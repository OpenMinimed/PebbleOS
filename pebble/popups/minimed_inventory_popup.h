/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! Ask which place to take the pending supplies from, in a window over the watchface. The choices
//! are the places that are on, "Not now" (the use stays pending) and "Skip" (the use is dropped).
//! Does nothing when nothing is pending or a window is up already. KernelMain only.
void minimed_inventory_popup_push(void);
