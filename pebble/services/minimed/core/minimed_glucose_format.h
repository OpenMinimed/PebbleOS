/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

//! Glucose as display text, in mmol/L or mg/dL. Pure, like the rest of core/.

//! mg/dL to tenths of mmol/L, rounded half up, with the pump's own constant (18.0182, not the
//! textbook 18.0156), so the number matches the pump's display at the rounding edges.
int32_t minimed_glucose_mmol_tenths(int32_t mgdl);

//! "5.3" (mmol/L) or "96" (mg/dL, `mgdl_unit` true). No unit text.
void minimed_glucose_format(char *out, size_t size, int32_t mgdl, bool mgdl_unit);
