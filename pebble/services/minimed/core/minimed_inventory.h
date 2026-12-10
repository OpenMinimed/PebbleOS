/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

//! Stock of the diabetes supplies, kept per place.
//!
//! The wearer adds what the pharmacy gave, split over the places. When the pump shows a new
//! reservoir or a new sensor, the supplies that change uses are booked off one place.
//!
//! The places are fixed, because the watch has no keyboard. The wearer switches each one on or off.
//! A place that is off keeps its counts, but takes no part in the totals and the suggestions.

#define MINIMED_INV_PLACES    3
#define MINIMED_INV_COUNT_MAX 999
#define MINIMED_INV_NO_PLACE  0xFF

typedef enum {
  MINIMED_INV_INSULIN, //!< a vial or a pen, the wearer chooses
  MINIMED_INV_RESERVOIR,
  MINIMED_INV_SET, //!< infusion set
  MINIMED_INV_SENSOR,
  MINIMED_INV_ITEM_COUNT,
} MinimedInvItem;

#define MINIMED_INV_BIT(item) ((uint8_t)(1u << (item)))

//! The supplies a new reservoir uses up. The set is changed with the reservoir.
#define MINIMED_INV_EVENT_RESERVOIR                                                \
  (MINIMED_INV_BIT(MINIMED_INV_INSULIN) | MINIMED_INV_BIT(MINIMED_INV_RESERVOIR) | \
   MINIMED_INV_BIT(MINIMED_INV_SET))
#define MINIMED_INV_EVENT_SENSOR MINIMED_INV_BIT(MINIMED_INV_SENSOR)

typedef struct {
  uint8_t active;                             //!< bit per place that is switched on
  uint8_t last_place[MINIMED_INV_ITEM_COUNT]; //!< booked from last, MINIMED_INV_NO_PLACE if none
  uint8_t pending[MINIMED_INV_ITEM_COUNT];    //!< used, not yet booked off a place
  uint16_t count[MINIMED_INV_PLACES][MINIMED_INV_ITEM_COUNT];
} MinimedInventory;

//! Size of the stored form.
#define MINIMED_INV_BLOB_SIZE \
  (2 + 2 * MINIMED_INV_ITEM_COUNT + 2 * MINIMED_INV_PLACES * MINIMED_INV_ITEM_COUNT)

void minimed_inventory_init(MinimedInventory *inv);

//! The name of a place, for the menus. "" if there is no such place.
const char *minimed_inventory_place_name(uint8_t place);

//! Switch a place on or off. Its counts stay.
bool minimed_inventory_set_active(MinimedInventory *inv, uint8_t place, bool active);
bool minimed_inventory_is_active(const MinimedInventory *inv, uint8_t place);
uint8_t minimed_inventory_num_active(const MinimedInventory *inv);
//! The one place that is on, or MINIMED_INV_NO_PLACE if none or several are.
uint8_t minimed_inventory_only_place(const MinimedInventory *inv);
//! True once a place is on. Without one, the feature stays quiet.
bool minimed_inventory_configured(const MinimedInventory *inv);

//! Set a count, cut to MINIMED_INV_COUNT_MAX.
bool minimed_inventory_set_count(MinimedInventory *inv, uint8_t place, MinimedInvItem item,
                                 uint16_t count);
//! Change a count by delta, kept between 0 and MINIMED_INV_COUNT_MAX.
bool minimed_inventory_adjust(MinimedInventory *inv, uint8_t place, MinimedInvItem item, int delta);
uint16_t minimed_inventory_count(const MinimedInventory *inv, uint8_t place, MinimedInvItem item);
//! Stock of an item over the places that are on.
uint16_t minimed_inventory_total(const MinimedInventory *inv, MinimedInvItem item);

//! Note that the items in the mask were used. They stay pending until a place is booked.
void minimed_inventory_add_pending(MinimedInventory *inv, uint8_t item_mask);
//! Items with a pending use, as a mask.
uint8_t minimed_inventory_pending_mask(const MinimedInventory *inv);

//! The place to offer for the items in the mask: the place booked from last for the first item,
//! if it is on and holds all of them, else the place with most of the first item that is on and
//! holds all of them. Returns MINIMED_INV_NO_PLACE when no place holds all of them.
uint8_t minimed_inventory_suggest(const MinimedInventory *inv, uint8_t item_mask);

//! Book the pending uses of the items in the mask off one place, and clear them. A count never goes
//! below zero. Returns the items the place did not hold enough of, as a mask.
uint8_t minimed_inventory_book(MinimedInventory *inv, uint8_t place, uint8_t item_mask);
//! Drop the pending uses of the items in the mask, booking nothing.
void minimed_inventory_skip(MinimedInventory *inv, uint8_t item_mask);

//! Items whose total is at or below the level at which a new purchase is due, as a mask.
uint8_t minimed_inventory_low_mask(const MinimedInventory *inv);

//! Store in a fixed little-endian form. Returns the bytes written, 0 if the buffer is too small.
size_t minimed_inventory_serialize(const MinimedInventory *inv, uint8_t *buf, size_t cap);
//! Load a stored form. Returns false, leaving inv as it was, if it is not valid.
bool minimed_inventory_deserialize(MinimedInventory *inv, const uint8_t *buf, size_t len);
