/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_stats.h"

#include <string.h>

void minimed_stats_reset(MinimedStats *st) {
  memset(st, 0, sizeof(*st));
}

// Integer square root, rounded down. No FPU or libm: the double math it replaces linked in about
// 4 KB of soft-float on the Pebble 2 Duo.
static uint32_t prv_isqrt(uint64_t v) {
  uint64_t root = 0;
  for (uint64_t bit = 1ull << 62; bit != 0; bit >>= 2) {
    if (v >= root + bit) {
      v -= root + bit;
      root = (root >> 1) + bit;
    } else {
      root >>= 1;
    }
  }
  return (uint32_t)root;
}

static uint8_t prv_encode(int32_t mgdl) {
  int32_t v = mgdl - MINIMED_STATS_GLUC_BASE;
  return (uint8_t)(v < 1 ? 1 : (v > 255 ? 255 : v));
}

// Advance a ring to `slot`, clearing the slots it passes. Returns false for a slot older than the
// ring holds. A slot far ahead clears the whole ring.
static bool prv_advance(uint32_t *head, bool *have, uint32_t slot, uint32_t slots,
                        void (*clear)(void *, uint32_t), void *ctx) {
  if (!*have) {
    *head = slot;
    *have = true;
    return true;
  }
  if (slot + slots <= *head) {
    return false;
  }
  if (slot > *head) {
    const uint32_t steps = slot - *head > slots ? slots : slot - *head;
    for (uint32_t i = 1; i <= steps; i++) {
      clear(ctx, (*head + i) % slots);
    }
    *head = slot;
  }
  return true;
}

static void prv_clear_gluc(void *ctx, uint32_t i) {
  ((MinimedStats *)ctx)->gluc[i] = 0;
}

static void prv_clear_ins(void *ctx, uint32_t i) {
  MinimedStats *st = ctx;
  st->basal[i] = 0;
  st->bolus[i] = 0;
  st->carbs[i] = 0;
}

void minimed_stats_add_glucose(MinimedStats *st, uint32_t ts, int32_t mgdl) {
  if (mgdl <= 0) {
    return;
  }
  const uint32_t slot = ts / MINIMED_STATS_GLUC_SECS;
  if (!prv_advance(&st->gluc_head, &st->gluc_have, slot, MINIMED_STATS_GLUC_SLOTS, prv_clear_gluc,
                   st)) {
    return;
  }
  st->gluc[slot % MINIMED_STATS_GLUC_SLOTS] = prv_encode(mgdl);
}

static void prv_add_cu(MinimedStats *st, uint32_t ts, float units, bool basal) {
  if (units <= 0.0f) {
    return;
  }
  const uint32_t slot = ts / MINIMED_STATS_INS_SECS;
  if (!prv_advance(&st->ins_head, &st->ins_have, slot, MINIMED_STATS_INS_SLOTS, prv_clear_ins,
                   st)) {
    return;
  }
  uint16_t *cell = &(basal ? st->basal : st->bolus)[slot % MINIMED_STATS_INS_SLOTS];
  const uint32_t sum = *cell + (uint32_t)(units * 100.0f + 0.5f);
  *cell = (uint16_t)(sum > 0xFFFF ? 0xFFFF : sum);
}

static void prv_clear_carb_h(void *ctx, uint32_t i) {
  ((MinimedStats *)ctx)->carb_h[i] = 0;
}

void minimed_stats_add_carbs_window(MinimedStats *st, uint32_t ts, uint16_t grams) {
  if (grams == 0) {
    return;
  }
  const uint32_t slot = ts / MINIMED_STATS_INS_SECS;
  if (prv_advance(&st->ins_head, &st->ins_have, slot, MINIMED_STATS_INS_SLOTS, prv_clear_ins, st)) {
    uint16_t *cell = &st->carbs[slot % MINIMED_STATS_INS_SLOTS];
    const uint32_t sum = *cell + grams;
    *cell = (uint16_t)(sum > 0xFFFF ? 0xFFFF : sum);
  }
}

void minimed_stats_add_carbs(MinimedStats *st, uint32_t ts, uint16_t grams) {
  if (grams == 0) {
    return;
  }
  minimed_stats_add_carbs_window(st, ts, grams);
  const uint32_t slot = ts / MINIMED_STATS_CARB_SECS;
  if (prv_advance(&st->carb_head, &st->carb_have, slot, MINIMED_STATS_CARB_SLOTS,
                  prv_clear_carb_h, st)) {
    uint16_t *cell = &st->carb_h[slot % MINIMED_STATS_CARB_SLOTS];
    const uint32_t sum = *cell + grams;
    *cell = (uint16_t)(sum > 0xFFFF ? 0xFFFF : sum);
  }
}

// Count the carried manual rate from rate_ts up to `ts`, a slot at a time.
static void prv_count_rate(MinimedStats *st, uint32_t ts) {
  if (st->rate_ts == 0 || ts <= st->rate_ts) {
    return;
  }
  if (st->rate_u_per_h > 0.0f) {
    uint32_t t = st->rate_ts;
    // Longer than the window counts the window only.
    if (ts - t > MINIMED_STATS_WINDOW_SECS) {
      t = ts - MINIMED_STATS_WINDOW_SECS;
    }
    while (t < ts) {
      const uint32_t slot_end = (t / MINIMED_STATS_INS_SECS + 1) * MINIMED_STATS_INS_SECS;
      const uint32_t end = slot_end < ts ? slot_end : ts;
      prv_add_cu(st, t, st->rate_u_per_h * (float)(end - t) / 3600.0f, true);
      t = end;
    }
  }
  st->rate_ts = ts;
}

void minimed_stats_add_bolus(MinimedStats *st, uint32_t ts, float units) {
  prv_add_cu(st, ts, units, false);
}

void minimed_stats_add_micro(MinimedStats *st, uint32_t ts, float units) {
  prv_add_cu(st, ts, units, true);
}

void minimed_stats_set_basal_rate(MinimedStats *st, uint32_t ts, float u_per_h) {
  prv_count_rate(st, ts);
  st->rate_u_per_h = u_per_h;
  if (ts > st->rate_ts) {
    st->rate_ts = ts;
  }
}

void minimed_stats_set_insulin_since(MinimedStats *st, uint32_t ts) {
  if (st->ins_since == 0) {
    // The first read after a boot. A restored ring that ends before it starts has a hole between
    // them, so its older days cannot be counted.
    if (st->carb_saved_at != 0 && st->carb_saved_at < ts) {
      st->carb_since = 0;
    }
    st->carb_saved_at = 0;
  }
  if (st->ins_since == 0 || ts < st->ins_since) {
    st->ins_since = ts;
  }
}

bool minimed_stats_carb_export(const MinimedStats *st, uint32_t now, MinimedStatsCarbSnap *out) {
  uint32_t since = st->ins_since;
  if (st->carb_since != 0 && (since == 0 || st->carb_since < since)) {
    since = st->carb_since;
  }
  if (!st->carb_have || since == 0 || now == 0) {
    return false;
  }
  out->head = st->carb_head;
  out->since = since;
  out->saved_at = now;
  memcpy(out->h, st->carb_h, sizeof(out->h));
  return true;
}

bool minimed_stats_carb_import(MinimedStats *st, uint32_t now, const MinimedStatsCarbSnap *snap) {
  if (snap->since == 0 || snap->since > snap->saved_at || snap->saved_at > now ||
      snap->head > now / MINIMED_STATS_CARB_SECS) {
    return false; // from the future: the clock was wrong when it was written, or since
  }
  st->carb_head = snap->head;
  st->carb_have = true;
  memcpy(st->carb_h, snap->h, sizeof(st->carb_h));
  st->carb_since = snap->since;
  st->carb_saved_at = snap->saved_at;
  return true;
}

void minimed_stats_carb_discard(MinimedStats *st) {
  st->carb_head = 0;
  st->carb_have = false;
  memset(st->carb_h, 0, sizeof(st->carb_h));
  st->carb_since = 0;
  st->carb_saved_at = 0;
}

void minimed_stats_glucose_figures(MinimedStatsSummary *out, uint32_t n, uint32_t low,
                                   uint32_t high, uint32_t sum, uint32_t sumsq) {
  // sd / mean = sqrt(n * sumsq - sum^2) / sum
  const uint64_t spread = (uint64_t)n * sumsq - (uint64_t)sum * sum;
  out->glucose_n = (uint16_t)n;
  out->glucose_cov = (uint16_t)(n * 100 / MINIMED_STATS_GLUC_SLOTS);
  out->low_x10 = (uint16_t)((low * 1000 + n / 2) / n);
  out->high_x10 = (uint16_t)((high * 1000 + n / 2) / n);
  out->in_x10 = (uint16_t)(1000 - out->low_x10 - out->high_x10);
  out->mean_mgdl = (uint16_t)((sum + n / 2) / n);
  out->cv_x10 = (uint16_t)(sum > 0 ? (prv_isqrt(spread) * 1000 + sum / 2) / sum : 0);
}

void minimed_stats_summary(MinimedStats *st, uint32_t now, MinimedStatsSummary *out) {
  memset(out, 0, sizeof(*out));
  prv_count_rate(st, now);

  const uint32_t now_slot = now / MINIMED_STATS_GLUC_SECS;
  uint32_t n = 0, low = 0, high = 0;
  uint32_t sum = 0, sumsq = 0; // 288 readings of at most 294 mg/dL fit both
  if (st->gluc_have) {
    for (uint32_t k = 0; k < MINIMED_STATS_GLUC_SLOTS; k++) {
      const uint32_t slot = st->gluc_head >= k ? st->gluc_head - k : 0;
      if (st->gluc_head < k || slot + MINIMED_STATS_GLUC_SLOTS <= now_slot) {
        break; // older than the window
      }
      if (slot > now_slot) {
        continue; // a clock step back left a future slot
      }
      const uint8_t v = st->gluc[slot % MINIMED_STATS_GLUC_SLOTS];
      if (v == 0) {
        continue;
      }
      const int32_t mgdl = (int32_t)v + MINIMED_STATS_GLUC_BASE;
      n++;
      if (mgdl < MINIMED_STATS_LOW_MGDL) {
        low++;
      } else if (mgdl > MINIMED_STATS_HIGH_MGDL) {
        high++;
      }
      sum += (uint32_t)mgdl;
      sumsq += (uint32_t)(mgdl * mgdl);
    }
  }
  if (n > 0) {
    minimed_stats_glucose_figures(out, n, low, high, sum, sumsq);
  }

  const uint32_t now_ins = now / MINIMED_STATS_INS_SECS;
  uint32_t basal = 0, bolus = 0, carbs = 0;
  if (st->ins_have) {
    for (uint32_t k = 0; k < MINIMED_STATS_INS_SLOTS && st->ins_head >= k; k++) {
      const uint32_t slot = st->ins_head - k;
      if (slot + MINIMED_STATS_INS_SLOTS <= now_ins) {
        break;
      }
      if (slot > now_ins) {
        continue;
      }
      basal += st->basal[slot % MINIMED_STATS_INS_SLOTS];
      bolus += st->bolus[slot % MINIMED_STATS_INS_SLOTS];
      carbs += st->carbs[slot % MINIMED_STATS_INS_SLOTS];
    }
  }
  out->basal_cu = basal;
  out->bolus_cu = bolus;
  out->carbs_g = carbs;
  if (st->ins_since != 0 && st->ins_since < now) {
    const uint32_t covered = now - st->ins_since;
    out->ins_cov = (uint16_t)(covered >= MINIMED_STATS_WINDOW_SECS
                                  ? 100
                                  : covered * 100 / MINIMED_STATS_WINDOW_SECS);
    uint32_t carb_from = st->ins_since;
    if (st->carb_since != 0 && st->carb_since < carb_from) {
      carb_from = st->carb_since;
    }
    uint32_t days = (now > carb_from ? now - carb_from : 0) / MINIMED_STATS_WINDOW_SECS;
    days = days > MINIMED_STATS_CARB_DAYS ? MINIMED_STATS_CARB_DAYS : days;
    if (days > 0 && st->carb_have) {
      const uint32_t now_h = now / MINIMED_STATS_CARB_SECS;
      uint32_t sum = 0;
      for (uint32_t k = 0; k < days * 24; k++) {
        const uint32_t slot = now_h - k;
        if (slot > st->carb_head || slot + MINIMED_STATS_CARB_SLOTS <= st->carb_head) {
          continue;
        }
        sum += st->carb_h[slot % MINIMED_STATS_CARB_SLOTS];
      }
      const uint32_t avg = (sum + days / 2) / days;
      out->carbs_avg_g = (uint16_t)(avg > 0xFFFF ? 0xFFFF : avg);
      out->carbs_days = (uint8_t)days;
    }
  }
}

int32_t minimed_stats_tank_minutes(MinimedStats *st, uint32_t now, int32_t reservoir_mu) {
  if (reservoir_mu < 0 || now == 0 || !st->ins_have || st->ins_since == 0 || st->ins_since >= now) {
    return MINIMED_STATS_TANK_UNKNOWN;
  }
  prv_count_rate(st, now);
  const uint32_t covered = now - st->ins_since;
  const uint32_t cov = covered >= MINIMED_STATS_WINDOW_SECS
                           ? 100
                           : covered * 100 / MINIMED_STATS_WINDOW_SECS;
  if (cov < 25) {
    return MINIMED_STATS_TANK_UNKNOWN;
  }

  // The insulin of each hour of the day over the covered part of the last 24 hours: four
  // 15-minute slots make an hour window.
  uint32_t hour_cu[24] = {0};
  uint8_t hour_slots[24] = {0};
  uint32_t total_cu = 0;
  const uint32_t now_ins = now / MINIMED_STATS_INS_SECS;
  const uint32_t first_slot =
      now_ins >= MINIMED_STATS_INS_SLOTS ? now_ins - MINIMED_STATS_INS_SLOTS : 0;
  for (uint32_t slot = first_slot; slot < now_ins; slot++) {
    if (slot * MINIMED_STATS_INS_SECS < st->ins_since) {
      continue;
    }
    const uint32_t hour = (slot / 4) % 24;
    hour_slots[hour]++;
    // A slot past the newest add has no insulin in it, and the oldest slot in the window may
    // already be overwritten by the current one: both count as a slot, without a reading.
    if (slot > st->ins_head || slot + MINIMED_STATS_INS_SLOTS <= st->ins_head) {
      continue;
    }
    const uint32_t idx = slot % MINIMED_STATS_INS_SLOTS;
    const uint32_t cu = (uint32_t)st->basal[idx] + st->bolus[idx];
    hour_cu[hour] += cu;
    total_cu += cu;
  }
  if (total_cu == 0) {
    return MINIMED_STATS_TANK_UNKNOWN;
  }

  // An hour the window does not cover in full, or one without any use in it, costs the day
  // average scaled up from what is covered, so the walk always spends something.
  uint32_t fallback_cu = (total_cu * 100 / cov + 12) / 24;
  if (fallback_cu == 0) {
    fallback_cu = 1;
  }
  for (uint32_t h = 0; h < 24; h++) {
    if (hour_slots[h] != 4 || hour_cu[h] == 0) {
      hour_cu[h] = fallback_cu;
    }
  }

  // Walk forward: the rest of this hour first, then whole hours, the same hours again next day.
  uint64_t remaining_mu = (uint32_t)reservoir_mu;
  uint64_t elapsed_secs = 0;
  uint32_t hour = (now / 3600) % 24;
  uint32_t block_secs = 3600 - (now % 3600);
  for (uint32_t block = 0; block < 24 * 366; block++) {
    // 0.01 U is 10 milli-units; scale the hour to the part of it still ahead.
    const uint32_t block_mu = (uint32_t)((uint64_t)hour_cu[hour] * 10 * block_secs / 3600);
    if (remaining_mu > block_mu) {
      remaining_mu -= block_mu;
      elapsed_secs += block_secs;
    } else {
      const uint64_t frac_secs = block_mu > 0 ? remaining_mu * block_secs / block_mu : block_secs;
      return (int32_t)((elapsed_secs + frac_secs) / 60);
    }
    hour = (hour + 1) % 24;
    block_secs = 3600;
  }
  return MINIMED_STATS_TANK_UNKNOWN;
}
