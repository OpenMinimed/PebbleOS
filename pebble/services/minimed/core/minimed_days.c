/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_days.h"

#include <string.h>

void minimed_days_add(MinimedDays *days, uint16_t day, uint16_t slot, int32_t mgdl) {
  if (day == 0 || slot >= MINIMED_DAYS_SLOTS || mgdl <= 0) {
    return;
  }
  MinimedDay *d = &days->d[day % MINIMED_DAYS_KEPT];
  if (d->day != day) {
    memset(d, 0, sizeof(*d));
    d->day = day;
  }
  const uint8_t bit = (uint8_t)(1u << (slot % 8));
  if (d->seen[slot / 8] & bit) {
    return;
  }
  d->seen[slot / 8] |= bit;
  // The same range as the 24-hour statistics, so both give the same figures.
  const int32_t lo = MINIMED_STATS_GLUC_BASE + 1;
  const int32_t hi = MINIMED_STATS_GLUC_BASE + 255;
  const uint32_t v = (uint32_t)(mgdl < lo ? lo : (mgdl > hi ? hi : mgdl));
  d->n++;
  if (v < MINIMED_STATS_LOW_MGDL) {
    d->low++;
  } else if (v > MINIMED_STATS_HIGH_MGDL) {
    d->high++;
  }
  d->sum += v;
  d->sumsq += v * v;
}

uint8_t minimed_face(const MinimedStatsSummary *s, uint16_t min_n) {
  if (s->glucose_n == 0 || s->glucose_n < min_n) {
    return MINIMED_FACE_NONE;
  }
  // One reading out of range is at least 0.1 %, so zero means none.
  if (s->low_x10 == 0 && s->high_x10 == 0 && s->glucose_n >= MINIMED_FACE_PERFECT_MIN_N) {
    return MINIMED_FACE_PERFECT;
  }
  uint8_t met = 0;
  met += s->in_x10 >= MINIMED_FACE_TIR_X10;
  met += s->mean_mgdl >= MINIMED_STATS_LOW_MGDL && s->mean_mgdl <= MINIMED_FACE_MEAN_MAX_MGDL;
  met += s->cv_x10 <= MINIMED_FACE_CV_X10;
  return met;
}

void minimed_days_figures(const MinimedDays *days, uint16_t day, MinimedDayFigures *out) {
  memset(out, 0, sizeof(*out));
  out->face = MINIMED_FACE_NONE;
  const MinimedDay *d = &days->d[day % MINIMED_DAYS_KEPT];
  if (day == 0 || d->day != day || d->n == 0) {
    return;
  }
  MinimedStatsSummary s;
  memset(&s, 0, sizeof(s));
  minimed_stats_glucose_figures(&s, d->n, d->low, d->high, d->sum, d->sumsq);
  out->face = minimed_face(&s, MINIMED_FACE_DAY_MIN_N);
  out->n = d->n;
  out->in_x10 = s.in_x10;
  out->cv_x10 = s.cv_x10;
  out->mean_mgdl = s.mean_mgdl;
}

uint8_t minimed_days_face(const MinimedDays *days, uint16_t day) {
  MinimedDayFigures f;
  minimed_days_figures(days, day, &f);
  return f.face;
}

bool minimed_face_popup_due(uint32_t last, uint32_t now) {
  if (last == 0 || now >= last + MINIMED_FACE_POPUP_GAP_SECS) {
    return true;
  }
  // A last time more than a gap ahead is from a wrong clock.
  return last >= now + MINIMED_FACE_POPUP_GAP_SECS;
}
