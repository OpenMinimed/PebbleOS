/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#define _POSIX_C_SOURCE 200809L

#include "minimed_expiry_alert.h"

#include <time.h>

#define LEAD_24H_SECS (24 * 60 * 60)
#define LEAD_3H_SECS  (3 * 60 * 60)
#define EVENING_HOUR  20
#define MORNING_HOUR  8

// Local `hour`:00 on the day `day_offset` days from the day of `timestamp`; 0 on failure.
static uint32_t prv_local_time_on_day(uint32_t timestamp, int day_offset, int hour) {
  const time_t base = (time_t)timestamp;
  struct tm local;
  if (localtime_r(&base, &local) == NULL) {
    return 0;
  }
  local.tm_mday += day_offset;
  local.tm_hour = hour;
  local.tm_min = 0;
  local.tm_sec = 0;
  local.tm_isdst = -1;
  const time_t result = mktime(&local);
  return result > 0 ? (uint32_t)result : 0;
}

// 20:00 before an expiry from 20:00 to 08:00, so both can be changed before bed; 0 otherwise.
static uint32_t prv_evening_time(uint32_t expiry) {
  const time_t expiry_time = (time_t)expiry;
  struct tm local;
  if (localtime_r(&expiry_time, &local) == NULL) {
    return 0;
  }
  if (local.tm_hour >= EVENING_HOUR) {
    return prv_local_time_on_day(expiry, 0, EVENING_HOUR);
  }
  if (local.tm_hour < MORNING_HOUR) {
    return prv_local_time_on_day(expiry, -1, EVENING_HOUR);
  }
  return 0;
}

uint8_t minimed_expiry_alert_due(uint32_t expiry, uint32_t now, uint8_t fired,
                                 uint8_t *fired_out) {
  *fired_out = fired;
  if (expiry <= LEAD_24H_SECS || now >= expiry) {
    return 0;
  }
  const struct {
    uint8_t bit;
    uint32_t at;
  } alerts[] = {
    {MINIMED_EXPIRY_24H, expiry - LEAD_24H_SECS},
    {MINIMED_EXPIRY_3H, expiry - LEAD_3H_SECS},
    {MINIMED_EXPIRY_EVENING, prv_evening_time(expiry)},
  };
  uint8_t due = 0;
  uint8_t latest = 0;
  uint32_t latest_at = 0;
  for (unsigned i = 0; i < sizeof(alerts) / sizeof(alerts[0]); i++) {
    if (alerts[i].at == 0 || (fired & alerts[i].bit) || now < alerts[i].at) {
      continue;
    }
    due |= alerts[i].bit;
    if (latest == 0 || alerts[i].at >= latest_at) {
      latest = alerts[i].bit;
      latest_at = alerts[i].at;
    }
  }
  *fired_out = (uint8_t)(fired | due);
  return latest;
}
