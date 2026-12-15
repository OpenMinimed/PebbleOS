/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_meal_check.h"

#include <pbl/kernel/time.h>
#include "minimed_hypo_check.h"
#include "minimed_meal.h"
#include "minimed_sake_sender.h"
#include "minimed_settings.h"
#include "popups/minimed_alert_popup.h"
#include "popups/minimed_sake_ui.h"

#include <math.h>
#include <stdio.h>

#include <pbl/logging/logging.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

// A meal nobody has bolused for yet: the model scores every live reading, the gate drops the cases
// a bolus, a recent low or a hypo model alert explain (the snack that treats a low looks like a
// meal) and a reading under 7.0 mmol/L, and one alert per cooldown at most. The model was fitted on
// a window with at most two missing readings in the last hour; fewer real readings than MIN_CELLS
// in the 4-hour window means the detector has not seen enough of the trace to be trusted.
#define MEAL_COOLDOWN_SECS (2 * 60 * 60)
#define MEAL_MIN_CELLS     40
#define MEAL_HYPO_SECS     (30 * 60) // a treat-level hypo score this recently closes the gate
static uint32_t s_meal_alert_last;

// A glucose change in mg/dL as signed text in the unit of the setting.
static void prv_delta_str(char *out, size_t n, float mgdl) {
  if (minimed_settings_get_unit_mgdl()) {
    int v = (int)lroundf(mgdl);
    v = v < -999 ? -999 : (v > 999 ? 999 : v);
    snprintf(out, n, "%+d", v);
    return;
  }
  int tenths = (int)lroundf(mgdl * 10.0f / 18.0182f);
  tenths = tenths < -999 ? -999 : (tenths > 999 ? 999 : tenths);
  const unsigned a = (unsigned)(tenths < 0 ? -tenths : tenths);
  snprintf(out, n, "%c%u.%u", tenths < 0 ? '-' : '+', a / 10, a % 10);
}

void minimed_meal_check(const MinimedPredictWindow *win, uint8_t bg_cells, const char *bg_str) {
  if (!win || !minimed_settings_feature_enabled(MINIMED_FEATURE_MEAL)) {
    return;
  }
  if (bg_cells < MEAL_MIN_CELLS) {
    PBL_LOG_INFO("minimed: meal skipped, %u/%d cells", (unsigned)bg_cells, MEAL_MIN_CELLS);
    return;
  }
  const float score = minimed_meal_score(win);
  const int32_t pct = (int32_t)(minimed_meal_percent(score) + 0.5f);
  const uint8_t level = minimed_settings_get_meal_alert_pct();
  const bool above = minimed_meal_above_threshold(score, level);
  const bool hypo = minimed_hypo_check_recent(MEAL_HYPO_SECS);
  const bool gate = minimed_meal_gate_open(win) && !hypo;
  const bool alert_on = minimed_settings_meal_alert_enabled();
  const uint32_t now = (uint32_t)pbl_realtime();
  const bool cooling = s_meal_alert_last != 0 && now - s_meal_alert_last < MEAL_COOLDOWN_SECS;
  PBL_LOG_INFO(
      "minimed: meal score %ld pct, level %u, above %d, gate %d, hypo %d, alert %d, cooldown %d",
      (long)pct, (unsigned)level, above, gate, hypo, alert_on, cooling);
  if (!above || !gate || !alert_on || cooling) {
    return;
  }
  s_meal_alert_last = now;
  char d15[12], d30[12], body[120];
  const float now_bg = win->bg[MINIMED_PREDICT_WINDOW - 1];
  prv_delta_str(d15, sizeof(d15), now_bg - win->bg[MINIMED_PREDICT_WINDOW - 4]);
  prv_delta_str(d30, sizeof(d30), now_bg - win->bg[MINIMED_PREDICT_WINDOW - 7]);
  snprintf(body, sizeof(body),
           "Meal score %ld%%\n%s in 15 min, %s in 30 min\nNo carbs logged in 45 min\nNow %s",
           (long)pct, d15, d30, bg_str[0] != '\0' ? bg_str : "---");
  char line[32];
  snprintf(line, sizeof(line), "meal alert %ld%%", (long)pct);
  minimed_sake_log(line);
  PBL_LOG_INFO("minimed: meal alert shown: score=%ld pct", (long)pct);
  minimed_alert_popup_push("Meal detected?", body, false);
}
