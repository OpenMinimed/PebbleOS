/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_gauge.h"

#include <stdio.h>

#define GAUGE_YELLOW_FROM 50 //!< percent where green starts to turn yellow
#define GAUGE_YELLOW_AT   80
#define GAUGE_RED_AT      100

static const uint8_t s_green[3] = {0, 170, 0};
static const uint8_t s_yellow[3] = {255, 255, 0};
static const uint8_t s_red[3] = {255, 0, 0};

uint8_t minimed_gauge_pct(int32_t used_min, int32_t total_min) {
  if (total_min <= 0) {
    return MINIMED_GAUGE_UNKNOWN;
  }
  if (used_min <= 0) {
    return 0;
  }
  if (used_min >= total_min) {
    return 100;
  }
  return (uint8_t)(((int64_t)used_min * 100 + total_min / 2) / total_min);
}

uint8_t minimed_gauge_tank_pct(int32_t reservoir_mu) {
  if (reservoir_mu < 0) {
    return MINIMED_GAUGE_UNKNOWN;
  }
  return minimed_gauge_pct(MINIMED_TANK_FULL_MU - reservoir_mu, MINIMED_TANK_FULL_MU);
}

void minimed_gauge_format_left(char *buf, size_t size, int32_t minutes) {
  if (minutes < 0) {
    minutes = 0;
  }
  if (minutes >= 24 * 60) {
    snprintf(buf, size, "%ldd %ldh", (long)(minutes / (24 * 60)), (long)(minutes % (24 * 60) / 60));
  } else {
    snprintf(buf, size, "%ldh %02ldm", (long)(minutes / 60), (long)(minutes % 60));
  }
}

static void prv_blend(const uint8_t *a, const uint8_t *b, int num, int den, uint8_t *out) {
  for (int i = 0; i < 3; i++) {
    out[i] = (uint8_t)(a[i] + ((int)b[i] - (int)a[i]) * num / den);
  }
}

void minimed_gauge_rgb(uint8_t pct, uint8_t rgb[3]) {
  if (pct <= GAUGE_YELLOW_FROM) {
    prv_blend(s_green, s_green, 0, 1, rgb);
  } else if (pct < GAUGE_YELLOW_AT) {
    prv_blend(s_green, s_yellow, pct - GAUGE_YELLOW_FROM, GAUGE_YELLOW_AT - GAUGE_YELLOW_FROM, rgb);
  } else if (pct < GAUGE_RED_AT) {
    prv_blend(s_yellow, s_red, pct - GAUGE_YELLOW_AT, GAUGE_RED_AT - GAUGE_YELLOW_AT, rgb);
  } else {
    prv_blend(s_red, s_red, 0, 1, rgb);
  }
}
