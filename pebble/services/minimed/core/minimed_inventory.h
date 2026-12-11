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

#define MINIMED_INV_PLACES   3
#define MINIMED_INV_NO_PLACE 0xFF

typedef enum {
  MINIMED_INV_INSULIN, //!< a vial, a cartridge or whatever holds it; a part is a decimal
  MINIMED_INV_RESERVOIR,
  MINIMED_INV_SET, //!< infusion set
  MINIMED_INV_SENSOR,
  MINIMED_INV_PEN,     //!< prefilled pen, counted by hand only; a part is a decimal
  MINIMED_INV_NEEDLE,  //!< pen needle, counted by hand only
  MINIMED_INV_SOLVENT, //!< adhesive remover (medical benzine), by hand only; a part is a decimal
  MINIMED_INV_TAPE,    //!< adhesive tape, by hand only
  MINIMED_INV_ITEM_COUNT,
} MinimedInvItem;

//! The items that a pump event uses up and that warn when low. The ones after them are counted by
//! hand only: no event books them and they never warn.
#define MINIMED_INV_EVENT_ITEMS (MINIMED_INV_SENSOR + 1)

//! A count is stored in the unit of its item: whole pieces, or tenths of a piece for the items with
//! a decimal. Use the item functions below to show or to limit one.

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
  uint32_t updated[MINIMED_INV_PLACES]; //!< when the counts of a place changed last, UTC seconds
} MinimedInventory;

//! Size of the stored form.
#define MINIMED_INV_BLOB_SIZE                                                         \
  (2 + 2 * MINIMED_INV_ITEM_COUNT + 2 * MINIMED_INV_PLACES * MINIMED_INV_ITEM_COUNT + \
   4 * MINIMED_INV_PLACES)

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

//! Note when the counts of a place changed. The caller passes the time, so the core stays free of
//! a clock. 0 means never.
void minimed_inventory_touch(MinimedInventory *inv, uint8_t place, uint32_t now);
uint32_t minimed_inventory_updated(const MinimedInventory *inv, uint8_t place);

//! The name of an item, for the menus.
const char *minimed_inventory_item_name(MinimedInvItem item);
//! Stored units in one piece: 10 for an item with a decimal, else 1.
uint16_t minimed_inventory_item_scale(MinimedInvItem item);
//! The largest count of an item: 999 pieces, or 999.9 for an item with a decimal.
uint16_t minimed_inventory_item_max(MinimedInvItem item);
//! Write a count as text, "25" or "2.5". Returns the length, as snprintf does.
int minimed_inventory_format(MinimedInvItem item, uint16_t count, char *buf, size_t len);

//! Set a count, cut to the maximum of the item.
bool minimed_inventory_set_count(MinimedInventory *inv, uint8_t place, MinimedInvItem item,
                                 uint16_t count);
//! Change a count by delta, kept between 0 and the maximum of the item.
bool minimed_inventory_adjust(MinimedInventory *inv, uint8_t place, MinimedInvItem item, int delta);
uint16_t minimed_inventory_count(const MinimedInventory *inv, uint8_t place, MinimedInvItem item);
//! Stock of an item over the places that are on, in its unit.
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
