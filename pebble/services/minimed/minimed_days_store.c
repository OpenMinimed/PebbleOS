/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_days_store.h"

#include "kernel/event_loop.h"

#include <pbl/kernel/malloc.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>

#define DAYS_FILE      "/minimeddays"
#define DAYS_FILE_SIZE 2048 // over twice the record: an overwrite holds the old and the new one
#define DAYS_VERSION   1
static const char s_key[] = "days";

typedef struct {
  uint8_t version;
  uint8_t pad[3];
  uint32_t popup_at;
  MinimedDays days;
} DaysFile;

static void prv_save_cb(void *data) {
  DaysFile *file = data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, DAYS_FILE, DAYS_FILE_SIZE) != 0) {
    PBL_LOG_WRN("minimed: days persist open fail");
  } else {
    if (pbl_settings_set(&fd, s_key, sizeof(s_key), file, sizeof(*file)) != 0) {
      PBL_LOG_WRN("minimed: days persist set fail");
    }
    pbl_settings_close(&fd);
  }
  pbl_free(file);
}

void minimed_days_store_load(MinimedDays *days, uint32_t *popup_at) {
  DaysFile *file = pbl_zalloc(sizeof(*file));
  if (file == NULL) {
    return;
  }
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, DAYS_FILE, DAYS_FILE_SIZE) == 0) {
    if (pbl_settings_get(&fd, s_key, sizeof(s_key), file, sizeof(*file)) == 0 &&
        file->version == DAYS_VERSION) {
      *days = file->days;
      *popup_at = file->popup_at;
    }
    pbl_settings_close(&fd);
  }
  pbl_free(file);
}

void minimed_days_store_save(const MinimedDays *days, uint32_t popup_at) {
  DaysFile *file = pbl_zalloc(sizeof(*file));
  if (file == NULL) {
    return;
  }
  file->version = DAYS_VERSION;
  file->popup_at = popup_at;
  file->days = *days;
  launcher_task_add_callback(prv_save_cb, file);
}
