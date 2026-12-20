/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_summary_ui.h"

#ifdef CONFIG_MINIMED_SMILEY

#include "applib/app_malloc.h"
#include "applib/app_timer.h"
#include "applib/fonts/fonts.h"
#include "applib/graphics/graphics.h"
#include "applib/graphics/text.h"
#include "applib/ui/recognizer/swipe.h"
#include "applib/ui/ui.h"
#include "minimed_glucose_format.h"
#include "minimed_session.h"
#include "minimed_settings.h"
#include "popups/minimed_smiley.h"
#include "shell/system_theme.h"

#include <stdio.h>
#include <string.h>

#define SUMMARY_REFRESH_MS 5000

typedef struct {
  Window window;
  Layer layer;
  AppTimer *timer;
  Recognizer *swipe_recognizer;
  MinimedFaceHistory history;
} SummaryWindow;

static void prv_refresh(SummaryWindow *w) {
  minimed_session_get_faces(&w->history);
  layer_mark_dirty(&w->layer);
}

static void prv_text(GContext *ctx, const char *text, const char *font_key, GRect box,
                     GTextAlignment align) {
  graphics_draw_text(ctx, text, fonts_get_system_font(font_key), box,
                     GTextOverflowModeTrailingEllipsis, align, NULL);
}

// The columns of a row, left to right: the weekday, a small face, and three figures aligned right.
#define COL_DAY_W 22
#define COL_TIR_W 36
#define COL_CV_W  34
#define COL_AVG_W 38
#define COL_GAP   2

// The last seven days, the day before today first: a small face and the figures of each day.
static void prv_draw(Layer *layer, GContext *ctx) {
  const SummaryWindow *w = window_get_user_data(layer_get_window(layer));
  const GRect bounds = layer->bounds;
  const int16_t width = bounds.size.w;
  const int16_t height = bounds.size.h;
  const int days = MINIMED_FACE_HISTORY_DAYS;
  const int16_t pad = PBL_IF_ROUND_ELSE(24, 4);
  const int16_t header_h = 18;
  int16_t row_h = (height - 2 * pad - header_h) / days;
  if (row_h > 28) {
    row_h = 28;
  }
  const int16_t total =
      COL_DAY_W + MINIMED_SMILEY_SIZE + COL_TIR_W + COL_CV_W + COL_AVG_W + 4 * COL_GAP;
  const int16_t x_day = (width - total) / 2;
  const int16_t x_face = x_day + COL_DAY_W + COL_GAP;
  const int16_t x_tir = x_face + MINIMED_SMILEY_SIZE + COL_GAP;
  const int16_t x_cv = x_tir + COL_TIR_W + COL_GAP;
  const int16_t x_avg = x_cv + COL_CV_W + COL_GAP;
  const bool mgdl = minimed_settings_get_unit_mgdl();

  graphics_context_set_text_color(ctx, system_theme_get_fg_color()); // white in dark mode
  prv_text(ctx, "TIR", FONT_KEY_GOTHIC_14, GRect(x_tir, pad, COL_TIR_W, header_h),
           GTextAlignmentRight);
  prv_text(ctx, "CV", FONT_KEY_GOTHIC_14, GRect(x_cv, pad, COL_CV_W, header_h),
           GTextAlignmentRight);
  prv_text(ctx, "Avg", FONT_KEY_GOTHIC_14, GRect(x_avg, pad, COL_AVG_W, header_h),
           GTextAlignmentRight);

  static const char *const weekday[] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
  for (int row = 0; row < days; row++) {
    const int idx = days - 1 - row; // the newest day on top
    const MinimedDayFigures *f = &w->history.day[idx];
    const int16_t y = pad + header_h + row * row_h;
    const int16_t text_y = y + (row_h - 22) / 2 - 2;
    // Day 0 was a Thursday.
    const unsigned wday = (w->history.today - days + idx + 4) % 7;
    prv_text(ctx, weekday[wday], FONT_KEY_GOTHIC_18, GRect(x_day, text_y, COL_DAY_W, 22),
             GTextAlignmentLeft);
    minimed_smiley_draw(ctx, GPoint(x_face, y + (row_h - MINIMED_SMILEY_SIZE) / 2),
                        (MinimedSmiley)f->face, 1);
    char tir[8] = "-", cv[8] = "-", avg[12] = "-";
    if (f->n > 0) {
      // Rounded down: 100 % only with no reading out of range.
      snprintf(tir, sizeof(tir), "%u%%", (unsigned)(f->in_x10 / 10));
      snprintf(cv, sizeof(cv), "%u%%", (unsigned)((f->cv_x10 + 5) / 10));
      minimed_glucose_format(avg, sizeof(avg), f->mean_mgdl, mgdl);
    }
    prv_text(ctx, tir, FONT_KEY_GOTHIC_18, GRect(x_tir, text_y, COL_TIR_W, 22),
             GTextAlignmentRight);
    prv_text(ctx, cv, FONT_KEY_GOTHIC_18, GRect(x_cv, text_y, COL_CV_W, 22), GTextAlignmentRight);
    prv_text(ctx, avg, FONT_KEY_GOTHIC_18, GRect(x_avg, text_y, COL_AVG_W, 22),
             GTextAlignmentRight);
  }
}

static void prv_timer_cb(void *context) {
  SummaryWindow *w = context;
  prv_refresh(w);
  w->timer = app_timer_register(SUMMARY_REFRESH_MS, prv_timer_cb, w);
}

// Right swipe = the Back button, as in the menus.
static void prv_swipe(const Recognizer *recognizer, RecognizerEvent event) {
  if ((event == RecognizerEvent_Completed) &&
      (swipe_recognizer_get_direction(recognizer) == SwipeDirection_Right)) {
    app_window_stack_pop(true);
  }
}

static void prv_load(Window *window) {
  SummaryWindow *w = window_get_user_data(window);
  layer_init(&w->layer, &window->layer.bounds);
  layer_set_update_proc(&w->layer, prv_draw);
  layer_add_child(&window->layer, &w->layer);
  prv_refresh(w);
  w->timer = app_timer_register(SUMMARY_REFRESH_MS, prv_timer_cb, w);
  // The window owns the recognizer and destroys it on unload.
  w->swipe_recognizer = swipe_recognizer_create(prv_swipe, NULL, SwipeDirection_Right);
  window_attach_recognizer(window, w->swipe_recognizer);
}

static void prv_unload(Window *window) {
  SummaryWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  layer_deinit(&w->layer);
  window_deinit(window);
  app_free(w);
}

void minimed_summary_ui_push(void) {
  SummaryWindow *w = app_zalloc_check(sizeof(SummaryWindow));
  window_init(&w->window, WINDOW_NAME("MiniMed Summary"));
  window_set_user_data(&w->window, w);
  window_set_window_handlers(&w->window, &(WindowHandlers){.load = prv_load, .unload = prv_unload});
  app_window_stack_push(&w->window, true /* animated */);
}

#endif // CONFIG_MINIMED_SMILEY
