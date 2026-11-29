/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pebble/services/app_session.h>
#include <process_management/app_manager.h>
#ifdef CONFIG_MINIMED_SAKE
#include "minimed_sake_sender.h"
#endif

struct pbl_pp_session *app_session_get_current(void) {
  const PebbleProcessMd *md = app_manager_get_current_app_md();

  if (md == nullptr) {
    return nullptr;
  }
#ifdef CONFIG_MINIMED_SAKE
  // A session claimed by the app (the MiniMed loopback) wins over the allow_js system pick.
  struct pbl_pp_session *claimed = minimed_sake_sender_get_session();
  if (claimed != nullptr) {
    return claimed;
  }
#endif
  if (md->allow_js) {
    return pbl_pp_session_get_system();
  }

  if (uuid_is_system(&md->uuid) || uuid_is_invalid(&md->uuid)) {
    return nullptr;
  }

  return pbl_pp_session_get_app();
}

void app_session_sanitize(struct pbl_pp_session **session) {
  struct pbl_pp_session *permitted = app_session_get_current();

  if (*session == nullptr || *session == permitted) {
    *session = permitted;
  } else {
    *session = nullptr;
  }
}
