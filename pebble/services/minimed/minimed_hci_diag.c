/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_hci_diag.h"

#include "kernel/event_loop.h"
#include <pbl/kernel/time.h>
#include <pbl/settings/settings.h>

#include <pbl/logging/logging.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

#define DIAG_FILE      "/hcidiag"
#define DIAG_FILE_SIZE 128 // twice the record: an overwrite holds the old and the new one
static const char s_key[] = "txBusy";

typedef struct {
  uint32_t cmd;
  uint32_t acl;
  uint32_t last; // UTC seconds
} HciDiag;

static HciDiag s_diag;

void minimed_hci_diag_init(void) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, DIAG_FILE, DIAG_FILE_SIZE) != 0) {
    return;
  }
  HciDiag d;
  if (pbl_settings_get(&fd, s_key, sizeof(s_key), &d, sizeof(d)) == 0) {
    s_diag = d;
  }
  pbl_settings_close(&fd);
  PBL_LOG_INFO("hci: TX lock busy so far cmd %lu acl %lu, last %lu", (unsigned long)s_diag.cmd,
               (unsigned long)s_diag.acl, (unsigned long)s_diag.last);
}

static void prv_store_cb(void *data) {
  const HciDiag d = s_diag;
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, DIAG_FILE, DIAG_FILE_SIZE) != 0) {
    PBL_LOG_WRN("hci: diag persist open fail");
    return;
  }
  if (pbl_settings_set(&fd, s_key, sizeof(s_key), &d, sizeof(d)) != 0) {
    PBL_LOG_WRN("hci: diag persist set fail");
  }
  pbl_settings_close(&fd);
}

void minimed_hci_tx_busy(bool acl) {
  if (acl) {
    s_diag.acl++;
  } else {
    s_diag.cmd++;
  }
  s_diag.last = (uint32_t)pbl_realtime();
  launcher_task_add_callback(prv_store_cb, NULL);
}

void minimed_hci_diag_get(uint32_t *cmd, uint32_t *acl, uint32_t *last) {
  *cmd = s_diag.cmd;
  *acl = s_diag.acl;
  *last = s_diag.last;
}
