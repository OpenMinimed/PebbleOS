/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_inventory_ui.h"

#ifdef CONFIG_MINIMED_INVENTORY

#include "applib/app_malloc.h"
#include "applib/app_timer.h"
#include "applib/ui/selection_layer.h"
#include "applib/ui/ui.h"
#include "minimed_inventory_service.h"
#include "minimed_sake_app.h"
#include "process_state/app_state/app_state.h"
#include "shell/prefs.h"

#include <stdio.h>
#include <string.h>

typedef struct {
  Window list_window;
  MenuLayer list_menu;
  Window detail_window;
  MenuLayer detail_menu;
  MinimedInventory inv; //!< a copy, refreshed whenever a window shows or the stock changes
  uint8_t place;        //!< the place of the detail window, MINIMED_INV_NO_PLACE for the totals
  AppTimer *timer;      //!< list refresh timer
} InventoryUi;

// Like the root menu of the MiniMed app: redraw each second while the list shows.
#define INV_LIST_REFRESH_MS 1000

static void prv_init_menu(MenuLayer *menu, Window *window, void *context,
                          const MenuLayerCallbacks *callbacks) {
  menu_layer_init(menu, &window->layer.bounds);
  menu_layer_set_callbacks(menu, context, callbacks);
  const GColor highlight_bg = shell_prefs_get_theme_highlight_color();
  menu_layer_set_highlight_colors(menu, highlight_bg, gcolor_legible_over(highlight_bg));
  menu_layer_set_click_config_onto_window(menu, window);
  layer_add_child(&window->layer, menu_layer_get_layer(menu));
}

static uint8_t prv_pending_uses(const MinimedInventory *inv) {
  uint8_t pending = 0;
  for (int item = 0; item < MINIMED_INV_ITEM_COUNT; item++) {
    if (inv->pending[item] > pending) {
      pending = inv->pending[item];
    }
  }
  return pending;
}

void minimed_inventory_ui_summary(char *buf, size_t len) {
  MinimedInventory inv;
  minimed_inv_get(&inv);
  const uint8_t pending = prv_pending_uses(&inv);
  if (pending > 0) {
    snprintf(buf, len, "%u to book", (unsigned)pending);
  } else if (minimed_inventory_configured(&inv)) {
    snprintf(buf, len, "%u place%s", (unsigned)minimed_inventory_num_active(&inv),
             minimed_inventory_num_active(&inv) == 1 ? "" : "s");
  } else {
    snprintf(buf, len, "Off");
  }
}

// Detail window
/////////////////

static uint16_t prv_detail_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  const InventoryUi *ui = context;
  // A place: the switch, its items, and the time of its last change.
  return ui->place == MINIMED_INV_NO_PLACE ? MINIMED_INV_ITEM_COUNT : 2 + MINIMED_INV_ITEM_COUNT;
}

static void prv_detail_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const InventoryUi *ui = context;
  char value[24];
  int row = index->row;
  if (ui->place != MINIMED_INV_NO_PLACE) {
    if (row == 0) {
      menu_cell_basic_draw(ctx, cell, "Active",
                           minimed_inventory_is_active(&ui->inv, ui->place) ? "On" : "Off", NULL);
      return;
    }
    if (row > MINIMED_INV_ITEM_COUNT) {
      minimed_inv_format_updated(&ui->inv, ui->place, value, sizeof(value));
      menu_cell_basic_draw(ctx, cell, "Last updated", value, NULL);
      return;
    }
    row--;
    minimed_inventory_format((MinimedInvItem)row,
                             minimed_inventory_count(&ui->inv, ui->place, (MinimedInvItem)row),
                             value, sizeof(value));
  } else {
    minimed_inventory_format((MinimedInvItem)row,
                             minimed_inventory_total(&ui->inv, (MinimedInvItem)row), value,
                             sizeof(value));
  }
  menu_cell_basic_draw(ctx, cell, minimed_inventory_item_name((MinimedInvItem)row), value, NULL);
}

// Count editor
////////////////

// Laid out like the system's time pickers: a large title, the value in wide cells, the one in
// focus in the theme's highlight colour.
#if PBL_DISPLAY_HEIGHT >= 200
#define EDIT_TITLE_FONT FONT_KEY_GOTHIC_28_BOLD
#define EDIT_CELL_FONT  FONT_KEY_GOTHIC_36_BOLD
#define EDIT_NOTE_FONT  FONT_KEY_GOTHIC_24_BOLD
#define EDIT_CELL_H     54
#else
#define EDIT_TITLE_FONT FONT_KEY_GOTHIC_24_BOLD
#define EDIT_CELL_FONT  FONT_KEY_GOTHIC_28_BOLD
#define EDIT_NOTE_FONT  FONT_KEY_GOTHIC_18_BOLD
#define EDIT_CELL_H     40
#endif
#define EDIT_MARGIN   PBL_IF_RECT_ELSE(8, 26)
#define EDIT_CELL_GAP 4

//! One cell for a whole count, two (the whole pieces, then the tenths) for a count with a decimal.
//! Up and Down change the cell in focus, OK goes to the next cell and saves on the last one, Back
//! leaves without a change.
typedef struct {
  Window window;
  StatusBarLayer status;
  TextLayer title;
  TextLayer note;
  SelectionLayer selection;
  InventoryUi *ui;
  uint16_t value; //!< in units of 1/scale
  uint16_t start;
  uint16_t max;
  uint16_t scale;
  uint8_t item;
  uint8_t place;
  bool accepted;
  char cell_text[8];
} CountEdit;

static char *prv_count_cell_text(unsigned index, void *context) {
  CountEdit *edit = context;
  if (index == 0) {
    snprintf(edit->cell_text, sizeof(edit->cell_text), "%u", (unsigned)(edit->value / edit->scale));
  } else {
    snprintf(edit->cell_text, sizeof(edit->cell_text), ".%u", (unsigned)(edit->value % edit->scale));
  }
  return edit->cell_text;
}

// The whole pieces step by one piece, the tenths by one tenth without carrying into the pieces.
static void prv_count_step(CountEdit *edit, unsigned index, int delta) {
  const int whole = edit->value / edit->scale;
  const int frac = edit->value % edit->scale;
  int value;
  if (index == 0) {
    value = (whole + delta) * edit->scale + frac;
  } else {
    if (frac + delta < 0 || frac + delta >= edit->scale) {
      return;
    }
    value = edit->value + delta;
  }
  if (value < 0 || value > edit->max) {
    return;
  }
  edit->value = (uint16_t)value;
}

static void prv_count_inc(unsigned index, void *context) {
  prv_count_step(context, index, 1);
}

static void prv_count_dec(unsigned index, void *context) {
  prv_count_step(context, index, -1);
}

static void prv_count_complete(void *context) {
  CountEdit *edit = context;
  edit->accepted = true;
  app_window_stack_pop(true /* animated */);
}

static void prv_count_text_init(TextLayer *text, Window *window, const GRect *frame,
                                const char *font_key, const char *str) {
  text_layer_init_with_parameters(text, frame, str, fonts_get_system_font(font_key), GColorBlack,
                                  GColorClear, GTextAlignmentCenter,
                                  GTextOverflowModeTrailingEllipsis);
  layer_add_child(&window->layer, &text->layer);
}

static void prv_count_load(Window *window) {
  CountEdit *edit = window_get_user_data(window);
  const GRect bounds = window->layer.bounds;
  const int16_t width = bounds.size.w - 2 * EDIT_MARGIN;
  const int16_t cell_y = bounds.size.h / 2 - EDIT_CELL_H / 2;

  prv_count_text_init(&edit->title, window, &GRect(EDIT_MARGIN, bounds.size.h / 7, width, 36),
                      EDIT_TITLE_FONT, minimed_inventory_item_name((MinimedInvItem)edit->item));
  prv_count_text_init(&edit->note, window,
                      &GRect(EDIT_MARGIN, cell_y + EDIT_CELL_H + 6, width, 30), EDIT_NOTE_FONT,
                      minimed_inventory_place_name(edit->place));

  const bool decimal = edit->scale > 1;
  SelectionLayer *selection = &edit->selection;
  selection_layer_init(selection, &GRect(EDIT_MARGIN, cell_y, width, EDIT_CELL_H), decimal ? 2 : 1);
  if (decimal) {
    const int16_t whole_w = (width - EDIT_CELL_GAP) * 3 / 5;
    selection_layer_set_cell_width(selection, 0, whole_w);
    selection_layer_set_cell_width(selection, 1, width - EDIT_CELL_GAP - whole_w);
  } else {
    selection_layer_set_cell_width(selection, 0, width);
  }
  selection_layer_set_cell_padding(selection, EDIT_CELL_GAP);
  selection_layer_set_font(selection, fonts_get_system_font(EDIT_CELL_FONT));
  selection_layer_set_active_bg_color(
      selection, PBL_IF_COLOR_ELSE(shell_prefs_get_theme_highlight_color(), GColorBlack));
  selection_layer_set_inactive_bg_color(selection, GColorDarkGray);
  selection_layer_set_callbacks(selection, edit,
                                (SelectionLayerCallbacks){
                                  .get_cell_text = prv_count_cell_text,
                                  .complete = prv_count_complete,
                                  .increment = prv_count_inc,
                                  .decrement = prv_count_dec,
                                });
  selection_layer_set_click_config_onto_window(selection, window);
  layer_add_child(&window->layer, &selection->layer);

  status_bar_layer_init(&edit->status);
  status_bar_layer_set_colors(&edit->status, GColorClear, GColorBlack);
  layer_add_child(&window->layer, &edit->status.layer);
}

static void prv_count_unload(Window *window) {
  CountEdit *edit = window_get_user_data(window);
  if (edit->accepted && edit->value != edit->start) {
    minimed_inv_set_count(edit->place, (MinimedInvItem)edit->item, edit->value);
    minimed_inv_get(&edit->ui->inv);
    menu_layer_reload_data(&edit->ui->detail_menu);
  }
  status_bar_layer_deinit(&edit->status);
  selection_layer_deinit(&edit->selection);
  text_layer_deinit(&edit->note);
  text_layer_deinit(&edit->title);
  app_free(edit);
}

static void prv_edit_count(InventoryUi *ui, uint8_t item) {
  CountEdit *edit = app_zalloc_check(sizeof(*edit));
  edit->ui = ui;
  edit->item = item;
  edit->place = ui->place;
  edit->scale = minimed_inventory_item_scale((MinimedInvItem)item);
  edit->max = minimed_inventory_item_max((MinimedInvItem)item);
  edit->start = edit->value = minimed_inventory_count(&ui->inv, ui->place, (MinimedInvItem)item);
  window_init(&edit->window, WINDOW_NAME("MiniMed Count"));
  window_set_user_data(&edit->window, edit);
  window_set_window_handlers(
      &edit->window, &(WindowHandlers){.load = prv_count_load, .unload = prv_count_unload});
  app_window_stack_push(&edit->window, true /* animated */);
}

static void prv_detail_select(MenuLayer *menu, MenuIndex *index, void *context) {
  InventoryUi *ui = context;
  if (ui->place == MINIMED_INV_NO_PLACE) {
    return; // the totals are read only
  }
  if (index->row == 0) {
    minimed_inv_set_active(ui->place, !minimed_inventory_is_active(&ui->inv, ui->place));
    minimed_inv_get(&ui->inv);
    menu_layer_reload_data(menu);
    return;
  }
  if (index->row > MINIMED_INV_ITEM_COUNT) {
    return; // the time of the last change is read only
  }
  prv_edit_count(ui, (uint8_t)(index->row - 1));
}

static void prv_detail_load(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  prv_init_menu(&ui->detail_menu, window, ui,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_detail_num_rows,
                  .draw_row = prv_detail_draw_row,
                  .select_click = prv_detail_select,
                });
}

static void prv_detail_unload(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  menu_layer_deinit(&ui->detail_menu);
}

static void prv_detail_push(InventoryUi *ui, uint8_t place) {
  ui->place = place;
  minimed_inv_get(&ui->inv);
  app_window_stack_push(&ui->detail_window, true /* animated */);
}

// List window
///////////////

// The first row books what is pending, when anything is.
static uint16_t prv_list_first_place_row(const InventoryUi *ui) {
  return prv_pending_uses(&ui->inv) > 0 ? 1 : 0;
}

static uint16_t prv_list_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  const InventoryUi *ui = context;
  return prv_list_first_place_row(ui) + MINIMED_INV_PLACES + 1;
}

static void prv_list_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const InventoryUi *ui = context;
  const int first = prv_list_first_place_row(ui);
  char subtitle[24];
  if (index->row < first) {
    snprintf(subtitle, sizeof(subtitle), "%u waiting", (unsigned)prv_pending_uses(&ui->inv));
    menu_cell_basic_draw(ctx, cell, "Book pending", subtitle, NULL);
  } else if (index->row < first + MINIMED_INV_PLACES) {
    const uint8_t place = (uint8_t)(index->row - first);
    menu_cell_basic_draw(ctx, cell, minimed_inventory_place_name(place), NULL, NULL);
    minimed_app_draw_chevron(ctx, cell);
  } else {
    menu_cell_basic_draw(ctx, cell, "Total stock", "All places that are on", NULL);
    minimed_app_draw_chevron(ctx, cell);
  }
}

static void prv_list_select(MenuLayer *menu, MenuIndex *index, void *context) {
  InventoryUi *ui = context;
  const int first = prv_list_first_place_row(ui);
  if (index->row < first) {
    minimed_inv_ask();
  } else if (index->row < first + MINIMED_INV_PLACES) {
    prv_detail_push(ui, (uint8_t)(index->row - first));
  } else {
    prv_detail_push(ui, MINIMED_INV_NO_PLACE);
  }
}

static void prv_list_refresh_cb(void *context) {
  InventoryUi *ui = context;
  minimed_inv_get(&ui->inv);
  menu_layer_reload_data(&ui->list_menu);
  ui->timer = app_timer_register(INV_LIST_REFRESH_MS, prv_list_refresh_cb, ui);
}

// Also covers coming back from a detail window, whose stock may have changed. The booking popup
// sits on the modal stack, so closing it brings no appear here: the timer is what keeps the copy
// fresh behind it, and the list draws the new stock once the popup is gone.
static void prv_list_appear(Window *window) {
  prv_list_refresh_cb(window_get_user_data(window));
}

static void prv_list_disappear(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  app_timer_cancel(ui->timer);
  ui->timer = NULL;
}

static void prv_list_load(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  prv_init_menu(&ui->list_menu, window, ui,
                &(MenuLayerCallbacks){
                  .get_num_rows = prv_list_num_rows,
                  .draw_row = prv_list_draw_row,
                  .select_click = prv_list_select,
                });
}

static void prv_list_unload(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  if (ui->timer != NULL) {
    app_timer_cancel(ui->timer);
  }
  menu_layer_deinit(&ui->list_menu);
  window_deinit(&ui->detail_window);
  app_free(ui);
}

void minimed_inventory_ui_push(void) {
  InventoryUi *ui = app_zalloc_check(sizeof(*ui));
  minimed_inv_get(&ui->inv);
  window_init(&ui->list_window, WINDOW_NAME("MiniMed Inventory"));
  window_set_user_data(&ui->list_window, ui);
  window_set_window_handlers(&ui->list_window, &(WindowHandlers){
                                                 .load = prv_list_load,
                                                 .appear = prv_list_appear,
                                                 .disappear = prv_list_disappear,
                                                 .unload = prv_list_unload
                                               });
  window_init(&ui->detail_window, WINDOW_NAME("MiniMed Stock"));
  window_set_user_data(&ui->detail_window, ui);
  window_set_window_handlers(
      &ui->detail_window, &(WindowHandlers){.load = prv_detail_load, .unload = prv_detail_unload});
  app_window_stack_push(&ui->list_window, true /* animated */);
}

#endif // CONFIG_MINIMED_INVENTORY
