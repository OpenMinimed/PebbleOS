/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_export.h"

#include <string.h>

#define RECORD_MIN 8 // type(2) + sequence number(4) + offset(2)

static uint32_t prv_seq(const uint8_t *record) {
  return (uint32_t)record[2] | ((uint32_t)record[3] << 8) | ((uint32_t)record[4] << 16) |
         ((uint32_t)record[5] << 24);
}

static void prv_put32(uint8_t *out, uint32_t value) {
  for (int i = 0; i < 4; i++) {
    out[i] = (uint8_t)(value >> (8 * i));
  }
}

static void prv_drop_batch(MinimedExport *e) {
  e->in_flight = false;
  e->overflow = false;
  e->count = 0;
  e->body_len = 0;
  e->batch_last = 0;
}

void minimed_export_init(MinimedExport *e) {
  memset(e, 0, sizeof(*e));
}

void minimed_export_set_cursor(MinimedExport *e, uint32_t server_last_seq) {
  const bool covers = e->in_flight && server_last_seq >= e->batch_last;
  e->have_cursor = true;
  e->server_seq = server_last_seq;
  e->want_first = false;
  if (covers && server_last_seq < e->read_to) {
    // The batch is stored. Windows after it were not read yet, so read_to stays where it is.
  } else {
    e->read_to = server_last_seq;
  }
  prv_drop_batch(e);
}

bool minimed_export_next_window(MinimedExport *e, uint32_t newest, uint32_t *lo, uint32_t *hi) {
  if (!e->have_cursor || e->in_flight || e->read_to >= newest) {
    return false;
  }
  prv_drop_batch(e);
  *lo = e->read_to + 1;
  const uint32_t span_end = *lo + (MINIMED_EXPORT_WINDOW - 1);
  *hi = (span_end < *lo || span_end > newest) ? newest : span_end;
  return true;
}

bool minimed_export_add_record(MinimedExport *e, const uint8_t *record, uint8_t len) {
  if (e->in_flight || len < RECORD_MIN || len > MINIMED_EXPORT_RECORD_MAX) {
    return false;
  }
  if (e->overflow || e->body_len + 1u + len > MINIMED_EXPORT_BODY_MAX) {
    e->overflow = true;
    return false;
  }
  e->body[e->body_len++] = len;
  memcpy(e->body + e->body_len, record, len);
  e->body_len = (uint16_t)(e->body_len + len);
  e->count++;
  e->batch_last = prv_seq(record);
  return true;
}

bool minimed_export_finish_read(MinimedExport *e, uint32_t hi) {
  if (e->count == 0) {
    e->read_to = hi;
    e->want_first = true;
    prv_drop_batch(e);
    return false;
  }
  e->want_first = false;
  e->read_to = e->overflow ? e->batch_last : hi;
  e->in_flight = true;
  return true;
}

uint16_t minimed_export_encode(const MinimedExport *e, uint32_t pump_secs, uint32_t utc,
                               uint8_t *out, uint16_t cap) {
  const uint16_t total = (uint16_t)(MINIMED_EXPORT_HEADER_LEN + e->body_len);
  if (!e->in_flight || e->count == 0 || cap < total) {
    return 0;
  }
  out[0] = MINIMED_EXPORT_VERSION;
  out[1] = e->count;
  prv_put32(out + 2, pump_secs);
  prv_put32(out + 6, utc);
  memcpy(out + MINIMED_EXPORT_HEADER_LEN, e->body, e->body_len);
  return total;
}

bool minimed_export_want_first(const MinimedExport *e) {
  return e->want_first && e->have_cursor && !e->in_flight;
}

void minimed_export_set_first(MinimedExport *e, uint32_t seq) {
  if (seq > 0 && e->read_to + 1 < seq) {
    e->read_to = seq - 1;
  }
}

void minimed_export_first_done(MinimedExport *e) {
  e->want_first = false;
}

void minimed_export_abort(MinimedExport *e) {
  // A batch that waits stays where it is: the server may still answer it. Only the window that
  // was being read is dropped. The read position moves at the end of a read, so the same window
  // is read again.
  if (!e->in_flight) {
    prv_drop_batch(e);
  }
}

void minimed_export_tick(MinimedExport *e, uint32_t newest) {
  if (!e->have_cursor || newest == 0 || e->server_seq >= newest) {
    e->stall_ticks = 0;
  } else if (e->server_seq == e->tick_seq) {
    if (e->stall_ticks < UINT8_MAX) {
      e->stall_ticks++;
    }
  } else {
    e->stall_ticks = 0;
  }
  e->tick_seq = e->server_seq;
}

void minimed_export_pause(MinimedExport *e) {
  e->stall_ticks = 0;
  e->lag_since = 0;
  e->tick_seq = e->server_seq;
}

uint8_t minimed_export_state(MinimedExport *e, uint32_t newest, uint32_t now) {
  if (!e->have_cursor || newest == 0 || e->server_seq >= newest) {
    e->lag_since = 0;
    return MINIMED_EXPORT_STATE_SYNCED;
  }
  if (e->lag_since == 0 || now < e->lag_since) {
    e->lag_since = now != 0 ? now : 1;
  }
  if (e->stall_ticks >= MINIMED_EXPORT_STALL_TICKS) {
    return MINIMED_EXPORT_STATE_ERROR;
  }
  return now - e->lag_since >= MINIMED_EXPORT_SYNCING_GRACE_SECS ? MINIMED_EXPORT_STATE_SYNCING
                                                                  : MINIMED_EXPORT_STATE_SYNCED;
}
