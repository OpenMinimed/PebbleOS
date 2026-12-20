/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_smiley_popup.h"

#ifdef CONFIG_MINIMED_SMILEY

#include "minimed_smiley.h"

#include <pbl/kernel/malloc.h>

#include <applib/fonts/fonts.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/text.h>
#include <applib/ui/ui.h>
#include <applib/ui/vibes.h>
#include <kernel/event_loop.h>
#include <kernel/ui/modals/modal_manager.h>
#include <pebble/services/evented_timer.h>
#include <pebble/services/light.h>
#include <pebble/services/notifications/do_not_disturb.h>
#include <shell/system_theme.h>

#define POPUP_TIMEOUT_MS (3 * 60 * 1000) // like a notification: give the watchface back

typedef struct {
  Window window;
  Layer layer;
  EventedTimerID timer;
} SmileyPopup;

static bool s_open;

static void prv_draw(Layer *layer, GContext *ctx) {
  const GRect bounds = layer->bounds;
  const int16_t scale = bounds.size.h >= 228 ? 6 : 4;
  const int16_t face_size = MINIMED_SMILEY_SIZE * scale;
  const int16_t y = (bounds.size.h - face_size) / 2;
  graphics_context_set_text_color(ctx, system_theme_get_fg_color()); // white in dark mode
  graphics_draw_text(ctx, "100% in range!", fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(0, y - 32, bounds.size.w, 28), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, NULL);
  minimed_smiley_draw(ctx, GPoint((bounds.size.w - face_size) / 2, y), MinimedSmileyPerfect, scale);
  graphics_draw_text(ctx, "Last 24 hours", fonts_get_system_font(FONT_KEY_GOTHIC_18),
                     GRect(0, y + face_size + 4, bounds.size.w, 22),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void prv_dismiss(ClickRecognizerRef recognizer, void *context) {
  SmileyPopup *popup = context;
  window_stack_remove(&popup->window, true /* animated */);
}

static void prv_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_BACK, prv_dismiss);
  window_single_click_subscribe(BUTTON_ID_UP, prv_dismiss);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_dismiss);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_dismiss);
}

static void prv_timeout(void *data) {
  SmileyPopup *popup = data;
  popup->timer = EVENTED_TIMER_INVALID_ID;
  window_stack_remove(&popup->window, true /* animated */);
}

static void prv_load(Window *window) {
  SmileyPopup *popup = window_get_user_data(window);
  layer_init(&popup->layer, &window->layer.bounds);
  layer_set_update_proc(&popup->layer, prv_draw);
  layer_add_child(&window->layer, &popup->layer);
  popup->timer = evented_timer_register(POPUP_TIMEOUT_MS, false, prv_timeout, popup);
}

static void prv_unload(Window *window) {
  SmileyPopup *popup = window_get_user_data(window);
  evented_timer_cancel(popup->timer);
  layer_deinit(&popup->layer);
  window_deinit(window);
  pbl_free(popup);
  s_open = false;
}

static void prv_push_cb(void *unused) {
  if (s_open) {
    return;
  }
  SmileyPopup *popup = pbl_zalloc(sizeof(*popup));
  if (popup == NULL) {
    return;
  }
  s_open = true;
  window_init(&popup->window, WINDOW_NAME("MiniMed Smiley"));
  window_set_user_data(&popup->window, popup);
  window_set_window_handlers(&popup->window,
                             &(WindowHandlers){.load = prv_load, .unload = prv_unload});
  window_set_click_config_provider_with_context(&popup->window, prv_click_config, popup);
  if (!do_not_disturb_is_active()) {
    light_enable_interaction();
    vibes_double_pulse();
  }
  window_stack_push(modal_manager_get_window_stack(ModalPriorityNotification), &popup->window,
                    true /* animated */);
}

void minimed_smiley_popup_push(void) {
  launcher_task_add_callback(prv_push_cb, NULL);
}

#endif // CONFIG_MINIMED_SMILEY
