/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_sake_app.h"

#ifdef CONFIG_MINIMED_SAKE

#include "applib/app.h"
#include "applib/app_launch_reason.h"
#include "applib/app_timer.h"
#include "applib/fonts/fonts.h"
#include "applib/ui/dialogs/confirmation_dialog.h"
#include "applib/ui/menu_layer.h"
#include "applib/ui/recognizer/swipe.h"
#include "applib/ui/ui.h"
#include "minimed_forecast.h"
#include "minimed_glucose_format.h"
#include "minimed_inventory_ui.h"
#include "minimed_session.h"
#include "minimed_settings.h"

#include <pbl/kernel/malloc.h>

#include <applib/app_malloc.h>
#ifdef CONFIG_MINIMED_SMILEY
#include "minimed_home_ui.h"
#include "minimed_summary_ui.h"
#endif
#include "pbl/util/size.h"
#include "popups/minimed_sake_ui.h"
#include "process_state/app_state/app_state.h"
#include "resource/resource_ids.auto.h"
#include "shell/prefs.h"
#include "system/version.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SAKE_APP_REFRESH_MS      400
#define SAKE_APP_MENU_REFRESH_MS 1000

//! One fixed level of a threshold, with a short note on what it means.
typedef struct {
  uint8_t pct;
  const char *note;
} Level;

//! A threshold picked from fixed levels in a list of its own.
typedef struct {
  const Level *levels;
  uint16_t num_levels;
  uint8_t (*get)(void);
  void (*set)(uint8_t pct);
} LevelList;

//! One row in a submenu: an on/off bit in the alerts or the features settings mask, or a threshold,
//! which opens its list of levels, or the predictor's score reset, which asks first.
typedef struct {
  const char *title;
  bool is_feature;
  uint8_t bit;
  bool is_reset_score;
  const LevelList *levels; //!< not NULL: a threshold
} ToggleItem;

typedef struct {
  const ToggleItem *items;
  uint16_t num_items;
} ToggleList;

static const ToggleItem s_pump_alert_items[] = {
  {"Low", false, MINIMED_ALERT_LOW},
  {"Other", false, MINIMED_ALERT_OTHER},
};
static const ToggleList s_pump_alerts = {s_pump_alert_items, PBL_ARRAY_SIZE(s_pump_alert_items)};

typedef struct {
  Window window;
  MenuLayer menu;
  const LevelList *list;
} LevelWindow;

typedef struct {
  Window window;
  MenuLayer menu;
  const ToggleList *list;
  LevelWindow level;
} ToggleWindow;

typedef struct {
  Window window;
  TextLayer text;
  AppTimer *timer;
  Recognizer *swipe_recognizer;
  char buf[640];
} LogWindow;

#define STATS_ROWS 14

typedef struct {
  Window window;
  MenuLayer menu;
  AppTimer *timer;
  Window *pump_info_window; //!< opened by the last row
  char title[STATS_ROWS][24];
  char value[STATS_ROWS][36];
} StatsWindow;

#define PUMP_INFO_ROWS 5

typedef struct {
  Window window;
  MenuLayer menu;
  AppTimer *timer;
  MinimedPumpInfo info;
} PumpInfoWindow;

#ifdef CONFIG_MINIMED_DEBUG
//! One page of the sensor debug view: a list of rows, each a title and a value, refreshed from
//! the session while it is showing.
typedef struct {
  Window window;
  MenuLayer menu;
  AppTimer *timer;
  MinimedDbgPage page;
  int num_lines;
  MinimedDbgView view;
  MinimedDbgLine lines[MINIMED_DBG_MAX_LINES];
} DebugPageWindow;

//! The raw current and the V counter of the kept samples as two lines, refreshed from the session.
typedef struct {
  Window window;
  Layer layer;
  AppTimer *timer;
  MinimedDbgView *view; //!< shared with the page window
} DebugGraphWindow;

//! The pages to choose from, the graph, and the row that writes them all to the flash log.
typedef struct {
  Window window;
  MenuLayer menu;
  DebugPageWindow *pages;
  DebugGraphWindow *graph;
  bool dumped;
} DebugListWindow;
#endif

typedef struct {
  Window window;
  MenuLayer menu;
  char pump_alerts_summary[32];
  char reminders_summary[24];
  char hypo_summary[20];
#ifdef CONFIG_MINIMED_INVENTORY
  char inventory_summary[16];
#endif
  char meal_summary[20];
  AppTimer *refresh_timer;
  ToggleWindow toggle;
  LogWindow log;
  StatsWindow stats;
  PumpInfoWindow pump_info;
#ifdef CONFIG_MINIMED_DEBUG
  DebugListWindow debug_list;
  DebugPageWindow debug_page;
  DebugGraphWindow debug_graph;
#endif
} MinimedSakeAppData;

static bool prv_item_on(const ToggleItem *item) {
  const uint8_t mask =
      item->is_feature ? minimed_settings_get_features() : minimed_settings_get_alerts();
  return (mask & item->bit) != 0;
}

static void prv_item_toggle(const ToggleItem *item) {
  if (item->is_feature) {
    minimed_settings_set_features(minimed_settings_get_features() ^ item->bit);
  } else {
    minimed_settings_set_alerts(minimed_settings_get_alerts() ^ item->bit);
  }
}

static void prv_init_menu(MenuLayer *menu, Window *window, void *context,
                          const MenuLayerCallbacks *callbacks) {
  menu_layer_init(menu, &window->layer.bounds);
  menu_layer_set_callbacks(menu, context, callbacks);
  const GColor highlight_bg = shell_prefs_get_theme_highlight_color();
  menu_layer_set_highlight_colors(menu, highlight_bg, gcolor_legible_over(highlight_bg));
  menu_layer_set_click_config_onto_window(menu, window);
  // Follow the system's menu settings, like the launcher and Settings do.
  menu_layer_set_scroll_wrap_around(menu, shell_prefs_get_menu_scroll_wrap_around_enable());
  menu_layer_set_scroll_vibe_on_wrap(
      menu, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnWrapAround);
  menu_layer_set_scroll_vibe_on_blocked(
      menu, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnLocked);
  layer_add_child(&window->layer, menu_layer_get_layer(menu));
}

static void prv_window_init(Window *window, const char *name, void *data, WindowHandlers handlers) {
  window_init(window, name);
  window_set_user_data(window, data);
  window_set_window_handlers(window, &handlers);
}

// Log window
//////////////

static void prv_log_refresh(LogWindow *log) {
  snprintf(log->buf, sizeof(log->buf), "%s", minimed_sake_get_log());
  text_layer_set_text(&log->text, log->buf);
}

static void prv_log_timer_cb(void *context) {
  LogWindow *log = context;
  prv_log_refresh(log);
  log->timer = app_timer_register(SAKE_APP_REFRESH_MS, prv_log_timer_cb, log);
}

// Right swipe = swipe-back: acts like the physical Back button. The menus get this from MenuLayer.
static void prv_log_swipe_handler(const Recognizer *recognizer, RecognizerEvent event) {
  if ((event == RecognizerEvent_Completed) &&
      (swipe_recognizer_get_direction(recognizer) == SwipeDirection_Right)) {
    app_window_stack_pop(true);
  }
}

static void prv_log_load(Window *window) {
  LogWindow *log = window_get_user_data(window);
  text_layer_init(&log->text, &window->layer.bounds);
  text_layer_set_font(&log->text, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  layer_add_child(&window->layer, &log->text.layer);
  // The window owns the recognizer and destroys it on unload.
  log->swipe_recognizer =
      swipe_recognizer_create(prv_log_swipe_handler, NULL, SwipeDirection_Right);
  window_attach_recognizer(window, log->swipe_recognizer);
  prv_log_refresh(log);
  log->timer = app_timer_register(SAKE_APP_REFRESH_MS, prv_log_timer_cb, log);
}

static void prv_log_unload(Window *window) {
  LogWindow *log = window_get_user_data(window);
  app_timer_cancel(log->timer);
  log->timer = NULL;
  log->swipe_recognizer = NULL;
  text_layer_deinit(&log->text);
}

// Stats window: the last 24 hours and the pump's consumables
//////////////////////////////////////////////////////////////

static void prv_stats_row(StatsWindow *w, int row, const char *title, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

static void prv_stats_row(StatsWindow *w, int row, const char *title, const char *fmt, ...) {
  strncpy(w->title[row], title, sizeof(w->title[row]) - 1);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(w->value[row], sizeof(w->value[row]), fmt, ap);
  va_end(ap);
}

// Duration in minutes as "6d 4h", or "3h 20m" under a day.
static void prv_stats_duration(char *buf, size_t size, int32_t min) {
  if (min >= 24 * 60) {
    snprintf(buf, size, "%ldd %ldh", (long)(min / (24 * 60)), (long)(min % (24 * 60) / 60));
  } else {
    snprintf(buf, size, "%ldh %02ldm", (long)(min / 60), (long)(min % 60));
  }
}

// Seconds as "42 s ago", "5 min ago" or "2h 05m ago"; "none yet" before the first answer.
static void prv_stats_age(char *buf, size_t size, uint32_t s) {
  if (s == MINIMED_STATS_UNKNOWN_AGE) {
    snprintf(buf, size, "none yet");
  } else if (s < 60) {
    snprintf(buf, size, "%lu s ago", (unsigned long)s);
  } else if (s < 3600) {
    snprintf(buf, size, "%lu min ago", (unsigned long)(s / 60));
  } else {
    snprintf(buf, size, "%luh %02lum ago", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60));
  }
}

static void prv_stats_pct(char *buf, size_t size, uint8_t pct) {
  if (pct == MINIMED_STATS_UNKNOWN_PCT) {
    snprintf(buf, size, "-");
  } else {
    snprintf(buf, size, "%u %%", (unsigned)pct);
  }
}

// The forecast's score since boot: rmse = forecast RMSE, cf = the carry-forward baseline's RMSE
// (both mg/dL), n = scored forecasts.
static void prv_stats_predictor(StatsWindow *w, int row, int32_t first_min) {
#ifdef CONFIG_MINIMED_PREDICTOR
  if (!minimed_settings_feature_enabled(MINIMED_FEATURE_PREDICTOR)) {
    prv_stats_row(w, row, "Forecast", "Off");
    return;
  }
  uint32_t rmse_x10, cf_x10, n;
  minimed_sake_get_pred_score(&rmse_x10, &cf_x10, &n);
  if (n == 0) {
    if (first_min > 0) {
      prv_stats_row(w, row, "Forecast", "no score yet (first in %ld min)", (long)first_min);
    } else {
      prv_stats_row(w, row, "Forecast", "no score yet");
    }
  } else {
    prv_stats_row(w, row, "Forecast", "rmse %lu.%lu cf %lu.%lu n%lu",
                  (unsigned long)(rmse_x10 / 10), (unsigned long)(rmse_x10 % 10),
                  (unsigned long)(cf_x10 / 10), (unsigned long)(cf_x10 % 10), (unsigned long)n);
  }
#else
  prv_stats_row(w, row, "Forecast", "not in this build");
#endif
}

static void prv_stats_refresh(StatsWindow *w) {
  MinimedStatsView v;
  minimed_session_get_stats(&v);
  const MinimedStatsSummary *d = &v.day;
  char buf[20];

  prv_stats_age(buf, sizeof(buf), v.server_sync_age_s);
  prv_stats_row(w, 0, "Last server sync", "%s", buf);
  if (d->glucose_n == 0) {
    prv_stats_row(w, 4, "Time in range", "no data");
    prv_stats_row(w, 5, "Average", "no data");
    prv_stats_row(w, 6, "CV", "no data");
  } else {
    char mean[12];
    minimed_glucose_format(mean, sizeof(mean), (int32_t)d->mean_mgdl,
                           minimed_settings_get_unit_mgdl());
    const unsigned under = (unsigned)((d->low_x10 + 5) / 10);
    const unsigned over = (unsigned)((d->high_x10 + 5) / 10);
    // One row, three lines: prv_stats_draw_row gives it the room.
    prv_stats_row(w, 4, "Time in range", "In %u%%\nUnder %u%%\nOver %u%%",
                  under + over > 100 ? 0 : 100 - under - over, under, over);
    prv_stats_row(w, 5, "Average", "%s %s", mean,
                  minimed_settings_get_unit_mgdl() ? "mg/dL" : "mmol/L");
    prv_stats_row(w, 6, "CV", "%u.%u %%", (unsigned)(d->cv_x10 / 10), (unsigned)(d->cv_x10 % 10));
  }
  prv_stats_pct(buf, sizeof(buf), v.gst_batt_pct);
  prv_stats_row(w, 7, "Sensor battery", "%s", buf);
  prv_stats_pct(buf, sizeof(buf), v.pump_batt_pct);
  prv_stats_row(w, 8, "Pump battery", "%s", buf);
  if (v.sensor_left_min == MINIMED_STATS_UNKNOWN_MIN) {
    prv_stats_row(w, 2, "Sensor left", "-");
  } else {
    prv_stats_duration(buf, sizeof(buf), v.sensor_left_min);
    prv_stats_row(w, 2, "Sensor left", "%s", buf);
  }
  if (v.set_age_min == MINIMED_STATS_UNKNOWN_MIN) {
    prv_stats_row(w, 3, "Set running", "-");
  } else {
    prv_stats_duration(buf, sizeof(buf), v.set_age_min);
    prv_stats_row(w, 3, "Set running", "%s", buf);
  }
  const uint32_t total_cu = d->basal_cu + d->bolus_cu;
  if (d->ins_cov == 0) {
    prv_stats_row(w, 9, "Basal 24h", "no data");
    prv_stats_row(w, 10, "Bolus 24h", "no data");
  } else {
    const unsigned long basal_pct =
        total_cu ? (d->basal_cu * 100 + total_cu / 2) / total_cu : 0;
    prv_stats_row(w, 9, "Basal 24h", "%lu.%02lu U (%lu%%)", (unsigned long)(d->basal_cu / 100),
                  (unsigned long)(d->basal_cu % 100), basal_pct);
    prv_stats_row(w, 10, "Bolus 24h", "%lu.%02lu U (%lu%%)", (unsigned long)(d->bolus_cu / 100),
                  (unsigned long)(d->bolus_cu % 100), total_cu ? 100 - basal_pct : 0);
  }
  prv_stats_predictor(w, 11, v.pred_first_min);
  if (d->carbs_days == 0) {
    prv_stats_row(w, 12, "Carbs average per day", "no data");
  } else {
    prv_stats_row(w, 12, "Carbs average per day", "%u g (%u %s)", (unsigned)d->carbs_avg_g,
                  (unsigned)d->carbs_days, d->carbs_days == 1 ? "day" : "days");
  }
  if (v.reservoir_mu == MINIMED_STATS_UNKNOWN_MIN) {
    prv_stats_row(w, 1, "Tank left", "-");
  } else if (v.tank_min == MINIMED_STATS_UNKNOWN_MIN) {
    prv_stats_row(w, 1, "Tank left", "%ld.%ld U", (long)((v.reservoir_mu + 50) / 1000),
                  (long)((v.reservoir_mu + 50) % 1000 / 100));
  } else {
    prv_stats_duration(buf, sizeof(buf), v.tank_min);
    prv_stats_row(w, 1, "Tank left", "%ld.%ld U, %s%s", (long)((v.reservoir_mu + 50) / 1000),
                  (long)((v.reservoir_mu + 50) % 1000 / 100), d->ins_cov < 100 ? "~" : "", buf);
  }
  // The build that runs, so a flashed image can be identified on the watch itself.
  const char *ver = TINTIN_METADATA.version_short;
  prv_stats_row(w, 13, "Commit", "%s", ver[0] ? ver : "-");
  menu_layer_reload_data(&w->menu);
}

// With the smiley, the menu's first row opens the summary view; the value rows follow it.
#ifdef CONFIG_MINIMED_SMILEY
#define STATS_SUMMARY_ROWS 1
#else
#define STATS_SUMMARY_ROWS 0
#endif

static uint16_t prv_stats_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  return STATS_SUMMARY_ROWS + STATS_ROWS + 1; // one more, for the pump info
}

// The pump info row sits above the last value row (the commit), which stays at the bottom.
#define STATS_PUMP_INFO_ROW (STATS_ROWS - 1)

// The value row of a menu row after the summary row, or -1 for the pump info row.
static int prv_stats_value_row(int row) {
  if (row == STATS_PUMP_INFO_ROW) {
    return -1;
  }
  return row > STATS_PUMP_INFO_ROW ? row - 1 : row;
}

// The time-in-range row has three value lines, which the basic cell cannot draw: title and lines
// are drawn here, and the row is taller.
#define STATS_TIR_ROW   4
#define STATS_TIR_LINES 3

static int16_t prv_stats_cell_height(MenuLayer *menu, MenuIndex *index, void *context) {
  const StatsWindow *w = context;
#ifdef CONFIG_MINIMED_SMILEY
  if (index->row < STATS_SUMMARY_ROWS) {
    return menu_cell_basic_cell_height();
  }
#endif
  const int row = prv_stats_value_row(index->row - STATS_SUMMARY_ROWS);
  if (row == STATS_TIR_ROW && strchr(w->value[row], '\n') != NULL) {
    return fonts_get_font_height(fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD)) +
           STATS_TIR_LINES * fonts_get_font_height(fonts_get_system_font(FONT_KEY_GOTHIC_18)) + 8;
  }
  return menu_cell_basic_cell_height();
}

static void prv_stats_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const StatsWindow *w = context;
#ifdef CONFIG_MINIMED_SMILEY
  if (index->row < STATS_SUMMARY_ROWS) {
    menu_cell_basic_draw(ctx, cell, "Last 7 days", "TIR, CV, average", NULL);
    return;
  }
#endif
  const int row = prv_stats_value_row(index->row - STATS_SUMMARY_ROWS);
  if (row < 0) {
    menu_cell_basic_draw(ctx, cell, "Pump info", "Model, serial, versions", NULL);
    return;
  }
  if (row != STATS_TIR_ROW || strchr(w->value[row], '\n') == NULL) {
    menu_cell_basic_draw(ctx, cell, w->title[row], w->value[row], NULL);
    return;
  }
  const GFont title_font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  const GFont line_font = fonts_get_system_font(FONT_KEY_GOTHIC_18);
  const int16_t title_h = fonts_get_font_height(title_font);
  const int16_t inset = menu_cell_basic_horizontal_inset();
  const GRect bounds = layer_get_bounds_by_value(cell);
  const int16_t width = bounds.size.w - 2 * inset;
  graphics_draw_text(ctx, w->title[row], title_font, GRect(inset, 2, width, title_h),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(ctx, w->value[row], line_font,
                     GRect(inset, 2 + title_h - 2, width, bounds.size.h - title_h),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void prv_stats_menu_select(MenuLayer *menu, MenuIndex *index, void *context) {
  StatsWindow *w = context;
#ifdef CONFIG_MINIMED_SMILEY
  if (index->row < STATS_SUMMARY_ROWS) {
    minimed_summary_ui_push();
    return;
  }
#endif
  if (prv_stats_value_row(index->row - STATS_SUMMARY_ROWS) < 0) {
    app_window_stack_push(w->pump_info_window, true /* animated */);
  }
}

static void prv_stats_timer_cb(void *context) {
  StatsWindow *w = context;
  prv_stats_refresh(w);
  w->timer = app_timer_register(SAKE_APP_MENU_REFRESH_MS * 5, prv_stats_timer_cb, w);
}

static void prv_stats_load(Window *window) {
  StatsWindow *w = window_get_user_data(window);
  prv_init_menu(&w->menu, window, w,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_stats_num_rows,
                  .get_cell_height = prv_stats_cell_height,
                  .draw_row = prv_stats_draw_row,
                  .select_click = prv_stats_menu_select,
                });
  prv_stats_refresh(w);
  w->timer = app_timer_register(SAKE_APP_MENU_REFRESH_MS * 5, prv_stats_timer_cb, w);
}

static void prv_stats_unload(Window *window) {
  StatsWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  w->timer = NULL;
  menu_layer_deinit(&w->menu);
}

// Pump info window: what the pump says about itself
//////////////////////////////////////////////////////////////

static uint16_t prv_pump_info_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  return PUMP_INFO_ROWS;
}

static void prv_pump_info_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index,
                                   void *context) {
  const PumpInfoWindow *w = context;
  static const char *const titles[PUMP_INFO_ROWS] = {
    "Model", "Serial", "Hardware", "Firmware", "System ID"
  };
  const char *const values[PUMP_INFO_ROWS] = {
    w->info.model, w->info.serial, w->info.hardware, w->info.firmware, w->info.system_id
  };
  const char *value = values[index->row];
  menu_cell_basic_draw(ctx, cell, titles[index->row], value[0] ? value : "-", NULL);
}

static void prv_pump_info_refresh(PumpInfoWindow *w) {
  minimed_session_get_pump_info(&w->info);
  menu_layer_reload_data(&w->menu);
}

static void prv_pump_info_timer_cb(void *context) {
  PumpInfoWindow *w = context;
  prv_pump_info_refresh(w);
  w->timer = app_timer_register(SAKE_APP_MENU_REFRESH_MS * 5, prv_pump_info_timer_cb, w);
}

static void prv_pump_info_load(Window *window) {
  PumpInfoWindow *w = window_get_user_data(window);
  prv_init_menu(&w->menu, window, w,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_pump_info_num_rows,
                  .draw_row = prv_pump_info_draw_row,
                });
  prv_pump_info_refresh(w);
  w->timer = app_timer_register(SAKE_APP_MENU_REFRESH_MS * 5, prv_pump_info_timer_cb, w);
}

static void prv_pump_info_unload(Window *window) {
  PumpInfoWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  w->timer = NULL;
  menu_layer_deinit(&w->menu);
}

#ifdef CONFIG_MINIMED_DEBUG
// Sensor debug: what the pump says about its sensor
///////////////////////////////////////////////////////

#define DEBUG_REFRESH_MS (SAKE_APP_MENU_REFRESH_MS * 2)

static uint16_t prv_debug_page_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  const DebugPageWindow *w = context;
  return w->num_lines;
}

static void prv_debug_page_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index,
                                    void *context) {
  const DebugPageWindow *w = context;
  const MinimedDbgLine *line = &w->lines[index->row];
  menu_cell_basic_draw(ctx, cell, line->t, line->v, NULL);
}

static void prv_debug_page_refresh(DebugPageWindow *w) {
  minimed_session_get_debug(&w->view);
  w->num_lines = minimed_debug_page_lines(&w->view, w->page, w->lines, MINIMED_DBG_MAX_LINES);
  menu_layer_reload_data(&w->menu);
}

static void prv_debug_page_timer_cb(void *context) {
  DebugPageWindow *w = context;
  prv_debug_page_refresh(w);
  w->timer = app_timer_register(DEBUG_REFRESH_MS, prv_debug_page_timer_cb, w);
}

static void prv_debug_page_load(Window *window) {
  DebugPageWindow *w = window_get_user_data(window);
  prv_init_menu(&w->menu, window, w,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_debug_page_num_rows,
                  .draw_row = prv_debug_page_draw_row,
                });
  prv_debug_page_refresh(w);
  w->timer = app_timer_register(DEBUG_REFRESH_MS, prv_debug_page_timer_cb, w);
}

static void prv_debug_page_unload(Window *window) {
  DebugPageWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  w->timer = NULL;
  menu_layer_deinit(&w->menu);
}

// The raw current (top) and V counter (bottom) of the real samples, oldest at the left. Each line
// runs from its smallest to its largest value; those and the newest are written on it.
static void prv_debug_graph_line(GContext *ctx, GRect box, const MinimedDbgView *v, bool use_v,
                                 const char *name) {
  const MinimedDebug *d = &v->d;
  int32_t lo = INT32_MAX, hi = INT32_MIN, last = 0;
  for (int i = 0; i < d->sg_n; i++) {
    if (!d->sg[i].has_isig || d->sg[i].sg >= 0x300)
      continue;
    const int32_t y = use_v ? d->sg[i].v_counter : d->sg[i].isig;
    lo = y < lo ? y : lo;
    hi = y > hi ? y : hi;
    last = y;
  }
  char text[28];
  if (hi < lo) {
    snprintf(text, sizeof(text), "%s: no samples", name);
    graphics_draw_text(ctx, text, fonts_get_system_font(FONT_KEY_GOTHIC_14), box,
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    return;
  }
  snprintf(text, sizeof(text), "%s %ld  (%ld..%ld)", name, (long)last, (long)lo, (long)hi);
  graphics_draw_text(ctx, text, fonts_get_system_font(FONT_KEY_GOTHIC_14), box,
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  const int16_t top = box.origin.y + 16, h = box.size.h - 18, w = box.size.w - 2;
  const uint32_t t0 = d->sg[0].when, t1 = d->sg[d->sg_n - 1].when;
  const int32_t span = hi > lo ? hi - lo : 1;
  graphics_context_set_stroke_color(ctx, GColorBlack);
  GPoint prev = GPointZero;
  bool have_prev = false;
  for (int i = 0; i < d->sg_n; i++) {
    if (!d->sg[i].has_isig || d->sg[i].sg >= 0x300) {
      have_prev = false;
      continue;
    }
    const int32_t y = use_v ? d->sg[i].v_counter : d->sg[i].isig;
    const GPoint p =
        GPoint(box.origin.x + 1 +
                   (t1 > t0 ? (int)((uint64_t)(d->sg[i].when - t0) * (uint64_t)w / (t1 - t0)) : 0),
               top + h - (int16_t)((y - lo) * h / span));
    if (have_prev)
      graphics_draw_line(ctx, prev, p);
    prev = p;
    have_prev = true;
  }
}

static void prv_debug_graph_draw(Layer *layer, GContext *ctx) {
  const DebugGraphWindow *w =
      (const DebugGraphWindow *)((const char *)layer - offsetof(DebugGraphWindow, layer));
  const GRect b = layer->bounds;
  const int16_t half = b.size.h * 6 / 10;
  prv_debug_graph_line(ctx, GRect(b.origin.x, b.origin.y, b.size.w, half), w->view, false,
                       "Current");
  prv_debug_graph_line(ctx, GRect(b.origin.x, b.origin.y + half, b.size.w, b.size.h - half),
                       w->view, true, "V counter");
}

static void prv_debug_graph_refresh(DebugGraphWindow *w) {
  minimed_session_get_debug(w->view);
  layer_mark_dirty(&w->layer);
}

static void prv_debug_graph_timer_cb(void *context) {
  DebugGraphWindow *w = context;
  prv_debug_graph_refresh(w);
  w->timer = app_timer_register(DEBUG_REFRESH_MS * 5, prv_debug_graph_timer_cb, w);
}

static void prv_debug_graph_load(Window *window) {
  DebugGraphWindow *w = window_get_user_data(window);
  layer_init(&w->layer, &window->layer.bounds);
  layer_set_update_proc(&w->layer, prv_debug_graph_draw);
  layer_add_child(&window->layer, &w->layer);
  prv_debug_graph_refresh(w);
  w->timer = app_timer_register(DEBUG_REFRESH_MS * 5, prv_debug_graph_timer_cb, w);
}

static void prv_debug_graph_unload(Window *window) {
  DebugGraphWindow *w = window_get_user_data(window);
  app_timer_cancel(w->timer);
  w->timer = NULL;
  layer_deinit(&w->layer);
}

// One row per page, then the graph and the row that writes all pages to the flash log.
static uint16_t prv_debug_list_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  return MinimedDbgPageCount + 2;
}

static void prv_debug_list_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index,
                                    void *context) {
  const DebugListWindow *w = context;
  if (index->row < MinimedDbgPageCount) {
    menu_cell_basic_draw(ctx, cell, minimed_debug_page_name((MinimedDbgPage)index->row), NULL,
                         NULL);
    minimed_app_draw_chevron(ctx, cell);
  } else if (index->row == MinimedDbgPageCount) {
    menu_cell_basic_draw(ctx, cell, "Raw current graph", "Current and V counter", NULL);
    minimed_app_draw_chevron(ctx, cell);
  } else {
    menu_cell_basic_draw(ctx, cell, "Write to log", w->dumped ? "Written" : "All pages and samples",
                         NULL);
  }
}

static void prv_debug_list_select(MenuLayer *menu, MenuIndex *index, void *context) {
  DebugListWindow *w = context;
  if (index->row < MinimedDbgPageCount) {
    w->pages->page = (MinimedDbgPage)index->row;
    app_window_stack_push(&w->pages->window, true /* animated */);
    return;
  }
  if (index->row == MinimedDbgPageCount) {
    app_window_stack_push(&w->graph->window, true /* animated */);
    return;
  }
  minimed_session_debug_dump(&w->pages->view, w->pages->lines);
  w->dumped = true;
  menu_layer_reload_data(menu);
}

static void prv_debug_list_load(Window *window) {
  DebugListWindow *w = window_get_user_data(window);
  prv_init_menu(&w->menu, window, w,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_debug_list_num_rows,
                  .draw_row = prv_debug_list_draw_row,
                  .select_click = prv_debug_list_select,
                });
  w->dumped = false;
}

static void prv_debug_list_unload(Window *window) {
  DebugListWindow *w = window_get_user_data(window);
  menu_layer_deinit(&w->menu);
}
#endif

// Toggle submenu
//////////////////

static uint16_t prv_toggle_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  const ToggleWindow *toggle = context;
  return toggle->list->num_items;
}

static void prv_toggle_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const ToggleWindow *toggle = context;
  const ToggleItem *item = &toggle->list->items[index->row];
  char pct[8];
  const char *value;
  if (item->is_reset_score) {
    value = NULL;
  } else if (item->levels) {
    snprintf(pct, sizeof(pct), "%u%%", (unsigned)item->levels->get());
    value = pct;
  } else {
    value = prv_item_on(item) ? "On" : "Off";
  }
  menu_cell_basic_draw(ctx, cell, item->title, value, NULL);
  if (item->levels) {
    minimed_app_draw_chevron(ctx, cell);
  }
}

// Level list
//////////////

static uint16_t prv_level_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  const LevelWindow *w = context;
  return w->list->num_levels;
}

// A radio button at the right edge of a row, filled on the level in use.
static void prv_draw_radio(GContext *ctx, const Layer *cell, bool on) {
  const GRect bounds = layer_get_bounds_by_value(cell);
  const GPoint centre = GPoint(bounds.size.w - 14, bounds.size.h / 2);
  const GColor color = menu_cell_layer_is_highlighted(cell)
                           ? gcolor_legible_over(shell_prefs_get_theme_highlight_color())
                           : GColorBlack;
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_fill_color(ctx, color);
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_circle(ctx, centre, 7);
  if (on) {
    graphics_fill_circle(ctx, centre, 3);
  }
}

static void prv_level_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const LevelWindow *w = context;
  const Level *level = &w->list->levels[index->row];
  char pct[8];
  snprintf(pct, sizeof(pct), "%u%%", (unsigned)level->pct);
  menu_cell_basic_draw(ctx, cell, pct, level->note, NULL);
  prv_draw_radio(ctx, cell, level->pct == w->list->get());
}

static void prv_level_select(MenuLayer *menu, MenuIndex *index, void *context) {
  const LevelWindow *w = context;
  w->list->set(w->list->levels[index->row].pct);
  app_window_stack_pop(true /* animated */);
}

static void prv_level_load(Window *window) {
  LevelWindow *w = window_get_user_data(window);
  prv_init_menu(&w->menu, window, w,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_level_num_rows,
                  .draw_row = prv_level_draw_row,
                  .select_click = prv_level_select,
                });
  // Start on the level in use.
  const uint8_t cur = w->list->get();
  for (uint16_t i = 0; i < w->list->num_levels; i++) {
    if (w->list->levels[i].pct == cur) {
      menu_layer_set_selected_index(&w->menu, MenuIndex(0, i), MenuRowAlignCenter, false);
      break;
    }
  }
}

static void prv_level_unload(Window *window) {
  LevelWindow *w = window_get_user_data(window);
  menu_layer_deinit(&w->menu);
}

static void prv_level_push(LevelWindow *w, const LevelList *list) {
  w->list = list;
  app_window_stack_push(&w->window, true /* animated */);
}

static void prv_reset_confirm(ClickRecognizerRef recognizer, void *context) {
  minimed_forecast_reset_score();
  confirmation_dialog_pop(context);
}

static void prv_reset_decline(ClickRecognizerRef recognizer, void *context) {
  confirmation_dialog_pop(context);
}

static void prv_reset_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, prv_reset_confirm);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_reset_decline);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_reset_decline);
}

static void prv_reset_push(void) {
  ConfirmationDialog *confirmation = confirmation_dialog_create("Reset score");
  Dialog *dialog = confirmation_dialog_get_dialog(confirmation);
  dialog_set_text(dialog, "Reset forecast score?");
  dialog_set_icon(dialog, RESOURCE_ID_GENERIC_WARNING_LARGE);
  confirmation_dialog_set_click_config_provider(confirmation, prv_reset_click_config);
  app_confirmation_dialog_push(confirmation);
}

static void prv_toggle_select(MenuLayer *menu, MenuIndex *index, void *context) {
  ToggleWindow *toggle = context;
  const ToggleItem *item = &toggle->list->items[index->row];
  if (item->is_reset_score) {
    prv_reset_push();
    return;
  }
  if (item->levels) {
    prv_level_push(&toggle->level, item->levels);
    return;
  }
  prv_item_toggle(item);
  menu_layer_reload_data(menu);
}

static void prv_toggle_load(Window *window) {
  ToggleWindow *toggle = window_get_user_data(window);
  prv_init_menu(&toggle->menu, window, toggle,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_toggle_num_rows,
                  .draw_row = prv_toggle_draw_row,
                  .select_click = prv_toggle_select,
                });
}

static void prv_toggle_unload(Window *window) {
  ToggleWindow *toggle = window_get_user_data(window);
  menu_layer_deinit(&toggle->menu);
}

static void prv_toggle_push(ToggleWindow *toggle, const ToggleList *list) {
  toggle->list = list;
  app_window_stack_push(&toggle->window, true);
}

// Forget pump confirmation
////////////////////////////

static void prv_forget_confirm(ClickRecognizerRef recognizer, void *context) {
  minimed_sake_forget_pump();
  confirmation_dialog_pop(context);
}

static void prv_forget_decline(ClickRecognizerRef recognizer, void *context) {
  confirmation_dialog_pop(context);
}

static void prv_forget_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, prv_forget_confirm);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_forget_decline);
  window_single_click_subscribe(BUTTON_ID_BACK, prv_forget_decline);
}

// For when the "Mobile PB" device has been removed on the pump and reconnect can never succeed.
static void prv_forget_push(void) {
  ConfirmationDialog *confirmation = confirmation_dialog_create("Forget pump");
  Dialog *dialog = confirmation_dialog_get_dialog(confirmation);
  dialog_set_text(dialog, "Forget pump? Re-pair needed");
  dialog_set_icon(dialog, RESOURCE_ID_GENERIC_WARNING_LARGE);
  confirmation_dialog_set_click_config_provider(confirmation, prv_forget_click_config);
  app_confirmation_dialog_push(confirmation);
}

// Root menu
/////////////

//! A root menu row: an on/off row for a MINIMED_FEATURE_* bit, or one with its own handlers. A
//! feature that can be compiled out keeps its row and handlers in one #ifdef.
typedef struct {
  const char *title;
  uint8_t feature;                                   //!< nonzero: toggles this feature in place
  const char *(*subtitle)(MinimedSakeAppData *data); //!< NULL: no subtitle
  void (*select)(MinimedSakeAppData *data);
  bool submenu; //!< opens a list of settings: drawn with an arrow
} RootItem;

static void prv_log_select(MinimedSakeAppData *data) {
  app_window_stack_push(&data->log.window, true);
}

static const char *prv_mode_subtitle(MinimedSakeAppData *data) {
  if (minimed_sake_get_mode() != MinimedSakeModeDual)
    return "Off (phone only)";
  if (!minimed_sake_pump_paired())
    return "On, not paired";
  return minimed_sake_pump_connected() ? "On, connected" : "On, searching";
}

static void prv_mode_select(MinimedSakeAppData *data) {
  minimed_sake_toggle_mode();
}

// The titles of the switched-on items of a list, or "Off".
static const char *prv_on_summary(char *buf, size_t size, const ToggleList *list) {
  buf[0] = '\0';
  for (uint16_t i = 0; i < list->num_items; i++) {
    const ToggleItem *item = &list->items[i];
    if (prv_item_on(item)) {
      const size_t len = strlen(buf);
      snprintf(buf + len, size - len, "%s%s", len ? ", " : "", item->title);
    }
  }
  return buf[0] ? buf : "Off";
}

static const char *prv_pump_alerts_subtitle(MinimedSakeAppData *data) {
  return prv_on_summary(data->pump_alerts_summary, sizeof(data->pump_alerts_summary),
                        &s_pump_alerts);
}

static void prv_pump_alerts_select(MinimedSakeAppData *data) {
  prv_toggle_push(&data->toggle, &s_pump_alerts);
}

static const ToggleItem s_reminder_items[] = {
  {"Set", true, MINIMED_FEATURE_SET_REMINDER},
  {"Sensor", true, MINIMED_FEATURE_SENSOR_ALERT},
  {"Tank", true, MINIMED_FEATURE_TANK_ALERT},
};
static const ToggleList s_reminders = {s_reminder_items, PBL_ARRAY_SIZE(s_reminder_items)};

static const char *prv_reminders_subtitle(MinimedSakeAppData *data) {
  return prv_on_summary(data->reminders_summary, sizeof(data->reminders_summary), &s_reminders);
}

static void prv_reminders_select(MinimedSakeAppData *data) {
  prv_toggle_push(&data->toggle, &s_reminders);
}

#ifdef CONFIG_MINIMED_HYPO
// From fewer needless alerts to more lows caught; 32% is the model's validated cut-off.
static const Level s_hypo_levels[] = {
  {50, "Fewest alerts"},
  {40, "Fewer alerts"},
  {32, "Default"},
  {20, "Most lows caught"},
};
static const LevelList s_hypo_level_list = {
  s_hypo_levels,
  PBL_ARRAY_SIZE(s_hypo_levels),
  minimed_settings_get_hypo_treat_pct,
  minimed_settings_set_hypo_treat_pct,
};

static const ToggleItem s_hypo_items[] = {
  {"Enabled", true, MINIMED_FEATURE_HYPO},
  {"Alert", false, MINIMED_ALERT_HYPO_MODEL},
  {"Alert in DND", false, MINIMED_ALERT_HYPO_DND_BYPASS},
  {"Alert and band at", .levels = &s_hypo_level_list},
};
static const ToggleList s_hypo = {s_hypo_items, PBL_ARRAY_SIZE(s_hypo_items)};

// The hypo model reads the forecast's window, so it cannot run without it.
static const char *prv_hypo_subtitle(MinimedSakeAppData *data) {
  if (!minimed_settings_feature_enabled(MINIMED_FEATURE_PREDICTOR))
    return "Needs forecast";
  if (!prv_item_on(&s_hypo_items[0]))
    return "Disabled";
  snprintf(data->hypo_summary, sizeof(data->hypo_summary), "Active, at %u%%",
           (unsigned)minimed_settings_get_hypo_treat_pct());
  return data->hypo_summary;
}

static void prv_hypo_select(MinimedSakeAppData *data) {
  prv_toggle_push(&data->toggle, &s_hypo);
}
#endif

#ifdef CONFIG_MINIMED_MEAL
// Alerts a day on one wearer's history; 15% is the default.
static const Level s_meal_levels[] = {
  {21, "1 in 2 days"},
  {15, "1 a day, default"},
  {12, "2 a day"},
  {10, "2-3 a day"},
};
static const LevelList s_meal_level_list = {
  s_meal_levels,
  PBL_ARRAY_SIZE(s_meal_levels),
  minimed_settings_get_meal_alert_pct,
  minimed_settings_set_meal_alert_pct,
};

static const ToggleItem s_meal_items[] = {
  {"Enabled", true, MINIMED_FEATURE_MEAL},
  {"Alert", false, MINIMED_ALERT_MEAL},
  {"Alert at", .levels = &s_meal_level_list},
};
static const ToggleList s_meal = {s_meal_items, PBL_ARRAY_SIZE(s_meal_items)};

// The detector reads the forecast's window, so it cannot run without it.
static const char *prv_meal_subtitle(MinimedSakeAppData *data) {
  if (!minimed_settings_feature_enabled(MINIMED_FEATURE_PREDICTOR))
    return "Needs forecast";
  if (!prv_item_on(&s_meal_items[0]))
    return "Disabled";
  if (!prv_item_on(&s_meal_items[1]))
    return "Alert off";
  snprintf(data->meal_summary, sizeof(data->meal_summary), "Alert at %u%%",
           (unsigned)minimed_settings_get_meal_alert_pct());
  return data->meal_summary;
}

static void prv_meal_select(MinimedSakeAppData *data) {
  prv_toggle_push(&data->toggle, &s_meal);
}
#endif

#ifdef CONFIG_MINIMED_PREDICTOR
static const ToggleItem s_predictor_items[] = {
  {"Enabled", true, MINIMED_FEATURE_PREDICTOR},
  {"Reset score", .is_reset_score = true},
};
static const ToggleList s_predictor = {s_predictor_items, PBL_ARRAY_SIZE(s_predictor_items)};

static const char *prv_predictor_subtitle(MinimedSakeAppData *data) {
  return minimed_settings_feature_enabled(MINIMED_FEATURE_PREDICTOR) ? "On" : "Off";
}

static void prv_predictor_select(MinimedSakeAppData *data) {
  prv_toggle_push(&data->toggle, &s_predictor);
}
#endif

#ifdef CONFIG_MINIMED_INVENTORY
static const char *prv_inventory_subtitle(MinimedSakeAppData *data) {
  minimed_inventory_ui_summary(data->inventory_summary, sizeof(data->inventory_summary));
  return data->inventory_summary;
}

static void prv_inventory_select(MinimedSakeAppData *data) {
  minimed_inventory_ui_push();
}
#endif

static const char *prv_unit_subtitle(MinimedSakeAppData *data) {
  return minimed_settings_get_unit_mgdl() ? "mg/dL" : "mmol/L";
}

static void prv_unit_select(MinimedSakeAppData *data) {
  minimed_settings_set_unit_mgdl(!minimed_settings_get_unit_mgdl());
}

static void prv_forget_select(MinimedSakeAppData *data) {
  prv_forget_push();
}

#ifdef CONFIG_MINIMED_DEBUG
static void prv_debug_select(MinimedSakeAppData *data) {
  app_window_stack_push(&data->debug_list.window, true /* animated */);
}
#endif

static void prv_stats_select(MinimedSakeAppData *data) {
  app_window_stack_push(&data->stats.window, true /* animated */);
}

#ifdef CONFIG_MINIMED_SMILEY
static void prv_overview_select(MinimedSakeAppData *data) {
  minimed_home_ui_push(NULL);
}
#endif

// Most used first, then the alerts, then the settings, and the rare and risky rows last.
static const RootItem s_root_items[] = {
#ifdef CONFIG_MINIMED_SMILEY
  // Must stay first: prv_handle_init hides it when the home screen is the first window.
  {"Overview", 0, NULL, prv_overview_select},
#endif
  {"Details", 0, NULL, prv_stats_select},
#ifdef CONFIG_MINIMED_INVENTORY
  {"Supplies", 0, prv_inventory_subtitle, prv_inventory_select, true},
#endif
  {"Pump alerts", 0, prv_pump_alerts_subtitle, prv_pump_alerts_select, true},
#ifdef CONFIG_MINIMED_HYPO
  {"Low prediction", 0, prv_hypo_subtitle, prv_hypo_select, true},
#endif
#ifdef CONFIG_MINIMED_MEAL
  {"Meal detector", 0, prv_meal_subtitle, prv_meal_select, true},
#endif
  {"Reminders", 0, prv_reminders_subtitle, prv_reminders_select, true},
#ifdef CONFIG_MINIMED_PREDICTOR
  {"Forecast", 0, prv_predictor_subtitle, prv_predictor_select, true},
#endif
  {"Glucose unit", 0, prv_unit_subtitle, prv_unit_select},
  {"Pump link", 0, prv_mode_subtitle, prv_mode_select},
#ifdef CONFIG_MINIMED_DEBUG
  {"Sensor debug", 0, NULL, prv_debug_select, true},
#endif
  {"Log", 0, NULL, prv_log_select},
  {"Forget pump", 0, NULL, prv_forget_select},
};

//! Rows of s_root_items not shown, from the top.
static uint16_t s_root_skip;

static uint16_t prv_root_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  return PBL_ARRAY_SIZE(s_root_items) - s_root_skip;
}

// A chevron at the right edge of a row that opens a list of settings.
void minimed_app_draw_chevron(GContext *ctx, const Layer *cell) {
  const GRect bounds = layer_get_bounds_by_value(cell);
  const int16_t x = bounds.size.w - 12;
  const int16_t y = bounds.size.h / 2;
  graphics_context_set_stroke_color(
      ctx, menu_cell_layer_is_highlighted(cell)
               ? gcolor_legible_over(shell_prefs_get_theme_highlight_color())
               : GColorBlack);
  graphics_context_set_stroke_width(ctx, 2);
  graphics_draw_line(ctx, GPoint(x, y - 5), GPoint(x + 5, y));
  graphics_draw_line(ctx, GPoint(x + 5, y), GPoint(x, y + 5));
}

static void prv_root_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const RootItem *item = &s_root_items[index->row + s_root_skip];
  const char *subtitle = NULL;
  if (item->feature) {
    subtitle = minimed_settings_feature_enabled(item->feature) ? "On" : "Off";
  } else if (item->subtitle) {
    subtitle = item->subtitle(context);
  }
  menu_cell_basic_draw(ctx, cell, item->title, subtitle, NULL);
  if (item->submenu) {
    minimed_app_draw_chevron(ctx, cell);
  }
}

static void prv_root_select(MenuLayer *menu, MenuIndex *index, void *context) {
  const RootItem *item = &s_root_items[index->row + s_root_skip];
  if (item->feature) {
    minimed_settings_set_features(minimed_settings_get_features() ^ item->feature);
  } else {
    item->select(context);
  }
  menu_layer_reload_data(menu);
}

static void prv_root_load(Window *window) {
  MinimedSakeAppData *data = window_get_user_data(window);
  prv_init_menu(&data->menu, window, data,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_root_num_rows,
                  .draw_row = prv_root_draw_row,
                  .select_click = prv_root_select,
                });
}

// Redraw once a second while the menu is showing, so the Mode row follows the pump link.
static void prv_root_refresh_cb(void *context) {
  MinimedSakeAppData *data = context;
  menu_layer_reload_data(&data->menu);
  data->refresh_timer = app_timer_register(SAKE_APP_MENU_REFRESH_MS, prv_root_refresh_cb, data);
}

// Also covers coming back from a submenu, whose subtitle may have changed.
static void prv_root_appear(Window *window) {
  prv_root_refresh_cb(window_get_user_data(window));
}

static void prv_root_disappear(Window *window) {
  MinimedSakeAppData *data = window_get_user_data(window);
  app_timer_cancel(data->refresh_timer);
  data->refresh_timer = NULL;
}

static void prv_root_unload(Window *window) {
  MinimedSakeAppData *data = window_get_user_data(window);
  menu_layer_deinit(&data->menu);
}

static void prv_handle_init(void) {
  MinimedSakeAppData *data = app_malloc_check(sizeof(MinimedSakeAppData));
  memset(data, 0, sizeof(*data));
  app_state_set_user_data(data);

  prv_window_init(&data->log.window, WINDOW_NAME("MiniMed Log"), &data->log,
                  (WindowHandlers){.load = prv_log_load, .unload = prv_log_unload});
  prv_window_init(&data->stats.window, WINDOW_NAME("MiniMed Stats"), &data->stats,
                  (WindowHandlers){.load = prv_stats_load, .unload = prv_stats_unload});
  prv_window_init(&data->pump_info.window, WINDOW_NAME("MiniMed Pump Info"), &data->pump_info,
                  (WindowHandlers){.load = prv_pump_info_load, .unload = prv_pump_info_unload});
  data->stats.pump_info_window = &data->pump_info.window;
#ifdef CONFIG_MINIMED_DEBUG
  prv_window_init(&data->debug_page.window, WINDOW_NAME("MiniMed Sensor Debug Page"),
                  &data->debug_page,
                  (WindowHandlers){.load = prv_debug_page_load, .unload = prv_debug_page_unload});
  prv_window_init(&data->debug_list.window, WINDOW_NAME("MiniMed Sensor Debug"), &data->debug_list,
                  (WindowHandlers){.load = prv_debug_list_load, .unload = prv_debug_list_unload});
  prv_window_init(&data->debug_graph.window, WINDOW_NAME("MiniMed Sensor Graph"),
                  &data->debug_graph,
                  (WindowHandlers){.load = prv_debug_graph_load, .unload = prv_debug_graph_unload});
  data->debug_list.pages = &data->debug_page;
  data->debug_list.graph = &data->debug_graph;
  data->debug_graph.view = &data->debug_page.view;
#endif
  prv_window_init(&data->toggle.window, WINDOW_NAME("MiniMed Toggles"), &data->toggle,
                  (WindowHandlers){.load = prv_toggle_load, .unload = prv_toggle_unload});
  prv_window_init(&data->toggle.level.window, WINDOW_NAME("MiniMed Levels"), &data->toggle.level,
                  (WindowHandlers){.load = prv_level_load, .unload = prv_level_unload});
  prv_window_init(&data->window, WINDOW_NAME("MiniMed App"), data,
                  (WindowHandlers){
                    .load = prv_root_load,
                    .appear = prv_root_appear,
                    .disappear = prv_root_disappear,
                    .unload = prv_root_unload,
                  });
  s_root_skip = 0; // a system app's statics outlive a launch
#ifdef CONFIG_MINIMED_SMILEY
  if (app_launch_reason() == APP_LAUNCH_QUICK_LAUNCH) {
    // Quick Launch wants the overview: the home screen opens first, and its Down button opens
    // this menu, so the menu needs no Overview row.
    s_root_skip = 1;
    minimed_home_ui_push(&data->window);
    return;
  }
  // From the launcher the menu opens first, with the Overview as its first row.
#endif
  app_window_stack_push(&data->window, true /* animated */);
}

static void prv_handle_deinit(void) {
  app_free(app_state_get_user_data());
}

static void s_main(void) {
  prv_handle_init();
  app_event_loop();
  prv_handle_deinit();
}

const PebbleProcessMd *minimed_sake_app_get_info(void) {
  // The install id is looked up by UUID. Without one the app runs with an invalid id and takes no
  // part in the system touch navigation, which only system apps with a valid id join.
  static const PebbleProcessMdSystem s_info = {
    .common =
        {
          .main_func = s_main,
          // UUID: 08136455-d1f8-4713-98e5-83f6cde0eea0
          .uuid =
              {0x08, 0x13, 0x64, 0x55, 0xd1, 0xf8, 0x47, 0x13, 0x98, 0xe5, 0x83, 0xf6, 0xcd, 0xe0,
               0xee, 0xa0},
        },
    .name = "MiniMed App",
  };
  return (const PebbleProcessMd *)&s_info;
}

#endif
