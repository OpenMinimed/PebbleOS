/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_home_ui.h"

#ifdef CONFIG_MINIMED_SMILEY

#include "applib/app_malloc.h"
#include "applib/app_timer.h"
#include "applib/fonts/fonts.h"
#include "applib/graphics/graphics.h"
#include "applib/graphics/text.h"
#include "applib/ui/ui.h"
#include "minimed_gauge.h"
#include "minimed_glucose_format.h"
#include "minimed_session.h"
#include "minimed_settings.h"
#include "popups/minimed_smiley.h"
#include "shell/system_theme.h"

#include <stdio.h>
#include <string.h>

#define HOME_REFRESH_MS 5000

#define GAUGE_LABEL_H 20 //!< the line over a bar
#define GAUGE_BAR_H   12
#define GAUGE_BLOCK_H (GAUGE_LABEL_H + GAUGE_BAR_H + 8)

typedef struct {
  Window window;
  Layer layer;
  AppTimer *timer;
  Window *menu;
  MinimedStatsView view;
} HomeWindow;

static void prv_refresh(HomeWindow *w) {
  minimed_session_get_stats(&w->view);
  layer_mark_dirty(&w->layer);
}

static void prv_text(GContext *ctx, const char *text, const char *font_key, GRect box,
                     GTextAlignment align) {
  graphics_draw_text(ctx, text, fonts_get_system_font(font_key), box,
                     GTextOverflowModeTrailingEllipsis, align, NULL);
}

// One gauge: its name and percent on top, a bar under them filled to the percent. The fill takes
// the colour of the percent, one step per percent.
static void prv_draw_gauge(GContext *ctx, GRect area, const char *name, uint8_t pct,
                           int32_t left_min) {
  char left[12] = "";
  if (left_min != MINIMED_STATS_UNKNOWN_MIN) {
    minimed_gauge_format_left(left, sizeof(left), left_min);
  }
  char value[8] = "-";
  if (pct != MINIMED_GAUGE_UNKNOWN) {
    snprintf(value, sizeof(value), "%u%%", (unsigned)pct);
  }
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  // The name at the left, the time left in the middle, the percent at the right.
  prv_text(ctx, name, FONT_KEY_GOTHIC_18,
           GRect(area.origin.x, area.origin.y, area.size.w, GAUGE_LABEL_H), GTextAlignmentLeft);
  prv_text(ctx, left, FONT_KEY_GOTHIC_18,
           GRect(area.origin.x, area.origin.y, area.size.w, GAUGE_LABEL_H), GTextAlignmentCenter);
  prv_text(ctx, value, FONT_KEY_GOTHIC_18_BOLD,
           GRect(area.origin.x, area.origin.y, area.size.w, GAUGE_LABEL_H), GTextAlignmentRight);

  const GRect bar =
      GRect(area.origin.x, area.origin.y + GAUGE_LABEL_H + 2, area.size.w, GAUGE_BAR_H);
  graphics_context_set_fill_color(ctx,
                                  system_theme_is_dark_mode() ? GColorDarkGray : GColorLightGray);
  graphics_fill_round_rect(ctx, &bar, GAUGE_BAR_H / 2, GCornersAll);
  if (pct == MINIMED_GAUGE_UNKNOWN || pct == 0) {
    return;
  }
  uint8_t rgb[3];
  minimed_gauge_rgb(pct, rgb);
  graphics_context_set_fill_color(ctx, GColorFromRGB(rgb[0], rgb[1], rgb[2]));
  // At least the round cap, so a first percent still shows.
  int16_t fill = (int16_t)(bar.size.w * pct / 100);
  if (fill < GAUGE_BAR_H) {
    fill = GAUGE_BAR_H;
  }
  graphics_fill_round_rect(ctx, &GRect(bar.origin.x, bar.origin.y, fill, bar.size.h),
                           GAUGE_BAR_H / 2, GCornersAll);
}

static void prv_draw(Layer *layer, GContext *ctx) {
  const HomeWindow *w = window_get_user_data(layer_get_window(layer));
  const MinimedStatsSummary *d = &w->view.day;
  const GRect bounds = layer->bounds;
  const int16_t width = bounds.size.w;
  const int16_t height = bounds.size.h;
  const int16_t margin = PBL_IF_ROUND_ELSE(34, 10);
  const int16_t scale = height >= 250 ? 4 : (height >= 228 ? 3 : 2);
  const int16_t face_size = MINIMED_SMILEY_SIZE * scale;
  const int16_t top = PBL_IF_ROUND_ELSE(28, 8);

  // Top: the face of the last 24 hours, and its numbers beside it.
  minimed_smiley_draw(ctx, GPoint(margin, top),
                      (MinimedSmiley)minimed_face(d, MINIMED_FACE_NOW_MIN_N), scale);
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  const int16_t text_x = margin + face_size + 8;
  const int16_t text_w = width - text_x - margin;
  if (d->glucose_n == 0) {
    prv_text(ctx, "No data yet", FONT_KEY_GOTHIC_18, GRect(text_x, top + 4, text_w, 40),
             GTextAlignmentLeft);
  } else {
    const bool mgdl = minimed_settings_get_unit_mgdl();
    char mean[12];
    minimed_glucose_format(mean, sizeof(mean), d->mean_mgdl, mgdl);
    char line[24];
    // Rounded down: 100 % only with no reading out of range.
    snprintf(line, sizeof(line), "TIR %u%%", (unsigned)(d->in_x10 / 10));
    prv_text(ctx, line, FONT_KEY_GOTHIC_24_BOLD, GRect(text_x, top - 4, text_w, 30),
             GTextAlignmentLeft);
    snprintf(line, sizeof(line), "CV %u%%", (unsigned)((d->cv_x10 + 5) / 10));
    prv_text(ctx, line, FONT_KEY_GOTHIC_18, GRect(text_x, top + 24, text_w, 22),
             GTextAlignmentLeft);
    snprintf(line, sizeof(line), "Avg %s", mean);
    prv_text(ctx, line, FONT_KEY_GOTHIC_18, GRect(text_x, top + 46, text_w, 22),
             GTextAlignmentLeft);
    prv_text(ctx, mgdl ? "mg/dL" : "mmol/L", FONT_KEY_GOTHIC_14,
             GRect(text_x, top + 68, text_w, 18), GTextAlignmentLeft);
  }

  // Bottom: the two gauges, with a hint that Down opens the menu under them.
  const int16_t bottom_pad = PBL_IF_ROUND_ELSE(40, 24);
  const int16_t gauges_top = height - bottom_pad - 2 * GAUGE_BLOCK_H;
  const int16_t gauge_w = width - 2 * margin;
  prv_draw_gauge(ctx, GRect(margin, gauges_top, gauge_w, GAUGE_BLOCK_H), "Sensor",
                 w->view.sensor_used_pct, w->view.sensor_left_min);
  // The set has no end of its own: what is left of its life from the day it was started.
  const int32_t set_left_min = w->view.set_age_min == MINIMED_STATS_UNKNOWN_MIN
                                   ? MINIMED_STATS_UNKNOWN_MIN
                                   : MINIMED_SET_LIFE_MIN - w->view.set_age_min;
  prv_draw_gauge(ctx, GRect(margin, gauges_top + GAUGE_BLOCK_H, gauge_w, GAUGE_BLOCK_H), "Set",
                 w->view.set_used_pct, set_left_min);

  if (w->menu) {
    const GPoint tip = GPoint(width / 2, height - PBL_IF_ROUND_ELSE(22, 8));
    graphics_context_set_stroke_color(ctx, system_theme_get_fg_color());
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_line(ctx, GPoint(tip.x - 6, tip.y - 4), tip);
    graphics_draw_line(ctx, GPoint(tip.x + 6, tip.y - 4), tip);
  }
}

static void prv_timer_cb(void *context) {
  HomeWindow *w = context;
  prv_refresh(w);
  w->timer = app_timer_register(HOME_REFRESH_MS, prv_timer_cb, w);
}

static void prv_down(ClickRecognizerRef recognizer, void *context) {
  HomeWindow *w = context;
  if (w->menu) {
    app_window_stack_push(w->menu, true /* animated */);
  }
}

static void prv_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_down);
}

static void prv_load(Window *window) {
  HomeWindow *w = window_get_user_data(window);
  layer_init(&w->layer, &window->layer.bounds);
  layer_set_update_proc(&w->layer, prv_draw);
  layer_add_child(&window->layer, &w->layer);
  prv_refresh(w);
  w->timer = app_timer_register(HOME_REFRESH_MS, prv_timer_cb, w);
}

// Back from the menu: the numbers may have moved.
static void prv_appear(Window *window) {
  prv_refresh(window_get_user_data(window));
}

static void prv_unload(Window *window) {
  HomeWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  layer_deinit(&w->layer);
  window_deinit(window);
  app_free(w);
}

void minimed_home_ui_push(Window *menu) {
  HomeWindow *w = app_zalloc_check(sizeof(HomeWindow));
  w->menu = menu;
  window_init(&w->window, WINDOW_NAME("MiniMed Home"));
  window_set_user_data(&w->window, w);
  window_set_click_config_provider_with_context(&w->window, prv_click_config, w);
  window_set_window_handlers(
      &w->window, &(WindowHandlers){.load = prv_load, .appear = prv_appear, .unload = prv_unload});
  app_window_stack_push(&w->window, true /* animated */);
}

#endif // CONFIG_MINIMED_SMILEY
