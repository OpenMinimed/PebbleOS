/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

// Column order and arithmetic mirror sugar_predictor/meal/common.py::engineer(); the host test
// checks this against logits recorded from the numpy model (meal_testvec.bin).

#include "minimed_meal.h"

#include "minimed_meal_model.h"

#include <math.h>

#define NEW  (MINIMED_PREDICT_WINDOW - 1) // index of the newest cell
#define N_INS 39                          // insulin cells t-9 back to t-47
#define LAG_INS 9                         // cells of insulin the model does not read
#define BOLUS_U 0.5f
#define LOW_MGDL 70.0f // 3.9 mmol/L: below it a snack to treat a low is likely, not a meal
#define LOW_CELLS 6    // how far back a low counts: 30 minutes
#define MEAL_MIN_MGDL 126.0f // 7.0 mmol/L: below it a slow rise is a morning rise, not a meal
#define CARB_CELLS 9   // how far back any carb entry counts: 45 minutes
#define MEAL_G     15.0f // a carb entry above it is a meal, which counts back the whole window

_Static_assert(MEAL_N_IN == 25, "meal model input size");
_Static_assert(MINIMED_PREDICT_WINDOW == 48, "meal model window size");

static inline float prv_rise(const float *bg, int k) { // g[t] - g[t-k]
  return bg[NEW] - bg[NEW - k];
}

// Insulin of the cell t-9-j in units, clipped like the training data.
static inline float prv_ins(const MinimedPredictWindow *in, int j) {
  const float v = in->ins[NEW - LAG_INS - j];
  return v < 0.0f ? 0.0f : (v > 20.0f ? 20.0f : v);
}

static void prv_features(const MinimedPredictWindow *in, float f[MEAL_N_IN]) {
  const float *bg = in->bg;
  int n = 0;
  f[n++] = (bg[NEW] - 120.0f) / 60.0f;
  static const int lags[7] = {1, 2, 3, 4, 6, 9, 12};
  for (int i = 0; i < 7; i++) {
    f[n++] = prv_rise(bg, lags[i]) / 30.0f;
  }
  f[n++] = (2.0f * prv_rise(bg, 2) - prv_rise(bg, 4)) / 20.0f;
  f[n++] = (2.0f * prv_rise(bg, 3) - prv_rise(bg, 6)) / 30.0f;
  f[n++] = (2.0f * prv_rise(bg, 6) - prv_rise(bg, 12)) / 40.0f;

  // The last two hours against the newest reading: highest, lowest, and how long ago the lowest.
  float hi = -1e9f, lo = 1e9f;
  int lo_k = 1;
  for (int k = 1; k <= 24; k++) {
    const float d = bg[NEW - k] - bg[NEW];
    if (d > hi) {
      hi = d;
    }
    if (d < lo) {
      lo = d;
      lo_k = k;
    }
  }
  f[n++] = hi / 60.0f;
  f[n++] = -lo / 60.0f;
  f[n++] = (float)lo_k / 24.0f;

  // The four hours: mean and standard deviation of the difference to the newest reading.
  float sum = 0.0f;
  for (int k = 1; k < MINIMED_PREDICT_WINDOW; k++) {
    sum += bg[NEW - k] - bg[NEW];
  }
  const float mean = sum / (float)NEW;
  float var = 0.0f;
  for (int k = 1; k < MINIMED_PREDICT_WINDOW; k++) {
    const float d = bg[NEW - k] - bg[NEW] - mean;
    var += d * d;
  }
  f[n++] = mean / 60.0f;
  f[n++] = sqrtf(var / (float)NEW) / 60.0f;

  // Insulin in bins of minutes before the newest reading: 45-60, 60-90, 90-120, 120-180, 180+.
  static const int edges[6] = {0, 3, 9, 15, 27, N_INS};
  for (int b = 0; b < 5; b++) {
    float s = 0.0f;
    for (int j = edges[b]; j < edges[b + 1]; j++) {
      s += prv_ins(in, j);
    }
    f[n++] = log1pf(s * 2.0f) / 2.0f;
  }
  int first = N_INS;
  float big = 0.0f;
  for (int j = 0; j < N_INS; j++) {
    const float v = prv_ins(in, j);
    if (first == N_INS && v >= BOLUS_U) {
      first = j;
    }
    if (v > big) {
      big = v;
    }
  }
  f[n++] = (float)(first + LAG_INS) / 48.0f;
  f[n++] = log1pf(big * 2.0f) / 2.0f;
  f[n++] = in->tod_sin;
  f[n++] = in->tod_cos;
}

static void prv_dense(const signed char *w, float scale, const float *b, const float *x, int n_in,
                      float *y, int n_out, bool relu) {
  for (int o = 0; o < n_out; o++) {
    float acc = 0.0f;
    const signed char *row = w + o * n_in;
    for (int i = 0; i < n_in; i++) {
      acc += (float)row[i] * x[i];
    }
    acc = acc * scale + b[o];
    y[o] = (relu && acc < 0.0f) ? 0.0f : acc;
  }
}

float minimed_meal_score(const MinimedPredictWindow *in) {
  float f[MEAL_N_IN], h1[MEAL_H1], h2[MEAL_H2], out;
  prv_features(in, f);
  prv_dense(meal_w1, meal_s1, meal_b1, f, MEAL_N_IN, h1, MEAL_H1, true);
  prv_dense(meal_w2, meal_s2, meal_b2, h1, MEAL_H1, h2, MEAL_H2, true);
  prv_dense(meal_w3, meal_s3, meal_b3, h2, MEAL_H2, &out, 1, false);
  return out;
}

float minimed_meal_percent(float score) {
  return 100.0f / (1.0f + expf(-score));
}

bool minimed_meal_above_threshold(float score, uint8_t pct) {
  return minimed_meal_percent(score) >= (float)pct;
}

bool minimed_meal_gate_open(const MinimedPredictWindow *in) {
  // A meal in the last 4 hours, or any entry in the last 45 minutes: the rise is announced. A meal
  // rises for longer than 45 minutes; a snack of 15 g or less does not cover a forgotten meal. A
  // bolus alone does not close the gate: the pump's auto corrections follow a rise, and a forgotten
  // meal makes one. No alert while the newest reading is under MEAL_MIN_MGDL.
  if (in->bg[NEW] < MEAL_MIN_MGDL) {
    return false;
  }
  for (int k = 0; k <= NEW; k++) {
    const float grams = in->carb[k];
    if (grams > MEAL_G || (grams > 0.0f && k >= NEW - CARB_CELLS)) {
      return false;
    }
  }
  for (int k = NEW - LOW_CELLS; k <= NEW; k++) {
    if (in->bg[k] < LOW_MGDL) {
      return false;
    }
  }
  return true;
}
