/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

// The pump session: after the SAKE handshake, read the pump's CGM and IDD services as a GATT
// client -- the exchange serialiser, the parsers, and what goes to the watchface. The forecast and
// hypo models live in minimed_forecast.c, fed from here. Runs on the MiniMed task (minimed_task.c),
// driven by the events the transport (minimed_transport.h) and the timers post; it never calls the
// Bluetooth stack directly.

#include "minimed_session.h"

#include <pbl/kernel/time.h>
#include <pbl/kernel/heap.h>
#include <pebble/services/time.h>
#include <pbl/kernel/malloc.h>
#include "minimed_annunciation.h"
#include "minimed_carb_store.h"
#include "minimed_basal_iob.h"
#ifdef CONFIG_MINIMED_DEBUG
#include "minimed_debug.h"
#endif
#include "minimed_forecast.h"
#include "minimed_history.h"
#include "minimed_export.h"
#include "minimed_idd_flags.h"
#include "minimed_inventory_service.h"
#include "minimed_iob.h"
#include "minimed_sake_sender.h"
#include "minimed_settings.h"
#include "minimed_glucose_format.h"
#include "minimed_stats.h"
#ifdef CONFIG_MINIMED_SMILEY
#include "minimed_days_store.h"
#endif
#include "minimed_status.h"
#include "minimed_sensor_reminder.h"
#include "minimed_expiry_alert.h"
#include "minimed_set_reminder.h"
#include "minimed_task.h"
#include "minimed_transport.h"
#include "pebble_glucose_protocol.h"
#include "popups/minimed_alert_popup.h"
#include "popups/minimed_sake_ui.h"
#ifdef CONFIG_MINIMED_SMILEY
#include "popups/minimed_smiley_popup.h"
#endif

#include <stdio.h>
#include <string.h>

#include <pbl/kernel/mutex.h>
#include <pbl/logging/logging.h>
#include <pbl/util/time.h>

#include <pebble/services/time.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

// Timers (minimed_task_timer_start). Each fires as a MinimedEventTimer on this task.
enum {
  TimerKickoff,   // a beat after the handshake: start discovery
  TimerPoll,      // 60 s poll, or the 6-minute dead-man once push mode is proven
  TimerWatchdog,  // pump-liveness watchdog (silent-link retoggle)
  TimerDispatch,  // issue the next pending exchange
  TimerOpTimeout, // unwedge a lost terminating indication
  TimerBattery,
  TimerHeap, // fixed-interval kernel heap watch
  TimerDevinfo,
  TimerSensorInfo,
  TimerReminder,    // once a minute, with or without a pump link: set reminders
  TimerCount
};
_Static_assert(TimerCount <= MINIMED_TIMER_COUNT, "raise MINIMED_TIMER_COUNT");

// GATT operation tags: which request a MinimedEventGattDone answers.
enum {
  TagNone, // fire-and-forget: no completion event
  TagCgmFeatureRead,
  TagSubMeasurement,
  TagSubCgmRacp,
  TagSubSrcp,
  TagSubIddRacp,
  TagSubHistory,
  TagCgmRacpWrite,
  TagIddRacpWrite,
  TagSrcpWrite,
  TagIddStatusRead,
  TagDevinfoRead,
  TagBatteryRead,
  TagGstBatteryRead,
  TagSensorInfoRead,
  TagSensorExpSub,
  TagSessionStartRead,
  TagSensorStartRead, // PEND_SENSOR_START: re-read the session start after a sensor change
  TagPumpClockRead,
};

// RACP "Report Stored Records: Last Record" and its success response (Bluetooth SIG RACP).
static const uint8_t RACP_REPORT_LAST_RECORD[] = {0x01, 0x06};
static const uint8_t RACP_REPORT_SUCCESS[] = {0x06, 0x00, 0x01, 0x01};

// SRCP "Get Insulin On Board" request: little-endian opcode 0x03F3. NOT E2E-CRC-wrapped -- the
// 780G leaves E2E protection off for the IDD service (Documentation/idd-service.md), matching the
// bridge's srcpGet which does not append a CRC. SAKE-encrypted before it goes on the wire.
static const uint8_t SRCP_GET_IOB[] = {0xF3, 0x03};

// SRCP "Reset Status": little-endian opcode 0x030C + the flag field to clear, encoded exactly
// like 0x101's (minimed_idd_flags_encode). Clears indication latches only -- the pump keeps each
// 0x101 bit latched until reset, so this is what makes a second indication ever arrive.
static const uint8_t SRCP_RESET_STATUS[] = {0x0C, 0x03};

// SRCP "Get Therapy Algorithm States": little-endian opcode 0x03FD -> response 0x03FE. Carries
// the SmartGuard shield/readiness and temp-target minutes, none of which are in IDD Status.
static const uint8_t SRCP_GET_TAS[] = {0xFD, 0x03};

// Re-poll the latest record on this cadence. The sensor updates ~every 5 min; polling faster just
// re-shows the current value and keeps the on-watch reading fresh within one interval.
#define POLL_INTERVAL_SECS 60

// Push mode: once a 0x101 indication has actually arrived (not merely been subscribed to), the
// poll timer becomes a dead-man fallback at the bridge's tuned rate. CGM should push every
// ~5 min, so 6 min of silence means push is late or dead -- do one full read and re-arm. A
// silently dead push thus degrades to a 6-minute poll, the bridge's soaked trade-off.
#define FALLBACK_AFTER_SECS (6 * 60)
static bool s_push_mode; // false until the first indication of this connection proves push

// Exchange serialiser (v40 0x101 push reads). The pump
// exchanges (CGM poll, SRCP IOB read, IDD Status read, SRCP TAS read, SRCP Reset Status) each
// span a request plus its response, share the reassembly buffers, and can be triggered
// asynchronously by 0x101 pushes -- so exactly one is in flight at a time. s_op holds the
// in-flight op's PEND_ bit (0 = idle) and doubles as the SRCP-response disambiguator: the same
// char carries the IOB response (complete at >= 7 bytes), the TAS response, and the short Reset
// Status response.
#define PEND_CGM    0x01
#define PEND_IOB    0x02
#define PEND_RESET  0x04
#define PEND_STATUS 0x08
#define PEND_TAS    0x10
#define PEND_ANNUNC 0x20
#define PEND_SENSOR_START 0x40
#define PEND_EXPORT 0x80 // one window of the pump log for the history server
static uint8_t s_pending;
static uint8_t s_op;
static uint64_t s_reset_flags; // union of received 0x101 flags awaiting a Reset Status write

// Writes are dispatched off a timer, never straight from a notify/indication: NimBLE sends an
// indication's confirmation only after the handler returns, so a synchronous write would go on
// air ahead of the confirmation the pump awaits. 200 ms is the v30-tuned CGM->IOB gap, kept.
#define DISPATCH_DELAY_MS 200
// Observed poll->notification latency is 0-3 s; NimBLE's own 30 s proc timer would kill the
// whole link long after this has cleanly skipped the lost exchange.
#define OP_TIMEOUT_SECS 10

// 780G sensor display range, 2.8-22.2 mmol/L. Off-scale readings graph at the edge they crossed.
#define SG_FLOOR_MGDL   50
#define SG_CEILING_MGDL 400

// Pump battery (SIG Battery Level 0x2A19, plaintext read). Hourly samples to characterise its
// granularity -- Documentation PR #2 claims it is very coarse (only 50 and 100 % ever seen, from
// bridge-era reads); the evidence log is gone, so re-gather. Plaintext single read on its own
// char: no SAKE cipher involvement and no shared buffers, so it bypasses the exchange serialiser.
// The pump's Device Information Service (0x180A), read once per boot. Plaintext, so no SAKE and
// no shared buffers. Identifies which pump and firmware produced a log -- the baseline for
// comparing against a newer, Simplera-Sync-capable pump -- and the whole set is listed as never
// captured in OpenMinimed's todo.md, so the values are also a doc contribution. The nine
// characteristics are those documented in Documentation/pump-services.md.
#define DEVINFO_READ_DELAY_SECS 20
static bool s_devinfo_read;
static uint8_t s_devinfo_idx;

// Binary fields are logged as hex: System ID is 8 bytes, PnP ID 7, and the IEEE 11073 regulatory
// certification list is a structured blob -- none of them are text.
static const struct {
  MinimedChr chr;
  const char *name;
  bool hex;
} s_devinfo_chrs[] = {
  {MinimedChrDisManufacturer, "manufacturer", false},
  {MinimedChrDisModel, "model", false},
  {MinimedChrDisSerial, "serial", false},
  {MinimedChrDisHardware, "hardware revision", false},
  {MinimedChrDisFirmware, "firmware revision", false},
  {MinimedChrDisSoftware, "software revision", false},
  {MinimedChrDisSystemId, "system id", true},
  {MinimedChrDisPnpId, "pnp id", true},
  {MinimedChrDisRegulatory, "ieee regulatory cert", true},
};
#define DEVINFO_CHR_COUNT (sizeof(s_devinfo_chrs) / sizeof(s_devinfo_chrs[0]))

#define BATTERY_READ_INTERVAL_SECS    (60 * 60)
#define BATTERY_FIRST_READ_DELAY_SECS 30

static void prv_op_complete(void);
static void prv_request(uint8_t mask);
static void prv_backfill_maybe_request(void);
static void prv_pump_clock_request(void);
static void prv_refill_if_gap(uint32_t prev_ts, uint32_t new_ts);
static void prv_status_publish_if_done(uint8_t completed_op);
static void prv_backfill_recheck_tick(uint32_t now);

#define REMINDER_CHECK_SECS 60
static MinimedSetReminder s_set_reminder;
static MinimedSensorReminder s_sensor_reminder;
static bool s_sensor_session_current;
static int16_t s_sensor_msg_seen = -1; // sensor message of the last status read
static bool s_watch_status_sent;
static char s_watch_status[20];
static uint32_t s_watch_status_start;
static uint32_t s_watch_status_end;
static void prv_sensorinfo_read(uint8_t step);
static void prv_sensorinfo_log_raw(const char *name, const uint8_t *raw, uint16_t n);
static bool prv_sensorinfo_log_value(const char *name, const uint8_t *raw, uint16_t n,
                                     uint8_t *plain_out, uint16_t *plain_len_out);
static void prv_sensor_start_update(const uint8_t *plain, uint16_t len);

// True between LinkUp and LinkDown: events for a link that is gone are dropped.
static bool s_link_up;

// Which characteristics this connection can use: what discovery found, minus any the setup gave
// up on (a failed subscribe drops IOB or alerts, and BG keeps working). Reset per connection.
static bool s_have[MinimedChrCount];
#define HAVE(chr) (s_have[(chr)])

// ---- Sensor-info probe (spike for issue #16) ----
// One chained sweep per connection, ~30 s after polling starts: Session Run Time (0x2AAB),
// Time Of Sensor Expiration (0x0202), IDD Features (0x0104), Session Start Time (0x2AAA).
// Every value is logged raw AND after a decrypt attempt, so the probe itself settles whether
// each characteristic is plaintext or SAKE-encrypted, and its real field width.
#define SENSORINFO_READ_DELAY_SECS 30
static bool s_sensorinfo_done;
// Steps of the sweep; each ends with a chained read of the next.
#define SI_STEP_RUN_TIME      0
#define SI_STEP_EXPIRATION    1
#define SI_STEP_IDD_FEATURES  2
#define SI_STEP_SESSION_START 3
#ifdef CONFIG_MINIMED_DEBUG
// More of the sensor's characteristics, for the debug view. They follow the probe, and the same
// chain runs again from the first of them when the sensor state changes.
#define SI_STEP_CGM_STATUS 4
#define SI_STEP_MEAS_EXT   5
#define SI_STEP_CONN_STATE 6
#define SI_STEP_CAL_TIME   7
#define SI_STEP_NEXT_CAL   8
#define SI_STEP_ALGORITHM  9
#define SI_STEP_COUNT      10
static bool s_sensorinfo_active; // a chain is running
static void prv_dbg_resweep(void);
#else
#define SI_STEP_COUNT 4
#endif
static uint8_t s_sensorinfo_step;
// Shared line buffers: PBL_LOG is stack-hungry (see the v57 note on the devinfo sweep).
static char s_sensorinfo_line[112];

// Pump-liveness watchdog. If the pump was connected but no traffic arrives for this long, the link
// is presumed silently dead (the controller may never deliver a disconnect), so re-toggle DUAL to
// free the phantom connection slot and re-arm the pump advert. This is the simplest recovery --
// not a diagnostic, hence separate from the Layer 4 'lnk' check.
#define PUMP_WD_NO_TRAFFIC_SECS (15 * 60)
static uint32_t s_last_pump_traffic; // wall-clock time of the last pump data/exchange completion

// Latest parsed status pair, one-shot per read cycle: invalidated after each publish so a failed
// read next cycle is not papered over with the previous cycle's fields (mirrors the bridge
// passing null for a failed read). The *label* state that survives across cycles lives in
// minimed_status.c.
static MinimedIddStatus s_idd_st;
static MinimedTas s_tas;

// Reassembly buffer for a (decrypted) CGM Measurement record. The record's byte 0 is its total
// length, so accumulate decrypted fragments until we have that many bytes.
static uint8_t s_rec[64];
static uint8_t s_rec_len;

// Reassembly buffer for a (decrypted) SRCP IOB response. Unlike the CGM record there is no byte-0
// length prefix -- the response is a single short indication starting with opcode 0x03FC on the
// 780G, complete once the 7-byte mandatory prefix is present.
static uint8_t s_srcp[24];
static uint8_t s_srcp_len;

// Reassembly buffer for one (decrypted) IDD History Data record. Records have no length prefix;
// the pump fills notifications to the ATT cap, so a fragment shorter than ATT_MTU-3 on the wire
// ends the record (the bridge's reassembler rule), with a flush at the RACP terminal indication
// covering a record that is an exact multiple of the fragment size.
static uint8_t s_hist[64];
static uint8_t s_hist_len;

// Annunciation cursor. s_annunc_seq is the newest history sequence number already processed;
// reads ask for everything after it. Re-baselined per connection via a "report last record"
// exchange that never notifies -- alarms raised while disconnected are deliberately dropped (the
// pump alarms audibly; the watch only mirrors alarms it is connected for). s_annunc_baseline
// marks the in-flight exchange as that baseline read.
static uint32_t s_annunc_seq;
static bool s_annunc_have;     // baseline done; catch-up reads may notify
static bool s_annunc_baseline; // the in-flight PEND_ANNUNC exchange is the baseline read
static bool s_annunc_seen;     // the in-flight exchange delivered >= 1 record

// Graph backfill: once per connection, after the annunciation baseline and the first CGM read (the
// anchor), read the SG Measurement records covering the visible graph window from the event log
// and hand them to the graph. The log has no time filter, so it is read by sequence number: a
// fixed span behind the newest record, which comfortably covers the window (SG samples share the
// log with basal, bolus and reference-time records). Runs through the PEND_ANNUNC exchange, with
// notifications suppressed as in the baseline read.
//
// The log carries no absolute times. Each sample's time is the pump-clock time of the latest NGP
// Reference Time record before it (logged hourly) plus its own minute offset. The pump clock has no
// time zone, so only differences are used: the newest sample is taken to be the CGM reading the
// watch already showed (stamped s_reading_ts), and older samples sit their pump-clock distance
// behind it.
#define BACKFILL_WINDOW_MIN 240 // the predictor reads 4 hours; the graph keeps what it shows
#define BACKFILL_SEQ_SPAN   300
// The first backfill after boot reads a day: it fills the 24-hour statistics, and the later ones
// only the hole since the last. A day is ~300 SG samples, ~300 microboluses and the rest.
#define BACKFILL_FULL_SPAN  1200
static bool s_backfill_done;   // this connection's backfill has been issued
static bool s_backfill_wait_logged; // the line that says why it waits has been logged
// A gap in what a backfill got may be one the pump fills later: after the transmitter has been out
// of range, its stored readings reach the pump when the signal comes back. Read the log again a
// few times, ten minutes apart, until the gap is gone or the tries are used.
#define RECHECK_TRIES    4
#define RECHECK_SECS     (10 * 60)
#define RECHECK_AGE_SECS (3 * 60 * 60) // a gap older than this has left the graph
static uint8_t s_recheck_left;
static uint32_t s_recheck_at;
static uint32_t s_recheck_gap; // where the gap was, to tell a new one from the same
static bool s_backfill_wanted; // the next PEND_ANNUNC exchange is to be the backfill read
static bool s_backfill_run;    // the in-flight PEND_ANNUNC exchange is the backfill read
static MinimedHistClock s_backfill_clock;

// The backfill places the log's samples on the watch clock through one offset, pump clock minus
// watch clock. Normally it comes from the newest sample being the reading the watch just received.
// With no live reading (a sensor warming up right after a change) it comes from the pump's
// Current Time instead, read at that moment, so the hours before the change still reach the graph.
static bool s_pump_clock_known;
static bool s_pump_clock_requested;
static bool s_pump_clock_failed;  // the clock read failed: anchor on the live reading instead
static bool s_refill_after_clock; // a refill waits for the clock read
static int32_t s_pump_clock_offset; // pump secs - watch secs, when s_pump_clock_known

// A short live gap (a couple of missed 5-min CGM cycles) while already connected: re-issue the same
// RACP history read the connect-time backfill above uses, so the pump's own log fills the hole
// instead of leaving a permanent break in the graph and the predictor's window. Cooldown bounds how
// often this can fire so a run of gaps (a bad radio patch) doesn't turn into a RACP read on every
// poll; REFILL_GAP_MIN is set above one missed cycle (5 min) with margin for poll jitter.
#define REFILL_GAP_MIN       12
#define REFILL_COOLDOWN_SECS (20 * 60)
static uint32_t s_last_refill_ts; // rtc seconds of the last live refill trigger; 0 = never
// Off-scale side of the newest SG sample in the pump's event log: 0 none, 1 below, 2 above. The IDD
// status only names the side sometimes, and in one capture never did over 15 minutes of 0 mg/dL
// records, while the log held the below-range code for every one of them.
static uint8_t s_hist_edge;
static uint16_t s_backfill_raw[MINIMED_BACKFILL_MAX_POINTS];
static uint8_t s_backfill_n; // the newest MINIMED_BACKFILL_MAX_POINTS samples, oldest first
static uint32_t s_backfill_secs[MINIMED_BACKFILL_MAX_POINTS]; // pump clock
static int16_t s_backfill_mgdl[MINIMED_BACKFILL_MAX_POINTS];
#ifdef CONFIG_MINIMED_DEBUG
static uint16_t s_backfill_isig[MINIMED_BACKFILL_MAX_POINTS]; // 0: the record has none
static int16_t s_backfill_vc[MINIMED_BACKFILL_MAX_POINTS];
#endif
// The insulin, meal and basal-rate events of the same read, for the predictor, oldest first.
#define BACKFILL_MAX_EVENTS 64
static uint8_t s_backfill_ne;
static uint32_t s_backfill_esecs[BACKFILL_MAX_EVENTS];
static float s_backfill_evalue[BACKFILL_MAX_EVENTS];
static uint8_t s_backfill_ekind[BACKFILL_MAX_EVENTS]; // MinimedHistEventKind

// Basal delivery of the last hours, for the basal part of total IOB. Filled from the backfill
// (which resets it, so a reconnect cannot count an event twice) and then live.
static MinimedBasalIobState s_basal_iob;
static bool s_basal_iob_ready;

// Latest BG as shown on the watchface ("4.2" mmol/L, "LO"/"HI"; "" while the pump has no valid
// glucose). Alert notifications carry it as their body -- a low alert without the number is
// half the information.
static char s_last_bg_str[12];

// Recently notified annunciation instance ids: the same annunciation can be re-logged with an
// updated status (semantics not fully characterised), and a raise must buzz exactly once.
// 0xFFFF = empty slot. Deliberately survives reconnects.
static uint16_t s_annunc_ids[8] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
static uint8_t s_annunc_ids_next;

// Distinguishes a genuinely new sensor reading from a re-poll of the same one. The CGM record's
// Time Offset (bytes 4-5, minutes since session start) is the only new-reading signal available --
// the value alone is not, since consecutive readings are often identical. Without this the BG
// timestamp would advance on every 60 s poll, so a stalled sensor would look permanently fresh on
// the watchface, and the graph would fill with duplicate points.
static uint16_t s_last_offset;
static bool s_have_offset;
static uint32_t s_reading_ts;  // wall-clock time we first saw the current reading
// The session start on the pump's own wall clock, as the pump reports it, and as UTC. Zero when
// not read this connection. Time Offset (minutes) counts from it.
static uint32_t s_session_start_pump;
static uint32_t s_session_start_utc;

// The rolling 24-hour figures for the app's stats view, and the readings it shows beside them.
// Written on the MiniMed task, read by the app, so the lock; leaf, held for a few stores.
static MinimedStats s_stats;
static PBL_MUTEX_DEFINE(s_stats_lock);
static uint32_t s_stats_hwm_seq; // the newest insulin record counted
// The newest meal in the hourly carb ring, which a reboot keeps: records up to it are in the ring
// already, so the backfill adds them to the 24-hour slots only.
static uint32_t s_carb_hwm_seq;
static uint8_t s_carb_live_count; // live readings since the ring was last written
#define CARB_SAVE_EVERY 12        // one write an hour while the readings flow
static bool s_stats_ready;       // the first backfill has loaded the insulin history
static bool s_stats_full_done;   // a full-day read has finished this boot
static bool s_stats_full_read;   // the read in progress is the full-day one
static uint32_t s_stats_oldest;  // oldest event time of the read in progress, watch clock
static int32_t s_stats_reservoir_mu = INT32_MIN; // last read, milli-units
static bool s_stats_reservoir_logged;
#ifdef CONFIG_MINIMED_SMILEY
// The readings of the last days behind the faces, and when the all-in-range popup last showed.
// Written on the MiniMed task only; the app reads the days under s_stats_lock.
static MinimedDays s_days;
static uint32_t s_popup_at;
static uint16_t s_days_saved_day;
static uint8_t s_days_live_count;
#define DAYS_SAVE_EVERY 6 // half an hour; after a reboot the backfill fills a gap this short
#endif
// Tank alerts sent for the current tank. They rearm when the estimate climbs back over 26 h, and
// they wait for half a day of insulin in the window.
static uint8_t s_tank_alerts;
#define TANK_ALERT_REARM_MIN     (26 * 60)
#define TANK_ALERT_MIN_COVERAGE  50
static uint8_t s_pump_batt_pct = 0xFF;
static uint8_t s_gst_batt_pct = 0xFF;

#ifdef CONFIG_MINIMED_DEBUG
// What the sensor debug view shows. Written on the MiniMed task, read by the app, both under
// s_stats_lock; DBG() takes it, so it must not be used while the lock is held.
static MinimedDebug s_dbg;
#define DBG(call)                               \
  do {                                          \
    pbl_mutex_lock(&s_stats_lock, PBL_FOREVER); \
    call;                                       \
    pbl_mutex_unlock(&s_stats_lock);            \
  } while (0)
#else
#define DBG(call) \
  do {            \
  } while (0)
#endif

// A live reading older than this on its own session clock reached us late (a calibration or
// warm-up gap, a reconnect). Younger ones keep the receipt time, so a small clock difference
// between pump and watch does not move every reading.
// The history log counts seconds from 2000-01-01, the session start from 1970.
#define PUMP_EPOCH_UNIX 946684800u
#define LIST_FORGET_SLACK_SECS (5 * 60)
#define LATE_READING_SECS (7 * 60)
#define MAX_READING_AGE_SECS (6 * 60 * 60)
static int32_t s_reading_mgdl; // its value, for checking the backfill anchor

// Decode an IEEE-11073 SFLOAT (MedFloat16) to an integer, scaled by `scale` before the exponent is
// applied (e.g. scale=10 keeps one decimal digit instead of truncating it away). Returns INT32_MIN
// for the NaN/NRes/Inf sentinels (no usable value).
static int32_t prv_decode_medfloat16_scaled(uint16_t raw, int32_t scale) {
  uint16_t m12 = raw & 0x0FFF;
  if (m12 == 0x07FF || m12 == 0x0800 || m12 == 0x0801 || m12 == 0x07FE || m12 == 0x0802) {
    return INT32_MIN;
  }
  int exp = (raw >> 12) & 0x0F;
  if (exp & 0x8)
    exp -= 0x10;
  int32_t mant = raw & 0x0FFF;
  if (mant & 0x800)
    mant -= 0x1000;
  int32_t val = mant * scale;
  for (; exp > 0; exp--)
    val *= 10;
  for (; exp < 0; exp++)
    val /= 10;
  return val;
}

// Decode an IEEE-11073 SFLOAT (MedFloat16) to an integer mg/dL. Glucose normally has exponent 0,
// so scale=1 loses nothing.
static int32_t prv_decode_medfloat16(uint16_t raw) {
  return prv_decode_medfloat16_scaled(raw, 1);
}

// Bucket a CGM trend rate (tenths of mg/dL/min) into one of the protocol's TREND_* arrows. Per the
// golden reference (PythonPumpConnector cgm/measurement.py, quoting the 780G
// manual): 1 arrow for 1-2 mg/dL/min, 2 arrows for 2-3, 3 arrows for more than 3 -- the pump's own
// display never distinguishes further, so the top bucket maps to DOUBLE_*, not TRIPLE_* (the
// protocol defines TRIPLE_* for other data sources with finer resolution; the pump just doesn't
// have a 4th tier).
static uint8_t prv_trend_arrow_from_rate_tenths(int32_t rate_tenths) {
  static const uint8_t up[] = {TREND_FLAT, TREND_SLANT_UP, TREND_UP, TREND_DOUBLE_UP};
  static const uint8_t down[] = {TREND_FLAT, TREND_SLANT_DOWN, TREND_DOWN, TREND_DOUBLE_DOWN};
  int32_t mag = (rate_tenths < 0) ? -rate_tenths : rate_tenths;
  int32_t level = mag / 10; // whole mg/dL/min
  if (level > 3) {
    level = 3; // cap at the table size (DOUBLE_*, the pump's own worst-case bucket)
  }
  return (rate_tenths < 0) ? down[level] : up[level];
}

// CGM Measurement flags bit 0 ("CGM Trend Information present"), per the Bluetooth CGMS spec and
// the golden reference's parse(): bits 0x80/0x40/0x20 gate optional Status/Cal-Temp/Warning
// octets that, when present, each push the trend field's offset one byte further out -- it is
// NOT always right after the mandatory 6-byte prefix.
#define CGM_FLAG_STATUS_PRESENT     0x80
#define CGM_FLAG_CAL_TEMP_PRESENT   0x40
#define CGM_FLAG_WARNING_PRESENT    0x20
#define CGM_FLAG_TREND_INFO_PRESENT 0x01

// Forward this reading's trend (or its absence) to the watchface. Called once per NEW reading,
// same cadence as add_graph_point: a re-poll of an unchanged record must not re-derive or
// re-announce a trend, and a reading that genuinely carries no trend field must clear any
// previously shown arrow rather than let it go stale.
static void prv_forward_trend(uint8_t flags) {
  size_t off = 6; // end of the mandatory prefix: size(1) flags(1) glucose(2) offset(2)
  if (flags & CGM_FLAG_STATUS_PRESENT)
    off += 1;
  if (flags & CGM_FLAG_CAL_TEMP_PRESENT)
    off += 1;
  if (flags & CGM_FLAG_WARNING_PRESENT)
    off += 1;
  if ((flags & CGM_FLAG_TREND_INFO_PRESENT) && s_rec_len >= off + 2) {
    uint16_t traw = (uint16_t)(s_rec[off] | (s_rec[off + 1] << 8));
    int32_t rate_tenths = prv_decode_medfloat16_scaled(traw, 10);
    if (rate_tenths != INT32_MIN) {
      minimed_sake_sender_send_trend_arrow(true, prv_trend_arrow_from_rate_tenths(rate_tenths));
      return;
    }
  }
  minimed_sake_sender_send_trend_arrow(false, TREND_UNKNOWN);
}

// Watch-clock time of the reading with this Time Offset: the receipt time, unless the session
// clock says it is clearly older.
static uint32_t prv_reading_time(uint16_t offset) {
  const uint32_t now = (uint32_t)pbl_realtime();
  if (s_session_start_utc == 0) {
    return now;
  }
  const uint32_t sample = s_session_start_utc + (uint32_t)offset * 60u;
  if (sample >= now || now - sample < LATE_READING_SECS) {
    return now;
  }
  if (now - sample > MAX_READING_AGE_SECS) {
    PBL_LOG_INFO("minimed: reading offset %u implies age %lu s, using receipt time",
                 (unsigned)offset, (unsigned long)(now - sample));
    return now;
  }
  PBL_LOG_INFO("minimed: late reading offset %u, age %lu s", (unsigned)offset,
               (unsigned long)(now - sample));
  return sample;
}

// Pump seconds minus watch seconds as far as it is known before a history read, else false.
static bool prv_stats_offset(int32_t *off) {
  if (s_pump_clock_known) {
    *off = s_pump_clock_offset;
    return true;
  }
  if (s_have_offset && s_session_start_pump != 0) {
    *off = (int32_t)(s_session_start_pump - PUMP_EPOCH_UNIX + (uint32_t)s_last_offset * 60u) -
           (int32_t)s_reading_ts;
    return true;
  }
  return false;
}

// Write the hourly carb ring and its newest meal. Takes the stats lock for the copy only.
static void prv_carb_save(void) {
  MinimedStatsCarbSnap snap;
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  const bool ok = minimed_stats_carb_export(&s_stats, (uint32_t)pbl_realtime(), &snap);
  const uint32_t hwm = s_carb_hwm_seq;
  pbl_mutex_unlock(&s_stats_lock);
  s_carb_live_count = 0;
  if (ok) {
    minimed_carb_store_save(&snap, hwm);
  }
}

// After each live reading: the ring goes out about once an hour, which also keeps the time it is
// known complete up to fresh, and at once after a new meal.
static void prv_carb_tick(void) {
  if (s_stats_ready && ++s_carb_live_count >= CARB_SAVE_EVERY) {
    prv_carb_save();
  }
}

#ifdef CONFIG_MINIMED_SMILEY
static uint32_t prv_local_secs(uint32_t utc) {
  return (uint32_t)time_utc_to_local((time_t)utc);
}

// After each live reading: save the days now and then, and show the popup when the last 24 hours
// were all in range.
static void prv_face_tick(void) {
  const uint32_t now = (uint32_t)pbl_realtime();
  const uint16_t today = (uint16_t)(prv_local_secs(now) / PBL_SEC_PER_DAY);
  MinimedStatsSummary day;
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  minimed_stats_summary(&s_stats, now, &day);
  pbl_mutex_unlock(&s_stats_lock);
  const bool popup = minimed_face(&day, MINIMED_FACE_PERFECT_MIN_N) == MINIMED_FACE_PERFECT &&
                     minimed_face_popup_due(s_popup_at, now);
  if (popup) {
    s_popup_at = now;
    PBL_LOG_INFO("minimed: 24 h all in range");
    minimed_smiley_popup_push();
  }
  if (popup || today != s_days_saved_day || ++s_days_live_count >= DAYS_SAVE_EVERY) {
    s_days_saved_day = today;
    s_days_live_count = 0;
    minimed_days_store_save(&s_days, s_popup_at);
  }
}

void minimed_session_get_faces(MinimedFaceHistory *out) {
  out->today = (uint16_t)(prv_local_secs((uint32_t)pbl_realtime()) / PBL_SEC_PER_DAY);
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  for (int i = 0; i < MINIMED_FACE_HISTORY_DAYS; i++) {
    minimed_days_figures(&s_days, (uint16_t)(out->today - MINIMED_FACE_HISTORY_DAYS + i),
                         &out->day[i]);
  }
  pbl_mutex_unlock(&s_stats_lock);
}
#endif

static void prv_stats_glucose(uint32_t ts, int32_t mgdl) {
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  minimed_stats_add_glucose(&s_stats, ts, mgdl);
#ifdef CONFIG_MINIMED_SMILEY
  const uint32_t local = prv_local_secs(ts);
  minimed_days_add(&s_days, (uint16_t)(local / PBL_SEC_PER_DAY),
                   (uint16_t)(local % PBL_SEC_PER_DAY / MINIMED_STATS_GLUC_SECS), mgdl);
#endif
  pbl_mutex_unlock(&s_stats_lock);
}

// An insulin event, once per record: the backfill and the live path can both see one.
static void prv_stats_insulin(const MinimedHistEvent *ev, uint32_t ts) {
  if (ev->kind != MinimedHistEventInsulin && ev->kind != MinimedHistEventMicro &&
      ev->kind != MinimedHistEventBasal && ev->kind != MinimedHistEventCarbs) {
    return;
  }
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  if (ev->seq > s_stats_hwm_seq) {
    s_stats_hwm_seq = ev->seq;
    if (ev->kind == MinimedHistEventCarbs) {
      const uint16_t grams = (uint16_t)(ev->value + 0.5f);
      if (ev->seq > s_carb_hwm_seq) {
        s_carb_hwm_seq = ev->seq;
        minimed_stats_add_carbs(&s_stats, ts, grams);
        s_carb_live_count = CARB_SAVE_EVERY; // a new meal: write at the next live reading
      } else {
        minimed_stats_add_carbs_window(&s_stats, ts, grams);
      }
    } else if (ev->kind == MinimedHistEventInsulin) {
      minimed_stats_add_bolus(&s_stats, ts, ev->value);
    } else if (ev->kind == MinimedHistEventMicro) {
      minimed_stats_add_micro(&s_stats, ts, ev->value);
    } else {
      minimed_stats_set_basal_rate(&s_stats, ts, ev->value);
    }
  }
  pbl_mutex_unlock(&s_stats_lock);
}

// A sensor's time offset only grows. The pump keeps reporting the old session start through the
// two-hour warm-up of a new sensor, so the session start read shows the change only when the
// first reading arrives. The records restart at offset zero from the first minute, so a fall of
// the offset tells the new sensor then. Its start is estimated from the offset; the session start
// that follows, a few seconds later than the estimate, is the same sensor (see the inventory).
static uint16_t s_offset_seen;
static bool s_offset_seen_valid;

static void prv_new_sensor_check(uint16_t offset) {
  const bool fell =
      s_offset_seen_valid && minimed_sensor_reminder_offset_fell(s_offset_seen, offset);
  const uint16_t before = s_offset_seen;
  s_offset_seen = offset;
  s_offset_seen_valid = true;
  if (!fell) {
    return;
  }
  const uint32_t start = minimed_sensor_reminder_start_from_offset(
      (uint32_t)time_utc_to_local((time_t)pbl_realtime()), offset);
  PBL_LOG_INFO("minimed: sensor offset fell %u -> %u, new sensor from %lu", (unsigned)before,
               (unsigned)offset, (unsigned long)start);
  minimed_inv_sensor_session(start);
}

static void prv_parse_and_show(void) {
  // Mandatory prefix: size(1) | flags(1) | glucose SFLOAT(2) | time offset(2).
  if (s_rec_len < 6 || s_rec[0] != s_rec_len) {
    char line[32];
    snprintf(line, sizeof(line), "bad CGM rec len=%u sz=%u", s_rec_len, s_rec[0]);
    minimed_sake_log(line);
    return;
  }
  DBG(minimed_debug_cgm(&s_dbg, s_rec, s_rec_len, (uint32_t)pbl_realtime()));
  const uint8_t flags = s_rec[1];
  uint16_t raw = (uint16_t)(s_rec[2] | (s_rec[3] << 8));
  int32_t mgdl = prv_decode_medfloat16(raw);
  char line[32];
  if (mgdl == INT32_MIN) {
    // Warmup / no usable value. Forget the tracked offset: a sentinel run usually means a new
    // sensor session, whose offsets restart from zero and could otherwise happen to land on the
    // previous session's last value -- which would read as a re-poll and pair a fresh reading with
    // an hours-old timestamp.
    s_have_offset = false;
    minimed_sake_log("SG: no value (warmup?)");
    // Raw bytes to flash: which sentinel the pump uses (and that records flow at all) during
    // warm-up / transmitter charging is undocumented.
    PBL_LOG_INFO("minimed: CGM sentinel rec %02x %02x %02x %02x %02x %02x", s_rec[0], s_rec[1],
                 s_rec[2], s_rec[3], s_rec[4], s_rec[5]);
    return;
  }
  const uint16_t offset = (uint16_t)(s_rec[4] | (s_rec[5] << 8));
  prv_new_sensor_check(offset);
  const bool is_new = (!s_have_offset || offset != s_last_offset);

  if (mgdl == 0 || (is_new && mgdl >= SG_CEILING_MGDL)) {
    // Raw-record capture for the still-uncharacterised off-scale encodings: 0 mg/dL confirmed on
    // HW 2026-08-16 during SG-below and "sensor updating"; what SG-above sends is an assumption
    // (0 like below?), so a real HIGH capture is what would correct the branch below.
    // side: 0 = neither, 1 = SG below, 2 = SG above (max 7 conversions per PBL_LOG).
    PBL_LOG_INFO("minimed: CGM edge rec %02x %02x %02x %02x %02x %02x side=%d", s_rec[0], s_rec[1],
                 s_rec[2], s_rec[3], s_rec[4], s_rec[5],
                 minimed_status_sg_below() ? 1 : (minimed_status_sg_above() ? 2 : 0));
    PBL_LOG_INFO("minimed: SG history edge=%d", (int)s_hist_edge);
  }
  if (mgdl == 0) {
    // 0 mg/dL is a marker, not a reading: the pump sends it (with advancing time offsets) while
    // the SG is off-scale or the sensor has no glucose ("sensor updating", ...). Never show it
    // as a number and never graph it as 0.
    const bool below = minimed_status_sg_below() || s_hist_edge == 1;
    const bool above = minimed_status_sg_above() || s_hist_edge == 2;
    if (!below && !above) {
      // No glucose to show: leave the last BG aging, the status band explains why. The offset is
      // deliberately NOT consumed, so if this is really an off-scale onset raced ahead of the
      // status read, the same record is re-judged as new once the status catches up (<=1 cycle).
      minimed_sake_log("SG: 0 marker, skip");
      return;
    }
    // Off-scale: show LO/HI like the pump, graph at the scale edge that was crossed ("at or
    // beyond"), timestamped fresh -- the sensor is reporting, just out of range.
    if (is_new) {
      const uint32_t prev_ts = s_reading_ts;
      s_last_offset = offset;
      s_have_offset = true;
      s_reading_ts = prv_reading_time(offset);
      s_reading_mgdl = below ? SG_FLOOR_MGDL : SG_CEILING_MGDL;
      minimed_sake_sender_add_graph_point(s_reading_ts, s_reading_mgdl);
      prv_stats_glucose(s_reading_ts, s_reading_mgdl);
      prv_carb_tick();
#ifdef CONFIG_MINIMED_SMILEY
      prv_face_tick();
#endif
      minimed_forecast_reading(s_reading_ts, s_reading_mgdl, s_last_bg_str);
      prv_forward_trend(flags);
      prv_backfill_maybe_request();
      prv_refill_if_gap(prev_ts, s_reading_ts);
    }
    minimed_sake_log(below ? "*** BG LO ***" : "*** BG HI ***");
    strcpy(s_last_bg_str, below ? "LO" : "HI");
    minimed_sake_sender_send_bg(s_last_bg_str, s_reading_ts);
    return;
  }

  // The reading in the unit the user chose, before anything below uses it: the hypo alert's body
  // and the log lines carry this text.
  const bool unit_mgdl = minimed_settings_get_unit_mgdl();
  minimed_glucose_format(s_last_bg_str, sizeof(s_last_bg_str), mgdl, unit_mgdl);
  minimed_sake_sender_send_glucose_unit(unit_mgdl ? GLUCOSE_UNIT_MGDL : GLUCOSE_UNIT_MMOL);

  if (is_new) {
    const uint32_t prev_ts = s_reading_ts;
    s_hist_edge = 0; // a real number: the sensor is back in range
    s_last_offset = offset;
    s_have_offset = true;
    s_reading_ts = prv_reading_time(offset);
    s_reading_mgdl = mgdl;
    minimed_sake_sender_add_graph_point(s_reading_ts, mgdl);
    prv_stats_glucose(s_reading_ts, mgdl);
    prv_carb_tick();
#ifdef CONFIG_MINIMED_SMILEY
    prv_face_tick();
#endif
    minimed_forecast_reading(s_reading_ts, mgdl, s_last_bg_str);
    prv_forward_trend(flags);
    prv_backfill_maybe_request();
    prv_refill_if_gap(prev_ts, s_reading_ts);
    snprintf(line, sizeof(line), "*** BG %s %s ***", s_last_bg_str, unit_mgdl ? "mg/dL" : "mmol/L");
    // Flash mirror (the ring lines don't reach flash): when readings resume after a sensor
    // state, and at what offset, is otherwise invisible in a dump.
    PBL_LOG_INFO("minimed: BG new %ld mg/dL offset=%u", (long)mgdl, (unsigned)offset);
  } else {
    // Same reading re-polled. Worth a line so the log still shows the link is alive, and the age
    // makes a stalled sensor obvious instead of looking like fresh data. Clamp at 0 rather than
    // letting an RTC step backwards print a nonsense six-digit age.
    const uint32_t now = (uint32_t)pbl_realtime();
    const uint32_t age_min = (now > s_reading_ts) ? (now - s_reading_ts) / 60 : 0;
    snprintf(line, sizeof(line), "BG %s same %lum", s_last_bg_str, (unsigned long)age_min);
    if (minimed_status_bg_invalid()) {
      // The pump has no current glucose (per the status read) and this is just the last stored
      // record re-polled: keep the "---" the status publish sent rather than flipping the stale
      // number back on. A genuinely NEW reading (branch above) always shows.
      PBL_LOG_DBG("minimed: %s", line);
      return;
    }
  }
  if (is_new) {
    minimed_sake_log(line);
  } else {
    PBL_LOG_DBG("minimed: %s", line); // a re-polled reading: the sync summary shows liveness
  }

  // Forward to the watchface (no-op if it isn't running). Timestamped when the reading first
  // appeared, not now, so the watchface's "N min ago" reflects the sensor, not our poll.
  minimed_sake_sender_send_bg(s_last_bg_str, s_reading_ts);
}

// Parse a reassembled SRCP IOB response and forward it to the watchface. On a parse failure log
// the leading bytes so an on-watch capture shows exactly what the pump returned (the first HW use
// of encrypt-for-pump could reveal a framing/E2E surprise -- see .agents/PROGRESS.md risk register).
static void prv_parse_iob(void) {
  int32_t iob_mu;
  if (!minimed_iob_parse_response(s_srcp, s_srcp_len, &iob_mu)) {
    char line[32];
    snprintf(line, sizeof(line), "IOB bad %u:%02x%02x%02x%02x", s_srcp_len, s_srcp[0], s_srcp[1],
             s_srcp_len > 2 ? s_srcp[2] : 0, s_srcp_len > 3 ? s_srcp[3] : 0);
    minimed_sake_log(line);
    return;
  }
  // Raw milliunits to the flash log: minute-cadence IOB traces from routine dumps are the data
  // for recovering the pump's decay curve (true-IOB investigation, 2026-08-17).
  PBL_LOG_DBG("minimed: IOB %ld mu", (long)iob_mu);

  // Round milliunits to 0.1 IU. Integer math (no float printf on the watch). Not in the on-watch
  // log: one line a minute pushed everything else out of it.
  int32_t tenths = (iob_mu + 50) / 100;
  char iob_str[12]; // matches bg_str sizing; the sender clamps to its own IOB_STR_MAX
  snprintf(iob_str, sizeof(iob_str), "%ld.%ld", (long)(tenths / 10), (long)(tenths % 10));
  minimed_sake_sender_send_iob(iob_str); // forward to the watchface (no-op if it isn't running)

  // Total IOB: the pump's number counts boluses only, so add the basal insulin still active. Only
  // once the backfill has loaded the last hours of delivery, or the basal part would be missing.
  if (s_basal_iob_ready) {
    const int32_t basal_mu = minimed_basal_iob_mu(&s_basal_iob, (uint32_t)pbl_realtime());
    const int32_t total_tenths = (iob_mu + basal_mu + 50) / 100;
    PBL_LOG_DBG("minimed: total IOB %ld mu = pump %ld + basal %ld", (long)(iob_mu + basal_mu),
                 (long)iob_mu, (long)basal_mu);
    snprintf(iob_str, sizeof(iob_str), "%ld.%ld", (long)(total_tenths / 10),
             (long)(total_tenths % 10));
    minimed_sake_sender_send_total_iob(iob_str);
  }
}

static bool prv_annunc_already_notified(uint16_t id) {
  const size_t n = sizeof(s_annunc_ids) / sizeof(s_annunc_ids[0]);
  for (size_t i = 0; i < n; i++) {
    if (s_annunc_ids[i] == id)
      return true;
  }
  s_annunc_ids[s_annunc_ids_next++ % n] = id;
  return false;
}

#ifdef CONFIG_MINIMED_DEBUG
// What kinds of record a backfill read returned, to find the ones the graph does not use.
#define BF_TYPES_MAX 12
static uint16_t s_bf_type[BF_TYPES_MAX];
static uint16_t s_bf_count[BF_TYPES_MAX];
static uint8_t s_bf_types_n;

static void prv_backfill_tally(uint8_t rec_len) {
  if (rec_len < 2)
    return;
  const uint16_t type = (uint16_t)(s_hist[0] | (s_hist[1] << 8));
  uint8_t i = 0;
  while (i < s_bf_types_n && s_bf_type[i] != type)
    i++;
  if (i == s_bf_types_n) {
    if (s_bf_types_n == BF_TYPES_MAX)
      return;
    s_bf_type[i] = type;
    s_bf_count[i] = 0;
    s_bf_types_n++;
  }
  if (s_bf_count[i] < UINT16_MAX)
    s_bf_count[i]++;
}

static void prv_backfill_tally_log(void) {
  char line[BF_TYPES_MAX * 11 + 1];
  size_t at = 0;
  line[0] = '\0';
  for (uint8_t i = 0; i < s_bf_types_n && at + 11 < sizeof(line); i++) {
    at += (size_t)snprintf(line + at, sizeof(line) - at, "%04x:%u ", (unsigned)s_bf_type[i],
                           (unsigned)s_bf_count[i]);
  }
  PBL_LOG_INFO("minimed: backfill record types %s", line);
  s_bf_types_n = 0;
}
#endif

// A history record read during the backfill: keep its event, timed on the pump's clock. The read
// starts hours back, so the oldest are shifted out to keep the newest.
static void prv_backfill_record(uint8_t rec_len) {
#ifdef CONFIG_MINIMED_DEBUG
  prv_backfill_tally(rec_len);
#endif
  MinimedHistEvent ev;
  if (!minimed_history_decode(&s_backfill_clock, s_hist, rec_len, SG_FLOOR_MGDL, SG_CEILING_MGDL,
                              &ev)) {
    return;
  }
  if (ev.kind == MinimedHistEventRef)
    return;
  int32_t stats_off;
  if (prv_stats_offset(&stats_off)) {
    const uint32_t ts = (uint32_t)((int32_t)ev.secs - stats_off);
    if (s_stats_oldest == 0 || ts < s_stats_oldest) {
      s_stats_oldest = ts;
    }
    if (ev.kind == MinimedHistEventSg) {
      prv_stats_glucose(ts, ev.mgdl);
    } else {
      prv_stats_insulin(&ev, ts);
    }
  }
  if (ev.kind == MinimedHistEventSg) {
    if (ev.mgdl < 0)
      return;
    if (s_backfill_n == MINIMED_BACKFILL_MAX_POINTS) {
      memmove(s_backfill_secs, s_backfill_secs + 1,
              (s_backfill_n - 1) * sizeof(s_backfill_secs[0]));
      memmove(s_backfill_mgdl, s_backfill_mgdl + 1,
              (s_backfill_n - 1) * sizeof(s_backfill_mgdl[0]));
      memmove(s_backfill_raw, s_backfill_raw + 1, (s_backfill_n - 1) * sizeof(s_backfill_raw[0]));
#ifdef CONFIG_MINIMED_DEBUG
      memmove(s_backfill_isig, s_backfill_isig + 1,
              (s_backfill_n - 1) * sizeof(s_backfill_isig[0]));
      memmove(s_backfill_vc, s_backfill_vc + 1, (s_backfill_n - 1) * sizeof(s_backfill_vc[0]));
#endif
      s_backfill_n--;
    }
    // Keep the samples in time order: the pump writes late ones behind newer records
    uint8_t at = s_backfill_n;
    while (at > 0 && s_backfill_secs[at - 1] > ev.secs) {
      s_backfill_secs[at] = s_backfill_secs[at - 1];
      s_backfill_mgdl[at] = s_backfill_mgdl[at - 1];
      s_backfill_raw[at] = s_backfill_raw[at - 1];
#ifdef CONFIG_MINIMED_DEBUG
      s_backfill_isig[at] = s_backfill_isig[at - 1];
      s_backfill_vc[at] = s_backfill_vc[at - 1];
#endif
      at--;
    }
    s_backfill_secs[at] = ev.secs;
    s_backfill_mgdl[at] = (int16_t)ev.mgdl;
    s_backfill_raw[at] = ev.sg;
#ifdef CONFIG_MINIMED_DEBUG
    MinimedHistSg rec_sg;
    const bool has = minimed_history_parse_sg(s_hist, rec_len, &rec_sg) && rec_sg.has_isig;
    s_backfill_isig[at] = has ? rec_sg.isig : 0;
    s_backfill_vc[at] = has ? rec_sg.v_counter : 0;
#endif
    s_backfill_n++;
    return;
  }
  if (s_backfill_ne == BACKFILL_MAX_EVENTS) {
    memmove(s_backfill_esecs, s_backfill_esecs + 1,
            (s_backfill_ne - 1) * sizeof(s_backfill_esecs[0]));
    memmove(s_backfill_evalue, s_backfill_evalue + 1,
            (s_backfill_ne - 1) * sizeof(s_backfill_evalue[0]));
    memmove(s_backfill_ekind, s_backfill_ekind + 1,
            (s_backfill_ne - 1) * sizeof(s_backfill_ekind[0]));
    s_backfill_ne--;
  }
  s_backfill_esecs[s_backfill_ne] = ev.secs;
  s_backfill_evalue[s_backfill_ne] = ev.value;
  s_backfill_ekind[s_backfill_ne] = (uint8_t)ev.kind;
  s_backfill_ne++;
}

// A live insulin, meal or basal record: stamped on arrival, like the meal shown on the watchface.
static void prv_live_event(const MinimedHistEvent *ev) {
  const uint32_t now = (uint32_t)pbl_realtime();
  if (s_stats_ready) {
    prv_stats_insulin(ev, now);
  }
  minimed_forecast_event(now, ev->kind, ev->value);
  if (ev->kind == MinimedHistEventMicro) {
    minimed_basal_iob_add_micro(&s_basal_iob, now, ev->value);
  } else if (ev->kind == MinimedHistEventBasal) {
    minimed_basal_iob_set_basal(&s_basal_iob, now, ev->value);
  }
}

// A live history record that may carry insulin, carbs or a basal rate: the predictor's inputs, and
// for a meal what the watchface shows. Records here have no usable reference time (the read starts
// after the last one), so each is timed by when we learn of it -- seconds after it happened.
static void prv_live_record(uint8_t rec_len) {
  MinimedHistMeal meal;
  MinimedHistBgReading bg;
  MinimedHistInsulin ins;
  MinimedHistEvent ev = {0};
  if (minimed_history_parse_bg_reading(s_hist, rec_len, &bg)) {
    PBL_LOG_INFO("minimed: fingerstick %u mg/dL seq=%lu", (unsigned)bg.mgdl, (unsigned long)bg.seq);
    minimed_sake_sender_send_bg_entry(bg.mgdl, (uint32_t)pbl_realtime());
    return;
  }
  if (minimed_history_parse_meal(s_hist, rec_len, &meal)) {
    if (meal.grams == 0)
      return; // the pump logs a Meal record for a bolus without carbs too
    PBL_LOG_INFO("minimed: meal %u g seq=%lu", (unsigned)meal.grams, (unsigned long)meal.seq);
    minimed_sake_sender_send_meal(meal.grams, (uint32_t)pbl_realtime());
    ev.kind = MinimedHistEventCarbs;
    ev.seq = meal.seq;
    ev.value = (float)meal.grams;
    prv_live_event(&ev);
  } else if (minimed_history_parse_insulin(s_hist, rec_len, &ins)) {
    ev.seq = ins.seq;
    if (ins.kind == MinimedHistInsulinBasalRate) {
      ev.kind = MinimedHistEventBasal;
      ev.value = ins.by_algorithm ? 0.0f : ins.amount;
    } else {
      ev.kind =
          ins.kind == MinimedHistInsulinMicro ? MinimedHistEventMicro : MinimedHistEventInsulin;
      ev.value = ins.amount;
    }
    prv_live_event(&ev);
  }
}

// Note the off-scale side of the newest SG sample in the log. When it turns off-scale, the CGM
// record that just arrived as a "0 mg/dL" marker may have been skipped for want of a side: read it
// again so it is judged with the side known.
static void prv_set_hist_edge(int edge) {
  if (edge == s_hist_edge)
    return;
  s_hist_edge = (uint8_t)edge;
  PBL_LOG_INFO("minimed: SG history edge -> %d", edge);
  if (edge != 0)
    prv_request(PEND_CGM);
}

// A live history record that may be an SG sample.
static void prv_hist_sg_record(uint8_t rec_len) {
  MinimedHistSg sg;
  if (!minimed_history_parse_sg(s_hist, rec_len, &sg))
    return;
  DBG(minimed_debug_sg(&s_dbg, &sg, (uint32_t)pbl_realtime()));
  prv_set_hist_edge(minimed_history_sg_edge(sg.sg));
}

// The backfill exchange ended: place what it collected relative to the newest sample, hand the
// samples to the graph, and prime the predictor with the whole window.
static void prv_backfill_finish(void) {
  s_backfill_run = false;
#ifdef CONFIG_MINIMED_DEBUG
  prv_backfill_tally_log();
#endif
  s_backfill_clock.have_ref = false;
  int32_t stats_off;
  if (prv_stats_offset(&stats_off) && s_stats_oldest != 0) {
    // The insulin figures are complete from the oldest record this read covered.
    pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
    minimed_stats_set_insulin_since(&s_stats, s_stats_oldest);
    pbl_mutex_unlock(&s_stats_lock);
    s_stats_ready = true;
    s_stats_full_done = s_stats_full_done || s_stats_full_read;
    if (s_stats_full_read) {
      prv_carb_save(); // the ring is now complete from the read's start
    }
    PBL_LOG_INFO("minimed: stats loaded from %lu, full=%d, hwm seq=%lu",
                 (unsigned long)s_stats_oldest, (int)s_stats_full_read,
                 (unsigned long)s_stats_hwm_seq);
  }
  uint32_t newest = 0;
  for (uint8_t i = 0; i < s_backfill_n; i++) {
    if (s_backfill_secs[i] > newest)
      newest = s_backfill_secs[i];
  }
  // Pump clock minus watch clock. With a live reading, the newest sample is the reading already
  // shown; without one, the pump clock read for this backfill (see s_pump_clock_offset).
  // The clock wins when known: after a calibration or warm-up gap the log's newest sample can be
  // an old one, and anchoring it on the live reading would drag old values up to now.
  const bool by_reading = s_have_offset && !s_pump_clock_known;
  // On the reading, the log sample with the reading's own time anchors it. Without one in the
  // log (it lags, or a calibration left only older samples) the session clock gives the
  // reading's pump time: session start plus Time Offset, both on the pump's clock.
  int32_t reading_pump_secs = -1;
  bool by_session = false;
  if (by_reading && s_session_start_pump != 0) {
    reading_pump_secs =
        (int32_t)(s_session_start_pump - PUMP_EPOCH_UNIX + (uint32_t)s_last_offset * 60u);
    bool found = false;
    for (uint8_t i = 0; i < s_backfill_n; i++) {
      const int32_t d = (int32_t)s_backfill_secs[i] - reading_pump_secs;
      if (d >= -90 && d <= 90 && s_backfill_mgdl[i] == s_reading_mgdl) {
        found = true;
      }
    }
    by_session = !found;
  }
  const int32_t offset = by_session ? (int32_t)((uint32_t)reading_pump_secs - s_reading_ts)
                         : by_reading ? (int32_t)(newest - s_reading_ts)
                                      : (s_pump_clock_known ? s_pump_clock_offset : 0);
  const bool anchored = by_reading || s_pump_clock_known;
  // The window ends at the anchor: the reading, or the pump's "now".
  const uint32_t window_end = by_session ? (uint32_t)reading_pump_secs
                              : by_reading ? newest
                                           : (uint32_t)((int32_t)pbl_realtime() + offset);
#define BF_TS(secs) ((uint32_t)((int32_t)(secs) - offset))
  const uint32_t window_secs = BACKFILL_WINDOW_MIN * 60u;

  uint32_t ts[MINIMED_BACKFILL_MAX_POINTS];
  int16_t mgdl[MINIMED_BACKFILL_MAX_POINTS];
  uint8_t kept = 0;
  for (uint8_t i = 0; i < s_backfill_n && anchored; i++) {
    if (s_backfill_secs[i] > window_end || window_end - s_backfill_secs[i] > window_secs)
      continue;
    ts[kept] = BF_TS(s_backfill_secs[i]);
    mgdl[kept] = s_backfill_mgdl[i];
#ifdef CONFIG_MINIMED_DEBUG
    const MinimedHistSg dbg_sg = {
      .sg = s_backfill_raw[i],
      .has_isig = s_backfill_isig[i] != 0,
      .isig = s_backfill_isig[i],
      .v_counter = s_backfill_vc[i]
    };
    DBG(minimed_debug_sg(&s_dbg, &dbg_sg, ts[kept]));
#endif
    kept++;
  }
  // Holes in what the graph gets: samples are five minutes apart, so a longer step is a gap in the
  // pump log or in the placement of its records. Log the biggest one, with how many there are.
  uint8_t gaps = 0;
  uint32_t gap_max = 0;
  uint32_t gap_at = 0;
  for (uint8_t i = 1; i < kept; i++) {
    const uint32_t step = ts[i] > ts[i - 1] ? ts[i] - ts[i - 1] : ts[i - 1] - ts[i];
    if (step > 6 * 60) {
      gaps++;
      if (step > gap_max) {
        gap_max = step;
        gap_at = ts[i - 1];
      }
    }
  }
  if (gaps > 0) {
    const uint32_t now_s = (uint32_t)pbl_realtime();
    PBL_LOG_INFO("minimed: backfill gaps=%u biggest=%lu min after %lu s ago", (unsigned)gaps,
                 (unsigned long)(gap_max / 60), (unsigned long)(now_s - gap_at));
    const uint32_t moved = gap_at > s_recheck_gap ? gap_at - s_recheck_gap : s_recheck_gap - gap_at;
    if (moved > RECHECK_SECS && now_s - gap_at < RECHECK_AGE_SECS) {
      // A gap not seen before: look again later, in case the pump fills it
      s_recheck_gap = gap_at;
      s_recheck_left = RECHECK_TRIES;
      s_recheck_at = now_s + RECHECK_SECS;
    }
  } else if (s_recheck_left > 0) {
    PBL_LOG_INFO("minimed: backfill gap filled, %u tries left", (unsigned)s_recheck_left);
    s_recheck_left = 0;
  }
  // The anchor check: the newest logged sample should be the reading the watch already shows. If
  // the values differ, a newer sample landed mid-read (or the two are not the same sample) and
  // the backfilled trace may sit one step off.
  int32_t newest_mgdl = -1;
  int newest_edge = 0;
  for (uint8_t i = 0; i < s_backfill_n; i++) {
    if (s_backfill_secs[i] == newest) {
      newest_mgdl = s_backfill_mgdl[i];
      newest_edge = minimed_history_sg_edge(s_backfill_raw[i]);
    }
  }
  if (s_backfill_n > 0)
    prv_set_hist_edge(newest_edge);
  PBL_LOG_INFO(
      "minimed: backfill %u of %u samples, %u events, newest sg=%ld cgm=%ld anchor=%s seq=%lu",
      (unsigned)kept, (unsigned)s_backfill_n, (unsigned)s_backfill_ne, (long)newest_mgdl,
      (long)s_reading_mgdl,
      !by_reading ? (anchored ? "pump-clock" : "NONE")
                  : (by_session ? "session"
                                : (newest_mgdl == s_reading_mgdl ? "match" : "MISMATCH")),
      (unsigned long)s_annunc_seq);
  PBL_LOG_INFO("minimed: backfill anchor reading_pump=%ld newest_log=%lu by_session=%d "
               "clock=%d",
               (long)reading_pump_secs, (unsigned long)newest, (int)by_session,
               (int)s_pump_clock_known);
  if (kept > 0) {
    minimed_sake_sender_backfill_graph(ts, mgdl, kept);
  }

  // The forecast and basal IOB start over from the log, so nothing is counted twice; the forecast
  // then takes back the reading the watch already had.
  // Only the span the log read actually covers: older entries cannot be replayed.
  uint32_t oldest = UINT32_MAX;
  for (uint8_t i = 0; i < s_backfill_n; i++)
    oldest = s_backfill_secs[i] < oldest ? s_backfill_secs[i] : oldest;
  for (uint8_t i = 0; i < s_backfill_ne; i++)
    oldest = s_backfill_esecs[i] < oldest ? s_backfill_esecs[i] : oldest;
  if (anchored && oldest != UINT32_MAX && oldest <= window_end) {
    // Meals and fingersticks seen live were stamped on arrival; the log replays them with their
    // own times below. Without this a late or lagging one shows twice.
    const uint32_t from = window_end - oldest > window_secs ? window_end - window_secs : oldest;
    minimed_sake_sender_forget_entries(BF_TS(from), BF_TS(window_end) + LIST_FORGET_SLACK_SECS);
  }
  minimed_forecast_backfill_begin();
  minimed_basal_iob_reset(&s_basal_iob);
  for (uint8_t i = 0; i < kept; i++)
    minimed_forecast_backfill_bg(ts[i], mgdl[i]);
  for (uint8_t i = 0; i < s_backfill_ne && anchored; i++) {
    if (s_backfill_esecs[i] > window_end || window_end - s_backfill_esecs[i] > window_secs) {
      continue;
    }
    const uint32_t ets = BF_TS(s_backfill_esecs[i]);
    const MinimedHistEventKind kind = (MinimedHistEventKind)s_backfill_ekind[i];
    minimed_forecast_event(ets, kind, s_backfill_evalue[i]);
    switch (kind) {
      case MinimedHistEventMicro:
        minimed_basal_iob_add_micro(&s_basal_iob, ets, s_backfill_evalue[i]);
        break;
      case MinimedHistEventBasal:
        minimed_basal_iob_set_basal(&s_basal_iob, ets, s_backfill_evalue[i]);
        break;
      case MinimedHistEventCarbs:
        // Every meal in the window, not just the newest -- the sender keeps all of them for the
        // watchface's meal list (KEY_MEAL_LIST) and the newest as the legacy single-meal fields.
        PBL_LOG_INFO("minimed: backfill meal %u g, %ld min ago",
                     (unsigned)(s_backfill_evalue[i] + 0.5f),
                     (long)(((int32_t)pbl_realtime() - (int32_t)ets) / 60));
        minimed_sake_sender_send_meal((uint16_t)(s_backfill_evalue[i] + 0.5f), ets);
        break;
      case MinimedHistEventBgReading:
        minimed_sake_sender_send_bg_entry((uint16_t)(s_backfill_evalue[i] + 0.5f), ets);
        break;
      default:
        break;
    }
  }
#undef BF_TS
  if (s_have_offset)
    minimed_forecast_backfill_bg(s_reading_ts, s_reading_mgdl);
  // The basal part needs the delivery events of the log, not the readings: after a sensor
  // warm-up or a long gap the window holds events and no readings.
  s_basal_iob_ready = anchored && (kept > 0 || s_backfill_ne > 0);
  minimed_forecast_backfill_end(kept > 0, s_reading_mgdl, s_last_bg_str);
  s_backfill_n = 0;
  s_backfill_ne = 0;
}

// Once a minute: read the log again when the last backfill left a gap and its time has come
static void prv_backfill_recheck_tick(uint32_t now) {
  if (s_recheck_left == 0 || now < s_recheck_at) {
    return;
  }
  if (now - s_recheck_gap >= RECHECK_AGE_SECS) {
    s_recheck_left = 0; // the gap has left the graph
    return;
  }
  if (!s_link_up || !s_annunc_have || !HAVE(MinimedChrIddRacp) || !HAVE(MinimedChrIddHistory) ||
      s_op != 0 || (s_pending & PEND_ANNUNC) != 0) {
    return; // try again next minute
  }
  s_recheck_left--;
  s_recheck_at = now + RECHECK_SECS;
  PBL_LOG_INFO("minimed: backfill gap not filled, reading the log again, %u tries left",
               (unsigned)s_recheck_left);
  s_backfill_wanted = true;
  prv_request(PEND_ANNUNC);
}

// A new reading landed REFILL_GAP_MIN or more after the previous one: at least one CGM cycle was
// missed (a brief radio dropout, not a real outage -- STALE_MINUTES/annunciations cover the bigger
// case). Re-run the same backfill read used at connect time so the pump's own history fills the
// hole in the graph and the predictor's window, instead of the gap sitting there for good.
static void prv_refill_if_gap(uint32_t prev_ts, uint32_t new_ts) {
  if (!s_annunc_have || !s_have_offset || !HAVE(MinimedChrIddRacp) || !HAVE(MinimedChrIddHistory)) {
    return;
  }
  if (prev_ts == 0 || new_ts <= prev_ts)
    return; // no prior reading yet, or a clock step back
  const uint32_t gap_min = (new_ts - prev_ts) / 60;
  if (gap_min < REFILL_GAP_MIN)
    return;
  if (s_last_refill_ts != 0 && new_ts - s_last_refill_ts < REFILL_COOLDOWN_SECS)
    return;
  s_last_refill_ts = new_ts;
  char line[32];
  snprintf(line, sizeof(line), "refill: gap %lu min", (unsigned long)gap_min);
  minimed_sake_log(line);
  PBL_LOG_INFO("minimed: %s, re-reading history", line);
  if (!s_pump_clock_known && !s_pump_clock_failed && HAVE(MinimedChrCurrentTime)) {
    s_refill_after_clock = true; // time the samples on the pump clock first
    prv_pump_clock_request();
    if (!s_pump_clock_failed) {
      return;
    }
    s_refill_after_clock = false;
  }
  s_backfill_wanted = true;
  prv_request(PEND_ANNUNC);
}

// Queue the backfill read once both of its inputs exist: the log cursor (baseline) and something
// to anchor sample times on -- a CGM reading, or failing that the pump's clock, read first.
static void prv_pump_clock_request(void) {
  if (s_pump_clock_requested || !HAVE(MinimedChrCurrentTime)) {
    return;
  }
  s_pump_clock_requested = true;
  MinimedGattStatus status;
  if (!minimed_transport_read(MinimedChrCurrentTime, TagPumpClockRead, &status)) {
    PBL_LOG_INFO("minimed: pump clock read rc=0x%04x", status.code);
    s_pump_clock_failed = true;
  }
}

static void prv_backfill_maybe_request(void) {
  if (s_backfill_done || !s_annunc_have || !HAVE(MinimedChrIddRacp) ||
      !HAVE(MinimedChrIddHistory)) {
    return;
  }
  const bool clock_unusable = s_pump_clock_failed || !HAVE(MinimedChrCurrentTime);
  if (!s_pump_clock_known && !(s_have_offset && clock_unusable)) {
    if (clock_unusable && !s_backfill_wait_logged) {
      // No reading to anchor on (warm-up, updating) and no pump clock: it waits for a reading.
      s_backfill_wait_logged = true;
      PBL_LOG_INFO("minimed: backfill waits for a reading, pump clock failed=%d have=%d",
                   (int)s_pump_clock_failed, (int)HAVE(MinimedChrCurrentTime));
    }
    prv_pump_clock_request();
    return; // the read's result calls back in here; a later reading also will
  }
  s_backfill_done = true;
  s_backfill_wanted = true;
  prv_request(PEND_ANNUNC);
}

static void prv_pump_clock_read_done(const MinimedEvent *e) {
  uint32_t pump_secs = 0;
  if (!e->status.ok || !minimed_history_parse_current_time(e->data, e->len, &pump_secs)) {
    PBL_LOG_INFO("minimed: pump clock read failed err=0x%04x len=%u", e->status.code,
                 (unsigned)e->len);
    s_pump_clock_failed = true;
    prv_backfill_maybe_request(); // falls back to the live reading, if any
    return;
  }
  s_pump_clock_offset = (int32_t)(pump_secs - (uint32_t)pbl_realtime());
  s_pump_clock_known = true;
  PBL_LOG_INFO("minimed: pump clock %lu, offset %ld s: backfill anchored on it",
               (unsigned long)pump_secs, (long)s_pump_clock_offset);
  prv_backfill_maybe_request();
  if (s_refill_after_clock) {
    s_refill_after_clock = false;
    s_backfill_wanted = true;
    prv_request(PEND_ANNUNC);
  }
}

#ifdef CONFIG_MINIMED_EXPORT
// History export: the server's cursor and the pump's log after it, window by window. All state is
// in s_export; nothing is stored on the watch, the server's cursor is the whole state.
static MinimedExport s_export;
static uint32_t s_export_hi;    // last sequence number of the window being read
static bool s_export_stale;     // the server's cursor changed during the read: drop its result
static bool s_export_first_read; // the read in flight asks for the pump's oldest record
static uint32_t s_export_srv_seq;  // the server's newest sequence number, from its latest answer
static uint32_t s_export_srv_prev; // the same at the previous summary
static uint32_t s_export_answer_utc; // when the server last answered, for the stats view
static uint8_t s_export_summary_ticks;
static uint8_t s_export_nocursor_count;

// The export's state for the watchface's sync icon. Cheap, and the sender sends only a change, so
// it is called wherever the pump's head or the server's cursor can have moved, and once a minute
// (the grace period for a slow link is only noticed at the next call).
static void prv_export_state_publish(void) {
  if (!minimed_sake_sender_export_host_in_front()) {
    // The upload runs with the watchface only: no stall, and nothing to show until it is back.
    minimed_export_pause(&s_export);
    minimed_sake_sender_send_export_state(MINIMED_EXPORT_STATE_SYNCED);
    return;
  }
  minimed_sake_sender_send_export_state(
      minimed_export_state(&s_export, s_annunc_have ? s_annunc_seq : 0, (uint32_t)pbl_realtime()));
}

static void prv_export_send(void) {
  uint8_t batch[MINIMED_EXPORT_BATCH_MAX];
  const uint32_t utc = (uint32_t)pbl_realtime();
  int32_t off;
  const uint32_t pump_secs = prv_stats_offset(&off) ? (uint32_t)((int32_t)utc + off) : 0;
  const uint16_t len = minimed_export_encode(&s_export, pump_secs, utc, batch, sizeof(batch));
  if (len != 0) {
    minimed_sake_sender_send_export(batch, len);
  }
}

// Ask for the next window if the pump has records the server does not. Called when something
// that can change that happens; a failed read is tried again from the minute tick.
static void prv_export_maybe_request(void) {
  prv_export_state_publish();
  if (!s_link_up || !s_annunc_have || !HAVE(MinimedChrIddRacp) || !HAVE(MinimedChrIddHistory) ||
      !s_export.have_cursor || s_export.in_flight || s_export.read_to >= s_annunc_seq ||
      (s_pending & PEND_EXPORT) || s_op == PEND_EXPORT) {
    return;
  }
  prv_request(PEND_EXPORT);
}

static void prv_export_cursor(uint32_t seq) {
  s_export_srv_seq = seq;
  s_export_answer_utc = (uint32_t)pbl_realtime();
  minimed_export_set_cursor(&s_export, seq);
  s_export_stale = (s_op == PEND_EXPORT);
  PBL_LOG_DBG("minimed: export cursor %lu", (unsigned long)seq);
  prv_export_maybe_request();
}

static void prv_export_read_done(bool ok) {
  if (s_export_first_read) {
    // The oldest record's number is in; the window read that follows starts behind it.
    s_export_first_read = false;
    minimed_export_first_done(&s_export);
    s_export_stale = false;
    prv_export_maybe_request();
    return;
  }
  if (!ok || s_export_stale) {
    minimed_export_abort(&s_export);
    s_export_stale = false;
    if (ok) {
      prv_export_maybe_request();
    }
    return;
  }
  if (minimed_export_finish_read(&s_export, s_export_hi)) {
    prv_export_send();
  } else {
    prv_export_maybe_request(); // an empty window: the next one at once
  }
}

// Every EXPORT_SUMMARY_MINUTES: how far the server is behind the pump, and how many records it took
// since the last summary, to the app log and the flash log.
#define EXPORT_SUMMARY_MINUTES 5U
static void prv_export_summary(void) {
  if (!s_link_up) {
    return;
  }
  if (!s_export.have_cursor) {
    // No answer from the server since the link came up: say so, but only every sixth summary, as a
    // watch with no history export set up looks the same.
    if (s_export_nocursor_count++ % 6 == 0) {
      minimed_sake_log_evt("sync: no server answer");
    }
    return;
  }
  s_export_nocursor_count = 0;
  if (!s_annunc_have) {
    return;
  }
  if (!minimed_sake_sender_export_host_in_front()) {
    minimed_sake_log_evt("sync paused, other app");
    return;
  }
  const uint32_t srv = s_export_srv_seq;
  const uint32_t behind_raw = (s_annunc_seq > srv) ? (s_annunc_seq - srv) : 0;
  const uint32_t moved_raw = (srv > s_export_srv_prev && s_export_srv_prev != 0)
                                 ? (srv - s_export_srv_prev)
                                 : 0;
  s_export_srv_prev = srv;
  // Five digits is all the line has room for.
  const unsigned behind = behind_raw > 99999U ? 99999U : (unsigned)behind_raw;
  const unsigned moved = moved_raw > 99999U ? 99999U : (unsigned)moved_raw;
  char line[32];
  if (behind == 0) {
    snprintf(line, sizeof(line), "sync ok, +%u/%um", moved, EXPORT_SUMMARY_MINUTES);
  } else if (moved == 0) {
    snprintf(line, sizeof(line), "sync stalled, %u behind", behind);
  } else {
    snprintf(line, sizeof(line), "sync +%u/%um, %u behind", moved, EXPORT_SUMMARY_MINUTES, behind);
  }
  minimed_sake_log_evt(line);
}

// Once a minute: a batch the watchface did not take goes out again, and a failed read is retried.
static void prv_export_tick(void) {
  minimed_export_tick(&s_export, s_annunc_have ? s_annunc_seq : 0);
  prv_export_state_publish();
  if (s_export.in_flight) {
    prv_export_send();
  } else {
    prv_export_maybe_request();
  }
  if (++s_export_summary_ticks >= EXPORT_SUMMARY_MINUTES) {
    s_export_summary_ticks = 0;
    prv_export_summary();
  }
}
#endif

// One reassembled history record is complete: advance the cursor, and post a notification for a
// new, un-silenced annunciation raise (never during the baseline read).
static void prv_annunc_record_done(void) {
#ifdef CONFIG_MINIMED_EXPORT
  if (s_op == PEND_EXPORT) {
    if (s_export_first_read) {
      if (s_hist_len >= 6) {
        minimed_export_set_first(&s_export, (uint32_t)s_hist[2] | ((uint32_t)s_hist[3] << 8) |
                                                ((uint32_t)s_hist[4] << 16) |
                                                ((uint32_t)s_hist[5] << 24));
      }
    } else {
      minimed_export_add_record(&s_export, s_hist, s_hist_len);
    }
    s_hist_len = 0;
    return;
  }
#endif
  MinimedAnnunciation a;
  const MinimedAnnuncRecord r = minimed_annunciation_parse_record(s_hist, s_hist_len, &a);
  const uint8_t rec_len = s_hist_len;
  s_hist_len = 0;
  if (r == MinimedAnnuncRecordBad) {
    PBL_LOG_INFO("minimed: bad hist rec len=%u %02x %02x %02x %02x", (unsigned)rec_len, s_hist[0],
                 s_hist[1], s_hist[2], s_hist[3]);
    return;
  }
  s_annunc_seen = true;
  if (a.seq > s_annunc_seq)
    s_annunc_seq = a.seq;
  if (r != MinimedAnnuncRecordYes) {
    // "Other" is a valid record of another event type, and SG measurements, NGP reference times
    // and meals are all "Other". Feed the backfill and meal parsers first: logging these and
    // returning here (2026-09-16) silently disabled both the graph backfill and meal forwarding.
    if (s_backfill_run) {
      prv_backfill_record(rec_len);
    } else if (!s_annunc_baseline) {
      prv_live_record(rec_len);
      prv_hist_sg_record(rec_len);
    }
    // Document unparsed event streams (the sensor-change burst) for #16 research. Skipped during a
    // backfill, which reads hundreds of SG records of its own.
    if (!s_backfill_run) {
      PBL_LOG_DBG("SAKE: hist type=0x%04x seq=%lu len=%u %02x%02x%02x",
                   (unsigned)(s_hist[0] | (s_hist[1] << 8)), (unsigned long)a.seq, rec_len,
                   s_hist[2], s_hist[3], s_hist[4]);
    }
    return;
  }

  // Every annunciation to flash, notified or not: this is also the field log that grows the
  // code/status catalog (docs/PUMP-DATA.md table).
  PBL_LOG_INFO("minimed: annunc type=0x%03x id=%u status=0x%02x sil=%d seq=%lu base=%d",
               (unsigned)a.type, (unsigned)a.id, (unsigned)a.status, (int)a.silenced,
               (unsigned long)a.seq, (int)s_annunc_baseline);
  if (a.aux_len > 0) {
    // The type's own data (Wait Duration of "Sensor updating", an SG, a time, ...), as sent.
    PBL_LOG_INFO("minimed: annunc aux %u:%02x%02x%02x%02x", (unsigned)a.aux_len, (unsigned)a.aux[0],
                 (unsigned)a.aux[1], (unsigned)a.aux[2], (unsigned)a.aux[3]);
  }
  if (s_annunc_baseline)
    return;
  DBG(minimed_debug_alarm(&s_dbg, &a, (uint32_t)pbl_realtime()));
  if (a.silenced)
    return; // the pump raised it quietly (alert settings); mirror that choice
  // Set in the MiniMed app's menu, not a compile flag: see minimed_settings.h.
  if (!minimed_settings_alert_enabled(minimed_annunciation_is_low(a.type)))
    return;
  if (prv_annunc_already_notified(a.id))
    return;

  char name[32];
  const char *known = minimed_annunciation_name(a.type);
  if (known != NULL) {
    snprintf(name, sizeof(name), "%s", known);
  } else {
    snprintf(name, sizeof(name), "Pump alert 0x%03x", (unsigned)a.type);
  }
  minimed_sake_log(name);
  // Body: for a predicted-low alert, the name with the latest BG in parens, e.g.
  // "Alert before low (4.2)" -- BG is at most one 5-min cycle old, and the CGM read dispatches
  // before this one on the same push, so on a fresh alert it is usually seconds old. Every other
  // alert just shows its name; the BG isn't relevant to e.g. a reservoir or battery alert.
  char body[52];
  const char *wait =
      (a.type == 0x321 && a.aux_len > 0) ? minimed_annunciation_wait_text(a.aux[0]) : NULL;
  if (s_last_bg_str[0] != '\0' && minimed_annunciation_shows_bg(a.type)) {
    snprintf(body, sizeof(body), "%s (%s)", name, s_last_bg_str);
  } else if (wait != NULL) {
    snprintf(body, sizeof(body), "%s, %s", name, wait); // the pump's own estimate
  } else {
    snprintf(body, sizeof(body), "%s", name);
  }
  // bypass_dnd false: the pump itself keeps alarming regardless; the watch mirror follows DND
  // like any other notification (issue #30 only asked for the model's own predicted-low alert).
  minimed_alert_popup_push("MiniMed", body, false);
}

// An inbound pump notification/indication on one of the characteristics the session uses.
static void prv_handle_notify(MinimedChr chr, const uint8_t *data, uint16_t len, bool truncated) {
  s_last_pump_traffic = (uint32_t)pbl_realtime(); // any pump notification = the link is alive
  if (truncated) {
    char line[32];
    snprintf(line, sizeof(line), "notify cut chr=%u", (unsigned)chr);
    minimed_sake_log(line);
    return; // a cut SAKE frame fails its MAC anyway
  }
  if (chr == MinimedChrSensorExpiration) {
    // The pump pushes Time Of Sensor Expiration here (indicate-only char).
    uint16_t minutes;
    prv_sensorinfo_log_raw("sensor exp", data, len);
    DBG(minimed_debug_raw(&s_dbg, MinimedDbgRawExpiration, data, len, false, 0,
                          (uint32_t)pbl_realtime()));
    if (minimed_sensor_reminder_parse_expiration(data, len, &minutes) &&
        minimed_sensor_reminder_set_expiration(&s_sensor_reminder, minutes)) {
      minimed_settings_set_sensor_reminder(s_sensor_reminder.session_start,
                                           s_sensor_reminder.expiration_minutes,
                                           s_sensor_reminder.alerts);
    }
    return;
  }
  if (chr == MinimedChrCgmMeasurement) {
    uint8_t plain[24];
    uint16_t plain_len = 0;
    if (!minimed_sake_decrypt(data, len, plain, sizeof(plain), &plain_len)) {
      minimed_sake_log("CGM decrypt failed");
      DBG(s_dbg.n_decrypt_fail++);
      return;
    }
    if (s_rec_len + plain_len > sizeof(s_rec)) {
      s_rec_len = 0; // overflow guard; abandon this frame
    }
    memcpy(s_rec + s_rec_len, plain, plain_len);
    s_rec_len += plain_len;
    if (s_rec_len >= 1 && s_rec_len >= s_rec[0]) {
      prv_parse_and_show();
      s_rec_len = 0;
    }
    return;
  }
  if (chr == MinimedChrIddStatusChanged) {
    uint8_t plain[24];
    uint16_t plain_len = 0;
    if (!minimed_sake_decrypt(data, len, plain, sizeof(plain), &plain_len)) {
      minimed_sake_log("0x101 decrypt failed");
      PBL_LOG_INFO("minimed: 0x101 decrypt failed (%u bytes on the wire)", (unsigned)len);
      DBG(s_dbg.n_decrypt_fail++);
      return;
    }

    // The pump's push channel. React like the bridge: targeted read(s) for the bits we display,
    // then queue a Reset Status for EVERYTHING received -- the pump latches each bit until
    // reset, so unlatching is what makes the next change indicate at all. The union survives an
    // in-flight exchange; one reset then covers a whole burst (a fingerstick fires ~5
    // indications in 15 s).
    const uint64_t flags = minimed_idd_flags_parse(plain, plain_len);
    DBG(minimed_debug_push(&s_dbg, flags, (uint32_t)pbl_realtime()));

    // The full flag word (incl. continuation bits) stays logged: the higher bits are still
    // being characterised (Documentation/idd-service.md notes observation contradicting some
    // documented names), and parse is host-tested to round-trip, so this replaces v39's
    // raw-bytes line without losing information.
    PBL_LOG_DBG("minimed: 0x101 push flags=0x%08x%08x (%u plaintext bytes)",
                 (unsigned)(flags >> 32), (unsigned)flags, (unsigned)plain_len);

    uint8_t req = 0;
    if (flags & MINIMED_IDD_FLAG_NEW_CGM) {
      req |= PEND_CGM;
      // No flag marks a reservoir change, and the pushes keep the dead-man poll from firing,
      // so ride the status pair on each new reading to keep the tank current.
      req |= (HAVE(MinimedChrIddStatus) ? PEND_STATUS : 0) |
             (HAVE(MinimedChrIddSrcp) ? PEND_TAS : 0);
    }
    if (flags & (MINIMED_IDD_FLAG_THERAPY_CONTROL | MINIMED_IDD_FLAG_OPERATIONAL |
                 MINIMED_IDD_FLAG_THERAPY_ALGORITHM | MINIMED_IDD_FLAG_SENSOR_STATUS_MESSAGE |
                 MINIMED_IDD_FLAG_SENSOR_CHANGED)) {
      // Suspend/resume, an operational-state transition (reservoir-change walk: bit 1 is rare,
      // unlike bit 2 which rides every microbolus), or SmartGuard/temp-target changed: re-read
      // the status pair (bridge bits + bit 1).
      req |=
          (HAVE(MinimedChrIddStatus) ? PEND_STATUS : 0) | (HAVE(MinimedChrIddSrcp) ? PEND_TAS : 0);
    }
    if ((flags & (MINIMED_IDD_FLAG_SENSOR_STATUS_MESSAGE | MINIMED_IDD_FLAG_SENSOR_CHANGED)) &&
        HAVE(MinimedChrCgmSessionStart)) {
      req |= PEND_SENSOR_START;
    }
#ifdef CONFIG_MINIMED_DEBUG
    if (flags & (MINIMED_IDD_FLAG_SENSOR_STATUS_MESSAGE | MINIMED_IDD_FLAG_SENSOR_CHANGED)) {
      prv_dbg_resweep();
    }
#endif
    if (HAVE(MinimedChrIddRacp) && HAVE(MinimedChrIddHistory) &&
        ((flags & (MINIMED_IDD_FLAG_ANNUNCIATION | MINIMED_IDD_FLAG_HISTORY_EVENT)) != 0 ||
         !s_annunc_have)) {
      // An alarm was raised or cleared, or any event was logged (a meal entry among them): read
      // the history records behind it. Until the baseline read has succeeded, any push doubles as
      // a retry of it.
      req |= PEND_ANNUNC;
    }
    if (HAVE(MinimedChrIddSrcp)) {
      if (flags & MINIMED_IDD_FLAG_IOB)
        req |= PEND_IOB;
      s_reset_flags |= flags;
      req |= PEND_RESET; // no SRCP char would mean no reset possible; fallback still covers us
    }

    if (!s_push_mode) {
      s_push_mode = true;
      minimed_sake_log("push mode (6m fallback)");
    }
    // Re-arm the dead-man: an indication is proof push is alive.
    minimed_task_timer_start(TimerPoll, FALLBACK_AFTER_SECS * 1000);

    if (req != 0)
      prv_request(req);
    return;
  }
  if (chr == MinimedChrCgmRacp) {
    // Success is the common case and stays quiet so the log keeps scrolling BG readings; only an
    // unexpected RACP response is worth a line.
    bool ok = (len == sizeof(RACP_REPORT_SUCCESS) && memcmp(data, RACP_REPORT_SUCCESS, len) == 0);
    if (!ok) {
      minimed_sake_log("RACP unexpected resp");
    }
    // Either way the CGM exchange is over. The serialiser then issues whatever is pending
    // (an IOB read queued with this poll, or a Reset Status). Ops don't strictly need
    // serialising for the stack's sake -- gattc ops queue FIFO -- but its 30 s unresponsive
    // timer starts at *queue* time, and the two reassembly buffers are single-exchange.
    if (s_op == PEND_CGM) {
      if (s_push_mode) {
        // A completed CGM exchange also proves the link; keep the dead-man from re-firing
        // right after a fallback-driven poll.
        minimed_task_timer_start(TimerPoll, FALLBACK_AFTER_SECS * 1000);
      }
      prv_op_complete();
    }
    return;
  }
  if (chr == MinimedChrIddHistory) {
    uint8_t plain[64];
    uint16_t plain_len = 0;
    if (!minimed_sake_decrypt(data, len, plain, sizeof(plain), &plain_len)) {
      minimed_sake_log("hist decrypt failed");
      return;
    }
    if (s_hist_len + plain_len > sizeof(s_hist)) {
      s_hist_len = 0; // overflow guard; abandon this record
    }
    memcpy(s_hist + s_hist_len, plain, plain_len);
    s_hist_len += plain_len;
    // No length prefix: a wire fragment shorter than the ATT cap ends the record (the pump fills
    // notifications to the cap; the bridge's reassembler uses the same rule). An exact-multiple
    // record is flushed at the RACP terminal instead.
    if (len < minimed_transport_max_value_len())
      prv_annunc_record_done();
    // A long catch-up read can outlive the 10 s op timer; each fragment is proof of progress.
    if (s_op == PEND_ANNUNC || s_op == PEND_EXPORT) {
      minimed_task_timer_start(TimerOpTimeout, OP_TIMEOUT_SECS * 1000);
    }
    return;
  }
  if (chr == MinimedChrIddRacp) {
    // Plaintext terminal indication: 0f 0f 33 f0 = success, 0f 0f 33 06 = no records (an empty
    // window is a clean result, not an error).
    if (s_hist_len != 0)
      prv_annunc_record_done(); // exact-multiple flush
    const bool ok =
        (len >= 4 && data[0] == 0x0F && data[2] == 0x33 && (data[3] == 0xF0 || data[3] == 0x06));
    if (!ok) {
      char line[32];
      snprintf(line, sizeof(line), "IDD RACP resp %02x%02x%02x%02x", len > 0 ? data[0] : 0,
               len > 1 ? data[1] : 0, len > 2 ? data[2] : 0, len > 3 ? data[3] : 0);
      minimed_sake_log(line);
    }
    if (s_op == PEND_ANNUNC) {
      if (s_backfill_run) {
        prv_backfill_finish();
        // The backfill exchange stood in for any annunciation catch-up queued behind it.
        s_pending |= PEND_ANNUNC;
      } else if (s_annunc_baseline && s_annunc_seen) {
        s_annunc_have = true;
        PBL_LOG_INFO("minimed: annunc baseline seq=%lu", (unsigned long)s_annunc_seq);
        prv_backfill_maybe_request();
      }
      prv_op_complete();
#ifdef CONFIG_MINIMED_EXPORT
      prv_export_maybe_request(); // the log may have grown, or the baseline just made it known
#endif
    }
#ifdef CONFIG_MINIMED_EXPORT
    if (s_op == PEND_EXPORT) {
      prv_op_complete();
      prv_export_read_done(ok);
    }
#endif
    return;
  }
  if (chr == MinimedChrIddSrcp) {
    uint8_t plain[24];
    uint16_t plain_len = 0;
    if (!minimed_sake_decrypt(data, len, plain, sizeof(plain), &plain_len)) {
      minimed_sake_log("SRCP decrypt failed");
      return;
    }
    if (s_op == PEND_RESET) {
      // The whole response is one short indication: the generic SRCP Response Code, expected
      // 03 03 0c 03 <result> (opcode 0x0303, echoed request 0x030C, result). Format not yet
      // HW-confirmed, so log the raw bytes; update Documentation/idd-service.md once seen.
      char line[32];
      snprintf(line, sizeof(line), "rst resp %u:%02x%02x%02x%02x%02x", plain_len,
               plain_len > 0 ? plain[0] : 0, plain_len > 1 ? plain[1] : 0,
               plain_len > 2 ? plain[2] : 0, plain_len > 3 ? plain[3] : 0,
               plain_len > 4 ? plain[4] : 0);
      // Arrives after every status push, and its format is not confirmed on hardware, so there is
      // nothing to tell a bad one from a good one: debug level only.
      PBL_LOG_DBG("minimed: %s", line);
      prv_op_complete();
      return;
    }
    if (s_op == PEND_TAS) {
      // Single short indication (max ~14 plaintext bytes); no reassembly needed.
      if (!minimed_status_parse_tas(plain, plain_len, &s_tas)) {
        minimed_sake_log("TAS bad resp");
      } else {
        PBL_LOG_DBG("minimed: tas auto=%d shield=%02x ready=%02x tt=%u", (int)s_tas.has_auto_mode,
                     s_tas.shield, s_tas.readiness, (unsigned)s_tas.temp_target_min);
      }
      prv_status_publish_if_done(PEND_TAS);
      prv_op_complete();
      return;
    }
    if (s_op != PEND_IOB) {
      minimed_sake_log("SRCP unsolicited");
      return;
    }
    if (s_srcp_len + plain_len > sizeof(s_srcp)) {
      s_srcp_len = 0; // overflow guard; abandon this frame
    }
    memcpy(s_srcp + s_srcp_len, plain, plain_len);
    s_srcp_len += plain_len;
    // No byte-0 length prefix here (unlike the CGM record): the IOB response is a single short
    // indication that starts with opcode 0x03FC, complete at the 7-byte mandatory prefix.
    if (s_srcp_len >= 7) {
      prv_parse_iob();
      s_srcp_len = 0;
      prv_op_complete();
    }
    return;
  }
}

// Layer 3 diagnostic: classify a GATT failure. A link-dead status (the transport's verdict: the
// stack knows the pump connection is gone, and the disconnect event should follow shortly) is
// told apart from an op-level error on a live link, so a silent pump drop is attributable.
// `issue` marks a failure to even start the operation rather than an error response.
static void prv_log_gatt_err(const char *op, MinimedGattStatus status, bool issue) {
  char line[40];
  if (status.link_dead) {
    snprintf(line, sizeof(line), "LINK DEAD %s %s=0x%04x", op, issue ? "rc" : "err", status.code);
  } else {
    snprintf(line, sizeof(line), "%s %s=0x%04x", op, issue ? "rc" : "err", status.code);
  }
  minimed_sake_log(line);
  DBG(s_dbg.n_gatt_err++);
  if (status.link_dead && !issue) {
    PBL_LOG_WRN("minimed: %s failed with link-dead status 0x%04x", op, (unsigned)status.code);
  }
}

static void prv_op_complete(void) {
  minimed_task_timer_stop(TimerOpTimeout);
  s_op = 0;
  if (s_pending != 0) {
    minimed_task_timer_start(TimerDispatch, DISPATCH_DELAY_MS);
  }
  // Any completed exchange proves the pump responded to a request; record it as traffic.
  s_last_pump_traffic = (uint32_t)pbl_realtime();
  // The op is the unit of pump work: all of its state setters have run, so emit one frame.
  minimed_sake_sender_commit();
}

// Watchdog tick: if in DUAL with the pump connected but silent for PUMP_WD_NO_TRAFFIC_SECS,
// re-toggle DUAL to free the phantom slot and re-arm the pump advert.
static void prv_wd_timer(void) {
  if (minimed_sake_get_mode() == MinimedSakeModeDual && minimed_sake_pump_connected() &&
      ((uint32_t)pbl_realtime() - s_last_pump_traffic) > PUMP_WD_NO_TRAFFIC_SECS) {
    minimed_sake_log("WD: pump silent, re-toggle");
    PBL_LOG_WRN("minimed: pump silent %us, re-toggling DUAL",
                (unsigned)((uint32_t)pbl_realtime() - s_last_pump_traffic));
    minimed_sake_watchdog_retoggle();
  }
  minimed_task_timer_start(TimerWatchdog, 60 * 1000);
}

// Called when a STATUS or TAS exchange finishes (success, failure, or timeout). The two are
// always requested as a pair when both chars exist; publish once the pair's other read is no
// longer queued -- ops are serialised, so "not pending" means "done or never requested". A read
// that failed leaves its struct invalid, and the mapping just skips its clauses.
// Send the pump status to the watchface. Returns true when what the watchface shows changed.
// Sensor and set reminders are alerts, never a status line.
static bool prv_send_status(const char *pump_status, MinimedStatusTimers timers) {
  const char *display = pump_status;
  if (s_watch_status_sent && strcmp(s_watch_status, display) == 0 &&
      s_watch_status_start == timers.start && s_watch_status_end == timers.end) {
    return false;
  }
  strncpy(s_watch_status, display, sizeof(s_watch_status) - 1);
  s_watch_status[sizeof(s_watch_status) - 1] = '\0';
  s_watch_status_start = timers.start;
  s_watch_status_end = timers.end;
  s_watch_status_sent = true;
  minimed_sake_sender_send_status(display, timers.start, timers.end);
  return true;
}

// "6h 05m" for a number of minutes.
static void prv_hours_minutes(char *buf, size_t size, uint32_t minutes) {
  snprintf(buf, size, "%uh %02um", (unsigned)(minutes / 60 % 1000), (unsigned)(minutes % 60));
}

// The sensor alerts: 24 h and 3 h before it expires, and at 20:00 for one that expires at night.
static void prv_sensor_reminder_notify_if_due(uint32_t now) {
  if (!s_sensor_session_current || !minimed_settings_feature_enabled(MINIMED_FEATURE_SENSOR_ALERT)) {
    return;
  }
  const uint32_t expiration = minimed_sensor_reminder_expiration(&s_sensor_reminder);
  uint8_t fired;
  if (minimed_expiry_alert_due(expiration, now, s_sensor_reminder.alerts, &fired) == 0) {
    return;
  }
  char left[12];
  char body[48];
  prv_hours_minutes(left, sizeof(left), (expiration - now + 59) / 60);
  snprintf(body, sizeof(body), "Sensor expires in %s", left);
  minimed_alert_popup_push("Sensor", body, false);
  s_sensor_reminder.alerts = fired;
  minimed_settings_set_sensor_reminder(s_sensor_reminder.session_start,
                                       s_sensor_reminder.expiration_minutes,
                                       s_sensor_reminder.alerts);
  minimed_sake_log_evt("sensor expiry alert");
}

// The tank alerts, on the same schedule as the sensor's, for the time the reservoir lasts.
static void prv_tank_alert_if_due(uint32_t now) {
  if (!minimed_settings_feature_enabled(MINIMED_FEATURE_TANK_ALERT) ||
      s_stats_reservoir_mu == INT32_MIN) {
    return;
  }
  MinimedStatsSummary day;
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  minimed_stats_summary(&s_stats, now, &day);
  const int32_t tank_min = minimed_stats_tank_minutes(&s_stats, now, s_stats_reservoir_mu);
  pbl_mutex_unlock(&s_stats_lock);
  // Half a day of insulin at least, or a night of basal alone gives a wrong rate.
  if (tank_min == MINIMED_STATS_TANK_UNKNOWN || day.ins_cov < TANK_ALERT_MIN_COVERAGE) {
    return;
  }
  if (tank_min > TANK_ALERT_REARM_MIN) {
    // A new tank, or a lower rate: the next one that runs low alerts again.
    s_tank_alerts = 0;
    minimed_settings_set_tank_alerts(0);
    return;
  }
  uint8_t fired;
  if (minimed_expiry_alert_due(now + (uint32_t)tank_min * 60u, now, s_tank_alerts, &fired) == 0) {
    return;
  }
  char left[12];
  char body[48];
  prv_hours_minutes(left, sizeof(left), (uint32_t)tank_min);
  snprintf(body, sizeof(body), "Tank empty in ~%s, %u.%u U", left,
           (unsigned)((s_stats_reservoir_mu + 50) / 1000 % 1000),
           (unsigned)((s_stats_reservoir_mu + 50) % 1000 / 100));
  minimed_alert_popup_push("Tank", body, false);
  s_tank_alerts = fired;
  minimed_settings_set_tank_alerts(fired);
  minimed_sake_log_evt("tank alert");
}

// The unit is a setting of the MiniMed app: when it changed, the reading on show is written
// again in the new one. Checked every minute, so a change shows within that.
static void prv_unit_refresh(void) {
  const bool unit_mgdl = minimed_settings_get_unit_mgdl();
  minimed_sake_sender_send_glucose_unit(unit_mgdl ? GLUCOSE_UNIT_MGDL : GLUCOSE_UNIT_MMOL);
  if (s_reading_mgdl <= 0 || s_last_bg_str[0] < '0' || s_last_bg_str[0] > '9') {
    return; // no number on show ("LO", "HI", "---" or nothing yet)
  }
  char text[sizeof(s_last_bg_str)];
  minimed_glucose_format(text, sizeof(text), s_reading_mgdl, unit_mgdl);
  if (strcmp(text, s_last_bg_str) != 0) {
    memcpy(s_last_bg_str, text, sizeof(s_last_bg_str));
    minimed_sake_sender_send_bg(s_last_bg_str, s_reading_ts);
  }
}

static void prv_reminder_timer(void) {
  const uint32_t now = (uint32_t)pbl_realtime();
  prv_unit_refresh();
  prv_sensor_reminder_notify_if_due(now);
  prv_tank_alert_if_due(now);
#ifdef CONFIG_MINIMED_EXPORT
  prv_export_tick();
#endif
  char pump_status[20];
  if (minimed_status_compose(pump_status, sizeof(pump_status))) {
    const MinimedStatusTimers timers = minimed_status_get_timers();
    if (prv_send_status(pump_status, timers)) {
      minimed_sake_sender_commit();
    }
  }

  if (s_set_reminder.have_reservoir &&
      minimed_settings_feature_enabled(MINIMED_FEATURE_SET_REMINDER) &&
      minimed_set_reminder_evening_due(&s_set_reminder, now)) {
    minimed_alert_popup_push("MiniMed", "Infusion set due", false);
    minimed_set_reminder_mark_notified(&s_set_reminder, now);
    minimed_settings_set_set_reminder(s_set_reminder.set_started_at,
                                      s_set_reminder.last_notification_day);
    minimed_sake_log_evt("set reminder notification");
  }

  prv_backfill_recheck_tick(now);

  minimed_task_timer_start(TimerReminder, REMINDER_CHECK_SECS * 1000);
}

static void prv_status_publish_if_done(uint8_t completed_op) {
  const uint8_t other = (completed_op == PEND_STATUS) ? PEND_TAS : PEND_STATUS;
  if (s_pending & other)
    return;
  const uint32_t now = (uint32_t)pbl_realtime();
  prv_sensor_reminder_notify_if_due(now);
  if (s_idd_st.valid &&
      minimed_set_reminder_observe_reservoir(&s_set_reminder, s_idd_st.reservoir_mu, now)) {
    minimed_settings_set_set_reminder(s_set_reminder.set_started_at, 0);
    minimed_sake_log_evt("set change detected from reservoir increase");
    minimed_inv_reservoir_changed();
  }
  minimed_status_update(&s_idd_st, &s_tas, now);
  DBG(minimed_debug_status(&s_dbg, &s_idd_st, &s_tas, minimed_status_bg_invalid(), now));
  char label[20];
  if (minimed_status_compose(label, sizeof(label))) {
    const MinimedStatusTimers timers = minimed_status_get_timers();
    prv_send_status(label, timers);
    static char s_logged_label[20];
    static MinimedStatusTimers s_logged_timers;
    if (strcmp(label, s_logged_label) != 0 || timers.start != s_logged_timers.start ||
        timers.end != s_logged_timers.end) {
      PBL_LOG_INFO("minimed: status '%s' start=%lu end=%lu now=%lu", label,
                   (unsigned long)timers.start, (unsigned long)timers.end, (unsigned long)now);
      strcpy(s_logged_label, label);
      s_logged_timers = timers;
    }
    char line[32];
    snprintf(line, sizeof(line), "st: %s", label[0] != '\0' ? label : "(normal)");
    minimed_sake_log(line);
    // minimed_status_compose returns true on every status poll once primed (including the common
    // "(normal)" case), so this would otherwise log at INFO on every poll cycle forever.
    PBL_LOG_DBG("minimed: status label '%s' bg_invalid=%d", label,
                (int)minimed_status_bg_invalid());
    if (minimed_status_bg_invalid()) {
      // The pump has no valid glucose right now (warm-up, signal lost, ...): blank the BG
      // immediately, stamped now so the watchface shows a current "---" like the pump does,
      // instead of an old number with a climbing age. The next real reading overwrites it. The
      // trend belongs to that old number, so it goes too.
      minimed_sake_sender_send_bg("---", now);
      minimed_sake_sender_send_trend_arrow(false, TREND_UNKNOWN);
      s_last_bg_str[0] = '\0'; // no valid glucose: alert notifications drop the BG body
    }
  }
  if (minimed_status_take_bg_became_valid()) {
    // Sensor recovered. Fetch a reading now rather than waiting for the pump to set its "new CGM"
    // push bit, which it need not do if the record it is displaying already existed -- that left
    // the watch blank for up to FALLBACK_AFTER_SECS while the pump showed a number.
    minimed_sake_log_evt("BG valid again -> fetch CGM");
    prv_request(PEND_CGM);
  }
  s_idd_st.valid = false;
  s_tas.valid = false;
}

// IDD Status (0x102) is a plain encrypted READ -- the one exchange that completes with its own
// read result rather than via an indication.
static void prv_idd_status_read_done(const MinimedEvent *e) {
  if (s_op != PEND_STATUS)
    return; // late/stale result; a newer op owns the buffers now
  char line[32];
  if (e->status.ok && e->len > 0) {
    uint8_t plain[24];
    uint16_t plain_len = 0;
    if (!minimed_sake_decrypt(e->data, e->len, plain, sizeof(plain), &plain_len)) {
      minimed_sake_log("st decrypt failed");
    } else if (!minimed_status_parse_idd(plain, plain_len, &s_idd_st)) {
      snprintf(line, sizeof(line), "st bad len=%u", plain_len);
      minimed_sake_log(line);
    } else {
      PBL_LOG_DBG("minimed: status t=%02x o=%02x fl=%02x conn=%02x msg=%02x res=%ld mu",
                   s_idd_st.therapy, s_idd_st.operational, s_idd_st.flags, s_idd_st.sensor_conn,
                   s_idd_st.sensor_msg, (long)s_idd_st.reservoir_mu);
      // Kept apart from s_idd_st, which is invalid again while each re-read is in flight.
      s_stats_reservoir_mu = s_idd_st.reservoir_mu;
      if (!s_stats_reservoir_logged) {
        s_stats_reservoir_logged = true;
        PBL_LOG_DBG("minimed: reservoir %ld mu flags=%02x", (long)s_idd_st.reservoir_mu,
                     s_idd_st.flags);
      }
      // A new sensor can start without a sensor flag from the pump, but its message moves.
      if (s_sensor_msg_seen >= 0 && s_idd_st.sensor_msg != s_sensor_msg_seen &&
          HAVE(MinimedChrCgmSessionStart)) {
        s_pending |= PEND_SENSOR_START;
      }
#ifdef CONFIG_MINIMED_DEBUG
      if (s_sensor_msg_seen >= 0 && s_idd_st.sensor_msg != s_sensor_msg_seen) {
        prv_dbg_resweep();
      }
#endif
      s_sensor_msg_seen = s_idd_st.sensor_msg;
    }
  } else {
    prv_log_gatt_err("st read", e->status, false);
  }
  prv_status_publish_if_done(PEND_STATUS);
  prv_op_complete();
}

// Queue work and kick the dispatcher. Callers guard on the characteristics they need (PEND_IOB
// and PEND_RESET require the SRCP), so the dispatcher never has to skip a queued op.
static void prv_request(uint8_t mask) {
  s_pending |= mask;
  if (s_op == 0) {
    minimed_task_timer_start(TimerDispatch, DISPATCH_DELAY_MS);
  }
}

// Encrypt and write an SRCP request (IOB, TAS, Reset Status). False: the op never started.
static bool prv_srcp_write(const uint8_t *plain, uint16_t plain_len, const char *what) {
  uint8_t enc[24]; // SeqCrypt appends a 1-byte counter + 2-byte MAC
  uint16_t enc_len = 0;
  if ((size_t)plain_len + 3 > sizeof(enc) ||
      !minimed_sake_encrypt(plain, plain_len, enc, &enc_len)) {
    char line[32];
    snprintf(line, sizeof(line), "%s encrypt failed", what);
    minimed_sake_log(line);
    return false;
  }
  s_srcp_len = 0;
  MinimedGattStatus status;
  if (!minimed_transport_write(MinimedChrIddSrcp, enc, enc_len, TagSrcpWrite, &status)) {
    prv_log_gatt_err(what, status, true);
    return false;
  }
  return true;
}

// Issue the highest-priority pending exchange. Reads before reset (data lands ASAP; one reset
// then covers a whole indication burst). On a failed issue, complete immediately -- no
// indication will terminate an exchange that never started.
static void prv_dispatch_timer(void) {
  if (s_op != 0)
    return; // in flight; prv_op_complete re-kicks
  MinimedGattStatus status;
  if (s_pending & PEND_CGM) {
    s_pending &= ~PEND_CGM;
    s_op = PEND_CGM;
    s_rec_len = 0; // reassembly reset at issue time, not in a free-running poll
    if (!minimed_transport_write(MinimedChrCgmRacp, RACP_REPORT_LAST_RECORD,
                                 sizeof(RACP_REPORT_LAST_RECORD), TagCgmRacpWrite, &status)) {
      prv_log_gatt_err("RACP", status, true);
      prv_op_complete();
      return;
    }
  } else if (s_pending & PEND_ANNUNC) {
    s_pending &= ~PEND_ANNUNC;
    s_op = PEND_ANNUNC;
    s_hist_len = 0;
    s_backfill_run = s_backfill_wanted;
    s_backfill_wanted = false;
    s_backfill_n = 0;
    s_backfill_ne = 0;
    s_backfill_clock.have_ref = false;
    s_stats_oldest = 0;
    s_stats_full_read = s_backfill_run && !s_stats_full_done;
    if (s_stats_full_read && s_annunc_have && s_carb_hwm_seq > s_annunc_seq) {
      // The pump's history numbers restarted: another pump, so the kept meals are not its own.
      pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
      minimed_stats_carb_discard(&s_stats);
      s_carb_hwm_seq = 0;
      pbl_mutex_unlock(&s_stats_lock);
    }
    // Backfill reads history the pump already showed: suppress notifications like the baseline.
    s_annunc_baseline = !s_annunc_have || s_backfill_run;
    s_annunc_seen = false;
    // IDD RACP is plaintext. Baseline: report last record (33 69 0f) to learn the newest
    // sequence number. Catch-up: report within range (33 5a 0f + min/max u32 LE) from the
    // cursor; the open-ended max is a HW question -- the terminal response will say if the
    // pump insists on a real upper bound.
    uint8_t req[11] = {0x33, 0x69, 0x0F};
    uint16_t req_len = 3;
    if (s_annunc_have) {
      req[1] = 0x5A;
      // Backfill: the fixed span behind the newest known record. Catch-up: everything after it.
      uint32_t lo = s_annunc_seq + 1;
      uint32_t hi = 0xFFFFFFFF;
      if (s_backfill_run) {
        const uint32_t span = s_stats_full_done ? BACKFILL_SEQ_SPAN : BACKFILL_FULL_SPAN;
        lo = (s_annunc_seq > span) ? s_annunc_seq - span : 1;
        hi = s_annunc_seq;
      }
      for (int i = 0; i < 4; i++) {
        req[3 + i] = (uint8_t)(lo >> (8 * i));
        req[7 + i] = (uint8_t)(hi >> (8 * i));
      }
      req_len = 11;
    }
    if (!minimed_transport_write(MinimedChrIddRacp, req, req_len, TagIddRacpWrite, &status)) {
      prv_log_gatt_err("IDD RACP", status, true);
      prv_op_complete();
      return;
    }
#ifdef CONFIG_MINIMED_EXPORT
  } else if (s_pending & PEND_EXPORT) {
    s_pending &= ~PEND_EXPORT;
    uint32_t lo, hi;
    s_export_first_read = minimed_export_want_first(&s_export);
    if (s_export_first_read) {
      // The last window was empty: where does the pump's log start? Report first record, by
      // sequence number (33 66 0f).
      s_op = PEND_EXPORT;
      s_hist_len = 0;
      static const uint8_t first_req[3] = {0x33, 0x66, 0x0F};
      if (!minimed_transport_write(MinimedChrIddRacp, first_req, sizeof(first_req), TagIddRacpWrite,
                                  &status)) {
        prv_log_gatt_err("IDD RACP", status, true);
        prv_op_complete();
        prv_export_read_done(false);
      }
      return;
    }
    if (!minimed_export_next_window(&s_export, s_annunc_seq, &lo, &hi)) {
      if (s_pending != 0) {
        minimed_task_timer_start(TimerDispatch, DISPATCH_DELAY_MS);
      }
      return; // nothing to read after all; the next trigger asks again
    }
    s_op = PEND_EXPORT;
    s_hist_len = 0;
    s_export_hi = hi;
    // IDD RACP: report within range (33 5a 0f + min and max sequence number, u32 LE).
    uint8_t req[11] = {0x33, 0x5A, 0x0F};
    for (int i = 0; i < 4; i++) {
      req[3 + i] = (uint8_t)(lo >> (8 * i));
      req[7 + i] = (uint8_t)(hi >> (8 * i));
    }
    if (!minimed_transport_write(MinimedChrIddRacp, req, sizeof(req), TagIddRacpWrite, &status)) {
      prv_log_gatt_err("IDD RACP", status, true);
      prv_op_complete();
      prv_export_read_done(false);
      return;
    }
#endif
  } else if (s_pending & PEND_IOB) {
    s_pending &= ~PEND_IOB;
    s_op = PEND_IOB;
    if (!prv_srcp_write(SRCP_GET_IOB, sizeof(SRCP_GET_IOB), "IOB")) {
      prv_op_complete();
      return;
    }
  } else if (s_pending & PEND_STATUS) {
    s_pending &= ~PEND_STATUS;
    s_op = PEND_STATUS;
    if (!minimed_transport_read(MinimedChrIddStatus, TagIddStatusRead, &status)) {
      prv_log_gatt_err("st", status, true);
      prv_status_publish_if_done(PEND_STATUS);
      prv_op_complete();
      return;
    }
  } else if (s_pending & PEND_TAS) {
    s_pending &= ~PEND_TAS;
    s_op = PEND_TAS;
    if (!prv_srcp_write(SRCP_GET_TAS, sizeof(SRCP_GET_TAS), "TAS")) {
      prv_status_publish_if_done(PEND_TAS);
      prv_op_complete();
      return;
    }
  } else if (s_pending & PEND_SENSOR_START) {
    s_pending &= ~PEND_SENSOR_START;
    s_op = PEND_SENSOR_START;
    if (!minimed_transport_read(MinimedChrCgmSessionStart, TagSensorStartRead, &status)) {
      prv_log_gatt_err("sensor start", status, true);
      prv_op_complete();
      return;
    }
  } else if (s_pending & PEND_RESET) {
    s_pending &= ~PEND_RESET;
    s_op = PEND_RESET;
    uint8_t plain[sizeof(SRCP_RESET_STATUS) + 6];
    memcpy(plain, SRCP_RESET_STATUS, sizeof(SRCP_RESET_STATUS));
    const uint16_t flags_len =
        minimed_idd_flags_encode(s_reset_flags, plain + sizeof(SRCP_RESET_STATUS));
    s_reset_flags = 0; // an indication landing mid-exchange starts a fresh union
    if (!prv_srcp_write(plain, sizeof(SRCP_RESET_STATUS) + flags_len, "rst")) {
      prv_op_complete();
      return;
    }
  } else {
    return; // nothing pending
  }
  minimed_task_timer_start(TimerOpTimeout, OP_TIMEOUT_SECS * 1000);
}

// A lost terminating indication must not wedge the serialiser (fallback polls dispatch through
// it too, so a wedge would mean "no data", not "stale data"). Drop the exchange and move on.
static void prv_op_timeout_timer(void) {
  char line[32];
  snprintf(line, sizeof(line), "op timeout 0x%02x", s_op);
  minimed_sake_log(line);
  const uint8_t op = s_op;
  s_rec_len = 0;
  s_srcp_len = 0;
  s_hist_len = 0;
  s_op = 0;
  if (op == PEND_ANNUNC && s_backfill_run) {
    prv_backfill_finish(); // keep what arrived; the samples read so far are still good
  }
#ifdef CONFIG_MINIMED_EXPORT
  if (op == PEND_EXPORT) {
    prv_export_read_done(false);
  }
#endif
  if (op == PEND_STATUS || op == PEND_TAS) {
    // The timed-out read stays invalid; publish whatever the pair's other half delivered.
    prv_status_publish_if_done(op);
  }
  if (s_pending != 0) {
    minimed_task_timer_start(TimerDispatch, DISPATCH_DELAY_MS);
  }
  // Whatever the dropped op's partial work set (a backfill's meals and forecast) still goes out.
  minimed_sake_sender_commit();
}

// A write the session answers only on failure: its exchange ends with an indication, which no
// failed write will produce, so skip the exchange now rather than stalling until the op timeout.
static void prv_write_done(const MinimedEvent *e) {
  if (e->status.ok)
    return;
  if (e->tag == TagCgmRacpWrite) {
    prv_log_gatt_err("RACP wr", e->status, false);
    if (s_op == PEND_CGM)
      prv_op_complete();
  } else if (e->tag == TagIddRacpWrite) {
    prv_log_gatt_err("IDD RACP wr", e->status, false);
    if (s_op == PEND_ANNUNC)
      prv_op_complete();
#ifdef CONFIG_MINIMED_EXPORT
    if (s_op == PEND_EXPORT) {
      prv_op_complete();
      prv_export_read_done(false);
    }
#endif
  } else if (e->tag == TagSrcpWrite) {
    prv_log_gatt_err("SRCP wr", e->status, false);
    if (s_op == PEND_TAS)
      prv_status_publish_if_done(PEND_TAS);
    if (s_op == PEND_IOB || s_op == PEND_RESET || s_op == PEND_TAS)
      prv_op_complete();
  }
}

// Everything a full poll reads, gated on the characteristics this connection has.
static uint8_t prv_full_poll_mask(void) {
  return PEND_CGM | (HAVE(MinimedChrIddSrcp) ? (PEND_IOB | PEND_TAS) : 0) |
         (HAVE(MinimedChrIddStatus) ? PEND_STATUS : 0) |
         // Annunciation baseline rides the poll until it succeeds; after that only 0x101
         // annunciation pushes trigger reads.
         (HAVE(MinimedChrIddRacp) && HAVE(MinimedChrIddHistory) && !s_annunc_have ? PEND_ANNUNC
                                                                                  : 0);
}

// ---- Device Information, once per boot ----
// These only change across a pump firmware update or a pump swap, and the pump reconnects often
// enough that a per-session sweep would be log spam.

// v57 hard-faulted twice inside picolibc's %s conversion, with the fault correlating to this
// sweep. Unproven, but the plausible mechanism is stack exhaustion: v57 put 73 bytes of buffers
// in the callback's frame and then called PBL_LOG, which is itself stack-hungry. So the whole
// line is composed into one *static* buffer here and logged with a single %s. The sweep is
// serialised, so one shared buffer is safe.
static char s_devinfo_line[80];

static void prv_devinfo_read_next(void) {
  if (s_devinfo_idx >= DEVINFO_CHR_COUNT) {
    s_devinfo_read = true; // whole sweep done; latch so it stays once per boot
    return;
  }
  const uint8_t idx = s_devinfo_idx;
  MinimedGattStatus status;
  if (!minimed_transport_read(s_devinfo_chrs[idx].chr, TagDevinfoRead, &status)) {
    // Abandon the sweep without latching, so the next session retries from the start.
    PBL_LOG_INFO("minimed: pump %s read rc=0x%04x", s_devinfo_chrs[idx].name, status.code);
    s_devinfo_idx = 0;
  }
}

// Written on the MiniMed task, read by the app under s_stats_lock.
static MinimedPumpInfo s_pump_info;

static void prv_pump_info_set(MinimedChr chr, const uint8_t *data, uint16_t len) {
  char *dst;
  size_t size;
  switch (chr) {
    case MinimedChrDisModel:
      dst = s_pump_info.model, size = sizeof(s_pump_info.model);
      break;
    case MinimedChrDisSerial:
      dst = s_pump_info.serial, size = sizeof(s_pump_info.serial);
      break;
    case MinimedChrDisHardware:
      dst = s_pump_info.hardware, size = sizeof(s_pump_info.hardware);
      break;
    case MinimedChrDisFirmware:
      dst = s_pump_info.firmware, size = sizeof(s_pump_info.firmware);
      break;
    case MinimedChrDisSystemId:
      dst = s_pump_info.system_id, size = sizeof(s_pump_info.system_id);
      break;
    default:
      return;
  }
  const bool hex = chr == MinimedChrDisSystemId;
  while (!hex && len > 0 && data[len - 1] == '\0') {
    len--; // trim a trailing NUL
  }
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  if (len == 0) {
    strcpy(dst, "none");
  } else if (hex) {
    for (size_t i = 0; i < len && 2 * i + 2 < size; i++) {
      snprintf(&dst[2 * i], 3, "%02x", data[i]);
    }
  } else {
    if (len > size - 1) {
      len = size - 1;
    }
    memcpy(dst, data, len);
    dst[len] = '\0';
  }
  pbl_mutex_unlock(&s_stats_lock);
}

void minimed_session_get_pump_info(MinimedPumpInfo *out) {
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  *out = s_pump_info;
  pbl_mutex_unlock(&s_stats_lock);
}

#ifdef CONFIG_MINIMED_DEBUG
void minimed_session_get_debug(MinimedDbgView *out) {
  memset(out, 0, sizeof(*out));
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  out->d = s_dbg;
  out->pump_batt_pct = s_pump_batt_pct == 0xFF ? MINIMED_DBG_UNKNOWN : s_pump_batt_pct;
  out->gst_batt_pct = s_gst_batt_pct == 0xFF ? MINIMED_DBG_UNKNOWN : s_gst_batt_pct;
  out->sensor_start = s_session_start_utc;
  out->sensor_end = minimed_sensor_reminder_expiration(&s_sensor_reminder);
  out->push_mode = s_push_mode;
  out->last_traffic = s_last_pump_traffic;
  pbl_mutex_unlock(&s_stats_lock);
  // The status module keeps its own state; these are single reads of it.
  if (!minimed_status_compose(out->label, sizeof(out->label)))
    out->label[0] = '\0';
  out->sg_below = minimed_status_sg_below();
  out->sg_above = minimed_status_sg_above();
  out->now = (uint32_t)pbl_realtime();
  out->link_alive = minimed_transport_link_alive(&out->mtu);
  unsigned int used = 0, free_bytes = 0, max_free = 0;
  pbl_heap_stats(pbl_malloc_heap(), &used, &free_bytes, &max_free);
  out->heap_free = free_bytes;
  out->heap_max_free = max_free;
}

void minimed_session_debug_dump(MinimedDbgView *view, MinimedDbgLine *lines) {
  minimed_session_get_debug(view);
  PBL_LOG_INFO("minimed: sensor debug dump, now=%lu", (unsigned long)view->now);
  for (int page = 0; page < MinimedDbgPageCount; page++) {
    const int n =
        minimed_debug_page_lines(view, (MinimedDbgPage)page, lines, MINIMED_DBG_MAX_LINES);
    for (int i = 0; i < n; i++) {
      char row[sizeof(lines[i].t) + sizeof(lines[i].v) + 4]; // a log line takes two strings
      snprintf(row, sizeof(row), "%s: %s", lines[i].t, lines[i].v);
      PBL_LOG_INFO("minimed: dbg %s | %s", minimed_debug_page_name((MinimedDbgPage)page), row);
    }
  }
  // Every kept sample, oldest first: the raw current and V counter behind the glucose values
  MinimedDbgLine one;
  for (int i = 0; minimed_debug_sample_row(view, i, &one); i++) {
    char row[sizeof(one.t) + sizeof(one.v) + 4];
    snprintf(row, sizeof(row), "%s: %s", one.t, one.v);
    PBL_LOG_INFO("minimed: dbg sample | %s", row);
  }
}
#endif

static void prv_devinfo_read_done(const MinimedEvent *e) {
  const uint8_t idx = s_devinfo_idx;
  if (idx >= DEVINFO_CHR_COUNT || e->chr != s_devinfo_chrs[idx].chr)
    return;
  s_devinfo_idx = idx + 1; // advance whatever happened: a field the pump won't give is skipped
  if (e->status.ok || e->status.code == 0) {
    prv_pump_info_set(e->chr, e->data, e->status.ok ? e->len : 0);
  }
  if (!e->status.ok || e->len < 1) {
    if (e->status.code != 0) { // code 0: the pump just doesn't have it
      snprintf(s_devinfo_line, sizeof(s_devinfo_line), "%s read err=0x%04x",
               s_devinfo_chrs[idx].name, e->status.code);
      PBL_LOG_INFO("minimed: pump %s", s_devinfo_line);
    }
    prv_devinfo_read_next();
    return;
  }
  int off = snprintf(s_devinfo_line, sizeof(s_devinfo_line), "%s ", s_devinfo_chrs[idx].name);
  if (off >= 0 && (unsigned)off < sizeof(s_devinfo_line)) {
    if (s_devinfo_chrs[idx].hex) {
      for (uint16_t i = 0; i < e->len && (unsigned)off + 3 < sizeof(s_devinfo_line); i++) {
        off += snprintf(&s_devinfo_line[off], 3, "%02x", e->data[i]);
      }
    } else {
      unsigned room = sizeof(s_devinfo_line) - off - 1;
      uint16_t len = e->len > room ? (uint16_t)room : e->len;
      memcpy(&s_devinfo_line[off], e->data, len);
      while (len > 0 && s_devinfo_line[off + len - 1] == '\0')
        len--; // trim a trailing NUL
      s_devinfo_line[off + len] = '\0';
    }
    PBL_LOG_INFO("minimed: pump %s", s_devinfo_line);
  }
  prv_devinfo_read_next();
}

static void prv_devinfo_timer(void) {
  if (s_devinfo_read) {
    return;
  }
  s_devinfo_idx = 0;
  prv_devinfo_read_next();
}

static void prv_gst_battery_read_done(const MinimedEvent *e) {
  if (e->status.ok && e->len >= 1 && e->data[0] <= 100) {
    s_gst_batt_pct = e->data[0];
    PBL_LOG_INFO("minimed: sensor transmitter battery %u pct", (unsigned)e->data[0]);
  } else {
    s_gst_batt_pct = 0xFF;
    PBL_LOG_INFO("minimed: transmitter battery read failed err=0x%04x len=%u", e->status.code,
                 (unsigned)e->len);
  }
}

static void prv_battery_read_done(const MinimedEvent *e) {
  if (e->status.ok && e->len >= 1) {
    s_pump_batt_pct = e->data[0] <= 100 ? e->data[0] : 0xFF;
    PBL_LOG_INFO("minimed: pump battery %u pct", (unsigned)e->data[0]);
  } else if (e->status.code != 0) {
    prv_log_gatt_err("battery read", e->status, false);
  }
  // One read at a time on the link: the transmitter's battery follows the pump's.
  MinimedGattStatus status;
  if (!minimed_transport_read(MinimedChrGstBattery, TagGstBatteryRead, &status)) {
    PBL_LOG_INFO("minimed: transmitter battery read rc=0x%04x", status.code);
  }
}

// Kernel heap watch on a fixed interval, independent of the pump poll (which push mode keeps
// deferring). The OOM crash (kernel heap to ~2.7 KB, 2026-09-09) was only visible after the fact;
// report free/max-free every 30 min so a slow leak shows in the flash log before it kills the
// watch, without flooding the log.
#define HEAP_LOG_INTERVAL_SECS (30 * 60)
// An incoming call needs this much in one block: a 13.6 KB icon after ~3 KB of other allocations.
// Below it the next call reboots the watch. Expected while a call is on screen.
#define HEAP_CALL_MIN_FREE 16800
static void prv_heap_timer(void) {
  unsigned int used = 0, free_bytes = 0, max_free = 0;
  pbl_heap_stats(pbl_malloc_heap(), &used, &free_bytes, &max_free);
  if (max_free < HEAP_CALL_MIN_FREE) {
    PBL_LOG_WRN("minimed: heap free=%u max_free=%u, too little for a call", free_bytes, max_free);
  } else {
    PBL_LOG_INFO("minimed: heap free=%u max_free=%u", free_bytes, max_free);
  }
  minimed_task_timer_start(TimerHeap, HEAP_LOG_INTERVAL_SECS * 1000);
}

static void prv_battery_timer(void) {
  MinimedGattStatus status;
  if (!minimed_transport_read(MinimedChrBattery, TagBatteryRead, &status)) {
    PBL_LOG_INFO("minimed: pump battery read rc=0x%04x", status.code);
  }
  minimed_task_timer_start(TimerBattery, BATTERY_READ_INTERVAL_SECS * 1000);
}

// ---- Sensor-info probe ----

static const char *prv_sensorinfo_step_name(uint8_t step) {
  switch (step) {
    case SI_STEP_RUN_TIME:
      return "sess run";
    case SI_STEP_EXPIRATION:
      return "sensor exp";
    case SI_STEP_IDD_FEATURES:
      return "idd feat";
    case SI_STEP_SESSION_START:
      return "sess start";
#ifdef CONFIG_MINIMED_DEBUG
    case SI_STEP_CGM_STATUS:
      return "cgm status";
    case SI_STEP_MEAS_EXT:
      return "meas ext";
    case SI_STEP_CONN_STATE:
      return "conn state";
    case SI_STEP_CAL_TIME:
      return "cal time";
    case SI_STEP_NEXT_CAL:
      return "next cal";
    case SI_STEP_ALGORITHM:
      return "algorithm";
#endif
    default:
      return "?";
  }
}

// Append hex; returns the new offset. Caller guarantees room.
static size_t prv_append_hex(char *dst, size_t cap, size_t off, const uint8_t *d, uint16_t n) {
  for (uint16_t i = 0; i < n && off + 3 < cap; i++) {
    off += (size_t)snprintf(&dst[off], 3, "%02x", d[i]);
  }
  dst[off] = '\0';
  return off;
}

static void prv_sensorinfo_log_raw(const char *name, const uint8_t *raw, uint16_t n) {
  const size_t off =
      (size_t)snprintf(s_sensorinfo_line, sizeof(s_sensorinfo_line), "sensor: %s raw=", name);
  prv_append_hex(s_sensorinfo_line, sizeof(s_sensorinfo_line), off, raw, n);
  PBL_LOG_INFO("SAKE: %s", s_sensorinfo_line);
}

// Log one probe value: raw hex on one line, then hex of a decrypt attempt on a second line.
// Two short lines, not one: long flash-log records get split. Returns the decrypted payload when
// the characteristic is SAKE-encrypted.
static bool prv_sensorinfo_log_value(const char *name, const uint8_t *raw, uint16_t n,
                                     uint8_t *plain_out, uint16_t *plain_len_out) {
  prv_sensorinfo_log_raw(name, raw, n);
  uint8_t plain[24];
  uint16_t plain_len = 0;
  if (!minimed_sake_decrypt(raw, n, plain, sizeof(plain), &plain_len))
    return false;
  const size_t off =
      (size_t)snprintf(s_sensorinfo_line, sizeof(s_sensorinfo_line), "sensor: %s plain=", name);
  prv_append_hex(s_sensorinfo_line, sizeof(s_sensorinfo_line), off, plain, plain_len);
  PBL_LOG_INFO("SAKE: %s", s_sensorinfo_line);
  if (plain_out != NULL && plain_len_out != NULL && plain_len <= *plain_len_out) {
    memcpy(plain_out, plain, plain_len);
    *plain_len_out = plain_len;
  }
  return true;
}

static void prv_sensor_start_update(const uint8_t *plain, uint16_t len) {
  uint32_t local_start;
  if (!minimed_sensor_reminder_parse_session_start(plain, len, &local_start)) {
    minimed_sake_log("sensor: bad session start");
    return;
  }
  const uint32_t watch_utc = (uint32_t)time_local_to_utc((time_t)local_start);
  int32_t pump_zone = 0;
  const bool have_zone = minimed_sensor_reminder_parse_session_zone(plain, len, &pump_zone);
  const uint32_t session_start = have_zone ? local_start - (uint32_t)pump_zone : watch_utc;
  s_session_start_pump = local_start;
  s_session_start_utc = session_start;
  PBL_LOG_INFO("minimed: session start local=%lu tz=%d dst=%d via=%s utc=%lu watch_utc=%lu "
               "diff=%ld s",
               (unsigned long)local_start, (int)(int8_t)plain[7], (int)plain[8],
               have_zone ? "pump" : "watch", (unsigned long)session_start,
               (unsigned long)watch_utc, (long)((int32_t)(session_start - watch_utc)));
  s_sensor_session_current = true;
  minimed_inv_sensor_session(local_start);
  if (minimed_sensor_reminder_set_session_start(&s_sensor_reminder, session_start)) {
    minimed_settings_set_sensor_reminder(s_sensor_reminder.session_start,
                                         s_sensor_reminder.expiration_minutes,
                                         s_sensor_reminder.alerts);
    minimed_sake_log_evt("sensor session changed");
  }
}

static void prv_sensor_start_read_done(const MinimedEvent *e) {
  if (s_op != PEND_SENSOR_START)
    return; // late/stale result
  if (e->status.ok && e->len > 0) {
    uint8_t plain[24];
    uint16_t plain_len = sizeof(plain);
    if (prv_sensorinfo_log_value("sess start", e->data, e->len, plain, &plain_len)) {
      prv_sensor_start_update(plain, plain_len);
    } else {
      minimed_sake_log("sensor: session start decrypt failed");
    }
  } else {
    prv_log_gatt_err("sensor start read", e->status, false);
  }
  prv_op_complete();
}

// The characteristic a read step asks for. Reads by UUID over the whole handle range.
static MinimedChr prv_sensorinfo_chr(uint8_t step) {
  switch (step) {
    case SI_STEP_IDD_FEATURES:
      return MinimedChrIddFeatures;
#ifdef CONFIG_MINIMED_DEBUG
    case SI_STEP_CGM_STATUS:
      return MinimedChrCgmStatus;
    case SI_STEP_MEAS_EXT:
      return MinimedChrMdtMeasExt;
    case SI_STEP_CONN_STATE:
      return MinimedChrMdtConnState;
    case SI_STEP_CAL_TIME:
      return MinimedChrMdtCalTime;
    case SI_STEP_NEXT_CAL:
      return MinimedChrMdtNextCal;
    case SI_STEP_ALGORITHM:
      return MinimedChrMdtAlgorithm;
#endif
    default:
      return MinimedChrSessionRunTime;
  }
}

#ifdef CONFIG_MINIMED_DEBUG
// Where the bytes of a step go in the debug view; MinimedDbgRawCount for a step it does not keep.
static MinimedDbgRawId prv_sensorinfo_raw_id(uint8_t step) {
  switch (step) {
    case SI_STEP_RUN_TIME:
      return MinimedDbgRawRunTime;
    case SI_STEP_CGM_STATUS:
      return MinimedDbgRawCgmStatus;
    case SI_STEP_MEAS_EXT:
      return MinimedDbgRawMeasExt;
    case SI_STEP_CONN_STATE:
      return MinimedDbgRawConnState;
    case SI_STEP_CAL_TIME:
      return MinimedDbgRawCalTime;
    case SI_STEP_NEXT_CAL:
      return MinimedDbgRawNextCal;
    case SI_STEP_ALGORITHM:
      return MinimedDbgRawAlgorithm;
    default:
      return MinimedDbgRawCount;
  }
}

// Read the sensor characteristics for the debug view again: the sensor state just changed. Not
// while a chain is already running. The reads queue behind whatever the link is doing.
static void prv_dbg_resweep(void) {
  if (s_link_up && s_sensorinfo_done && !s_sensorinfo_active) {
    prv_sensorinfo_read(SI_STEP_CGM_STATUS);
  }
}
#endif

// Chained sweep. Steps 0 and 2 read by UUID over the whole handle range; step 1 is an
// indicate-only characteristic, so it subscribes instead of reading and the value logs from the
// notify handler when the pump pushes it; step 3 reads 0x2AAA by its discovered handle (a SIG
// UUID another service could also expose).
static void prv_sensorinfo_read(uint8_t step) {
  if (step >= SI_STEP_COUNT) {
    s_sensorinfo_done = true;
#ifdef CONFIG_MINIMED_DEBUG
    s_sensorinfo_active = false;
#endif
    PBL_LOG_DBG("minimed: sensor probe done");
    return;
  }
#ifdef CONFIG_MINIMED_DEBUG
  s_sensorinfo_active = true;
#endif
  s_sensorinfo_step = step;
  MinimedGattStatus status;
  bool started;
  if (step == SI_STEP_SESSION_START) {
    if (!HAVE(MinimedChrCgmSessionStart)) {
      minimed_sake_log_evt("sensor: no sess start chr");
      prv_sensorinfo_read(step + 1);
      return;
    }
    started = minimed_transport_read(MinimedChrCgmSessionStart, TagSessionStartRead, &status);
  } else if (step == SI_STEP_EXPIRATION) {
    if (!HAVE(MinimedChrSensorExpiration)) {
      minimed_sake_log_evt("sensor: no sensor exp chr");
      prv_sensorinfo_read(step + 1);
      return;
    }
    started =
        minimed_transport_subscribe(MinimedChrSensorExpiration, true, TagSensorExpSub, &status);
  } else {
    const MinimedChr chr = prv_sensorinfo_chr(step);
    started = minimed_transport_read(chr, TagSensorInfoRead, &status);
  }
  if (!started) {
#ifdef CONFIG_MINIMED_DEBUG
    DBG(minimed_debug_raw(&s_dbg, prv_sensorinfo_raw_id(step), NULL, 0, false, status.code,
                          (uint32_t)pbl_realtime()));
#endif
    snprintf(s_sensorinfo_line, sizeof(s_sensorinfo_line), "sensor: %s rc=0x%04x",
             prv_sensorinfo_step_name(step), status.code);
    minimed_sake_log_evt(s_sensorinfo_line);
    prv_sensorinfo_read(step + 1); // keep sweeping; failure of one step is not fatal
  }
}

static void prv_sensorinfo_done(const MinimedEvent *e) {
  const uint8_t step = s_sensorinfo_step;
  if (e->tag == TagSensorExpSub) {
    if (!e->status.ok) {
      snprintf(s_sensorinfo_line, sizeof(s_sensorinfo_line), "sensor: exp sub err=0x%04x",
               e->status.code);
      minimed_sake_log_evt(s_sensorinfo_line);
    }
    prv_sensorinfo_read(SI_STEP_IDD_FEATURES);
    return;
  }
  if (e->status.ok && e->len >= 1) {
    uint8_t plain[24];
    uint16_t plain_len = sizeof(plain);
    const bool decrypted = prv_sensorinfo_log_value(prv_sensorinfo_step_name(step), e->data, e->len,
                                                    plain, &plain_len);
    if (decrypted && e->tag == TagSessionStartRead) {
      prv_sensor_start_update(plain, plain_len);
    }
#ifdef CONFIG_MINIMED_DEBUG
    // What the pump sent, or what it decrypts to.
    DBG(minimed_debug_raw(&s_dbg, prv_sensorinfo_raw_id(step), decrypted ? plain : e->data,
                          decrypted ? plain_len : e->len, decrypted, 0, (uint32_t)pbl_realtime()));
#endif
  } else {
#ifdef CONFIG_MINIMED_DEBUG
    DBG(minimed_debug_raw(&s_dbg, prv_sensorinfo_raw_id(step), NULL, 0, false,
                          e->status.code ? e->status.code : MINIMED_DBG_ABSENT,
                          (uint32_t)pbl_realtime()));
#endif
    snprintf(s_sensorinfo_line, sizeof(s_sensorinfo_line), "sensor: %s err=0x%04x len=%u",
             prv_sensorinfo_step_name(step), e->status.code, e->len);
    PBL_LOG_INFO("SAKE: %s", s_sensorinfo_line);
    if (e->tag == TagSessionStartRead) {
      prv_sensorinfo_read(SI_STEP_SESSION_START + 1); // the sweep goes on without it
      return;
    }
  }
  prv_sensorinfo_read(step + 1);
}

static void prv_sensorinfo_timer(void) {
  if (s_sensorinfo_done)
    return;
  PBL_LOG_DBG("minimed: sensor probe start");
  prv_sensorinfo_read(SI_STEP_RUN_TIME);
}

static void prv_poll_timer(void) {
  if (s_push_mode)
    minimed_sake_log("fallback poll");
  // Layer 4 diagnostic: does the stack still believe the pump link is connected? Runs on the same
  // cadence as the poll. If the pump has gone silent but the link is still there (and MTU is
  // sane), the silence is the pump not pushing, not a dropped link. If it is gone, the stack
  // knows even though no disconnect event has arrived yet.
  {
    uint16_t mtu = 0;
    char line[48];
    if (minimed_transport_link_alive(&mtu)) {
      snprintf(line, sizeof(line), "lnk mtu=%u", (unsigned)mtu);
    } else {
      snprintf(line, sizeof(line), "lnk GONE");
    }
    minimed_sake_log(line);
  }
  prv_request(prv_full_poll_mask());
  const uint32_t secs = s_push_mode ? FALLBACK_AFTER_SECS : POLL_INTERVAL_SECS;
  minimed_task_timer_start(TimerPoll, secs * 1000);
}

// ---- Connection setup: subscriptions, then polling ----

// Begin the continuous CGM poll. IOB rides each poll only if the IDD SRCP char is usable; a
// missing/failed IDD discovery leaves BG working, just without IOB.
static void prv_start_polling(void) {
  minimed_sake_log(HAVE(MinimedChrIddSrcp) ? "polling BG + IOB" : "polling BG only");
  prv_request(prv_full_poll_mask());
  minimed_task_timer_start(TimerPoll, POLL_INTERVAL_SECS * 1000);
  minimed_task_timer_start(TimerBattery, BATTERY_FIRST_READ_DELAY_SECS * 1000);
  minimed_task_timer_start(TimerDevinfo, DEVINFO_READ_DELAY_SECS * 1000);
  minimed_task_timer_start(TimerSensorInfo, SENSORINFO_READ_DELAY_SECS * 1000);
  // Push subscription, deliberately LAST and deliberately fire-and-forget. Everything that
  // matters (BG, IOB) is already polling by this point, so a failure here -- or no indication
  // ever arriving -- just leaves the 60 s poll running; push mode only engages on the first
  // actual indication (see the 0x101 branch of prv_handle_notify).
  if (HAVE(MinimedChrIddStatusChanged)) {
    MinimedGattStatus status;
    minimed_transport_subscribe(MinimedChrIddStatusChanged, true, TagNone, &status);
    if (status.code != 0) {
      char line[32];
      snprintf(line, sizeof(line), "0x101 sub rc=%d", (int)status.code);
      minimed_sake_log(line);
    }
    PBL_LOG_DBG("minimed: subscribed IDD Status Changed (0x101): rc=%d", (int)status.code);
  } else {
    PBL_LOG_INFO("minimed: no IDD Status Changed (0x101) characteristic found");
  }
}

// Annunciation subscriptions (IDD RACP indicate, then History Data notify), chained before
// polling starts. Any failure drops both -- no alerts, BG/IOB/status unaffected.
static void prv_annunc_give_up(const char *what, uint16_t code) {
  char line[32];
  snprintf(line, sizeof(line), "%s 0x%04x", what, code);
  minimed_sake_log(line);
  s_have[MinimedChrIddRacp] = false;
  s_have[MinimedChrIddHistory] = false;
  prv_start_polling();
}

static void prv_sub_annunc(void) {
  if (!HAVE(MinimedChrIddRacp) || !HAVE(MinimedChrIddHistory)) {
    s_have[MinimedChrIddRacp] = false;
    s_have[MinimedChrIddHistory] = false;
    minimed_sake_log("no IDD RACP/hist chr");
    prv_start_polling();
    return;
  }
  MinimedGattStatus status;
  if (!minimed_transport_subscribe(MinimedChrIddRacp, true, TagSubIddRacp, &status)) {
    prv_annunc_give_up("IDD RACP sub rc", status.code);
  }
}

// The IDD part of the setup, once the CGM characteristics are subscribed.
static void prv_setup_idd(void) {
  if (!HAVE(MinimedChrIddSrcp)) {
    minimed_sake_log("no IDD SRCP chr");
    prv_sub_annunc(); // BG still works without IOB
    return;
  }
  MinimedGattStatus status;
  if (!minimed_transport_subscribe(MinimedChrIddSrcp, true, TagSubSrcp, &status)) {
    char line[32];
    snprintf(line, sizeof(line), "SRCP sub rc=0x%04x", status.code);
    minimed_sake_log(line);
    s_have[MinimedChrIddSrcp] = false;
    prv_sub_annunc();
  }
}

// One step of the setup chain finished. Each step is chained off the previous one's response, so
// e.g. notifications are effective before the first RACP write that would produce them.
static void prv_setup_done(const MinimedEvent *e) {
  char line[40];
  MinimedGattStatus status;
  switch (e->tag) {
    case TagCgmFeatureRead: {
      if (!e->status.ok) {
        snprintf(line, sizeof(line), "feat read err=0x%04x", e->status.code);
        minimed_sake_log(line);
        return;
      }
      DBG(minimed_debug_raw(&s_dbg, MinimedDbgRawCgmFeature, e->data, e->len, false, 0,
                            (uint32_t)pbl_realtime()));
      snprintf(line, sizeof(line), "CGM feat %u:%02x %02x", e->len, e->len > 0 ? e->data[0] : 0,
               e->len > 1 ? e->data[1] : 0);
      PBL_LOG_DBG("minimed: %s", line);
      if (!HAVE(MinimedChrCgmMeasurement) || !HAVE(MinimedChrCgmRacp)) {
        minimed_sake_log("missing meas/RACP chr");
        return;
      }
      if (!minimed_transport_subscribe(MinimedChrCgmMeasurement, false, TagSubMeasurement,
                                       &status)) {
        snprintf(line, sizeof(line), "meas sub rc=0x%04x", status.code);
        minimed_sake_log(line);
      }
      return;
    }
    case TagSubMeasurement:
      if (!e->status.ok) {
        snprintf(line, sizeof(line), "meas sub err=0x%04x", e->status.code);
        minimed_sake_log(line);
        return;
      }
      if (!minimed_transport_subscribe(MinimedChrCgmRacp, true, TagSubCgmRacp, &status)) {
        snprintf(line, sizeof(line), "RACP sub rc=0x%04x", status.code);
        minimed_sake_log(line);
      }
      return;
    case TagSubCgmRacp:
      if (!e->status.ok) {
        snprintf(line, sizeof(line), "RACP sub err=0x%04x", e->status.code);
        minimed_sake_log(line);
        return;
      }
      prv_setup_idd();
      return;
    case TagSubSrcp:
      if (!e->status.ok) {
        snprintf(line, sizeof(line), "SRCP sub err=0x%04x", e->status.code);
        minimed_sake_log(line);
        s_have[MinimedChrIddSrcp] = false; // give up on IOB, keep BG
      }
      prv_sub_annunc();
      return;
    case TagSubIddRacp:
      if (!e->status.ok) {
        prv_annunc_give_up("IDD RACP sub err", e->status.code);
        return;
      }
      if (!minimed_transport_subscribe(MinimedChrIddHistory, false, TagSubHistory, &status)) {
        prv_annunc_give_up("hist sub rc", status.code);
      }
      return;
    case TagSubHistory:
      if (!e->status.ok) {
        prv_annunc_give_up("hist sub err", e->status.code);
        return;
      }
      prv_start_polling();
      return;
    default:
      return;
  }
}

// Discovery finished: note what this pump exposes, then start the setup chain with the CGM
// Feature read.
static void prv_discovered(void) {
  for (unsigned i = 0; i < MinimedChrCount; i++) {
    s_have[i] = minimed_transport_has((MinimedChr)i);
  }
  char line[40];
  snprintf(line, sizeof(line), "chrs: m=%d f=%d r=%d ss=%d i=%d", HAVE(MinimedChrCgmMeasurement),
           HAVE(MinimedChrCgmFeature), HAVE(MinimedChrCgmRacp), HAVE(MinimedChrCgmSessionStart),
           HAVE(MinimedChrIddSrcp));
  PBL_LOG_DBG("minimed: %s", line);
  if (!HAVE(MinimedChrCgmFeature)) {
    minimed_sake_log("no CGM feature chr!");
    return;
  }
  MinimedGattStatus status;
  if (!minimed_transport_read(MinimedChrCgmFeature, TagCgmFeatureRead, &status)) {
    snprintf(line, sizeof(line), "feat read rc=0x%04x", status.code);
    minimed_sake_log(line);
  }
}

// ---- Link lifecycle ----

static void prv_link_up(void) {
  s_sensor_session_current = false;
  s_stats_reservoir_logged = false;
  minimed_task_timer_stop(TimerPoll);
  minimed_task_timer_stop(TimerDispatch);
  minimed_task_timer_stop(TimerOpTimeout);
  s_link_up = true;
  s_last_pump_traffic = (uint32_t)pbl_realtime(); // fresh baseline; pump just connected
  minimed_task_timer_start(TimerWatchdog, 60 * 1000);
  minimed_task_timer_start(TimerHeap, HEAP_LOG_INTERVAL_SECS * 1000);
  memset(s_have, 0, sizeof(s_have)); // re-discovered per connection; a stale one could alias
  s_sensorinfo_done = false;
  s_backfill_wait_logged = false;
#ifdef CONFIG_MINIMED_DEBUG
  s_sensorinfo_active = false;
#endif
  s_rec_len = 0;
  s_srcp_len = 0;
  s_hist_len = 0;
  // Annunciations re-baseline per connection: alarms raised while disconnected are dropped by
  // design (the pump alarms audibly; the watch mirrors alarms it is connected for). The
  // notified-ids ring deliberately survives, so a re-logged pre-reconnect alarm can't re-buzz.
  s_annunc_have = false;
  s_annunc_seq = 0;
  s_annunc_baseline = false;
  s_annunc_seen = false;
  s_backfill_done = false;
  s_backfill_wanted = false;
  s_backfill_run = false;
  s_last_refill_ts = 0;
  s_backfill_clock.have_ref = false;
  s_backfill_n = 0;
  s_backfill_ne = 0;
  s_pump_clock_known = false; // re-read per connection, like everything else here
  s_pump_clock_requested = false;
  s_pump_clock_failed = false;
  s_refill_after_clock = false;
  minimed_forecast_unprime(); // primed again by this connection's backfill
  s_basal_iob_ready = false;
  s_hist_edge = 0;
  s_pending = 0;
  s_op = 0;
#ifdef CONFIG_MINIMED_EXPORT
  s_export_stale = false;
  prv_export_state_publish(); // the pump's head is unknown again
#endif
  s_reset_flags = 0;
  s_push_mode = false; // a reconnect re-subscribes and must re-prove push
  s_idd_st.valid = false;
  s_tas.valid = false;
  // minimed_status.c state deliberately survives the reconnect (a suspend count-up keeps
  // counting through a pump dropout); only the per-cycle parse structs reset here.
  // s_last_offset/s_have_offset deliberately survive a reconnect: the pump's Time Offset is
  // monotonic within a sensor session, so keeping it means the first read after a brief dropout is
  // recognised as the reading we already have, rather than being re-timestamped and re-plotted. A
  // new sensor session restarts the offset, which reads as a new value anyway.
  // A beat after the handshake, so discovery doesn't start inside the SAKE-port write exchange
  // that completed it.
  minimed_task_timer_start(TimerKickoff, 250);
}

static void prv_link_down(void) {
  s_link_up = false;
  s_sensor_session_current = false;
  s_stats_reservoir_logged = false;
  for (unsigned t = 0; t < TimerCount; t++) {
    if (t != TimerReminder) {
      minimed_task_timer_stop(t);
    }
  }
}

static void prv_timer(uint8_t timer) {
  if (timer == TimerReminder) {
    prv_reminder_timer();
    return;
  }
  if (!s_link_up)
    return; // a timer that fired just before the link went down
  switch (timer) {
    case TimerKickoff:
      minimed_sake_log("discovering pump svcs...");
      minimed_transport_discover();
      break;
    case TimerPoll:
      prv_poll_timer();
      break;
    case TimerWatchdog:
      prv_wd_timer();
      break;
    case TimerDispatch:
      prv_dispatch_timer();
      break;
    case TimerOpTimeout:
      prv_op_timeout_timer();
      break;
    case TimerBattery:
      prv_battery_timer();
      break;
    case TimerHeap:
      prv_heap_timer();
      break;
    case TimerDevinfo:
      prv_devinfo_timer();
      break;
    case TimerSensorInfo:
      prv_sensorinfo_timer();
      break;
    default:
      break;
  }
}

static void prv_gatt_done(const MinimedEvent *e) {
  switch (e->tag) {
    case TagCgmRacpWrite:
    case TagIddRacpWrite:
    case TagSrcpWrite:
      prv_write_done(e);
      break;
    case TagIddStatusRead:
      prv_idd_status_read_done(e);
      break;
    case TagDevinfoRead:
      prv_devinfo_read_done(e);
      break;
    case TagBatteryRead:
      prv_battery_read_done(e);
      break;
    case TagGstBatteryRead:
      prv_gst_battery_read_done(e);
      break;
    case TagSensorInfoRead:
    case TagSensorExpSub:
    case TagSessionStartRead:
      prv_sensorinfo_done(e);
      break;
    case TagSensorStartRead:
      prv_sensor_start_read_done(e);
      break;
    case TagPumpClockRead:
      prv_pump_clock_read_done(e);
      break;
    default:
      prv_setup_done(e);
      break;
  }
}

void minimed_session_init(void) {
#ifdef CONFIG_MINIMED_DEBUG
  minimed_debug_init(&s_dbg);
#endif
  minimed_settings_init();
  minimed_forecast_init();
  minimed_inv_load();
#ifdef CONFIG_MINIMED_SMILEY
  minimed_days_store_load(&s_days, &s_popup_at);
#endif
  MinimedStatsCarbSnap carb_snap;
  uint32_t carb_hwm;
  if (minimed_carb_store_load(&carb_snap, &carb_hwm) &&
      minimed_stats_carb_import(&s_stats, (uint32_t)pbl_realtime(), &carb_snap)) {
    s_carb_hwm_seq = carb_hwm;
  }
  uint32_t set_started_at, last_notification_day;
  minimed_settings_get_set_reminder(&set_started_at, &last_notification_day);
  minimed_set_reminder_init(&s_set_reminder, set_started_at, last_notification_day);
  uint32_t sensor_start;
  uint16_t sensor_duration;
  uint8_t sensor_alerts;
  minimed_settings_get_sensor_reminder(&sensor_start, &sensor_duration, &sensor_alerts);
  minimed_sensor_reminder_init(&s_sensor_reminder, sensor_start, sensor_duration, sensor_alerts);
  s_tank_alerts = minimed_settings_get_tank_alerts();
}

void minimed_session_task_started(void) {
  minimed_task_timer_start(TimerReminder, REMINDER_CHECK_SECS * 1000);
}

void minimed_session_handle_event(const MinimedEvent *e) {
  switch ((MinimedEventType)e->type) {
    case MinimedEventLinkUp:
      prv_link_up();
      return;
    case MinimedEventLinkDown:
      prv_link_down();
      return;
    case MinimedEventTimer:
      prv_timer(e->tag);
      return;
#ifdef CONFIG_MINIMED_EXPORT
    case MinimedEventExportCursor:
      if (e->len == 4) {
        prv_export_cursor((uint32_t)e->data[0] | ((uint32_t)e->data[1] << 8) |
                          ((uint32_t)e->data[2] << 16) | ((uint32_t)e->data[3] << 24));
      }
      return;
#endif
    default:
      break;
  }
  if (!s_link_up)
    return; // a result from a link that is already gone
  switch ((MinimedEventType)e->type) {
    case MinimedEventDiscovered:
      prv_discovered();
      break;
    case MinimedEventNotify:
      prv_handle_notify((MinimedChr)e->chr, e->data, e->len, e->truncated);
      break;
    case MinimedEventGattDone:
      prv_gatt_done(e);
      break;
    default:
      break;
  }
}

void minimed_session_export_cursor(uint32_t server_last_seq) {
#ifdef CONFIG_MINIMED_EXPORT
  MinimedEvent e = {.type = MinimedEventExportCursor, .len = 4};
  for (int i = 0; i < 4; i++) {
    e.data[i] = (uint8_t)(server_last_seq >> (8 * i));
  }
  minimed_task_post(&e);
#else
  (void)server_last_seq;
#endif
}

void minimed_session_get_stats(MinimedStatsView *out) {
  const uint32_t now = (uint32_t)pbl_realtime();
  memset(out, 0, sizeof(*out));
  pbl_mutex_lock(&s_stats_lock, PBL_FOREVER);
  minimed_stats_summary(&s_stats, now, &out->day);
  const int32_t tank_min = s_stats_reservoir_mu != INT32_MIN && s_stats_reservoir_mu >= 0
                               ? minimed_stats_tank_minutes(&s_stats, now, s_stats_reservoir_mu)
                               : MINIMED_STATS_TANK_UNKNOWN;
  pbl_mutex_unlock(&s_stats_lock);
  out->pump_batt_pct = s_pump_batt_pct;
  out->gst_batt_pct = s_gst_batt_pct;
  out->sensor_left_min = MINIMED_STATS_UNKNOWN_MIN;
  out->set_age_min = MINIMED_STATS_UNKNOWN_MIN;
  out->reservoir_mu = MINIMED_STATS_UNKNOWN_MIN;
  out->tank_min = MINIMED_STATS_UNKNOWN_MIN;
  out->server_sync_age_s = MINIMED_STATS_UNKNOWN_AGE;
  const uint32_t first_due = minimed_sake_get_pred_first_due();
  out->pred_first_min = first_due > now ? (int32_t)((first_due - now + 59) / 60) : 0;
#ifdef CONFIG_MINIMED_EXPORT
  const uint32_t answered = s_export_answer_utc;
  if (answered != 0) {
    out->server_sync_age_s = now > answered ? now - answered : 0;
  }
#endif

  const uint32_t expiry = minimed_sensor_reminder_expiration(&s_sensor_reminder);
  if (expiry != 0) {
    out->sensor_left_min = expiry > now ? (int32_t)((expiry - now) / 60) : 0;
  }
#ifdef CONFIG_MINIMED_SMILEY
  out->sensor_used_pct = MINIMED_GAUGE_UNKNOWN;
  out->set_used_pct = MINIMED_GAUGE_UNKNOWN;
  out->tank_used_pct = MINIMED_GAUGE_UNKNOWN;
  if (expiry != 0) {
    const int32_t total_min = s_sensor_reminder.expiration_minutes;
    out->sensor_used_pct = minimed_gauge_pct(total_min - out->sensor_left_min, total_min);
  }
#endif
  if (s_set_reminder.set_started_at != 0 && now >= s_set_reminder.set_started_at) {
    out->set_age_min = (int32_t)((now - s_set_reminder.set_started_at) / 60);
#ifdef CONFIG_MINIMED_SMILEY
    out->set_used_pct = minimed_gauge_pct(out->set_age_min, MINIMED_SET_LIFE_MIN);
#endif
  }
  if (s_stats_reservoir_mu != INT32_MIN && s_stats_reservoir_mu >= 0) {
    out->reservoir_mu = s_stats_reservoir_mu;
    out->tank_min = tank_min;
#ifdef CONFIG_MINIMED_SMILEY
    out->tank_used_pct = minimed_gauge_tank_pct(s_stats_reservoir_mu);
#endif
  }
}
