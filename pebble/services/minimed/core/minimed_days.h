/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_stats.h"

#include <stdbool.h>
#include <stdint.h>

//! The face of a stretch of glucose, and the readings of the last days it is judged on. Pure, like
//! the rest of core/.
//!
//! A face counts the targets met, from 0 (very sad) to 3 (very happy): time in range at least
//! 70 %, mean 3.9 to 8.6 mmol/L, coefficient of variation at most 36 %. The fifth face is only for
//! every reading in range.

#define MINIMED_FACE_COUNT   5
#define MINIMED_FACE_PERFECT 4
#define MINIMED_FACE_NONE    MINIMED_FACE_COUNT //!< too few readings to tell

#define MINIMED_FACE_TIR_X10       700
#define MINIMED_FACE_MEAN_MAX_MGDL 154
#define MINIMED_FACE_CV_X10        360

#define MINIMED_FACE_NOW_MIN_N     12  //!< readings for the running 24 hours: one hour
#define MINIMED_FACE_DAY_MIN_N     202 //!< for a day of the history: 70 % of its 288
#define MINIMED_FACE_PERFECT_MIN_N 260 //!< for the fifth face: 90 %

#define MINIMED_FACE_POPUP_GAP_SECS (24 * 60 * 60)

//! Today and the seven days before it.
#define MINIMED_DAYS_KEPT  8
#define MINIMED_DAYS_SLOTS 288 //!< 5-minute slots of a day

//! The readings of one local day. `seen` marks the slots counted, so a reading read again (the
//! backfill after a reboot) is not counted twice.
typedef struct {
  uint16_t day; //!< local days since 1970; 0 = free
  uint16_t n;
  uint16_t low;
  uint16_t high;
  uint32_t sum;
  uint32_t sumsq;
  uint8_t seen[MINIMED_DAYS_SLOTS / 8];
} MinimedDay;

typedef struct {
  MinimedDay d[MINIMED_DAYS_KEPT]; //!< a day's place is day % MINIMED_DAYS_KEPT
} MinimedDays;

//! One reading (mg/dL) in slot `slot` of local day `day`. The slot's first reading counts.
void minimed_days_add(MinimedDays *days, uint16_t day, uint16_t slot, int32_t mgdl);

//! The figures of one day, for a list of days.
typedef struct {
  uint8_t face;    //!< MINIMED_FACE_NONE: too few readings to judge
  uint16_t n;      //!< readings kept; 0 for a day not kept
  uint16_t in_x10; //!< time in range, percent x10
  uint16_t cv_x10; //!< coefficient of variation, percent x10
  uint16_t mean_mgdl;
} MinimedDayFigures;

//! The figures of a kept day. A day not kept has n = 0 and no face.
void minimed_days_figures(const MinimedDays *days, uint16_t day, MinimedDayFigures *out);

//! The face of a kept day; MINIMED_FACE_NONE for one not kept or with too few readings.
uint8_t minimed_days_face(const MinimedDays *days, uint16_t day);

//! The face for the glucose figures of `s`; MINIMED_FACE_NONE under `min_n` readings.
uint8_t minimed_face(const MinimedStatsSummary *s, uint16_t min_n);

//! May the all-in-range popup show at `now`, when the last one was at `last` (0 = never)?
bool minimed_face_popup_due(uint32_t last, uint32_t now);
