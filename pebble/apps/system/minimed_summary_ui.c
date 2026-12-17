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
#include "shell/system_theme.h"

#include <stdio.h>
#include <string.h>

#define SUMMARY_REFRESH_MS 5000

typedef struct {
  Window window;
  Layer layer;
  AppTimer *timer;
  Recognizer *swipe_recognizer;
  MinimedStatsSummary day; //!< the last 24 hours
  MinimedFaceHistory history;
} SummaryWindow;

static void prv_refresh(SummaryWindow *w) {
  MinimedStatsView view;
  minimed_session_get_stats(&view);
  w->day = view.day;
  minimed_session_get_faces(&w->history);
  layer_mark_dirty(&w->layer);
}

MinimedSmiley minimed_summary_ui_today(void) {
  MinimedStatsView view;
  minimed_session_get_stats(&view);
  return (MinimedSmiley)minimed_face(&view.day, MINIMED_FACE_NOW_MIN_N);
}

static void prv_text(GContext *ctx, const char *text, const char *font_key, GRect box) {
  graphics_draw_text(ctx, text, fonts_get_system_font(font_key), box,
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void prv_draw(Layer *layer, GContext *ctx) {
  const SummaryWindow *w = window_get_user_data(layer_get_window(layer));
  const MinimedStatsSummary *d = &w->day;
  const GRect bounds = layer->bounds;
  const int16_t width = bounds.size.w;
  const int16_t height = bounds.size.h;
  const int16_t top = PBL_IF_ROUND_ELSE(8, 0);
  const int16_t scale = height >= 228 ? 5 : 3;
  const int16_t face_size = MINIMED_SMILEY_SIZE * scale;

  graphics_context_set_text_color(ctx, system_theme_get_fg_color()); // white in dark mode
  // With gaps in the data, say how much of the window the face is from.
  char title[32] = "Last 24 h";
  if (d->glucose_n > 0 && d->glucose_n < MINIMED_FACE_DAY_MIN_N) {
    snprintf(title, sizeof(title), "Last 24 h (%u%% data)", (unsigned)d->glucose_cov);
  }
  prv_text(ctx, title, FONT_KEY_GOTHIC_18_BOLD, GRect(0, top, width, 22));
  minimed_smiley_draw(ctx, GPoint((width - face_size) / 2, top + 22),
                      (MinimedSmiley)minimed_face(d, MINIMED_FACE_NOW_MIN_N), scale);

  char text[64] = "No data yet";
  if (d->glucose_n > 0) {
    char mean[12];
    const bool mgdl = minimed_settings_get_unit_mgdl();
    minimed_glucose_format(mean, sizeof(mean), d->mean_mgdl, mgdl);
    // Rounded down: 100 % only with no reading out of range.
    snprintf(text, sizeof(text), "TIR %u%%   CV %u%%\nAvg %s %s", (unsigned)(d->in_x10 / 10),
             (unsigned)((d->cv_x10 + 5) / 10), mean, mgdl ? "mg/dL" : "mmol/L");
  }
  prv_text(ctx, text, FONT_KEY_GOTHIC_18, GRect(0, top + 20 + face_size, width, 40));

  // The days before today, oldest on the left.
  static const char *const weekday[] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
  const int days = MINIMED_FACE_HISTORY_DAYS;
  const int16_t gap = PBL_IF_ROUND_ELSE(1, 4);
  const int16_t fit = width / days;
  const int16_t stride = MINIMED_SMILEY_SIZE + gap < fit ? MINIMED_SMILEY_SIZE + gap : fit;
  const int16_t x0 = (width - (days - 1) * stride - MINIMED_SMILEY_SIZE) / 2;
  const int16_t y = height - PBL_IF_ROUND_ELSE(60, 41);
  for (int i = 0; i < days; i++) {
    const int16_t x = x0 + i * stride;
    minimed_smiley_draw(ctx, GPoint(x, y), (MinimedSmiley)w->history.face[i], 1);
    // Day 0 was a Thursday.
    const unsigned wday = (w->history.today - days + i + 4) % 7;
    prv_text(ctx, weekday[wday], FONT_KEY_GOTHIC_14,
             GRect(x - 2, y + MINIMED_SMILEY_SIZE - 1, MINIMED_SMILEY_SIZE + 4, 16));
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
