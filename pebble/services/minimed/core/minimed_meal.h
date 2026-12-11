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
//! readings follows a meal. 21 % is the default alert level, about 0.8 alerts a day past the gate.
float minimed_meal_percent(float score);

//! True when the score reaches `pct` percent (0 is always, 100 never).
bool minimed_meal_above_threshold(float score, uint8_t pct);

//! True when an alert makes sense at all: no bolus of 0.5 U or more in the last 45 minutes (the
//! meal is covered) and no reading under 90 mg/dL (5 mmol/L) in the last 30 minutes (a rebound
//! from a low, or the snack that treats one).
bool minimed_meal_gate_open(const MinimedPredictWindow *in);
