/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "applib/ui/window.h"

//! The home screen of the MiniMed app: the face of the last 24 hours with its numbers on top, and
//! how much of the sensor and of the infusion set is used up at the bottom. The Down button pushes
//! `menu`, the menu of every other view, and a hint says so. `menu` may be NULL when the menu is
//! already below on the stack: the Down button then does nothing. App task only.
void minimed_home_ui_push(Window *menu);
