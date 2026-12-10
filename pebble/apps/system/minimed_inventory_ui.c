/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_inventory_ui.h"

#ifdef CONFIG_MINIMED_INVENTORY

#include "applib/app_malloc.h"
#include "applib/ui/ui.h"
#include "minimed_inventory_service.h"
#include "process_state/app_state/app_state.h"
#include "shell/prefs.h"

#include <stdio.h>
#include <string.h>

typedef struct {
  Window list_window;
  MenuLayer list_menu;
  Window detail_window;
  MenuLayer detail_menu;
  NumberWindow *number; //!< the count editor, while one exists
  MinimedInventory inv; //!< a copy, refreshed whenever a window shows or the stock changes
  uint8_t place;        //!< the place of the detail window, MINIMED_INV_NO_PLACE for the totals
  uint8_t edit_item;
} InventoryUi;

static const char *const s_item_names[MINIMED_INV_ITEM_COUNT] = {
  "Insulin", "Reservoirs", "Infusion sets", "Sensors"
};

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
  return ui->place == MINIMED_INV_NO_PLACE ? MINIMED_INV_ITEM_COUNT : 1 + MINIMED_INV_ITEM_COUNT;
}

static void prv_detail_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const InventoryUi *ui = context;
  char value[16];
  int row = index->row;
  if (ui->place != MINIMED_INV_NO_PLACE) {
    if (row == 0) {
      menu_cell_basic_draw(ctx, cell, "Active",
                           minimed_inventory_is_active(&ui->inv, ui->place) ? "On" : "Off", NULL);
      return;
    }
    row--;
    snprintf(value, sizeof(value), "%u",
             (unsigned)minimed_inventory_count(&ui->inv, ui->place, (MinimedInvItem)row));
  } else {
    snprintf(value, sizeof(value), "%u",
             (unsigned)minimed_inventory_total(&ui->inv, (MinimedInvItem)row));
  }
  menu_cell_basic_draw(ctx, cell, s_item_names[row], value, NULL);
}

static void prv_count_selected(NumberWindow *number_window, void *context) {
  InventoryUi *ui = context;
  minimed_inv_set_count(ui->place, (MinimedInvItem)ui->edit_item,
                        (uint16_t)number_window_get_value(number_window));
  minimed_inv_get(&ui->inv);
  menu_layer_reload_data(&ui->detail_menu);
  app_window_stack_remove(&number_window->window, true /* animated */);
}

static void prv_edit_count(InventoryUi *ui, uint8_t item) {
  // The previous editor is off the window stack by now; the click handler that closed it is done.
  number_window_destroy(ui->number);
  ui->edit_item = item;
  ui->number = number_window_create(s_item_names[item],
                                    (NumberWindowCallbacks){.selected = prv_count_selected}, ui);
  if (!ui->number) {
    return;
  }
  number_window_set_min(ui->number, 0);
  number_window_set_max(ui->number, MINIMED_INV_COUNT_MAX);
  number_window_set_step_size(ui->number, 1);
  number_window_set_value(ui->number,
                          minimed_inventory_count(&ui->inv, ui->place, (MinimedInvItem)item));
  app_window_stack_push(&ui->number->window, true /* animated */);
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
  number_window_destroy(ui->number);
  ui->number = NULL;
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
    menu_cell_basic_draw(ctx, cell, minimed_inventory_place_name(place),
                         minimed_inventory_is_active(&ui->inv, place) ? "On" : "Off", NULL);
  } else {
    menu_cell_basic_draw(ctx, cell, "Total stock", "All places that are on", NULL);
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

// Also covers coming back from a detail window, whose stock may have changed.
static void prv_list_appear(Window *window) {
  InventoryUi *ui = window_get_user_data(window);
  minimed_inv_get(&ui->inv);
  menu_layer_reload_data(&ui->list_menu);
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
                                                 .unload = prv_list_unload
                                               });
  window_init(&ui->detail_window, WINDOW_NAME("MiniMed Stock"));
  window_set_user_data(&ui->detail_window, ui);
  window_set_window_handlers(
      &ui->detail_window, &(WindowHandlers){.load = prv_detail_load, .unload = prv_detail_unload});
  app_window_stack_push(&ui->list_window, true /* animated */);
}

#endif // CONFIG_MINIMED_INVENTORY
