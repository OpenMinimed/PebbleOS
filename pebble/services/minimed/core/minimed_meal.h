/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_predict.h"

#include <stdbool.h>

//! Meal detector: scores whether a meal started in the last half hour, from the glucose trace and
//! the insulin of the window the predictor already builds (MinimedPredictWindow). The insulin of
//! the last 45 minutes is not read on purpose, so a bolus given with the meal cannot hide it: the
//! detector is for a meal the user has not bolused for yet. 25 features into a 32-16-1 int8 net
//! (about 1.4 KB), trained on MetaboNet subjects (sugar_predictor/meal). Pure C, no firmware
//! dependencies, so the host harness can run it.

//! The net's logit for the newest reading. Higher means more like the start of a meal.
float minimed_meal_score(const MinimedPredictWindow *in);

//! The score as a percentage, 100 / (1 + exp(-score)): 50 is the net's own even point. It is a
//! ranking, not the chance of a meal: the net was trained on a population where about 1 in 12
//! readings follows a meal. The alert level is a setting (MINIMED_MEAL_ALERT_DEFAULT).
float minimed_meal_percent(float score);

//! True when the score reaches `pct` percent (0 is always, 100 never).
bool minimed_meal_above_threshold(float score, uint8_t pct);

//! True when an alert makes sense at all: no carb entry above 15 g in the window (4 hours) and none
//! at all in the last 45 minutes (the rise is announced), and no reading under 70 mg/dL
//! (3.9 mmol/L) in the last 30 minutes (a rebound from a low, or the snack that treats one).
bool minimed_meal_gate_open(const MinimedPredictWindow *in);
