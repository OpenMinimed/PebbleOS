/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "core/minimed_stats.h"

#include <stdbool.h>
#include <stdint.h>

//! The hourly carbohydrate ring, and the newest meal record it holds, survive a reboot in a small
//! file of their own. Without it the multi-day average restarts from the one day the first
//! backfill reads.

//! Read the file. False if there is none, or it is not this version.
bool minimed_carb_store_load(MinimedStatsCarbSnap *snap, uint32_t *hwm_seq);

//! Write it from the launcher task. Copies its arguments first, so the caller's may change.
void minimed_carb_store_save(const MinimedStatsCarbSnap *snap, uint32_t hwm_seq);
