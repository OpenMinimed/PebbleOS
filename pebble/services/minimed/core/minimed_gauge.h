/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

//! How much of a part's life is used up (the sensor, the infusion set), and the colour of that on a
//! gauge. Pure, like the rest of core/.

#define MINIMED_GAUGE_UNKNOWN 0xFF

//! Life of an infusion set. The set reminder starts on the third day.
#define MINIMED_SET_LIFE_MIN (3 * 24 * 60)

//! Percent used, rounded, from 0 to 100. More time used than the life allows is 100.
//! MINIMED_GAUGE_UNKNOWN when the life or the time used is not known (negative or zero life).
uint8_t minimed_gauge_pct(int32_t used_min, int32_t total_min);

//! A time left in minutes as "6d 4h", or "3h 20m" under a day. Negative is 0.
void minimed_gauge_format_left(char *buf, size_t size, int32_t minutes);

//! The gauge colour at `pct` used, one step per percent: green up to 50, then blending to yellow at
//! 80 and to red at 100. Above 100 is red.
void minimed_gauge_rgb(uint8_t pct, uint8_t rgb[3]);
