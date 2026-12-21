/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_inventory_service.h"

#ifdef CONFIG_MINIMED_INVENTORY

#include "kernel/event_loop.h"
#include "minimed_sensor_reminder.h"
#include "popups/minimed_alert_popup.h"
#include "popups/minimed_inventory_popup.h"

#include <stdio.h>
#include <string.h>

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>

#include <pebble/services/clock.h>
#include <pebble/services/time.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

#define INV_FILE      "/minimedinv"
#define INV_FILE_SIZE 512

static const char s_inv_key[] = "inv";
static const char s_sensor_key[] = "sensorSeen";

static MinimedInventory s_inv;
static uint32_t s_sensor_seen; // the newest session start seen, pump clock; 0 until the first
static bool s_loaded;
static PBL_MUTEX_DEFINE(s_lock);

// On the launcher task. A copy goes out, so the stock can change while the write runs.
static void prv_store_cb(void *unused) {
  uint8_t blob[MINIMED_INV_BLOB_SIZE];
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const size_t len = minimed_inventory_serialize(&s_inv, blob, sizeof(blob));
  const uint32_t sensor_seen = s_sensor_seen;
  pbl_mutex_unlock(&s_lock);

  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, INV_FILE, INV_FILE_SIZE) != 0) {
    PBL_LOG_WRN("minimed: inventory persist open fail");
    return;
  }
  const int inv_rc = pbl_settings_set(&fd, s_inv_key, sizeof(s_inv_key), blob, len);
  const int sensor_rc =
      pbl_settings_set(&fd, s_sensor_key, sizeof(s_sensor_key), &sensor_seen, sizeof(sensor_seen));
  if (inv_rc != 0 || sensor_rc != 0) {
    PBL_LOG_WRN("minimed: inventory persist set fail %d %d", inv_rc, sensor_rc);
  }
  pbl_settings_close(&fd);
}

static void prv_store(void) {
  launcher_task_add_callback(prv_store_cb, NULL);
}

// On the launcher task. A pump event alerts; a user who asked for the window does not.
static void prv_ask_cb(void *unused) {
  minimed_inventory_popup_push(false);
}

static void prv_ask_alert_cb(void *unused) {
  minimed_inventory_popup_push(true);
}

static void prv_event(uint8_t item_mask, const char *what) {
  bool ask;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  ask = minimed_inventory_configured(&s_inv);
  if (ask) {
    minimed_inventory_add_pending(&s_inv, item_mask);
  }
  pbl_mutex_unlock(&s_lock);
  if (!ask) {
    return; // no place is on: the feature is not in use
  }
  PBL_LOG_INFO("minimed: inventory: %s", what);
  prv_store();
  launcher_task_add_callback(prv_ask_alert_cb, NULL);
}

void minimed_inv_load(void) {
  MinimedInventory loaded;
  uint8_t blob[MINIMED_INV_BLOB_SIZE];
  uint32_t sensor_seen = 0;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, INV_FILE, INV_FILE_SIZE) != 0) {
    PBL_LOG_WRN("minimed: inventory open fail");
    return;
  }
  // An older blob is shorter, and a read longer than the stored value fails.
  size_t stored = pbl_settings_get_len(&fd, s_inv_key, sizeof(s_inv_key));
  if (stored > sizeof(blob)) {
    stored = sizeof(blob);
  }
  const bool have =
      stored > 0 && pbl_settings_get(&fd, s_inv_key, sizeof(s_inv_key), blob, stored) == 0;
  pbl_settings_get(&fd, s_sensor_key, sizeof(s_sensor_key), &sensor_seen, sizeof(sensor_seen));
  pbl_settings_close(&fd);

  bool loaded_ok = false;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (have) {
    minimed_inventory_init(&loaded);
    if (minimed_inventory_deserialize(&loaded, blob, stored)) {
      s_inv = loaded;
      loaded_ok = true;
    }
  }
  s_sensor_seen = sensor_seen;
  s_loaded = true;
  pbl_mutex_unlock(&s_lock);

  // Once per boot: a log that shows whether the stock came back.
  if (loaded_ok) {
    PBL_LOG_INFO("minimed: inventory loaded, v%u, %u B", (unsigned)blob[0], (unsigned)stored);
  } else if (have) {
    PBL_LOG_WRN("minimed: inventory refused, v%u, %u B", (unsigned)blob[0], (unsigned)stored);
  } else {
    PBL_LOG_INFO("minimed: inventory empty");
  }
}

void minimed_inv_reservoir_changed(void) {
  prv_event(MINIMED_INV_EVENT_RESERVOIR, "new reservoir");
}

void minimed_inv_sensor_session(uint32_t pump_start) {
  if (pump_start == 0) {
    return;
  }
  bool changed;
  bool first;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint32_t before = s_sensor_seen;
  first = s_sensor_seen == 0;
  changed = !first && minimed_sensor_reminder_is_newer_session(s_sensor_seen, pump_start);
  // A start that is only a little later is the same session, read from its first record before
  // (see minimed_session.c): keep it, and do not ask again.
  const bool refined = !first && !changed && pump_start > s_sensor_seen;
  if (first || changed || refined) {
    s_sensor_seen = pump_start;
  }
  pbl_mutex_unlock(&s_lock);
  // Every read of the session start leaves a line, so a sensor change that was not asked about
  // can be told from one that was never seen.
  PBL_LOG_INFO("minimed: inventory: sensor session %lu, seen %lu, first=%d changed=%d",
               (unsigned long)pump_start, (unsigned long)before, (int)first, (int)changed);
  if (first || changed || refined) {
    prv_store();
  }
  if (changed) {
    prv_event(MINIMED_INV_EVENT_SENSOR, "new sensor");
  }
}

void minimed_inv_get(MinimedInventory *out) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  *out = s_inv;
  pbl_mutex_unlock(&s_lock);
}

void minimed_inv_set_active(uint8_t place, bool active) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  minimed_inventory_set_active(&s_inv, place, active);
  pbl_mutex_unlock(&s_lock);
  prv_store();
}

void minimed_inv_set_count(uint8_t place, MinimedInvItem item, uint16_t count) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (minimed_inventory_set_count(&s_inv, place, item, count)) {
    minimed_inventory_touch(&s_inv, place, (uint32_t)pbl_realtime());
  }
  pbl_mutex_unlock(&s_lock);
  prv_store();
}

uint8_t minimed_inv_book(uint8_t place, uint8_t item_mask) {
  char body[64] = "";
  size_t used = 0;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const uint8_t short_mask = minimed_inventory_book(&s_inv, place, item_mask);
  minimed_inventory_touch(&s_inv, place, (uint32_t)pbl_realtime());
  const uint8_t low = minimed_inventory_low_mask(&s_inv) & item_mask;
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if ((low & MINIMED_INV_BIT(item)) != 0 && used < sizeof(body)) {
      char total[12];
      minimed_inventory_format((MinimedInvItem)item,
                               minimed_inventory_total(&s_inv, (MinimedInvItem)item), total,
                               sizeof(total));
      used += (size_t)snprintf(body + used, sizeof(body) - used, "%s%s %s", used > 0 ? ", " : "",
                               minimed_inventory_item_name((MinimedInvItem)item), total);
    }
  }
  pbl_mutex_unlock(&s_lock);
  prv_store();
  if (low != 0) {
    minimed_alert_popup_push("Low stock", body, false);
  }
  return short_mask;
}

void minimed_inv_format_updated(const MinimedInventory *inv, uint8_t place, char *buf, size_t len) {
  const time_t updated = (time_t)minimed_inventory_updated(inv, place);
  if (updated == 0) {
    snprintf(buf, len, "Never");
    return;
  }
  struct pbl_tm t;
  pbl_localtime_r(&updated, &t);
  char clock[TIME_STRING_TIME_LENGTH];
  clock_copy_time_string_timestamp(clock, sizeof(clock), updated);
  snprintf(buf, len, "%04d-%02d-%02d %s", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, clock);
}

void minimed_inv_skip(uint8_t item_mask) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  minimed_inventory_skip(&s_inv, item_mask);
  pbl_mutex_unlock(&s_lock);
  prv_store();
}

void minimed_inv_ask(void) {
  launcher_task_add_callback(prv_ask_cb, NULL);
}

#endif // CONFIG_MINIMED_INVENTORY
