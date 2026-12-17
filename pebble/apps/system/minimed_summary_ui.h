/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "popups/minimed_smiley.h"

//! The summary view of the MiniMed app's Stats: the face of the last 24 hours, its numbers and the
//! faces of the last seven days. App task only.
void minimed_summary_ui_push(void);

//! The face of the last 24 hours, for the Stats menu row. MinimedSmileyCount: no data.
MinimedSmiley minimed_summary_ui_today(void);
