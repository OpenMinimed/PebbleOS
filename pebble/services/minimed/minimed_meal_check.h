/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_predict.h"

//! Run the meal detector on the predictor's window and, past its threshold with the gate open, pop
//! up an alert. `bg_cells` is how many of the window's 48 cells hold a real reading; `bg_str` is
//! the BG shown in the popup.
#ifdef CONFIG_MINIMED_MEAL
void minimed_meal_check(const MinimedPredictWindow *win, uint8_t bg_cells, const char *bg_str);
#else
static inline void minimed_meal_check(const MinimedPredictWindow *win, uint8_t bg_cells,
                                      const char *bg_str) {}
#endif
