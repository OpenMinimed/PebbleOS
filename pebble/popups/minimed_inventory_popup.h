/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

//! Ask which place to take the pending supplies from, in a window over the watchface. The choices
//! are the places that are on, "Not now" (the use stays pending) and "Skip" (the use is dropped).
//! Does nothing when nothing is pending or a window is up already. KernelMain only.
//! A pump event pushes with \a alert true, so the watch vibrates. A user who opened the menu and
//! selected "Book pending" already knows, so that push passes false and stays quiet.
void minimed_inventory_popup_push(bool alert);
