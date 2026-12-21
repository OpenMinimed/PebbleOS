/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_days.h"
#include "minimed_gauge.h"
#include "minimed_stats.h"
#include "minimed_task.h"

//! The pump session (minimed_session.c). minimed_task.c is the sole caller.

//! One-time setup, from minimed_task_init (the caller's task, before the MiniMed task exists).
void minimed_session_init(void);

//! The MiniMed task is running and its timers exist. MiniMed task only.
void minimed_session_task_started(void);

//! Handle one event from the transport or a timer. MiniMed task only.
void minimed_session_handle_event(const MinimedEvent *event);

#define MINIMED_STATS_UNKNOWN_PCT 0xFF
#define MINIMED_STATS_UNKNOWN_MIN INT32_MIN
#define MINIMED_STATS_UNKNOWN_AGE UINT32_MAX

//! What the app's stats view shows, gathered in one call.
typedef struct {
  MinimedStatsSummary day; //!< the last 24 hours
  uint8_t pump_batt_pct;   //!< or MINIMED_STATS_UNKNOWN_PCT
  uint8_t gst_batt_pct;    //!< the sensor transmitter's, or unknown
  int32_t sensor_left_min; //!< or MINIMED_STATS_UNKNOWN_MIN
  int32_t set_age_min;     //!< since the infusion set was started, or unknown
  int32_t reservoir_mu;    //!< milli-units, or MINIMED_STATS_UNKNOWN_MIN
  int32_t tank_min;        //!< minutes the reservoir lasts, in hour windows, or unknown
  uint32_t server_sync_age_s; //!< seconds since the history server last answered, or unknown
  int32_t pred_first_min;     //!< minutes until the first forecast can be scored, 0 if none waits
#ifdef CONFIG_MINIMED_SMILEY
  uint8_t sensor_used_pct; //!< of the sensor's session, or MINIMED_GAUGE_UNKNOWN
  uint8_t set_used_pct;    //!< of the infusion set's life, or MINIMED_GAUGE_UNKNOWN
  uint8_t tank_used_pct;   //!< of a full reservoir, or MINIMED_GAUGE_UNKNOWN
#endif
} MinimedStatsView;

//! The history server's newest stored sequence number, as the watchface passes it on. Safe from
//! any task. Without CONFIG_MINIMED_EXPORT it does nothing.
void minimed_session_export_cursor(uint32_t server_last_seq);

//! Fill `out` from the session's current state. Safe from the app task.
void minimed_session_get_stats(MinimedStatsView *out);

//! What the pump says about itself in its Device Information service, read once after each boot.
//! A field is empty until read, and "none" if the pump gives it empty. App task.
typedef struct {
  char model[12];
  char serial[16];
  char hardware[12];
  char firmware[12];
  char system_id[17]; //!< 8 bytes as hex
} MinimedPumpInfo;

void minimed_session_get_pump_info(MinimedPumpInfo *out);

#ifdef CONFIG_MINIMED_DEBUG
#include "minimed_debug.h"

//! Fill `out` with what the sensor debug view shows. Safe from the app task. MinimedDbgView is
//! about a kilobyte: the caller keeps it off its stack.
void minimed_session_get_debug(MinimedDbgView *out);

//! Write every page of the debug view to the flash log, one line per row. `view` and `lines`
//! (MINIMED_DBG_MAX_LINES rows) are the caller's buffers.
void minimed_session_debug_dump(MinimedDbgView *view, MinimedDbgLine *lines);
#endif

#ifdef CONFIG_MINIMED_SMILEY
#define MINIMED_FACE_HISTORY_DAYS (MINIMED_DAYS_KEPT - 1)

//! The figures of the days before today, oldest first.
typedef struct {
  uint16_t today; //!< local days since 1970
  MinimedDayFigures day[MINIMED_FACE_HISTORY_DAYS];
} MinimedFaceHistory;

//! Safe from the app task.
void minimed_session_get_faces(MinimedFaceHistory *out);
#endif
