/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "applib/graphics/graphics.h"
#include "applib/ui/layer.h"
#include "process_management/pebble_process_md.h"

const PebbleProcessMd *minimed_sake_app_get_info(void);

//! A chevron at the right edge of a menu row that opens a list.
void minimed_app_draw_chevron(GContext *ctx, const Layer *cell);
