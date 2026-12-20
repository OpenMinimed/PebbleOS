/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_smiley.h"

#ifdef CONFIG_MINIMED_SMILEY

#include "applib/graphics/graphics.h"
#include "pbl/util/size.h"

#include <string.h>

// clang-format off
// The art: one head for all faces, plus a few parts per face. '.' is transparent.
// k outline, f fill, s shade, w white, r red, b tear, c jewel, o gold.
static const char *const s_head[MINIMED_SMILEY_SIZE] = {
  "........................",
  ".........kkkkkk.........",
  "......kkkffffffkkk......",
  ".....kffffffffffffk.....",
  "....kfwwfffffffffffk....",
  "...kfwffffffffffffffk...",
  "..kfwfffffffffffffffsk..",
  "..kfwfffffffffffffffsk..",
  "..kffffffffffffffffffk..",
  ".kfffffffffffffffffffsk.",
  ".kfffffffffffffffffffsk.",
  ".kfffffffffffffffffffsk.",
  ".kfffffffffffffffffffsk.",
  ".kffffffffffffffffffssk.",
  ".kffffffffffffffffffssk.",
  "..kffffffffffffffffssk..",
  "..kffffffffffffffffssk..",
  "..kfffffffffffffffsssk..",
  "...kfffffffffffffsssk...",
  "....kffffffffffssssk....",
  ".....kssfffffsssssk.....",
  "......kkksssssskkk......",
  ".........kkkkkk.........",
  "........................",
};

typedef struct {
  int8_t x, y;
  uint8_t h;
  const char *const *rows;
} Part;

#define PART(x, y, rows) {x, y, PBL_ARRAY_SIZE(rows), rows}

static const char *const s_brow_sad_left[] = {"...kk", ".kk..", "k...."};
static const char *const s_brow_sad_right[] = {"kk...", "..kk.", "....k"};
static const char *const s_eye_small[] = {"kk", "kk"};
static const char *const s_tear[] = {".b.", "bbb", "bwb", ".b."};
static const char *const s_frown_deep[] = {"..kkkk..", ".k....k.", "k......k", "k......k"};

static const char *const s_eye_dot[] = {"kk", "kk", "kk"};
static const char *const s_frown[] = {"..kkkk..", "kk....kk"};

static const char *const s_smile[] = {"k........k", "k........k", ".kk....kk.", "...kkkk..."};

static const char *const s_eye_arc[] = {".kk.", "k..k"};
static const char *const s_cheek[] = {"rr"};
static const char *const s_laugh[] = {
  "kkkkkkkkkkkk",
  "kwwwwwwwwwwk",
  ".kkkkkkkkkk.",
  ".kkkrrrrkkk.",
  "..kkrrrrkk..",
  "....kkkk....",
};

static const char *const s_crown[] = {
  "o....oo....o",
  "oo..oooo..oo",
  "oooooooooooo",
  "oroooccoooro",
  "kkkkkkkkkkkk",
};
static const char *const s_shades[] = {
  "kkkkkkkkkkkkkkkkkk",
  ".kkwkkk....kkwkkk.",
  ".kwkkkk....kwkkkk.",
  "..kkkk......kkkk..",
};
static const char *const s_grin[] = {
  "k..........k",
  "kkkkkkkkkkkk",
  ".kwwwwwwwwk.",
  "..kwwwwwwk..",
  "...kkkkkk...",
};
static const char *const s_sparkle[] = {".o.", "ooo", ".o."};
// clang-format on

static const Part s_very_sad[] = {
  PART(5, 6, s_brow_sad_left), PART(14, 6, s_brow_sad_right), PART(7, 9, s_eye_small),
  PART(15, 9, s_eye_small),    PART(5, 11, s_tear),           PART(8, 15, s_frown_deep),
};
static const Part s_sad[] = {
  PART(7, 7, s_eye_dot),
  PART(15, 7, s_eye_dot),
  PART(8, 16, s_frown),
};
static const Part s_happy[] = {
  PART(7, 7, s_eye_dot),
  PART(15, 7, s_eye_dot),
  PART(7, 14, s_smile),
};
static const Part s_very_happy[] = {
  PART(6, 8, s_eye_arc), PART(14, 8, s_eye_arc), PART(3, 12, s_cheek),
  PART(19, 12, s_cheek), PART(6, 13, s_laugh),
};
static const Part s_perfect[] = {
  PART(6, 0, s_crown),    PART(3, 8, s_shades),    PART(6, 14, s_grin),    PART(0, 1, s_sparkle),
  PART(21, 2, s_sparkle), PART(21, 20, s_sparkle), PART(0, 21, s_sparkle),
};

static const struct {
  const Part *parts;
  uint8_t num_parts;
  uint8_t fill;  //!< GColor8 ARGB of 'f' on a colour screen
  uint8_t shade; //!< and of 's'
} s_faces[MinimedSmileyCount] = {
  {s_very_sad, PBL_ARRAY_SIZE(s_very_sad), GColorSunsetOrangeARGB8, GColorDarkCandyAppleRedARGB8},
  {s_sad, PBL_ARRAY_SIZE(s_sad), GColorChromeYellowARGB8, GColorWindsorTanARGB8},
  {s_happy, PBL_ARRAY_SIZE(s_happy), GColorYellowARGB8, GColorChromeYellowARGB8},
  {s_very_happy, PBL_ARRAY_SIZE(s_very_happy), GColorBrightGreenARGB8, GColorIslamicGreenARGB8},
  {s_perfect, PBL_ARRAY_SIZE(s_perfect), GColorYellowARGB8, GColorChromeYellowARGB8},
};

static char prv_art_pixel(MinimedSmiley face, int x, int y) {
  char ch = s_head[y][x];
  for (unsigned i = 0; i < s_faces[face].num_parts; i++) {
    const Part *p = &s_faces[face].parts[i];
    const int dx = x - p->x;
    const int dy = y - p->y;
    if (dx >= 0 && dy >= 0 && dy < p->h && dx < (int)strlen(p->rows[dy]) &&
        p->rows[dy][dx] != '.') {
      ch = p->rows[dy][dx];
    }
  }
  return ch;
}

// The screen colour of an art pixel as GColor8 ARGB; 0 (clear) for a transparent one. On a black
// and white screen the face is white and everything drawn on it is black.
static uint8_t prv_color(MinimedSmiley face, int x, int y) {
  if (face >= MinimedSmileyCount) {
    return s_head[y][x] == 'k' ? GColorLightGrayARGB8 : GColorClearARGB8;
  }
  switch (prv_art_pixel(face, x, y)) {
    case 'k':
      return GColorBlackARGB8;
    case 'w':
      return GColorWhiteARGB8;
    case 'f':
      return PBL_IF_COLOR_ELSE(s_faces[face].fill, GColorWhiteARGB8);
    case 's':
      return PBL_IF_COLOR_ELSE(s_faces[face].shade, GColorWhiteARGB8);
    case 'r':
      return PBL_IF_COLOR_ELSE(GColorRedARGB8, GColorBlackARGB8);
    case 'b':
    case 'c':
      return PBL_IF_COLOR_ELSE(GColorVividCeruleanARGB8, GColorBlackARGB8);
    case 'o':
      return PBL_IF_COLOR_ELSE(GColorChromeYellowARGB8, GColorBlackARGB8);
    default:
      return GColorClearARGB8;
  }
}

void minimed_smiley_draw(GContext *ctx, GPoint origin, MinimedSmiley face, int16_t scale) {
  for (int y = 0; y < MINIMED_SMILEY_SIZE; y++) {
    // One rectangle per run of a colour.
    int start = 0;
    uint8_t run = prv_color(face, 0, y);
    for (int x = 1; x <= MINIMED_SMILEY_SIZE; x++) {
      const uint8_t color = x < MINIMED_SMILEY_SIZE ? prv_color(face, x, y) : GColorClearARGB8;
      if (color == run && x < MINIMED_SMILEY_SIZE) {
        continue;
      }
      if (run != GColorClearARGB8) {
        graphics_context_set_fill_color(ctx, (GColor){.argb = run});
        graphics_fill_rect(ctx, &GRect(origin.x + start * scale, origin.y + y * scale,
                                       (x - start) * scale, scale));
      }
      start = x;
      run = color;
    }
  }
}

#endif // CONFIG_MINIMED_SMILEY
