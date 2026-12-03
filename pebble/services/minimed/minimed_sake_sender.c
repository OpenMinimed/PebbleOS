/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_sake_sender.h"

#include "applib/app_message/app_message_internal.h"
#include "comm/bt_lock.h"
#include <pbl/kernel/time.h>
#include "kernel/event_loop.h"
#include "minimed_glucose_announce.h"
#include "minimed_graph.h"
#include "minimed_export.h"
#include "minimed_session.h"
#include <pbl/pp/protocol.h>
#include <pbl/pp/send.h>
#include <pbl/pp/transport.h>
#include "pbl/util/size.h"
#include <pbl/kernel/mutex.h>
#include "pbl/util/uuid.h"
#include "pebble_glucose_protocol.h"
#include "popups/minimed_sake_ui.h"
#include "process_management/app_install_manager.h"
#include "process_management/app_manager.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <pbl/logging/logging.h>
#include <pbl/util/byteorder.h>

#include <applib/dict.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

// Who we send to, and what they asked for -- both learned from the watchface's capability
// announcement rather than hardcoded, so any watchface implementing the Pebble Glucose Protocol
// works. Zeroed = nobody has announced yet, and we send nothing.
static Uuid s_target_uuid;
static bool s_have_target;
static uint32_t s_caps;
static uint8_t s_graph_hours;

// One-entry negative cache: a watchface we claimed (see prv_get_uuid) that turned out not to
// speak our protocol. One entry is enough -- there is one foreground app at a time -- and it
// costs that watchface exactly one swallowed-then-NACKed message before we get out of its way.
static Uuid s_not_glucose_uuid;
static bool s_have_not_glucose;

// An installed or upgraded app may be a fixed version of a rejected watchface under the same UUID,
// so any install clears the cache. A foreign watchface then costs one more NACK.
static void prv_app_installed_cb(const AppInstallId install_id, void *data) {
  s_have_not_glucose = false;
}

static const AppInstallCallback s_app_install_callbacks[NUM_INSTALL_EVENT_TYPES] = {
  [APP_AVAILABLE] = prv_app_installed_cb,
  [APP_UPGRADED] = prv_app_installed_cb,
};
static struct AppInstallCallbackNode s_app_install_node = {.callbacks = s_app_install_callbacks};
static bool s_app_install_registered;

// Returned by prv_get_uuid when we do NOT want to claim the foreground app. It must be a *valid*
// UUID that cannot match: prv_get_app_session treats a session with an invalid UUID as a
// catch-all fallback (session.c prv_find_session_by_app_uuid_comparator), which would capture
// traffic meant for the phone. All-zeros is never compared against, because that function bails
// out before the walk when the foreground app's own UUID is system/invalid.
static const Uuid s_no_claim_uuid = UUID_SYSTEM;

#define BG_STR_MAX     8 // watchface buffer is 16; bridge sends "N.N"/"NN.N"/"---"
#define IOB_STR_MAX    8 // "N.N"/"NN.N" IU
#define STATUS_STR_MAX 20

// Enough for any capability announcement: 3 tuples of at most 7 + 4 bytes plus the count byte.
// Sized with slack so a future key or two still parses rather than being read as a foreign app.
#define ANNOUNCE_DICT_MAX 64

// Largest dictionary we serialize. The graph blob dominates; the rest is every other key with a
// 7-byte Tuple header each: the strings, timestamps and small values come to about 200 bytes, the
// meal and fingerstick lists to 56 each. Sized with room to spare -- an undersized buffer is a
// silent "wf dict fail", not a crash, but it would also mean no data reaches the watchface at all.
#define WF_DICT_MAX (MINIMED_GRAPH_BLOB_MAX + 384)

// All state below is only touched on KernelMain (every entry point marshals there), except the
// string/timestamp pair which is written before the marshal -- see minimed_sake_sender_send_bg.
static struct pbl_pp_session *s_session;
static uint8_t s_txn;
static char s_bg_str[BG_STR_MAX];
static uint32_t s_bg_timestamp;
static char s_iob_str[IOB_STR_MAX];
static char s_iob_total_str[IOB_STR_MAX];
static char s_status_str[STATUS_STR_MAX]; // "" = normal (watchface hides the band)
static uint32_t s_status_start;
static uint32_t s_status_end;
static uint8_t
    s_pump_link_state; // PUMP_LINK_OFFLINE is the correct default until the pump connects
static bool s_pred_valid;
static uint16_t s_pred_mgdl;
static bool s_meal_valid;
static uint16_t s_meal_grams;
static uint32_t s_meal_timestamp;
static bool s_trend_valid;    // false = no trend field in the last reading; omit the key
static uint8_t s_trend_arrow; // one of the TREND_* constants; only meaningful if s_trend_valid
static bool s_hypo_valid;     // false = not in the falling-low regime the hypo model was fit for
static uint8_t s_hypo_pct;    // treat-or-wait score, 0-100; only meaningful if s_hypo_valid
static uint8_t s_hypo_p_low;  // P(nadir < 70), 0-100; the watchface's displayed confidence number
static uint8_t s_export_state; // EXPORT_STATE_*, for the watchface's sync icon
static uint8_t s_glucose_unit; // GLUCOSE_UNIT_*

// Every meal still inside the graph window, not just the newest -- KEY_MEAL_LIST. Kept sorted
// oldest-first by timestamp so eviction (dropping the globally oldest once full) and picking the
// legacy single-meal fields (the newest entry) don't depend on call order between a live meal and
// a backfill replaying the same window in whatever order the pump's event log gave it.
#define MINIMED_MEAL_LIST_MAX 8
static uint32_t s_meal_list_ts[MINIMED_MEAL_LIST_MAX];
static uint16_t s_meal_list_g[MINIMED_MEAL_LIST_MAX];
static uint8_t s_meal_list_count;

// Fingerstick BGs still inside the graph window -- KEY_BG_ENTRY_LIST. Same ordering and eviction
// as the meal list.
#define MINIMED_BG_ENTRY_LIST_MAX 8
static uint32_t s_bg_entry_ts[MINIMED_BG_ENTRY_LIST_MAX];
static uint16_t s_bg_entry_mgdl[MINIMED_BG_ENTRY_LIST_MAX];
static uint8_t s_bg_entry_count;

// The meal and fingerstick lists are written by the MiniMed task and read by the push on
// KernelMain, which preempts it: an insert is a memmove plus two stores, so an unlocked read can
// see a doubled or half-written entry. Leaf lock, held for a few stores only.
static PBL_MUTEX_DEFINE(s_list_lock);

// An entry seen live is stamped on arrival and replayed by the next backfill on the pump's clock,
// a little earlier: the same value this close together is the same entry.
#define LIST_SAME_SECS (5 * 60)

static MinimedGraph s_graph;

// True when a graph point was added since the last push. Serializing the graph on every push
// (BG/IOB/status) allocates a fresh ~100 B blob in KernelMain each time; under 0x101 bursts that
// accumulates faster than the watchface drains and was a contributor to the OOM crash (kernel heap
// draining to ~2.7 KB, 2026-09-09). Only re-serialize the graph when it changed, or on a full BG
// push (which the watchface treats as a fresh-data event and expects a graph with).
static bool s_graph_dirty;
static bool s_bg_dirty; // a new BG reading arrived since the last graph serialize

// True when any pushable state changed since the last frame went out. Setters only store state and
// mark this; one commit per unit of pump work schedules the push, so a frame is never built from
// half-updated state (the bug that had the CGM op's trend setter push the previous BG string).
static bool s_dirty;

// Push throttle: coalesce pushes that arrive within a short window into one. The pump's 0x101
// bursts can fire several reads per second, each calling send_bg/send_iob/send_status, each
// scheduling a push. If the watchface is busy (or not foreground) the injected frames sit in its
// app-inbox, which is a fixed 2048 B buffer in KernelMain -- under a burst it accumulates faster
// than the watchface drains and was a contributor to the OOM crash (kernel heap to ~2.7 KB,
// 2026-09-09). Pushes within 150 ms of the previous one are dropped; the next one carries the
// latest values, so nothing is lost, only coalesced.
#define PUSH_COALESCE_MS 150
static uint32_t s_last_push_ticks;

// The one outbound frame: [struct pbl_pp_header][AppMessagePush ... dictionary]. Static rather
// than two nested stack buffers -- with the graph blob that pair came to ~500 B of KernelMain
// stack. Every writer runs on KernelMain, so there is no concurrent use to guard against.
static uint8_t
    s_frame[sizeof(struct pbl_pp_header) + offsetof(AppMessagePush, dictionary) + WF_DICT_MAX];
#define FRAME_PAYLOAD (s_frame + sizeof(struct pbl_pp_header))

// -- Outbound (watchface -> us): drain the send queue, detect the "ready" ping -----------------

// bt_lock held (called by the send queue when the watchface's outbox has data). The watchface
// sends a ready ping (a CMD_PUSH with protocol version + capabilities) on launch and on
// (believed) reconnect; replying with an ACK makes its outbox succeed, and we follow up with the
// latest BG. Its ACKs of OUR pushes also land here and must be ignored, or we'd loop forever.
//
// `uuid` and the dictionary come straight from the frame, so the sender identifies itself: no
// need to re-ask app_manager which app is in the foreground.
static void prv_handle_watchface_push(uint8_t txn, const Uuid *uuid, const uint8_t *dict,
                                      uint16_t dict_len, bool truncated);

static void prv_send_next(struct pbl_pp_session *session) {
  if (!s_session || session != s_session) {
    return;
  }
  size_t remaining = pbl_pp_session_send_queue_length(s_session);
  while (remaining >= sizeof(struct pbl_pp_header)) {
    struct pbl_pp_header hdr;
    pbl_pp_session_send_queue_copy(s_session, 0, sizeof(hdr), (uint8_t *)&hdr);
    const uint16_t payload_len = pbl_be16_to_cpu(hdr.length);
    const uint16_t endpoint = pbl_be16_to_cpu(hdr.endpoint_id);
    const size_t frame_len = sizeof(hdr) + payload_len;
    if (remaining < frame_len) {
      break; // partial frame; wait for the rest
    }
    if (endpoint == APP_MESSAGE_ENDPOINT_ID && payload_len >= sizeof(AppMessageHeader)) {
      AppMessageHeader msg;
      pbl_pp_session_send_queue_copy(s_session, sizeof(hdr), sizeof(msg), (uint8_t *)&msg);
      if (msg.command == CMD_PUSH && payload_len >= offsetof(AppMessagePush, dictionary)) {
        // Copy out the UUID + as much of the dictionary as an announcement could possibly be.
        // A longer message is not one (ours is 3 tuples, ~28 B), but say so rather than letting
        // the parse fail on our own truncation -- see prv_handle_watchface_push.
        Uuid uuid;
        pbl_pp_session_send_queue_copy(s_session, sizeof(hdr) + offsetof(AppMessagePush, uuid),
                                     sizeof(uuid), (uint8_t *)&uuid);
        const uint16_t dict_len = (uint16_t)(payload_len - offsetof(AppMessagePush, dictionary));
        uint8_t dict[ANNOUNCE_DICT_MAX];
        const bool truncated = dict_len > sizeof(dict);
        const uint16_t copy_len = truncated ? sizeof(dict) : dict_len;
        pbl_pp_session_send_queue_copy(s_session, sizeof(hdr) + offsetof(AppMessagePush, dictionary),
                                     copy_len, dict);
        prv_handle_watchface_push(msg.transaction_id, &uuid, dict, copy_len, truncated);
      }
      // CMD_ACK/CMD_NACK (responses to our pushes): swallow silently.
    }
    pbl_pp_session_send_queue_consume(s_session, frame_len);
    remaining -= frame_len;
  }
}

static void prv_reset(struct pbl_pp_session *session) {
}

static void prv_set_responsiveness(struct pbl_pp_session *session, enum pbl_bt_consumer consumer,
                                              enum pbl_bt_response_time_state state,
                                              uint16_t max_period_secs,
                                              pbl_bt_responsiveness_granted_cb_t granted_handler) {
  if (granted_handler) {
    launcher_task_add_callback((void (*)(void *))granted_handler, NULL);
  }
}

// Which app this loopback speaks for. prv_get_app_session matches sessions against the foreground
// app's UUID, so whatever we return here decides whose outbound AppMessages reach us. Without a
// match the watchface's launch/reconnect ready ping falls back to the phone's Hybrid session --
// the ping never arrives, we never ACK + resend, and the watchface stays stale until the next
// poll happens to land while it is foreground.
//
// We claim the foreground app's own UUID, so ANY watchface's ping reaches us rather than only one
// hardcoded UUID. Two limits keep that from stealing traffic that isn't ours:
//   - watchfaces only. Settings and ordinary watchapps (ProcessTypeApp) are left alone entirely,
//     which is most of what could have been intercepted.
//   - the negative cache. A watchface that turns out not to speak our protocol is dropped after
//     one message (see prv_handle_watchface_push).
// Claiming has to come first: there is no way to receive the announcement that identifies a
// watchface without already being the session its messages route to.
static const Uuid *prv_claimed_uuid(void) {
  const PebbleProcessMd *md = app_manager_get_current_app_md();
  if (!md || md->process_type != ProcessTypeWatchface) {
    return &s_no_claim_uuid;
  }
  if (s_have_not_glucose && uuid_equal(&md->uuid, &s_not_glucose_uuid)) {
    return &s_no_claim_uuid;
  }
  return &md->uuid;
}

// Never any app's UUID: the session is picked by minimed_sake_sender_get_session(), not by the
// fallback rules of pbl_pp_session_get_app().
static const Uuid s_loopback_uuid = {0x4d, 0x69, 0x6e, 0x69, 0x4d, 0x65, 0x64, 0x4c,
                                     0x6f, 0x6f, 0x70, 0x62, 0x61, 0x63, 0x6b, 0x01};

static const struct pbl_pp_transport s_loopback_transport = {
  .name = "MiniMed",
  .priority = 0U,
  .shared = true,
  .send_next = prv_send_next,
  .reset = prv_reset,
  .set_responsiveness = prv_set_responsiveness,
};

struct pbl_pp_session *minimed_sake_sender_get_session(void) {
  // Only while the foreground watchface is one we claim (see prv_claimed_uuid).
  if (!s_session || uuid_equal(prv_claimed_uuid(), &s_no_claim_uuid)) {
    return NULL;
  }
  return s_session;
}

// -- Inbound injection (us -> watchface) --------------------------------------------------------

// KernelMain only. The caller has already built the payload at FRAME_PAYLOAD; stamp the header in
// front of it and inject through the same inbound router the phone uses, so the watchface receives
// a completely normal AppMessage.
static void prv_inject(uint16_t payload_len) {
  if (payload_len > sizeof(s_frame) - sizeof(struct pbl_pp_header)) {
    return;
  }
  struct pbl_pp_header *hdr = (struct pbl_pp_header *)s_frame;
  hdr->length = pbl_cpu_to_be16(payload_len);
  hdr->endpoint_id = pbl_cpu_to_be16(APP_MESSAGE_ENDPOINT_ID);

  bt_lock();
  if (s_session) {
    pbl_pp_session_receive(s_session, s_frame, sizeof(*hdr) + payload_len);
  }
  bt_unlock();
}

// KernelMain only. Push the stored data to the target watchface. Delivery silently no-ops when
// that watchface isn't the foreground app (inbox missing or UUID mismatch -> clean drop), so
// there is no foreground check here.
//
// Every push carries every announced field, not just the one that changed. The protocol allows
// sending only what is new, but this transport is a memcpy rather than a radio, so re-sending the
// whole frame costs nothing and keeps the watchface correct after a relaunch.
// A list blob for KEY_MEAL_LIST / KEY_BG_ENTRY_LIST: [count u8][(timestamp u32 LE)(value u16 LE)].
static DictionaryResult prv_write_list(DictionaryIterator *iter, uint32_t key, const uint32_t *ts,
                                       const uint16_t *value, uint8_t count) {
  static_assert(MINIMED_BG_ENTRY_LIST_MAX <= MINIMED_MEAL_LIST_MAX);
  uint8_t blob[1 + MINIMED_MEAL_LIST_MAX * 6];
  blob[0] = count;
  for (uint8_t i = 0; i < count; i++) {
    uint8_t *p = blob + 1 + i * 6;
    p[0] = (uint8_t)ts[i];
    p[1] = (uint8_t)(ts[i] >> 8);
    p[2] = (uint8_t)(ts[i] >> 16);
    p[3] = (uint8_t)(ts[i] >> 24);
    p[4] = (uint8_t)value[i];
    p[5] = (uint8_t)(value[i] >> 8);
  }
  return dict_write_data(iter, key, blob, 1 + count * 6);
}

static void prv_push_bg_cb(void *unused) {
  // Coalesce bursts (see PUSH_COALESCE_MS). The injected frame would otherwise pile up in the
  // watchface's app-inbox when the watchface is busy or not foreground.
  const uint32_t now = (uint32_t)pbl_uptime_ticks();
  if (s_last_push_ticks != 0 && (now - s_last_push_ticks) < PUSH_COALESCE_MS) {
    PBL_LOG_DBG("wf push: dropped, within coalesce window");
    return;
  }
  s_last_push_ticks = now;

  if (!s_session) {
    PBL_LOG_DBG("wf push: dropped, no session");
    return;
  }
  s_dirty = false;

  // BG/IOB/status/graph have nothing to say until the first real reading arrives. Pump-connected
  // is different: false (offline) is itself a real, correct value before that, so it must not
  // wait behind this gate.
  const bool have_bg = (s_bg_str[0] != '\0');

  // Before anyone has announced, send everything to the foreground watchface. Waiting for an
  // announcement is the protocol-correct behaviour but loses the first one in practice: the
  // watchface announces at launch and on the app-connection event, and a boot that starts in
  // NORMAL has already done both by the time the mode toggle creates this session -- so the ping
  // routes to the phone and is never repeated (HW, v67, 2026-09-08). A watchface that does not
  // speak the protocol just ignores keys it doesn't know; this stops for good the moment any
  // watchface announces, after which we are exact.
  Uuid target;
  uint32_t caps;
  uint32_t graph_window_secs;
  bool send_graph;
  if (s_have_target) {
    target = s_target_uuid;
    caps = s_caps;
    graph_window_secs = (uint32_t)s_graph_hours * 60 * 60;
    send_graph = (s_graph_hours > 0); // GRAPH_HOURS == 0 is how a watchface declines the graph
  } else {
    const Uuid *fg = prv_claimed_uuid();
    if (uuid_equal(fg, &s_no_claim_uuid)) {
      PBL_LOG_DBG("wf push: dropped, foreground is not a glucose watchface");
      return; // not a watchface, or one we already know isn't ours
    }
    target = *fg;
    // Everything we can currently supply.
    caps = CAP_BG | CAP_IOB | CAP_STATUS | CAP_PUMP_CONNECTED | CAP_TREND_ARROW | CAP_MEAL |
           CAP_PREDICTION | CAP_IOB_TOTAL | CAP_HYPO | CAP_MEAL_LIST | CAP_PUMP_LINK_STATE |
           CAP_BG_ENTRIES;
    graph_window_secs = MINIMED_GRAPH_MAX_HOURS * 60 * 60;
    send_graph = true;
  }

  AppMessagePush *push = (AppMessagePush *)FRAME_PAYLOAD;
  *push = (AppMessagePush){
    .header = {.command = CMD_PUSH, .transaction_id = s_txn++},
    .uuid = target,
  };

  uint8_t graph[MINIMED_GRAPH_BLOB_MAX];
  // Only re-serialize the graph when it changed since the last push, or on a BG push (the
  // watchface keys a fresh graph off a new BG). This avoids a KernelMain allocation on every
  // IOB/status-only push, which under bursts was draining the heap.
  bool graph_present = false;
  uint16_t graph_len = 0;
  if (have_bg && send_graph && (s_graph_dirty || ((caps & CAP_BG) && s_bg_dirty))) {
    graph_len = minimed_graph_serialize(&s_graph, graph_window_secs, graph);
    s_graph_dirty = false;
    s_bg_dirty = false;
    graph_present = true;
  }

  // Written key by key rather than from a Tuplet array: Tuplet's value union has const members,
  // so a conditionally-filled array can't be assigned into.
  DictionaryIterator iter;
  DictionaryResult res = dict_write_begin(&iter, (uint8_t *)&push->dictionary, WF_DICT_MAX);
  uint8_t n = 0;

  // Only the announced fields (or, pre-announcement, everything). A field a watchface did not ask
  // for is one it cannot render, and its key number may well mean something else there. BG/IOB/
  // status/graph additionally wait for have_bg -- there is nothing real to say there yet.
  if (have_bg && (caps & CAP_BG)) {
    res |= dict_write_uint32(&iter, KEY_BG_TIMESTAMP, s_bg_timestamp);
    res |= dict_write_cstring(&iter, KEY_BG_STRING, s_bg_str);
    n += 2;
  }
  if (have_bg && (caps & CAP_IOB)) {
    // Empty until the first IOB read; the watchface blanks the field.
    res |= dict_write_cstring(&iter, KEY_IOB_STRING, s_iob_str);
    n++;
  }
  if (have_bg && (caps & CAP_STATUS)) {
    res |= dict_write_cstring(&iter, KEY_STATUS_STRING, s_status_str); // "" = normal, band hidden
    n++;
    if (s_status_start != 0) {
      res |= dict_write_uint32(&iter, KEY_STATUS_START, s_status_start);
      n++;
    }
    if (s_status_end != 0) {
      res |= dict_write_uint32(&iter, KEY_STATUS_END, s_status_end);
      n++;
    }
  }
  // Neither is gated on have_bg: offline is a real value from boot, not a placeholder waiting on
  // the pump's first reading.
  if (caps & CAP_PUMP_CONNECTED) {
    res |= dict_write_uint8(&iter, KEY_PUMP_CONNECTED, s_pump_link_state != PUMP_LINK_OFFLINE);
    n++;
  }
  if (caps & CAP_PUMP_LINK_STATE) {
    res |= dict_write_uint8(&iter, KEY_PUMP_LINK_STATE, s_pump_link_state);
    n++;
  }
  if (have_bg && (caps & CAP_TREND_ARROW) && s_trend_valid) {
    // Omitted (not sent as TREND_UNKNOWN) when the pump didn't supply one -- see
    // minimed_sake_sender_send_trend_arrow.
    res |= dict_write_uint8(&iter, KEY_TREND_ARROW, s_trend_arrow);
    n++;
  }
  if (have_bg && s_iob_total_str[0] != '\0' && (caps & CAP_IOB_TOTAL)) {
    res |= dict_write_cstring(&iter, KEY_IOB_TOTAL_STRING, s_iob_total_str);
    n++;
  }
  if (have_bg && s_pred_valid && (caps & CAP_PREDICTION)) {
    res |= dict_write_uint16(&iter, KEY_PREDICTED_BG, s_pred_mgdl);
    n++;
  }
  if (caps & CAP_GLUCOSE_UNIT) {
    res |= dict_write_uint8(&iter, KEY_GLUCOSE_UNIT, s_glucose_unit);
    n++;
  }
  // Like the link state, a real value from boot: not gated on have_bg.
  if (caps & CAP_HISTORY_EXPORT) {
    res |= dict_write_uint8(&iter, KEY_EXPORT_STATE, s_export_state);
    n++;
  }
  if (have_bg && s_hypo_valid && (caps & CAP_HYPO)) {
    res |= dict_write_uint8(&iter, KEY_HYPO_TREAT_PCT, s_hypo_pct);
    res |= dict_write_uint8(&iter, KEY_HYPO_P_LOW_PCT, s_hypo_p_low);
    n += 2;
  }
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  if (s_meal_valid && (caps & CAP_MEAL)) {
    // Legacy single-meal fields: the newest entry in the list, for a watchface that predates
    // CAP_MEAL_LIST.
    res |= dict_write_uint16(&iter, KEY_MEAL_CARBS, s_meal_grams);
    res |= dict_write_uint32(&iter, KEY_MEAL_TIMESTAMP, s_meal_timestamp);
    n += 2;
  }
  if (s_meal_list_count > 0 && (caps & CAP_MEAL_LIST)) {
    res |= prv_write_list(&iter, KEY_MEAL_LIST, s_meal_list_ts, s_meal_list_g, s_meal_list_count);
    n++;
  }
  if (s_bg_entry_count > 0 && (caps & CAP_BG_ENTRIES)) {
    res |=
        prv_write_list(&iter, KEY_BG_ENTRY_LIST, s_bg_entry_ts, s_bg_entry_mgdl, s_bg_entry_count);
    n++;
  }
  pbl_mutex_unlock(&s_list_lock);
  // Omit the graph key entirely until there is a point to plot -- a zero-length byte array would
  // tell the watchface that "count=0" is a real, parseable graph.
  if (graph_present && graph_len > 0) {
    res |= dict_write_data(&iter, KEY_GRAPH_DATA, graph, graph_len);
    n++;
  }
  if (n == 0) {
    PBL_LOG_DBG("wf push: dropped, nothing to send");
    return; // a watchface that announced nothing we can currently supply
  }
  if (res != DICT_OK) {
    minimed_sake_log_evt("wf dict fail");
    return;
  }
  // Injection cannot report a drop (no inbox, wrong foreground app), so log whether the
  // target is in the foreground to tell a delivered push from a discarded one.
  const PebbleProcessMd *fg = app_manager_get_current_app_md();
  PBL_LOG_DBG("wf push: sent n=%u bg=%u fg_match=%d", (unsigned)n, (unsigned)have_bg,
              (int)(fg && uuid_equal(&fg->uuid, &target)));
  prv_inject(offsetof(AppMessagePush, dictionary) + dict_write_end(&iter));
}

// KernelMain only. ACK the watchface's ready ping (txn in ctx), then answer it with the data it
// asked for.
static void prv_ack_and_resend_cb(void *ctx) {
  AppMessageAck *ack = (AppMessageAck *)FRAME_PAYLOAD;
  *ack = (AppMessageAck){
    .header = {.command = CMD_ACK, .transaction_id = (uint8_t)(uintptr_t)ctx},
  };
  prv_inject(sizeof(*ack));
  PBL_LOG_DBG("minimed: wf ready ping");
  s_last_push_ticks = 0; // a resend request: do not let the coalesce swallow it
  s_bg_dirty = true;     // and send the graph again with the rest
  prv_push_bg_cb(NULL);
}

// KernelMain only. ACK a message that only carried the history server's answer, so the watchface
// outbox succeeds. Nothing is resent: the watchface already has the state it showed.
static void prv_ack_cb(void *ctx) {
  AppMessageAck *ack = (AppMessageAck *)FRAME_PAYLOAD;
  *ack = (AppMessageAck){
    .header = {.command = CMD_ACK, .transaction_id = (uint8_t)(uintptr_t)ctx},
  };
  prv_inject(sizeof(*ack));
}

#ifdef CONFIG_MINIMED_EXPORT
// The batch waits here for KernelMain. One batch is in flight at most, and the session sends the
// next one only after the server answered, so a second copy never overwrites an unsent one in
// normal use; a resend of the same batch writes the same bytes.
static uint8_t s_export_blob[MINIMED_EXPORT_BATCH_MAX];
static uint16_t s_export_len;
// Its own transaction numbers, high up, and never the one the watchface used last or will use next,
// so the phone's ACK for a batch cannot pass for one the watchface is waiting for. The watchface
// only sees an unknown ACK and drops it.
static uint8_t s_export_txn;
static uint8_t s_wf_txn; // the transaction number of the watchface's latest message

// KernelMain only. The batch does not go to the watchface: the watchface cannot send to the
// phone side while the loopback holds its session. It goes to the phone itself, as an AppMessage
// of the watchface's UUID, which the Pebble app hands to the watchface's JavaScript. With no phone
// there is no system session and nothing is sent; the session sends the batch again later.
static void prv_export_cb(void *unused) {
  if (!s_have_target || !(s_caps & CAP_HISTORY_EXPORT)) {
    return;
  }
  struct pbl_pp_session *phone = pbl_pp_session_get_system();
  if (phone == NULL) {
    PBL_LOG_DBG("export: no phone session");
    return;
  }
  static uint8_t s_msg[offsetof(AppMessagePush, dictionary) + MINIMED_EXPORT_BATCH_MAX + 16];
  AppMessagePush *push = (AppMessagePush *)s_msg;
  uint8_t txn;
  do {
    txn = (uint8_t)(0x80 | (s_export_txn++ & 0x7F));
  } while (txn == s_wf_txn || txn == (uint8_t)(s_wf_txn + 1));
  *push = (AppMessagePush){
    .header = {.command = CMD_PUSH, .transaction_id = txn},
    .uuid = s_target_uuid,
  };
  DictionaryIterator iter;
  DictionaryResult res = dict_write_begin(&iter, (uint8_t *)&push->dictionary,
                                          sizeof(s_msg) - offsetof(AppMessagePush, dictionary));
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  res |= dict_write_data(&iter, KEY_EXPORT_BATCH, s_export_blob, s_export_len);
  pbl_mutex_unlock(&s_list_lock);
  if (res != DICT_OK) {
    minimed_sake_log_evt("export dict fail");
    return;
  }
  const size_t len = offsetof(AppMessagePush, dictionary) + dict_write_end(&iter);
  const int rc = pbl_pp_send(phone, APP_MESSAGE_ENDPOINT_ID, s_msg, len, 0);
  PBL_LOG_DBG("export: batch len=%u rc=%d", (unsigned)s_export_len, rc);
}
#endif

bool minimed_sake_sender_send_export(const uint8_t *batch, uint16_t len) {
#ifdef CONFIG_MINIMED_EXPORT
  if (!s_have_target || !(s_caps & CAP_HISTORY_EXPORT) || len == 0 ||
      len > sizeof(s_export_blob)) {
    return false;
  }
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  memcpy(s_export_blob, batch, len);
  s_export_len = len;
  pbl_mutex_unlock(&s_list_lock);
  launcher_task_add_callback(prv_export_cb, NULL);
  return true;
#else
  return false;
#endif
}

// KernelMain only. NACK a message that was not an announcement, so the app sees its send fail
// rather than the message vanishing. By now prv_get_uuid has stopped claiming this watchface, so
// its retry routes wherever it was meant to go.
static void prv_nack_cb(void *ctx) {
  AppMessageAck *nack = (AppMessageAck *)FRAME_PAYLOAD;
  *nack = (AppMessageAck){
    .header = {.command = CMD_NACK, .transaction_id = (uint8_t)(uintptr_t)ctx},
  };
  prv_inject(sizeof(*nack));
  minimed_sake_log_evt("not a glucose wf");
}

static void prv_handle_watchface_push(uint8_t txn, const Uuid *uuid, const uint8_t *dict,
                                      uint16_t dict_len, bool truncated) {
  MinimedGlucoseAnnounce announce;
  if (truncated || !minimed_glucose_parse_announce(dict, dict_len, &announce)) {
    // Not one of ours; fail the send. Blacklist it so prv_get_uuid stops claiming it -- but not
    // when we truncated the read, since that is us failing to look rather than the watchface
    // failing to announce, and a permanent blacklist is too harsh a price for our own buffer.
    if (!truncated) {
      s_not_glucose_uuid = *uuid;
      s_have_not_glucose = true;
    }
    launcher_task_add_callback(prv_nack_cb, (void *)(uintptr_t)txn);
    return;
  }
  // Confirmed. Everything we send from here on is addressed and shaped by this announcement.
#ifdef CONFIG_MINIMED_EXPORT
  s_wf_txn = txn;
#endif
  s_target_uuid = *uuid;
  s_have_target = true;
  if (announce.caps != s_caps || announce.graph_hours != s_graph_hours) {
    PBL_LOG_INFO("minimed: announce caps 0x%lx -> 0x%lx, graph_hours %u -> %u",
                 (unsigned long)s_caps, (unsigned long)announce.caps, (unsigned)s_graph_hours,
                 (unsigned)announce.graph_hours);
  }
  s_caps = announce.caps;
  s_graph_hours = announce.graph_hours;
  // Only clear the cache for THIS watchface. Clearing it unconditionally would re-probe (and
  // re-NACK) a known non-match every time you switched back from the glucose watchface, since
  // returning to a watchface relaunches it and re-announces.
  if (s_have_not_glucose && uuid_equal(uuid, &s_not_glucose_uuid)) {
    s_have_not_glucose = false;
  }
  if (announce.has_export_cursor) {
    // The server's answer: not a launch, so no state is sent again.
    minimed_session_export_cursor(announce.export_cursor);
    launcher_task_add_callback(prv_ack_cb, (void *)(uintptr_t)txn);
    return;
  }
  launcher_task_add_callback(prv_ack_and_resend_cb, (void *)(uintptr_t)txn);
}

// -- Session lifecycle --------------------------------------------------------------------------

// KernelMain only. ctx != NULL -> open (DUAL mode), NULL -> close (NORMAL mode).
// NOTE: we deliberately do NOT emit PEBBLE_BT_CONNECTION_EVENT here (tried in v19). The watchface's
// system "not connected" banner is a separate problem, tackled after pairing works; faking a
// connection at DUAL entry is also a discovery confound we want out of the way.
static void prv_set_mode_cb(void *ctx) {
  const bool open = (ctx != NULL);
  if (open && !s_app_install_registered) {
    app_install_register_callback(&s_app_install_node);
    s_app_install_registered = true;
  }
  bt_lock();
  if (open && !s_session) {
    // PBL_PP_DESTINATION_APP (not Hybrid): opening a system session closes the existing one, which
    // would evict the real phone session. In DUAL mode both must coexist.
    s_session = pbl_pp_session_open(&s_loopback_transport, PBL_PP_DESTINATION_APP,
                                    &s_loopback_uuid);
    if (s_session) {
      pbl_pp_session_set_capabilities(s_session, PBL_PP_CAP_APP_MESSAGE_8K);
    }
    minimed_sake_log_evt(s_session ? "wf sender up" : "wf sender FAIL");
  } else if (!open && s_session) {
    pbl_pp_session_close(s_session);
    s_session = NULL;
  }
  bt_unlock();
}

// -- Public API ---------------------------------------------------------------------------------

void minimed_sake_sender_send_bg(const char *bg_str, uint32_t timestamp) {
  // Written on the BT host task, consumed on KernelMain. A torn read would garble one displayed
  // value for one 60s poll cycle -- tolerable, matching the MiniMed pump link's lock-free logging
  // approach.
  if (s_bg_timestamp == timestamp && strncmp(s_bg_str, bg_str, sizeof(s_bg_str) - 1) == 0) {
    return; // the same reading again: nothing for the watchface to redraw
  }
  strncpy(s_bg_str, bg_str, sizeof(s_bg_str) - 1);
  s_bg_str[sizeof(s_bg_str) - 1] = '\0';
  s_bg_timestamp = timestamp;
  s_bg_dirty = true;
  s_dirty = true;
}

void minimed_sake_sender_add_graph_point(uint32_t timestamp, int32_t mgdl) {
  // Runs on the BT host task; read on KernelMain during the push. Same lock-free discipline as the
  // BG string -- the worst case is one frame drawn from a half-updated array.
  minimed_graph_add(&s_graph, timestamp, mgdl);
  s_graph_dirty = true;
  s_dirty = true;
}

// Staging for a backfill: filled on the BT host task, consumed on KernelMain so the sorted inserts
// never run concurrently with a serialize. One backfill happens per connection, so a second call
// racing the first is not a case worth a lock.
static uint32_t s_backfill_ts[MINIMED_BACKFILL_MAX_POINTS];
static int16_t s_backfill_mgdl[MINIMED_BACKFILL_MAX_POINTS];
static uint8_t s_backfill_count;

static void prv_backfill_cb(void *unused) {
  for (uint8_t i = 0; i < s_backfill_count; i++) {
    minimed_graph_insert_past(&s_graph, s_backfill_ts[i], s_backfill_mgdl[i]);
  }
  s_backfill_count = 0;
  s_graph_dirty = true;
  s_dirty = true;
  minimed_sake_sender_commit();
}

void minimed_sake_sender_backfill_graph(const uint32_t *timestamps, const int16_t *mgdl,
                                        uint8_t count) {
  if (count > MINIMED_BACKFILL_MAX_POINTS) {
    count = MINIMED_BACKFILL_MAX_POINTS;
  }
  memcpy(s_backfill_ts, timestamps, count * sizeof(timestamps[0]));
  memcpy(s_backfill_mgdl, mgdl, count * sizeof(mgdl[0]));
  s_backfill_count = count;
  launcher_task_add_callback(prv_backfill_cb, NULL);
}

void minimed_sake_sender_send_iob(const char *iob_str) {
  // Same lock-free discipline as send_bg. Deliberately does NOT touch s_bg_timestamp: an IOB
  // update must not make a stale BG look fresh (the watchface keys staleness off the BG timestamp).
  if (strncmp(s_iob_str, iob_str, sizeof(s_iob_str) - 1) == 0) {
    return;
  }
  strncpy(s_iob_str, iob_str, sizeof(s_iob_str) - 1);
  s_iob_str[sizeof(s_iob_str) - 1] = '\0';
  s_dirty = true;
}

void minimed_sake_sender_send_status(const char *status_str, uint32_t start, uint32_t end) {
  // Same lock-free discipline as send_iob; likewise leaves s_bg_timestamp alone.
  if (s_status_start == start && s_status_end == end &&
      strncmp(s_status_str, status_str, sizeof(s_status_str) - 1) == 0) {
    return;
  }
  strncpy(s_status_str, status_str, sizeof(s_status_str) - 1);
  s_status_str[sizeof(s_status_str) - 1] = '\0';
  s_status_start = start;
  s_status_end = end;
  s_dirty = true;
}

void minimed_sake_sender_set_mode(bool open) {
  launcher_task_add_callback(prv_set_mode_cb, open ? (void *)1 : NULL);
}

void minimed_sake_sender_commit(void) {
  // One frame for the state accumulated since the last push. Call once per unit of work -- an op
  // completion, a pump-link transition -- never from inside a setter.
  if (!s_dirty) {
    return;
  }
  launcher_task_add_callback(prv_push_bg_cb, NULL);
}

void minimed_sake_sender_send_pump_link_state(uint8_t state) {
  // Same lock-free discipline as send_bg/send_iob/send_status: written here (BT host task or
  // KernelMain, depending on caller), read on KernelMain during the push.
  if (s_pump_link_state == state) {
    return;
  }
  s_pump_link_state = state;
  s_dirty = true;
}

void minimed_sake_sender_send_total_iob(const char *iob_str) {
  // Same lock-free discipline as send_iob.
  if (strncmp(s_iob_total_str, iob_str, sizeof(s_iob_total_str) - 1) == 0) {
    return;
  }
  strncpy(s_iob_total_str, iob_str, sizeof(s_iob_total_str) - 1);
  s_iob_total_str[sizeof(s_iob_total_str) - 1] = '\0';
  s_dirty = true;
}

void minimed_sake_sender_send_prediction(bool valid, int32_t mgdl) {
  // Same lock-free discipline as the other setters.
  const bool pred_valid = valid && mgdl > 0;
  const uint16_t pred_mgdl = (uint16_t)(mgdl > 0 ? (mgdl > 1000 ? 1000 : mgdl) : 0);
  if (s_pred_valid == pred_valid && s_pred_mgdl == pred_mgdl) {
    return;
  }
  s_pred_valid = pred_valid;
  s_pred_mgdl = pred_mgdl;
  s_dirty = true;
}

// Insert into a list kept sorted oldest-first. The same value within LIST_SAME_SECS of an entry is
// that entry again (a backfill replaying what the watch already has) and leaves the list as it is.
// Once full the globally oldest entry is dropped for the new one -- the caller has already filtered
// to the graph window, so anything that falls off is the least relevant entry, not necessarily the
// last one added. False if the list is unchanged.
static bool prv_list_insert(uint32_t *ts, uint16_t *value, uint8_t *count, uint8_t max,
                            uint32_t timestamp, uint16_t v) {
  uint8_t at = *count;
  for (uint8_t i = 0; i < *count; i++) {
    const uint32_t gap = ts[i] > timestamp ? ts[i] - timestamp : timestamp - ts[i];
    if (value[i] == v && gap <= LIST_SAME_SECS) {
      return false;
    }
    if (at == *count && ts[i] > timestamp) {
      at = i;
    }
  }
  if (*count == max) {
    if (at == 0) {
      return false; // older than everything already kept
    }
    memmove(&ts[0], &ts[1], (at - 1) * sizeof(ts[0]));
    memmove(&value[0], &value[1], (at - 1) * sizeof(value[0]));
    at--;
  } else {
    memmove(&ts[at + 1], &ts[at], (*count - at) * sizeof(ts[0]));
    memmove(&value[at + 1], &value[at], (*count - at) * sizeof(value[0]));
    (*count)++;
  }
  ts[at] = timestamp;
  value[at] = v;
  return true;
}

// The meal list as one line, oldest first: grams and minutes ago. Lock held.
static void prv_meal_list_log(const char *why, uint16_t grams, uint32_t timestamp) {
  char list[96];
  size_t n = 0;
  const uint32_t now = (uint32_t)pbl_realtime();
  list[0] = '\0';
  for (uint8_t i = 0; i < s_meal_list_count && n + 14 < sizeof(list); i++) {
    const long ago = now > s_meal_list_ts[i] ? (long)((now - s_meal_list_ts[i]) / 60) : 0;
    n += (size_t)snprintf(list + n, sizeof(list) - n, "%s%ug/-%ldm", i ? " " : "",
                          (unsigned)s_meal_list_g[i], ago);
  }
  const long ago = now > timestamp ? (long)((now - timestamp) / 60) : 0;
  PBL_LOG_INFO("minimed: meals %s %ug/-%ldm -> %u: %s", why, (unsigned)grams, ago,
               (unsigned)s_meal_list_count, list);
}

// Legacy single-meal fields: the newest entry, i.e. the tail of the sorted list. Lock held.
static void prv_meal_legacy_update(void) {
  s_meal_valid = s_meal_list_count > 0;
  if (s_meal_valid) {
    s_meal_grams = s_meal_list_g[s_meal_list_count - 1];
    s_meal_timestamp = s_meal_list_ts[s_meal_list_count - 1];
  }
}

void minimed_sake_sender_send_meal(uint16_t grams, uint32_t timestamp) {
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  if (prv_list_insert(s_meal_list_ts, s_meal_list_g, &s_meal_list_count, MINIMED_MEAL_LIST_MAX,
                      timestamp, grams)) {
    prv_meal_legacy_update();
    prv_meal_list_log("added", grams, timestamp);
    s_dirty = true;
  } else {
    prv_meal_list_log("ignored", grams, timestamp); // a duplicate, or older than the eight kept
  }
  pbl_mutex_unlock(&s_list_lock);
}

// Drop the entries in [from_ts, to_ts] from a list, keeping it sorted.
static bool prv_list_remove_range(uint32_t *ts, uint16_t *value, uint8_t *count, uint32_t from_ts,
                                  uint32_t to_ts) {
  uint8_t kept = 0;
  for (uint8_t i = 0; i < *count; i++) {
    if (ts[i] >= from_ts && ts[i] <= to_ts) {
      continue;
    }
    ts[kept] = ts[i];
    value[kept] = value[i];
    kept++;
  }
  const bool changed = kept != *count;
  *count = kept;
  return changed;
}

void minimed_sake_sender_forget_entries(uint32_t from_ts, uint32_t to_ts) {
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  const bool meals = prv_list_remove_range(s_meal_list_ts, s_meal_list_g, &s_meal_list_count,
                                           from_ts, to_ts);
  const bool bgs = prv_list_remove_range(s_bg_entry_ts, s_bg_entry_mgdl, &s_bg_entry_count,
                                         from_ts, to_ts);
  if (meals) {
    prv_meal_legacy_update();
    prv_meal_list_log("forgot", 0, from_ts);
  }
  if (meals || bgs) {
    s_dirty = true;
  }
  pbl_mutex_unlock(&s_list_lock);
}

void minimed_sake_sender_send_bg_entry(uint16_t mgdl, uint32_t timestamp) {
  pbl_mutex_lock(&s_list_lock, PBL_FOREVER);
  if (prv_list_insert(s_bg_entry_ts, s_bg_entry_mgdl, &s_bg_entry_count, MINIMED_BG_ENTRY_LIST_MAX,
                      timestamp, mgdl)) {
    s_dirty = true;
  }
  pbl_mutex_unlock(&s_list_lock);
}

void minimed_sake_sender_send_hypo(bool valid, uint8_t treat_pct, uint8_t p_low_pct) {
  // Same lock-free discipline as the other setters.
  const uint8_t pct = valid ? treat_pct : 0;
  const uint8_t p_low = valid ? p_low_pct : 0;
  if (s_hypo_valid == valid && s_hypo_pct == pct && s_hypo_p_low == p_low) {
    return;
  }
  s_hypo_valid = valid;
  s_hypo_pct = pct;
  s_hypo_p_low = p_low;
  s_dirty = true;
}

void minimed_sake_sender_send_export_state(uint8_t state) {
  // Same lock-free discipline as the other setters.
  if (s_export_state == state) {
    return;
  }
  s_export_state = state;
  s_dirty = true;
}

void minimed_sake_sender_send_glucose_unit(uint8_t unit) {
  if (s_glucose_unit == unit) {
    return;
  }
  s_glucose_unit = unit;
  s_dirty = true;
}

bool minimed_sake_sender_export_host_in_front(void) {
  if (!s_have_target || !(s_caps & CAP_HISTORY_EXPORT)) {
    return true;
  }
  const PebbleProcessMd *fg = app_manager_get_current_app_md();
  return fg && uuid_equal(&fg->uuid, &s_target_uuid);
}

void minimed_sake_sender_send_trend_arrow(bool valid, uint8_t trend) {
  // Same lock-free discipline as send_bg/send_iob/send_status.
  if (s_trend_valid == valid && s_trend_arrow == trend) {
    return;
  }
  s_trend_valid = valid;
  s_trend_arrow = trend;
  s_dirty = true;
}
