/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! Rolling 24-hour statistics for the MiniMed app: glucose in 5-minute slots, insulin in
//! 15-minute slots. Pure, like the rest of core/. Times are seconds on any one clock, as long as
//! the caller uses the same clock throughout.

#define MINIMED_STATS_WINDOW_SECS (24 * 60 * 60)
#define MINIMED_STATS_GLUC_SECS   300
#define MINIMED_STATS_GLUC_SLOTS  (MINIMED_STATS_WINDOW_SECS / MINIMED_STATS_GLUC_SECS)
#define MINIMED_STATS_INS_SECS    900
#define MINIMED_STATS_INS_SLOTS   (MINIMED_STATS_WINDOW_SECS / MINIMED_STATS_INS_SECS)
//! Carbohydrates also go into hourly slots for the multi-day average.
#define MINIMED_STATS_CARB_DAYS   7
#define MINIMED_STATS_CARB_SECS   3600
#define MINIMED_STATS_CARB_SLOTS  (MINIMED_STATS_CARB_DAYS * 24)

//! A glucose slot keeps mg/dL - MINIMED_STATS_GLUC_BASE in one byte: 40..294 mg/dL, clamped.
#define MINIMED_STATS_GLUC_BASE 39
//! The time-in-range band, mg/dL: 3.9 to 10.0 mmol/L.
#define MINIMED_STATS_LOW_MGDL  70
#define MINIMED_STATS_HIGH_MGDL 180

typedef struct {
  uint32_t gluc_head; //!< slot index of the newest glucose slot; valid if gluc_have
  bool gluc_have;
  uint8_t gluc[MINIMED_STATS_GLUC_SLOTS]; //!< 0 = empty
  uint32_t ins_head;                      //!< slot index of the newest insulin slot
  bool ins_have;
  uint16_t basal[MINIMED_STATS_INS_SLOTS]; //!< 0.01 U per slot, microboluses and manual basal
  uint16_t bolus[MINIMED_STATS_INS_SLOTS]; //!< 0.01 U per slot
  uint16_t carbs[MINIMED_STATS_INS_SLOTS]; //!< grams per slot
  uint32_t carb_head;                      //!< slot index of the newest hourly carbohydrate slot
  bool carb_have;
  uint16_t carb_h[MINIMED_STATS_CARB_SLOTS]; //!< grams per hour, the last CARB_DAYS days
  float rate_u_per_h;                     //!< manual-mode basal rate carried forward
  uint32_t rate_ts;                        //!< the time up to which it has been counted
  uint32_t ins_since;                      //!< insulin is complete from here on; 0 = unknown
  uint32_t carb_since;     //!< the hourly carbs are complete from here (a restored ring); 0 = ins_since
  uint32_t carb_saved_at;  //!< when the restored ring was saved; 0 = none, or already checked
} MinimedStats;

//! The hourly carbohydrate ring as the firmware keeps it across a reboot.
typedef struct {
  uint32_t head;      //!< slot index of the newest hourly slot
  uint32_t since;     //!< the ring is complete from here on
  uint32_t saved_at;  //!< when it was written
  uint16_t h[MINIMED_STATS_CARB_SLOTS];
} MinimedStatsCarbSnap;

typedef struct {
  uint16_t glucose_n;   //!< readings in the window
  uint16_t glucose_cov; //!< percent of the window's 5-minute slots with a reading
  uint16_t low_x10;     //!< percent x10 of readings below the band
  uint16_t in_x10;
  uint16_t high_x10;
  uint16_t mean_mgdl;
  uint16_t cv_x10; //!< coefficient of variation, percent x10
  uint32_t basal_cu; //!< insulin of the window, 0.01 U
  uint32_t bolus_cu;
  uint32_t carbs_g;  //!< carbohydrates entered in the last 24 hours, grams
  uint16_t carbs_avg_g; //!< average per day over the whole days covered; 0 if carbs_days is 0
  uint8_t carbs_days;   //!< whole days the average covers, up to MINIMED_STATS_CARB_DAYS
  uint16_t ins_cov;//!< percent of the window the insulin figures cover
} MinimedStatsSummary;

void minimed_stats_reset(MinimedStats *st);

//! One glucose reading (mg/dL). A reading in the same slot replaces the earlier one.
void minimed_stats_add_glucose(MinimedStats *st, uint32_t ts, int32_t mgdl);

//! Insulin delivered at `ts`, in units: a bolus, or the algorithm's microbolus (counted as basal).
void minimed_stats_add_bolus(MinimedStats *st, uint32_t ts, float units);
void minimed_stats_add_micro(MinimedStats *st, uint32_t ts, float units);

//! Carbohydrates entered at `ts`, in grams. The average counts whole days back from now, so meals
//! at different times of the day weigh the same.
void minimed_stats_add_carbs(MinimedStats *st, uint32_t ts, uint16_t grams);
//! Only the 24-hour slots: for a meal whose hour is already in a restored ring.
void minimed_stats_add_carbs_window(MinimedStats *st, uint32_t ts, uint16_t grams);
//! Copy the hourly ring out. False while there is nothing worth keeping.
bool minimed_stats_carb_export(const MinimedStats *st, uint32_t now, MinimedStatsCarbSnap *out);
//! Take a ring back. False, and nothing taken, for a snapshot that cannot be right.
bool minimed_stats_carb_import(MinimedStats *st, uint32_t now, const MinimedStatsCarbSnap *snap);
//! Drop a restored ring, for example for another pump.
void minimed_stats_carb_discard(MinimedStats *st);

//! The manual-mode basal rate from `ts` on (U/h); 0 when the algorithm delivers basal.
void minimed_stats_set_basal_rate(MinimedStats *st, uint32_t ts, float u_per_h);

//! Insulin figures are complete from `ts` on (the oldest record the log read covered).
void minimed_stats_set_insulin_since(MinimedStats *st, uint32_t ts);

//! Fill the glucose figures of `out` from the sums over `n` readings (n > 0).
void minimed_stats_glucose_figures(MinimedStatsSummary *out, uint32_t n, uint32_t low,
                                   uint32_t high, uint32_t sum, uint32_t sumsq);

//! The window ending at `now`.
void minimed_stats_summary(MinimedStats *st, uint32_t now, MinimedStatsSummary *out);

#define MINIMED_STATS_TANK_UNKNOWN INT32_MIN
//! Minutes the reservoir lasts, walked forward in hour windows. Each future hour is charged what
//! the same hour used in the last 24 hours (basal and bolus together, so meals are in it), so a
//! night hour costs the night rate and a meal hour the meal rate. An hour with no full window
//! behind it, or no use in it, is charged the day average instead. Hours repeat day after day
//! until the reservoir runs out. A window with less than a day of insulin is scaled up, but not
//! from under a quarter of a day. MINIMED_STATS_TANK_UNKNOWN when it cannot be told.
int32_t minimed_stats_tank_minutes(MinimedStats *st, uint32_t now, int32_t reservoir_mu);
