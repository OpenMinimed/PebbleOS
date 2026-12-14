/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_inventory_popup.h"

#ifdef CONFIG_MINIMED_INVENTORY

#include "minimed_inventory_service.h"

#include <stdio.h>
#include <string.h>

#include <pbl/kernel/malloc.h>
#include <pebble/services/light.h>

#include <applib/ui/ui.h>
#include <applib/ui/vibes.h>
#include <kernel/ui/modals/modal_manager.h>

typedef struct {
  Window window;
  MenuLayer menu_layer;
  StatusBarLayer status_layer;
  MinimedInventory inv; // a copy, taken when the window opened
  uint8_t item_mask;    // the supplies this question is about
  uint8_t num_places;
  uint8_t places[MINIMED_INV_PLACES]; // the places that are on, in menu order
  char title[24];
} InvPopup;

static bool s_open;

// Only the items that a pump event uses are asked about, so only they need a short name.
static const char *const s_short_names[MINIMED_INV_EVENT_ITEMS] = {"Ins", "Res", "Set", "Sen"};

// The pending items that belong to one event: a reservoir change first, then a sensor.
static uint8_t prv_event_mask(uint8_t pending) {
  if ((pending & MINIMED_INV_EVENT_RESERVOIR) != 0) {
    return pending & MINIMED_INV_EVENT_RESERVOIR;
  }
  return pending & MINIMED_INV_EVENT_SENSOR;
}

static uint16_t prv_num_rows(MenuLayer *menu_layer, uint16_t section, void *context) {
  const InvPopup *data = context;
  return data->num_places + 2;
}

static void prv_draw_row(GContext *ctx, const Layer *cell_layer, MenuIndex *index, void *context) {
  const InvPopup *data = context;
  char title[24];
  char subtitle[32] = "";

  if (index->row < data->num_places) {
    const uint8_t place = data->places[index->row];
    if (data->num_places == 1) {
      snprintf(title, sizeof(title), "Take from %s", minimed_inventory_place_name(place));
    } else {
      snprintf(title, sizeof(title), "%s", minimed_inventory_place_name(place));
    }
    size_t used = 0;
    for (int item = 0; item < MINIMED_INV_EVENT_ITEMS; item++) {
      if ((data->item_mask & MINIMED_INV_BIT(item)) != 0) {
        char count[12];
        minimed_inventory_format((MinimedInvItem)item,
                                 minimed_inventory_count(&data->inv, place, (MinimedInvItem)item),
                                 count, sizeof(count));
        used += (size_t)snprintf(subtitle + used, sizeof(subtitle) - used, "%s%s %s",
                                 used > 0 ? " " : "", s_short_names[item], count);
      }
    }
  } else if (index->row == data->num_places) {
    snprintf(title, sizeof(title), "Not now");
    snprintf(subtitle, sizeof(subtitle), "Ask again later");
  } else {
    snprintf(title, sizeof(title), "Skip");
    snprintf(subtitle, sizeof(subtitle), "Do not log this one");
  }
  menu_cell_basic_draw(ctx, cell_layer, title, subtitle, NULL);
}

static void prv_select(MenuLayer *menu_layer, MenuIndex *index, void *context) {
  InvPopup *data = context;
  const uint8_t mask = data->item_mask;
  const uint8_t row = (uint8_t)index->row;

  if (row < data->num_places) {
    minimed_inv_book(data->places[row], mask);
  } else if (row > data->num_places) {
    minimed_inv_skip(mask);
  }
  window_stack_remove(&data->window, true /* animated */);

  // A sensor change can wait behind a reservoir change.
  if (row != data->num_places) {
    minimed_inv_ask();
  }
}

static void prv_unload(Window *window) {
  InvPopup *data = window_get_user_data(window);
  menu_layer_deinit(&data->menu_layer);
  status_bar_layer_deinit(&data->status_layer);
  s_open = false;
  pbl_free(data);
}

static void prv_load(Window *window) {
  InvPopup *data = window_get_user_data(window);
  const GRect bounds =
      grect_inset(data->window.layer.bounds, (GEdgeInsets){.top = STATUS_BAR_LAYER_HEIGHT});
  menu_layer_init(&data->menu_layer, &bounds);
  menu_layer_set_callbacks(&data->menu_layer, data,
                           &(MenuLayerCallbacks){
                             .get_num_rows = prv_num_rows,
                             .draw_row = prv_draw_row,
                             .select_click = prv_select,
                           });
#if PBL_COLOR
  menu_layer_set_highlight_colors(&data->menu_layer, GColorIslamicGreen, GColorWhite);
#endif
  const uint8_t suggest = minimed_inventory_suggest(&data->inv, data->item_mask);
  for (uint8_t i = 0; i < data->num_places; i++) {
    if (data->places[i] == suggest) {
      menu_layer_set_selected_index(&data->menu_layer, (MenuIndex){.section = 0, .row = i},
                                    MenuRowAlignCenter, false);
    }
  }
  menu_layer_set_click_config_onto_window(&data->menu_layer, &data->window);
  layer_add_child(&data->window.layer, menu_layer_get_layer(&data->menu_layer));

  status_bar_layer_init(&data->status_layer);
#if PBL_COLOR
  status_bar_layer_set_colors_follow_theme(&data->status_layer, false /* transparent_background */);
#else
  status_bar_layer_set_colors(&data->status_layer, GColorBlack, GColorWhite);
#endif
  status_bar_layer_set_title(&data->status_layer, data->title, false /* revert */,
                             false /* animated */);
  status_bar_layer_set_separator_mode(&data->status_layer, StatusBarLayerSeparatorModeDotted);
  layer_add_child(&data->window.layer, status_bar_layer_get_layer(&data->status_layer));
}

void minimed_inventory_popup_push(bool alert) {
  if (s_open) {
    return;
  }
  MinimedInventory inv;
  minimed_inv_get(&inv);
  const uint8_t mask = prv_event_mask(minimed_inventory_pending_mask(&inv));
  if (mask == 0 || !minimed_inventory_configured(&inv)) {
    return;
  }

  InvPopup *data = pbl_zalloc_check(sizeof(*data));
  data->inv = inv;
  data->item_mask = mask;
  for (uint8_t i = 0; i < MINIMED_INV_PLACES; i++) {
    if (minimed_inventory_is_active(&inv, i)) {
      data->places[data->num_places++] = i;
    }
  }
  const bool reservoir = (mask & MINIMED_INV_BIT(MINIMED_INV_RESERVOIR)) != 0;
  const uint8_t first = reservoir ? MINIMED_INV_RESERVOIR : MINIMED_INV_SENSOR;
  if (inv.pending[first] > 1) {
    snprintf(data->title, sizeof(data->title), "%u new %s", (unsigned)inv.pending[first],
             reservoir ? "reservoirs" : "sensors");
  } else {
    snprintf(data->title, sizeof(data->title), "New %s", reservoir ? "reservoir" : "sensor");
  }

  window_init(&data->window, WINDOW_NAME("MiniMed Inventory"));
  window_set_user_data(&data->window, data);
  window_set_window_handlers(&data->window,
                             &(WindowHandlers){.load = prv_load, .unload = prv_unload});
  s_open = true;
  if (alert) {
    light_enable_interaction();
    vibes_short_pulse();
  }
  window_stack_push(modal_manager_get_window_stack(ModalPriorityAlert), &data->window,
                    true /* animated */);
}

#endif // CONFIG_MINIMED_INVENTORY
