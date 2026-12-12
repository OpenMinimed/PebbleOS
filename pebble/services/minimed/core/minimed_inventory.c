/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_inventory.h"

#include <stdio.h>
#include <string.h>

#define BLOB_VERSION 5
#define BLOB_VERSION_NO_TAPE 4
#define BLOB_HEADER  (2 + 2 * MINIMED_INV_ITEM_COUNT)
#define ACTIVE_ALL   ((1u << MINIMED_INV_PLACES) - 1u)

static const char *const s_place_names[MINIMED_INV_PLACES] = {"Home", "Darling", "Stash"};

typedef struct {
  const char *name;
  uint8_t scale;     // stored units in one piece
  uint8_t low_level; // a new purchase is due at or below this many pieces, 0 for never
} ItemInfo;

static const ItemInfo s_items[MINIMED_INV_ITEM_COUNT] = {
  [MINIMED_INV_INSULIN] = {"Insulin", 10, 1},    [MINIMED_INV_RESERVOIR] = {"Reservoirs", 1, 3},
  [MINIMED_INV_SET] = {"Infusion sets", 1, 3},   [MINIMED_INV_SENSOR] = {"Sensors", 1, 1},
  [MINIMED_INV_PEN] = {"Prefilled pens", 10, 0}, [MINIMED_INV_NEEDLE] = {"Needles", 1, 0},
  [MINIMED_INV_SOLVENT] = {"Solvent", 10, 0},    [MINIMED_INV_TAPE] = {"Tape", 1, 0},
};

void minimed_inventory_touch(MinimedInventory *inv, uint8_t place, uint32_t now) {
  if (place < MINIMED_INV_PLACES) {
    inv->updated[place] = now;
  }
}

uint32_t minimed_inventory_updated(const MinimedInventory *inv, uint8_t place) {
  return place < MINIMED_INV_PLACES ? inv->updated[place] : 0;
}

const char *minimed_inventory_item_name(MinimedInvItem item) {
  return (unsigned)item < MINIMED_INV_ITEM_COUNT ? s_items[item].name : "";
}

uint16_t minimed_inventory_item_scale(MinimedInvItem item) {
  return (unsigned)item < MINIMED_INV_ITEM_COUNT ? s_items[item].scale : 1;
}

uint16_t minimed_inventory_item_max(MinimedInvItem item) {
  return (uint16_t)(1000u * minimed_inventory_item_scale(item) - 1u);
}

int minimed_inventory_format(MinimedInvItem item, uint16_t count, char *buf, size_t len) {
  const unsigned scale = minimed_inventory_item_scale(item);
  if (scale == 1) {
    return snprintf(buf, len, "%u", (unsigned)count);
  }
  return snprintf(buf, len, "%u.%u", (unsigned)(count / scale), (unsigned)(count % scale));
}

void minimed_inventory_init(MinimedInventory *inv) {
  memset(inv, 0, sizeof(*inv));
  memset(inv->last_place, MINIMED_INV_NO_PLACE, sizeof(inv->last_place));
}

const char *minimed_inventory_place_name(uint8_t place) {
  return place < MINIMED_INV_PLACES ? s_place_names[place] : "";
}

bool minimed_inventory_set_active(MinimedInventory *inv, uint8_t place, bool active) {
  if (place >= MINIMED_INV_PLACES) {
    return false;
  }
  if (active) {
    inv->active |= (uint8_t)(1u << place);
  } else {
    inv->active &= (uint8_t)~(1u << place);
  }
  return true;
}

bool minimed_inventory_is_active(const MinimedInventory *inv, uint8_t place) {
  return place < MINIMED_INV_PLACES && (inv->active & (1u << place)) != 0;
}

uint8_t minimed_inventory_num_active(const MinimedInventory *inv) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < MINIMED_INV_PLACES; i++) {
    n += minimed_inventory_is_active(inv, i) ? 1 : 0;
  }
  return n;
}

uint8_t minimed_inventory_only_place(const MinimedInventory *inv) {
  uint8_t only = MINIMED_INV_NO_PLACE;
  for (uint8_t i = 0; i < MINIMED_INV_PLACES; i++) {
    if (minimed_inventory_is_active(inv, i)) {
      if (only != MINIMED_INV_NO_PLACE) {
        return MINIMED_INV_NO_PLACE;
      }
      only = i;
    }
  }
  return only;
}

bool minimed_inventory_configured(const MinimedInventory *inv) {
  return minimed_inventory_num_active(inv) > 0;
}

bool minimed_inventory_set_count(MinimedInventory *inv, uint8_t place, MinimedInvItem item,
                                 uint16_t count) {
  if (place >= MINIMED_INV_PLACES || (unsigned)item >= MINIMED_INV_ITEM_COUNT) {
    return false;
  }
  const uint16_t max = minimed_inventory_item_max(item);
  inv->count[place][item] = count > max ? max : count;
  return true;
}

bool minimed_inventory_adjust(MinimedInventory *inv, uint8_t place, MinimedInvItem item,
                              int delta) {
  if (place >= MINIMED_INV_PLACES || (unsigned)item >= MINIMED_INV_ITEM_COUNT) {
    return false;
  }
  long count = (long)inv->count[place][item] + delta;
  if (count < 0) {
    count = 0;
  } else if (count > minimed_inventory_item_max(item)) {
    count = minimed_inventory_item_max(item);
  }
  inv->count[place][item] = (uint16_t)count;
  return true;
}

uint16_t minimed_inventory_count(const MinimedInventory *inv, uint8_t place, MinimedInvItem item) {
  if (place >= MINIMED_INV_PLACES || (unsigned)item >= MINIMED_INV_ITEM_COUNT) {
    return 0;
  }
  return inv->count[place][item];
}

uint16_t minimed_inventory_total(const MinimedInventory *inv, MinimedInvItem item) {
  if ((unsigned)item >= MINIMED_INV_ITEM_COUNT) {
    return 0;
  }
  uint32_t total = 0;
  for (uint8_t i = 0; i < MINIMED_INV_PLACES; i++) {
    if (minimed_inventory_is_active(inv, i)) {
      total += inv->count[i][item];
    }
  }
  return total > UINT16_MAX ? UINT16_MAX : (uint16_t)total;
}

void minimed_inventory_add_pending(MinimedInventory *inv, uint8_t item_mask) {
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if ((item_mask & MINIMED_INV_BIT(item)) != 0 && inv->pending[item] < UINT8_MAX) {
      inv->pending[item]++;
    }
  }
}

uint8_t minimed_inventory_pending_mask(const MinimedInventory *inv) {
  uint8_t mask = 0;
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if (inv->pending[item] > 0) {
      mask |= MINIMED_INV_BIT(item);
    }
  }
  return mask;
}

static bool prv_holds_all(const MinimedInventory *inv, uint8_t place, uint8_t item_mask) {
  if (!minimed_inventory_is_active(inv, place)) {
    return false;
  }
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if ((item_mask & MINIMED_INV_BIT(item)) != 0 && inv->count[place][item] == 0) {
      return false;
    }
  }
  return true;
}

uint8_t minimed_inventory_suggest(const MinimedInventory *inv, uint8_t item_mask) {
  int first = -1;
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT && first < 0; item++) {
    if ((item_mask & MINIMED_INV_BIT(item)) != 0) {
      first = item;
    }
  }
  if (first < 0) {
    return MINIMED_INV_NO_PLACE;
  }

  const uint8_t last = inv->last_place[first];
  if (prv_holds_all(inv, last, item_mask)) {
    return last;
  }

  uint8_t best = MINIMED_INV_NO_PLACE;
  uint16_t best_count = 0;
  for (uint8_t i = 0; i < MINIMED_INV_PLACES; i++) {
    if (prv_holds_all(inv, i, item_mask) && inv->count[i][first] > best_count) {
      best = i;
      best_count = inv->count[i][first];
    }
  }
  return best;
}

uint8_t minimed_inventory_book(MinimedInventory *inv, uint8_t place, uint8_t item_mask) {
  if (place >= MINIMED_INV_PLACES) {
    return 0;
  }
  uint8_t short_mask = 0;
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if ((item_mask & MINIMED_INV_BIT(item)) == 0 || inv->pending[item] == 0) {
      continue;
    }
    uint16_t *count = &inv->count[place][item];
    const uint16_t used =
        (uint16_t)(inv->pending[item] * minimed_inventory_item_scale((MinimedInvItem)item));
    if (*count < used) {
      short_mask |= MINIMED_INV_BIT(item);
      *count = 0;
    } else {
      *count = (uint16_t)(*count - used);
    }
    inv->pending[item] = 0;
    inv->last_place[item] = place;
  }
  return short_mask;
}

void minimed_inventory_skip(MinimedInventory *inv, uint8_t item_mask) {
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if ((item_mask & MINIMED_INV_BIT(item)) != 0) {
      inv->pending[item] = 0;
    }
  }
}

uint8_t minimed_inventory_low_mask(const MinimedInventory *inv) {
  uint8_t mask = 0;
  if (!minimed_inventory_configured(inv)) {
    return 0;
  }
  for (int item = 0; item < MINIMED_INV_EVENT_ITEMS; item++) {
    if (minimed_inventory_total(inv, (MinimedInvItem)item) <=
        s_items[item].low_level * s_items[item].scale) {
      mask |= MINIMED_INV_BIT(item);
    }
  }
  return mask;
}

size_t minimed_inventory_serialize(const MinimedInventory *inv, uint8_t *buf, size_t cap) {
  if (cap < MINIMED_INV_BLOB_SIZE) {
    return 0;
  }
  uint8_t *p = buf;
  *p++ = BLOB_VERSION;
  *p++ = inv->active;
  memcpy(p, inv->last_place, MINIMED_INV_ITEM_COUNT);
  p += MINIMED_INV_ITEM_COUNT;
  memcpy(p, inv->pending, MINIMED_INV_ITEM_COUNT);
  p += MINIMED_INV_ITEM_COUNT;
  for (int place = 0; place < MINIMED_INV_PLACES; place++) {
    for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
      *p++ = (uint8_t)(inv->count[place][item] & 0xFF);
      *p++ = (uint8_t)(inv->count[place][item] >> 8);
    }
  }
  for (int place = 0; place < MINIMED_INV_PLACES; place++) {
    for (int shift = 0; shift < 32; shift += 8) {
      *p++ = (uint8_t)(inv->updated[place] >> shift);
    }
  }
  return MINIMED_INV_BLOB_SIZE;
}

bool minimed_inventory_deserialize(MinimedInventory *inv, const uint8_t *buf, size_t len) {
  // v4 had the same layout with one item less: Tape came last, so it loads with a zero count.
  const int items = len >= 1 && buf[0] == BLOB_VERSION_NO_TAPE ? MINIMED_INV_ITEM_COUNT - 1
                                                              : MINIMED_INV_ITEM_COUNT;
  const size_t size = 2 + 2 * items + 2 * MINIMED_INV_PLACES * items + 4 * MINIMED_INV_PLACES;
  if (len < size || (buf[0] != BLOB_VERSION && buf[0] != BLOB_VERSION_NO_TAPE)) {
    return false;
  }
  MinimedInventory loaded;
  minimed_inventory_init(&loaded);
  loaded.active = buf[1] & ACTIVE_ALL;
  const uint8_t *p = buf + 2;
  for (int item = 0; item < items; item++) {
    loaded.last_place[item] = p[item] < MINIMED_INV_PLACES ? p[item] : MINIMED_INV_NO_PLACE;
    loaded.pending[item] = p[items + item];
  }
  p += 2 * items;
  for (int place = 0; place < MINIMED_INV_PLACES; place++) {
    for (int item = 0; item < items; item++) {
      const uint16_t count = (uint16_t)(p[0] | (p[1] << 8));
      const uint16_t max = minimed_inventory_item_max((MinimedInvItem)item);
      loaded.count[place][item] = count > max ? max : count;
      p += 2;
    }
  }
  for (int place = 0; place < MINIMED_INV_PLACES; place++) {
    loaded.updated[place] =
        (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    p += 4;
  }
  *inv = loaded;
  return true;
}
