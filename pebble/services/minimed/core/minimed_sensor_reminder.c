/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#define _POSIX_C_SOURCE 200809L

#include "minimed_sensor_reminder.h"


#include <stdlib.h>

#define CGMS_START_TIME_BYTES 11
#define SENSOR_EXPIRATION_VALUE_OFFSET 8
// A sensor lasts a week. The pump pushes 0xFFFF (45 days) while it changes sensors, and that is
// not a duration; anything over two weeks is treated the same way.
#define SENSOR_EXPIRATION_MAX_MIN (14 * 24 * 60)

static int64_t prv_days_from_civil(int32_t year, uint32_t month, uint32_t day) {
  year -= month <= 2;
  const int32_t era = (year >= 0 ? year : year - 399) / 400;
  const uint32_t year_of_era = (uint32_t)(year - era * 400);
  const uint32_t adjusted_month = month > 2 ? month - 3 : month + 9;
  const uint32_t day_of_year = (153 * adjusted_month + 2) / 5 + day - 1;
  const uint32_t day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return (int64_t)era * 146097 + day_of_era - 719468;
}

void minimed_sensor_reminder_init(MinimedSensorReminder *state, uint32_t session_start,
                                  uint16_t expiration_minutes, uint8_t alerts) {
  *state = (MinimedSensorReminder){
      .session_start = session_start,
      .expiration_minutes = expiration_minutes,
      .alerts = alerts,
  };
}

bool minimed_sensor_reminder_parse_session_start(const uint8_t *plain, uint16_t len,
                                                 uint32_t *timestamp_out) {
  if (len != CGMS_START_TIME_BYTES) return false;
  const int year = plain[0] | (plain[1] << 8);
  if (year < 2000 || plain[2] < 1 || plain[2] > 12 || plain[3] < 1 || plain[3] > 31 ||
      plain[4] > 23 || plain[5] > 59 || plain[6] > 59) {
    return false;
  }
  const int64_t days = prv_days_from_civil(year, plain[2], plain[3]);
  const int64_t local_wall_time = days * 86400 + plain[4] * 3600 + plain[5] * 60 + plain[6];
  if (local_wall_time <= 0 || local_wall_time > UINT32_MAX) return false;
  *timestamp_out = (uint32_t)local_wall_time;
  return true;
}

bool minimed_sensor_reminder_parse_session_zone(const uint8_t *plain, uint16_t len,
                                                int32_t *offset_secs_out) {
  if (len != CGMS_START_TIME_BYTES) return false;
  const int8_t tz = (int8_t)plain[7];  // 15-minute steps from UTC, -128 unknown
  const uint8_t dst = plain[8];        // 15-minute steps, 255 unknown
  if (tz == -128 || tz < -56 || tz > 56 || dst == 255 || dst > 8) return false;
  *offset_secs_out = ((int32_t)tz + (int32_t)dst) * 900;
  return true;
}

bool minimed_sensor_reminder_parse_expiration(const uint8_t *value, uint16_t len,
                                              uint16_t *minutes_out) {
  if (len < SENSOR_EXPIRATION_VALUE_OFFSET + 2) return false;
  *minutes_out = (uint16_t)(value[SENSOR_EXPIRATION_VALUE_OFFSET] |
                            (value[SENSOR_EXPIRATION_VALUE_OFFSET + 1] << 8));
  return *minutes_out != 0 && *minutes_out <= SENSOR_EXPIRATION_MAX_MIN;
}

#define SENSOR_OFFSET_FALL_MIN   60
#define SENSOR_SAME_SESSION_SECS (10 * 60)

bool minimed_sensor_reminder_offset_fell(uint16_t seen_offset, uint16_t now_offset) {
  return (uint32_t)now_offset + SENSOR_OFFSET_FALL_MIN < seen_offset;
}

uint32_t minimed_sensor_reminder_start_from_offset(uint32_t local_now, uint16_t offset) {
  const uint32_t back = (uint32_t)offset * 60u;
  return local_now > back ? local_now - back : 0;
}

bool minimed_sensor_reminder_is_newer_session(uint32_t seen, uint32_t start) {
  return start > seen && start - seen > SENSOR_SAME_SESSION_SECS;
}

bool minimed_sensor_reminder_set_session_start(MinimedSensorReminder *state, uint32_t timestamp) {
  if (timestamp == 0 || timestamp == state->session_start) return false;
  state->session_start = timestamp;
  state->alerts = 0;
  return true;
}

bool minimed_sensor_reminder_set_expiration(MinimedSensorReminder *state, uint16_t minutes) {
  if (minutes == 0 || minutes == state->expiration_minutes) return false;
  state->expiration_minutes = minutes;
  return true;
}

uint32_t minimed_sensor_reminder_expiration(const MinimedSensorReminder *state) {
  if (state->session_start == 0 || state->expiration_minutes == 0) return 0;
  return state->session_start + (uint32_t)state->expiration_minutes * 60;
}
