/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_carb_store.h"

#include "kernel/event_loop.h"
#include <pbl/kernel/malloc.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>

#include <string.h>

#define CARB_FILE      "/minimedcarb"
#define CARB_FILE_SIZE 1024 // twice the record: an overwrite holds the old and the new one
#define CARB_VERSION   1
static const char s_key[] = "carb";

typedef struct {
  uint8_t version;
  uint8_t pad[3];
  uint32_t hwm_seq;
  MinimedStatsCarbSnap snap;
} CarbFile;

// The launcher task writes a copy that is freed after: no static buffer on the Pebble 2 Duo.
static void prv_save_cb(void *data) {
  CarbFile *file = data;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, CARB_FILE, CARB_FILE_SIZE) != 0) {
    PBL_LOG_WRN("minimed: carb persist open fail");
  } else {
    if (pbl_settings_set(&fd, s_key, sizeof(s_key), file, sizeof(*file)) != 0) {
      PBL_LOG_WRN("minimed: carb persist set fail");
    }
    pbl_settings_close(&fd);
  }
  pbl_free(file);
}

bool minimed_carb_store_load(MinimedStatsCarbSnap *snap, uint32_t *hwm_seq) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, CARB_FILE, CARB_FILE_SIZE) != 0) {
    return false;
  }
  CarbFile file;
  const bool ok = pbl_settings_get(&fd, s_key, sizeof(s_key), &file, sizeof(file)) == 0 &&
                  file.version == CARB_VERSION;
  pbl_settings_close(&fd);
  if (ok) {
    *snap = file.snap;
    *hwm_seq = file.hwm_seq;
  }
  return ok;
}

void minimed_carb_store_save(const MinimedStatsCarbSnap *snap, uint32_t hwm_seq) {
  CarbFile *file = pbl_zalloc(sizeof(*file));
  if (file == NULL) {
    return;
  }
  file->version = CARB_VERSION;
  file->hwm_seq = hwm_seq;
  file->snap = *snap;
  launcher_task_add_callback(prv_save_cb, file);
}
