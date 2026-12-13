/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! History export: raw pump history records, in batches, to a server that keeps the cursor.
//!
//! The pump is the buffer. The server knows the newest sequence number it stored; the watch
//! reads the pump's event log after that number, a window at a time, and hands each window to the
//! phone as one batch. The server answers with its new newest number, and only then is the next
//! window read. The watch keeps nothing on flash. After a restart, a lost link or a server that
//! was away, the cursor from the server is the whole state.
//!
//! Pure, like the rest of core/: no PebbleOS or NimBLE includes.

//! Sequence numbers one read asks for. The log can have gaps, so a window can hold fewer records.
#define MINIMED_EXPORT_WINDOW 12
//! One history record is at most this long (the session's reassembly buffer).
#define MINIMED_EXPORT_RECORD_MAX 64
//! Record bytes of one batch, each with a length byte in front.
#define MINIMED_EXPORT_BODY_MAX 192
//! Bytes before the records in an encoded batch.
#define MINIMED_EXPORT_HEADER_LEN 10
#define MINIMED_EXPORT_BATCH_MAX (MINIMED_EXPORT_HEADER_LEN + MINIMED_EXPORT_BODY_MAX)
#define MINIMED_EXPORT_VERSION 1

//! What the watchface shows of the export (KEY_EXPORT_STATE).
#define MINIMED_EXPORT_STATE_SYNCED  0 //!< the server has every record of the pump
#define MINIMED_EXPORT_STATE_SYNCING 1 //!< records are on their way
#define MINIMED_EXPORT_STATE_ERROR   2 //!< the server lacks records and has taken none for a while
//! Minute ticks without progress, while the server lacks records, before the state is ERROR. Half
//! an hour: a phone without signal for a while is not yet an error.
#define MINIMED_EXPORT_STALL_TICKS 30
//! Seconds the server has to lack records before the state is SYNCING. A batch on a slow mobile
//! network and a slow server takes a while, and a record that arrives and goes through at once
//! should not make the icon blink.
#define MINIMED_EXPORT_SYNCING_GRACE_SECS 20

typedef struct {
  bool have_cursor;   //!< the server's cursor is known: nothing is read before that
  uint32_t read_to;   //!< newest sequence number already read (or skipped) from the pump
  uint32_t batch_last; //!< newest sequence number in the batch that waits for its answer
  bool in_flight;     //!< a batch was handed out and has no answer yet
  bool overflow;      //!< a record of the window did not fit; the window is read again from it
  bool want_first;    //!< a window came back empty: ask the pump where its log starts
  uint32_t server_seq; //!< the server's newest sequence number, from its latest answer
  uint32_t tick_seq;  //!< `server_seq` at the previous tick
  uint8_t stall_ticks; //!< ticks in a row the server lacked records and did not move
  uint32_t lag_since; //!< when the server was first seen lacking records (0: it is not)
  uint8_t count;      //!< records in `body`
  uint16_t body_len;
  uint8_t body[MINIMED_EXPORT_BODY_MAX];
} MinimedExport;

void minimed_export_init(MinimedExport *e);

//! The server's newest sequence number. Always believed: a lower number than before (the server
//! lost data) makes the watch read the pump again from there. A batch that waits is dropped,
//! except when this answer covers it.
void minimed_export_set_cursor(MinimedExport *e, uint32_t server_last_seq);

//! The next read, as a range of sequence numbers, for a pump whose newest record is `newest`.
//! False when there is nothing to read: no cursor yet, a batch still waits, or the watch is up
//! to date. Starts a new batch.
bool minimed_export_next_window(MinimedExport *e, uint32_t newest, uint32_t *lo, uint32_t *hi);

//! One record of the window, whole (type, sequence number, offset, data). False if it is
//! malformed or the batch is full; a full batch drops the record, and the next window starts
//! after the last record that fitted, so the record is read again.
bool minimed_export_add_record(MinimedExport *e, const uint8_t *record, uint8_t len);

//! The read of window [lo, hi] is over. True when a batch is ready to send (`encode`). Records
//! of a window that came back empty move the read position on at once: nothing waits for an
//! answer.
bool minimed_export_finish_read(MinimedExport *e, uint32_t hi);

//! The batch for the phone: version, count, pump clock (seconds since 2000-01-01, 0 if not
//! known), UTC (seconds since 1970), then the records, each with a length byte in front. Returns
//! the length, or 0 if there is no batch.
uint16_t minimed_export_encode(const MinimedExport *e, uint32_t pump_secs, uint32_t utc,
                               uint8_t *out, uint16_t cap);

//! True when the pump should be asked for its oldest record (`33 66 0f`) before the next window:
//! the last window came back empty, so the read position may be far behind the start of the log.
bool minimed_export_want_first(const MinimedExport *e);

//! The oldest record's sequence number, from that read. The read position jumps to just before it
//! if it was behind; the number of empty windows to walk is then not the length of the log.
void minimed_export_set_first(MinimedExport *e, uint32_t seq);

//! The oldest-record read is over, with a record or without one.
void minimed_export_first_done(MinimedExport *e);

//! The read failed or timed out. The records of the window are dropped and the window is read
//! again. A batch that waits for its answer stays, and `encode` gives it again, for a phone that
//! missed it.
void minimed_export_abort(MinimedExport *e);

//! Once a minute, with the pump's newest sequence number (0 if not known yet): counts the ticks
//! in which the server lacked records and its answer did not move.
void minimed_export_tick(MinimedExport *e, uint32_t newest);
//! The export cannot run now (another app is in front of the watchface, so the phone script is
//! stopped). Forgets the stall count and the grace period, so the pause is not held against the
//! server and both start again when the watchface is back.
void minimed_export_pause(MinimedExport *e);
//! The export's state for the watchface (MINIMED_EXPORT_STATE_*), at time `now` (seconds, any
//! clock that does not go back). SYNCED while there is no cursor or the pump's head is not known:
//! nothing can be said then, and a watch with no history export set up looks the same. SYNCED
//! too until the server has lacked records for MINIMED_EXPORT_SYNCING_GRACE_SECS.
uint8_t minimed_export_state(MinimedExport *e, uint32_t newest, uint32_t now);
