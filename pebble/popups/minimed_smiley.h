/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "applib/graphics/gtypes.h"
#include "minimed_days.h"

//! Faces are square, this many pixels a side at scale 1.
#define MINIMED_SMILEY_SIZE 24

//! From sad to happy, numbered like the faces of minimed_days.h. The last one is only for 100 %
//! time in range.
typedef enum {
  MinimedSmileyVerySad,
  MinimedSmileySad,
  MinimedSmileyHappy,
  MinimedSmileyVeryHappy,
  MinimedSmileyPerfect = MINIMED_FACE_PERFECT,
  MinimedSmileyCount = MINIMED_FACE_COUNT,
} MinimedSmiley;

//! Draw a face with its top left corner at `origin`, each art pixel `scale` screen pixels wide.
//! MinimedSmileyCount draws an empty ring, for a day without data.
void minimed_smiley_draw(GContext *ctx, GPoint origin, MinimedSmiley face, int16_t scale);
