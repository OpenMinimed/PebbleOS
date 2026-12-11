/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_predict.h"

#include <stdbool.h>
#include <stdint.h>

//! Run the hypo model on the predictor's window, and send the result to the watchface and, past
//! the treat threshold, as an alert popup. `bg_str` is the BG shown in the popup.
#ifdef CONFIG_MINIMED_HYPO
void minimed_hypo_check(const MinimedPredictWindow *win, const char *bg_str);

//! True if the model's treat score reached the treat threshold within the last `secs` seconds,
//! whether or not its popup is on. False while the hypo model is switched off.
bool minimed_hypo_check_recent(uint32_t secs);
#else
static inline void minimed_hypo_check(const MinimedPredictWindow *win, const char *bg_str) {}
static inline bool minimed_hypo_check_recent(uint32_t secs) { return false; }
#endif
