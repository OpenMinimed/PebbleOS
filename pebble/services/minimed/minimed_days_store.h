/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "minimed_days.h"

#include <stdint.h>

//! The days behind the faces, in a file of its own, with the time of the last all-in-range popup.

//! Leaves both untouched when there is nothing saved.
void minimed_days_store_load(MinimedDays *days, uint32_t *popup_at);

//! Write a copy of both, on KernelMain.
void minimed_days_store_save(const MinimedDays *days, uint32_t popup_at);
