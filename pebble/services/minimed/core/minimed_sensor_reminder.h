/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  uint32_t session_start;
  uint16_t expiration_minutes;
  uint8_t alerts; //!< MINIMED_EXPIRY_* alerts sent for this session
} MinimedSensorReminder;

void minimed_sensor_reminder_init(MinimedSensorReminder *state, uint32_t session_start,
                                  uint16_t expiration_minutes, uint8_t alerts);
//! Parse CGMS DateTime into local wall-clock seconds; convert with time_local_to_utc before use.
bool minimed_sensor_reminder_parse_session_start(const uint8_t *plain, uint16_t len,
                                                 uint32_t *timestamp_out);
//! The pump's own offset from UTC (time zone plus DST, seconds) from the same record, or false
//! when it reports either as unknown. Local wall time minus this is UTC.
bool minimed_sensor_reminder_parse_session_zone(const uint8_t *plain, uint16_t len,
                                                int32_t *offset_secs_out);
bool minimed_sensor_reminder_parse_expiration(const uint8_t *value, uint16_t len,
                                              uint16_t *minutes_out);

//! A sensor's time offset only grows. True when `now_offset` is more than an hour under
//! `seen_offset` (minutes): a new sensor, whose records start at zero while the pump still reports
//! the old sensor's session start through the warm-up.
bool minimed_sensor_reminder_offset_fell(uint16_t seen_offset, uint16_t now_offset);
//! The local wall-clock start of the session that the record at `offset` minutes belongs to, from
//! the local time of the record. Accurate to a minute.
uint32_t minimed_sensor_reminder_start_from_offset(uint32_t local_now, uint16_t offset);
//! True when `start` is a later session than `seen`, and not just the same session read again
//! with the minute of an estimate (`start_from_offset`) between them.
bool minimed_sensor_reminder_is_newer_session(uint32_t seen, uint32_t start);

//! Return true when the session start changes. A new session rearms its alerts.
bool minimed_sensor_reminder_set_session_start(MinimedSensorReminder *state, uint32_t timestamp);
bool minimed_sensor_reminder_set_expiration(MinimedSensorReminder *state, uint16_t minutes);

//! Expiration as a Unix timestamp, or zero when either input is missing.
uint32_t minimed_sensor_reminder_expiration(const MinimedSensorReminder *state);
