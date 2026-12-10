/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>

//! The inventory menus of the MiniMed app: the places and the stock of each, with the totals.
//! App task only.
void minimed_inventory_ui_push(void);

//! One line for the root menu: the pending uses, or whether the feature is in use.
void minimed_inventory_ui_summary(char *buf, size_t len);
