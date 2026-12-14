/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_inventory.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

//! The supply inventory of the firmware: the stock in RAM, its copy on flash, and the events that
//! make the watch ask where to take supplies from. The stock logic is in core/minimed_inventory.c.
//!
//! Every call is safe from any task. The stock sits behind one lock, held for a few stores.

#ifdef CONFIG_MINIMED_INVENTORY

//! Load the stock from flash. Call once at boot, before the first event.
void minimed_inv_load(void);

//! The pump showed a new reservoir (and with it a new infusion set). Notes the use and asks.
void minimed_inv_reservoir_changed(void);

//! The pump reported the start of a sensor session, as the pump's own wall clock reads it. A start
//! later than the one seen before is a new sensor. The first start only sets the baseline.
void minimed_inv_sensor_session(uint32_t pump_start);

//! A copy of the stock, for a menu.
void minimed_inv_get(MinimedInventory *out);

//! Write when a place was last changed, local date and time, "Never" if it was not. A copy from
//! minimed_inv_get() goes in.
void minimed_inv_format_updated(const MinimedInventory *inv, uint8_t place, char *buf, size_t len);

//! Change the stock. Each stores to flash soon after.
void minimed_inv_set_active(uint8_t place, bool active);
void minimed_inv_set_count(uint8_t place, MinimedInvItem item, uint16_t count);

//! Book the pending uses of the items in the mask off a place. Warns when a supply runs low.
//! Returns the items the place did not hold enough of, as a mask.
uint8_t minimed_inv_book(uint8_t place, uint8_t item_mask);
//! Drop the pending uses of the items in the mask.
void minimed_inv_skip(uint8_t item_mask);

//! Ask again where to take the pending supplies from, if any are pending. The window opens
//! without a vibration: the user asked for it, or just answered the previous question.
void minimed_inv_ask(void);

#else

static inline void minimed_inv_load(void) {
}
static inline void minimed_inv_reservoir_changed(void) {
}
static inline void minimed_inv_sensor_session(uint32_t pump_start) {
}

#endif
