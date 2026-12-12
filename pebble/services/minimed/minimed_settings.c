/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_settings.h"

#include "kernel/event_loop.h"
#include <pbl/settings/settings.h>

#include <pbl/logging/logging.h>
#include <pbl/util/size.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

// Shares the pump-pairing settings file (minimed_sake_service.c) rather than opening a second one
// -- this is one more small key in the same 256-byte budget, not a reason to pay for another file.
#define MINIMED_SETTINGS_FILE     "/minimedsake"
// An overwrite needs room for the old and the new record, so the file must hold twice its data.
#define MINIMED_SETTINGS_MAX_SIZE 512
static const char s_alerts_key[] = "alerts";
// Features are stored as the mask of those switched off, so a feature added later defaults on.
// The older "features" key held the enabled mask with only MINIMED_FEATURE_HYPO; it is read once
// if the new key is missing.
static const char s_features_off_key[] = "featuresOff";
static const char s_old_features_key[] = "features";
static const char s_set_started_key[] = "setStarted";
static const char s_set_notified_key[] = "setNotified";
static uint32_t s_set_started_at;
static uint32_t s_set_last_notification_day;
static const char s_sensor_start_key[] = "sensorStart";
static const char s_sensor_duration_key[] = "sensorDuration";
static const char s_sensor_notified_key[] = "sensorNotified";
static uint32_t s_sensor_start;
static uint16_t s_sensor_duration;
static uint8_t s_sensor_notified; // the MINIMED_EXPIRY_* alerts sent
static const char s_tank_alerts_key[] = "tankAlerts";
static uint8_t s_tank_alerts;
static const char s_hypo_treat_key[] = "hypoTreat";
static uint8_t s_hypo_treat_pct = MINIMED_HYPO_TREAT_DEFAULT;
static const char s_meal_alert_key[] = "mealAlert";
static uint8_t s_meal_alert_pct = MINIMED_MEAL_ALERT_DEFAULT;
static const char s_unit_mgdl_key[] = "unitMgdl";
static bool s_unit_mgdl;

// Defaults until the user changes them: low-BG pump alerts and the hypo alert, which also rings
// through Quiet Time (a predicted low should wake you, like a real pump alarm would).
static uint8_t s_alerts_mask =
    MINIMED_ALERT_LOW | MINIMED_ALERT_HYPO_MODEL | MINIMED_ALERT_HYPO_DND_BYPASS;
static uint8_t s_features_off;

void minimed_settings_init(void) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    return; // no file yet -> the default above stands
  }
  uint8_t v;
  if (pbl_settings_get(&fd, s_alerts_key, sizeof(s_alerts_key), &v, sizeof(v)) == 0) {
    s_alerts_mask = v;
  }
  if (pbl_settings_get(&fd, s_features_off_key, sizeof(s_features_off_key), &v, sizeof(v)) ==
      0) {
    s_features_off = v;
  } else if (pbl_settings_get(&fd, s_old_features_key, sizeof(s_old_features_key), &v,
                               sizeof(v)) == 0) {
    s_features_off = (v & MINIMED_FEATURE_HYPO) ? 0 : MINIMED_FEATURE_HYPO;
  }
  pbl_settings_get(&fd, s_set_started_key, sizeof(s_set_started_key), &s_set_started_at,
                    sizeof(s_set_started_at));
  pbl_settings_get(&fd, s_set_notified_key, sizeof(s_set_notified_key),
                    &s_set_last_notification_day, sizeof(s_set_last_notification_day));
  pbl_settings_get(&fd, s_sensor_start_key, sizeof(s_sensor_start_key), &s_sensor_start,
                    sizeof(s_sensor_start));
  pbl_settings_get(&fd, s_sensor_duration_key, sizeof(s_sensor_duration_key), &s_sensor_duration,
                    sizeof(s_sensor_duration));
  pbl_settings_get(&fd, s_sensor_notified_key, sizeof(s_sensor_notified_key), &s_sensor_notified,
                    sizeof(s_sensor_notified));
  pbl_settings_get(&fd, s_tank_alerts_key, sizeof(s_tank_alerts_key), &s_tank_alerts,
                    sizeof(s_tank_alerts));
  if (pbl_settings_get(&fd, s_hypo_treat_key, sizeof(s_hypo_treat_key), &v, sizeof(v)) == 0 &&
      v <= 100) {
    s_hypo_treat_pct = v;
  }
  if (pbl_settings_get(&fd, s_meal_alert_key, sizeof(s_meal_alert_key), &v, sizeof(v)) == 0 &&
      v <= 100) {
    s_meal_alert_pct = v;
  }
  if (pbl_settings_get(&fd, s_unit_mgdl_key, sizeof(s_unit_mgdl_key), &v, sizeof(v)) == 0 &&
      v <= 1) {
    s_unit_mgdl = (v != 0);
  }
  pbl_settings_close(&fd);
}

uint8_t minimed_settings_get_alerts(void) {
  return s_alerts_mask;
}

uint8_t minimed_settings_get_features(void) {
  return (uint8_t)~s_features_off;
}

bool minimed_settings_alert_enabled(bool is_low) {
  return (s_alerts_mask & (is_low ? MINIMED_ALERT_LOW : MINIMED_ALERT_OTHER)) != 0;
}

bool minimed_settings_hypo_alert_enabled(void) {
  return (s_alerts_mask & MINIMED_ALERT_HYPO_MODEL) != 0;
}

bool minimed_settings_meal_alert_enabled(void) {
  return (s_alerts_mask & MINIMED_ALERT_MEAL) != 0;
}

bool minimed_settings_hypo_dnd_bypass_enabled(void) {
  return (s_alerts_mask & MINIMED_ALERT_HYPO_DND_BYPASS) != 0;
}

// Flash writes are deferred to KernelMain so the app's menu never waits on filesystem I/O.
static void prv_store_alerts_cb(void *data) {
  const uint8_t v = (uint8_t)(uintptr_t)data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: settings persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_alerts_key, sizeof(s_alerts_key), &v, sizeof(v)) != 0) {
    PBL_LOG_WRN("minimed: settings persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_set_alerts(uint8_t mask) {
  if (mask == s_alerts_mask) {
    return; // no change -> no flash write
  }
  PBL_LOG_INFO("minimed: settings alerts 0x%02x -> 0x%02x", s_alerts_mask, mask);
  s_alerts_mask = mask;
  launcher_task_add_callback(prv_store_alerts_cb, (void *)(uintptr_t)mask);
}

uint8_t minimed_settings_get_hypo_treat_pct(void) {
  return s_hypo_treat_pct;
}

static void prv_store_hypo_treat_cb(void *data) {
  const uint8_t v = (uint8_t)(uintptr_t)data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: settings persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_hypo_treat_key, sizeof(s_hypo_treat_key), &v, sizeof(v)) != 0) {
    PBL_LOG_WRN("minimed: settings persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_set_hypo_treat_pct(uint8_t pct) {
  if (pct > 100 || pct == s_hypo_treat_pct) {
    return;
  }
  PBL_LOG_INFO("minimed: settings hypo treat %u -> %u pct", s_hypo_treat_pct, pct);
  s_hypo_treat_pct = pct;
  launcher_task_add_callback(prv_store_hypo_treat_cb, (void *)(uintptr_t)pct);
}

uint8_t minimed_settings_get_meal_alert_pct(void) {
  return s_meal_alert_pct;
}

static void prv_store_meal_alert_cb(void *data) {
  const uint8_t v = (uint8_t)(uintptr_t)data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: settings persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_meal_alert_key, sizeof(s_meal_alert_key), &v, sizeof(v)) != 0) {
    PBL_LOG_WRN("minimed: settings persist set fail");
  }
  pbl_settings_close(&fd);
}

// The first level below `cur` in a falling list, else the first one.
static uint8_t prv_next_level(uint8_t cur, const uint8_t *levels, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (levels[i] < cur) {
      return levels[i];
    }
  }
  return levels[0];
}

uint8_t minimed_settings_next_meal_alert_pct(void) {
  static const uint8_t levels[] = {21, 15, 12, 10};
  return prv_next_level(s_meal_alert_pct, levels, PBL_ARRAY_SIZE(levels));
}

uint8_t minimed_settings_next_hypo_treat_pct(void) {
  static const uint8_t levels[] = {50, 40, 32, 20};
  return prv_next_level(s_hypo_treat_pct, levels, PBL_ARRAY_SIZE(levels));
}

void minimed_settings_set_meal_alert_pct(uint8_t pct) {
  if (pct > 100 || pct == s_meal_alert_pct) {
    return;
  }
  PBL_LOG_INFO("minimed: settings meal alert %u -> %u pct", s_meal_alert_pct, pct);
  s_meal_alert_pct = pct;
  launcher_task_add_callback(prv_store_meal_alert_cb, (void *)(uintptr_t)pct);
}

bool minimed_settings_get_unit_mgdl(void) {
  return s_unit_mgdl;
}

static void prv_store_unit_cb(void *data) {
  const uint8_t v = (uint8_t)(uintptr_t)data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: settings persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_unit_mgdl_key, sizeof(s_unit_mgdl_key), &v, sizeof(v)) != 0) {
    PBL_LOG_WRN("minimed: settings persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_set_unit_mgdl(bool mgdl) {
  if (mgdl == s_unit_mgdl) {
    return;
  }
  PBL_LOG_INFO("minimed: settings unit mgdl %d -> %d", (int)s_unit_mgdl, (int)mgdl);
  s_unit_mgdl = mgdl;
  launcher_task_add_callback(prv_store_unit_cb, (void *)(uintptr_t)(mgdl ? 1 : 0));
}

bool minimed_settings_feature_enabled(uint8_t feature) {
  return (s_features_off & feature) == 0;
}

static void prv_store_features_cb(void *data) {
  const uint8_t v = (uint8_t)(uintptr_t)data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: settings persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_features_off_key, sizeof(s_features_off_key), &v, sizeof(v)) !=
      0) {
    PBL_LOG_WRN("minimed: settings persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_set_features(uint8_t mask) {
  const uint8_t off = (uint8_t)~mask;
  if (off == s_features_off) {
    return;
  }
  PBL_LOG_INFO("minimed: settings features off 0x%02x -> 0x%02x", s_features_off, off);
  s_features_off = off;
  launcher_task_add_callback(prv_store_features_cb, (void *)(uintptr_t)off);
}

static void prv_store_set_reminder_cb(void *unused) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: reminder persist open fail");
    return;
  }
  const int start_rc = pbl_settings_set(&fd, s_set_started_key, sizeof(s_set_started_key),
                                              &s_set_started_at, sizeof(s_set_started_at));
  const int notified_rc =
      pbl_settings_set(&fd, s_set_notified_key, sizeof(s_set_notified_key),
                        &s_set_last_notification_day, sizeof(s_set_last_notification_day));
  if (start_rc != 0 || notified_rc != 0) {
    PBL_LOG_WRN("minimed: reminder persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_get_set_reminder(uint32_t *set_started_at, uint32_t *last_notification_day) {
  *set_started_at = s_set_started_at;
  *last_notification_day = s_set_last_notification_day;
}

void minimed_settings_set_set_reminder(uint32_t set_started_at, uint32_t last_notification_day) {
  if (set_started_at == s_set_started_at && last_notification_day == s_set_last_notification_day) {
    return;
  }
  s_set_started_at = set_started_at;
  s_set_last_notification_day = last_notification_day;
  launcher_task_add_callback(prv_store_set_reminder_cb, NULL);
}

static void prv_store_sensor_reminder_cb(void *unused) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: sensor reminder persist open fail");
    return;
  }
  const int start_rc = pbl_settings_set(&fd, s_sensor_start_key, sizeof(s_sensor_start_key),
                                              &s_sensor_start, sizeof(s_sensor_start));
  const int duration_rc =
      pbl_settings_set(&fd, s_sensor_duration_key, sizeof(s_sensor_duration_key),
                        &s_sensor_duration, sizeof(s_sensor_duration));
  const int notified_rc =
      pbl_settings_set(&fd, s_sensor_notified_key, sizeof(s_sensor_notified_key),
                        &s_sensor_notified, sizeof(s_sensor_notified));
  if (start_rc != 0 || duration_rc != 0 || notified_rc != 0) {
    PBL_LOG_WRN("minimed: sensor reminder persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_settings_get_sensor_reminder(uint32_t *session_start, uint16_t *duration_minutes,
                                          uint8_t *alerts) {
  *session_start = s_sensor_start;
  *duration_minutes = s_sensor_duration;
  *alerts = s_sensor_notified;
}

void minimed_settings_set_sensor_reminder(uint32_t session_start, uint16_t duration_minutes,
                                          uint8_t alerts) {
  if (session_start == s_sensor_start && duration_minutes == s_sensor_duration &&
      alerts == s_sensor_notified) {
    return;
  }
  s_sensor_start = session_start;
  s_sensor_duration = duration_minutes;
  s_sensor_notified = alerts;
  launcher_task_add_callback(prv_store_sensor_reminder_cb, NULL);
}

static void prv_store_tank_alerts_cb(void *unused) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    PBL_LOG_WRN("minimed: tank alerts persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_tank_alerts_key, sizeof(s_tank_alerts_key), &s_tank_alerts,
                       sizeof(s_tank_alerts)) != 0) {
    PBL_LOG_WRN("minimed: tank alerts persist set fail");
  }
  pbl_settings_close(&fd);
}

uint8_t minimed_settings_get_tank_alerts(void) {
  return s_tank_alerts;
}

void minimed_settings_set_tank_alerts(uint8_t alerts) {
  if (alerts == s_tank_alerts) {
    return;
  }
  s_tank_alerts = alerts;
  launcher_task_add_callback(prv_store_tank_alerts_cb, NULL);
}
