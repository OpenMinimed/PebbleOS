/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_annunciation.h"
#include "minimed_history.h"
#include "minimed_status.h"

#include <stdbool.h>
#include <stdint.h>

//! What the pump says about its sensor, kept for the sensor debug view: the raw bytes, the flags
//! and states behind the one label the watchface shows, and a short history of them, so that a
//! "Sensor updating" can be read back after the fact. NimBLE-free and PebbleOS-free: the session
//! feeds it, the app reads a copy and asks for text lines. Times are watch-clock seconds.

#define MINIMED_DBG_REC_MAX 24 //!< raw bytes of the newest CGM record
#define MINIMED_DBG_SG_N      48 //!< SG samples kept, oldest first: four hours at five minutes
#define MINIMED_DBG_SG_ROWS   8  //!< how many of them the SG history page lists
#define MINIMED_DBG_PUSH_N  8
#define MINIMED_DBG_ALARM_N 6
#define MINIMED_DBG_TL_N    16
#define MINIMED_DBG_RAW_MAX 20 //!< raw bytes kept of one extra read
#define MINIMED_DBG_UNKNOWN 0xFF
#define MINIMED_DBG_ABSENT  0xFFFE //!< `err` of an extra read: the pump has no such characteristic
#define MINIMED_DBG_MAX_LINES 24

//! Kinds of timeline entry. `a` and `b` carry the values, see minimed_debug_page_lines.
typedef enum {
  MinimedDbgTlMsg,       //!< Sensor Message State a -> b
  MinimedDbgTlConn,      //!< Sensor Connectivity State a -> b
  MinimedDbgTlBgInvalid, //!< a = 1: the pump has no glucose, a = 0: it has again
  MinimedDbgTlMarker,    //!< a = 1: a run of records without a value began, a = 0: it ended
  MinimedDbgTlAlarm,     //!< an annunciation, its type is a + (b << 8)
} MinimedDbgTlKind;

typedef struct {
  uint32_t when;
  uint8_t kind; //!< MinimedDbgTlKind
  uint8_t a;
  uint8_t b;
  uint8_t pad;
} MinimedDbgEvent;

typedef struct {
  uint32_t when;
  uint64_t flags; //!< the IDD Status Changed word, continuation bits included
} MinimedDbgPush;

typedef struct {
  uint32_t when;
  uint32_t seq;
  uint16_t sg; //!< raw SG value, a code from 0x0300 up
  uint16_t isig;
  int16_t v_counter;
  uint8_t has_isig;
  uint8_t pad;
} MinimedDbgSg;

typedef struct {
  uint32_t when;
  uint16_t type;
  uint8_t status;
  uint8_t silenced;
  uint8_t aux_len;
  uint8_t aux[8];
} MinimedDbgAlarm;

//! The reads that are not part of the normal poll. Their bytes are shown as the pump sent them
//! (or decrypted, when the pump had encrypted them).
typedef enum {
  MinimedDbgRawCgmStatus,  //!< CGM Status 0x2AA9
  MinimedDbgRawCgmFeature, //!< CGM Feature 0x2AA8
  MinimedDbgRawRunTime,    //!< CGM Session Run Time 0x2AAB
  MinimedDbgRawExpiration, //!< Medtronic 0x0202, as pushed
  MinimedDbgRawMeasExt,    //!< Medtronic 0x0200
  MinimedDbgRawConnState,  //!< Medtronic 0x0201
  MinimedDbgRawCalTime,    //!< Medtronic 0x0203
  MinimedDbgRawNextCal,    //!< Medtronic 0x0204
  MinimedDbgRawAlgorithm,  //!< Medtronic 0x0205
  MinimedDbgRawCount
} MinimedDbgRawId;

typedef struct {
  uint32_t when; //!< 0: not read yet
  uint16_t err;  //!< stack status when the read failed, else 0
  uint8_t len;
  uint8_t decrypted; //!< the bytes are the SAKE plaintext
  uint8_t data[MINIMED_DBG_RAW_MAX];
} MinimedDbgRaw;

typedef struct {
  // IDD Status and the therapy algorithm states, as of the last read of both.
  bool have_status;
  uint32_t status_when;
  uint8_t therapy;
  uint8_t operational;
  uint8_t conn; //!< Sensor Connectivity State bits
  uint8_t msg;  //!< Sensor Message State
  uint8_t flags;
  bool have_tas;
  uint8_t shield;
  uint8_t readiness;
  uint16_t temp_target_min;
  uint32_t msg_since;  //!< when `msg` was first seen with its current value
  uint32_t conn_since; //!< likewise
  bool bg_invalid;

  // The newest CGM record.
  uint8_t rec[MINIMED_DBG_REC_MAX];
  uint8_t rec_len;
  uint32_t rec_when;
  uint16_t rec_offset; //!< its Time Offset, the one that tells a new reading from a re-poll
  bool have_rec;
  uint32_t n_new;       //!< records with a new Time Offset
  uint32_t n_same;      //!< the same record read again
  uint32_t n_nosg;      //!< new records without a glucose value
  uint16_t marker_run;  //!< new records without a value in a row now
  uint16_t marker_last; //!< length of the previous such run
  uint32_t marker_since;
  int32_t last_mgdl; //!< the last real value, or -1
  uint32_t last_mgdl_when;

  // Counters of the session.
  uint16_t n_push;
  uint16_t n_decrypt_fail;
  uint16_t n_gatt_err;

  // The SG samples, oldest first (they arrive late and out of order from the backfill).
  MinimedDbgSg sg[MINIMED_DBG_SG_N];
  uint8_t sg_n;
  // Short histories, newest written last; `head` is the next slot to write.
  MinimedDbgPush push[MINIMED_DBG_PUSH_N];
  uint8_t push_n, push_head;
  MinimedDbgAlarm alarm[MINIMED_DBG_ALARM_N];
  uint8_t alarm_n, alarm_head;
  MinimedDbgEvent tl[MINIMED_DBG_TL_N];
  uint8_t tl_n, tl_head;
  MinimedDbgRaw raw[MinimedDbgRawCount];
} MinimedDebug;

void minimed_debug_init(MinimedDebug *d);

//! The IDD Status and TAS reads of one status cycle (either may be invalid) and the verdict
//! on whether the pump has glucose.
void minimed_debug_status(MinimedDebug *d, const MinimedIddStatus *st, const MinimedTas *tas,
                          bool bg_invalid, uint32_t now);

//! One CGM Measurement record as the pump sent it, decrypted, whole.
void minimed_debug_cgm(MinimedDebug *d, const uint8_t *rec, uint16_t len, uint32_t now);

//! One IDD Status Changed push.
void minimed_debug_push(MinimedDebug *d, uint64_t flags, uint32_t now);

//! One SG Measurement record of the pump's event log, with its time `when` (watch clock). Read live
//! it is the arrival time; from the backfill it is the placed time. The samples are kept in time
//! order, and one within two and a half minutes of a kept one is the same sample.
void minimed_debug_sg(MinimedDebug *d, const MinimedHistSg *sg, uint32_t when);

//! One annunciation record.
void minimed_debug_alarm(MinimedDebug *d, const MinimedAnnunciation *a, uint32_t now);

//! The result of one extra read. `err` is the stack status for a failed read, else 0.
void minimed_debug_raw(MinimedDebug *d, MinimedDbgRawId id, const uint8_t *data, uint16_t len,
                       bool decrypted, uint16_t err, uint32_t now);

//! What the app shows: the history above plus what the session knows besides.
typedef struct {
  MinimedDebug d;
  uint32_t now;
  uint8_t pump_batt_pct; //!< or MINIMED_DBG_UNKNOWN
  uint8_t gst_batt_pct;  //!< or MINIMED_DBG_UNKNOWN
  uint32_t sensor_start; //!< 0 if unknown
  uint32_t sensor_end;   //!< 0 if unknown
  char label[20];        //!< the status label the watchface gets ("" = normal)
  bool sg_below;
  bool sg_above;
  bool push_mode;
  bool link_alive;
  uint16_t mtu;
  uint32_t heap_free;
  uint32_t heap_max_free;
  uint32_t last_traffic; //!< when the pump last sent anything, 0 if never
} MinimedDbgView;

typedef enum {
  MinimedDbgPageHealth,
  MinimedDbgPageState,
  MinimedDbgPageCgm,
  MinimedDbgPageSg,
  MinimedDbgPagePush,
  MinimedDbgPageAlarm,
  MinimedDbgPageTimeline,
  MinimedDbgPageSession,
  MinimedDbgPageExtra,
  MinimedDbgPageCount
} MinimedDbgPage;

//! One row of a page: a short title and a value.
typedef struct {
  char t[14];
  char v[30];
} MinimedDbgLine;

const char *minimed_debug_page_name(MinimedDbgPage page);

//! One row for sample `i` (0 = oldest) of the kept SG samples, for the log: age, SG code, ISIG and
//! V counter. False when there is no such sample.
bool minimed_debug_sample_row(const MinimedDbgView *view, int i, MinimedDbgLine *out);

//! Fill `out` with the rows of `page`, at most `max` (MINIMED_DBG_MAX_LINES is always enough).
//! Returns how many. Pure text: ages are against `view->now`.
int minimed_debug_page_lines(const MinimedDbgView *view, MinimedDbgPage page, MinimedDbgLine *out,
                             int max);

//! Names used in the pages, exposed for the host tests.
const char *minimed_debug_msg_name(uint8_t msg);
