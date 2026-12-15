/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

/* What is on air with a phone and a MiniMed pump connecting alongside each other. */

#include "bluetooth/adv/adv.h"

#include <pbl/bluetooth/adv.h>

#include <clar.h>
#include <fake_rtc.h>
#include <fake_work.h>
#include <host/ble_hs.h>

#define PHONE_HANDLE 1
#define PUMP_HANDLE  2

static ble_gap_event_fn *s_listener;
static bool s_active;
static const struct pbl_bt_adv *s_on_air;
static int s_num_starts;

int ble_gap_event_listener_register(struct ble_gap_event_listener *listener, ble_gap_event_fn *fn,
                                    void *arg) {
  s_listener = fn;
  return 0;
}

int ble_gap_adv_start(uint8_t own_addr_type, const ble_addr_t *direct_addr, int32_t duration_ms,
                      const struct ble_gap_adv_params *adv_params, ble_gap_event_fn *cb,
                      void *cb_arg) {
  s_num_starts++;
  s_active = true;
  return 0;
}

int ble_gap_adv_stop(void) {
  s_active = false;
  return 0;
}

int ble_gap_adv_active(void) {
  return s_active;
}

int ble_hs_id_infer_auto(int privacy, uint8_t *out_addr_type) {
  *out_addr_type = 0;
  return 0;
}

int ble_hs_synced(void) {
  return 1;
}

int ble_gap_conn_find(uint16_t handle, struct ble_gap_conn_desc *out_desc) {
  *out_desc = (struct ble_gap_conn_desc){.conn_handle = handle};
  return 0;
}

bool minimed_sake_conn_is_pump(uint16_t conn_handle, const ble_addr_t *addr) {
  return conn_handle == PUMP_HANDLE;
}

static int prv_set_data(void) {
  return 0;
}

static struct pbl_bt_adv s_pump_adv = {.set_data = prv_set_data, .while_connected = true};
static struct pbl_bt_adv s_reconnect = {.set_data = prv_set_data};
static struct pbl_bt_adv *const s_advs[] = {&s_pump_adv, &s_reconnect};

static void prv_changed(const struct pbl_bt_adv *adv, bool short_interval) {
  s_on_air = adv;
}

static const struct pbl_bt_adv_config s_config = {
  .advs = s_advs,
  .num_advs = 2,
  .short_interval_ms = 20,
  .long_interval_ms = 1022,
  .changed = prv_changed,
};

static void prv_connect(uint16_t handle) {
  struct ble_gap_event event = {
    .type = BLE_GAP_EVENT_CONNECT,
    .connect = {.conn_handle = handle},
  };

  // The controller stops advertising for a connection.
  s_active = false;
  s_listener(&event, nullptr);
}

static void prv_disconnect(uint16_t handle) {
  struct ble_gap_event event = {
    .type = BLE_GAP_EVENT_DISCONNECT,
    .disconnect = {.conn = {.conn_handle = handle}},
  };

  s_listener(&event, nullptr);
}

void test_adv__initialize(void) {
  s_active = false;
  s_on_air = nullptr;
  s_num_starts = 0;
  pbl_bt_adv_start(&s_config);
}

void test_adv__cleanup(void) {
  pbl_bt_adv_stop();
}

void test_adv__phone_reconnects_next_to_the_pump(void) {
  pbl_bt_adv_enable(&s_reconnect, 0);
  prv_connect(PUMP_HANDLE);
  cl_assert(s_on_air == &s_reconnect);

  prv_connect(PHONE_HANDLE);
  cl_assert(s_on_air == nullptr);

  prv_disconnect(PHONE_HANDLE);
  cl_assert(s_on_air == &s_reconnect);
}

void test_adv__phone_holds_back_the_reconnection(void) {
  pbl_bt_adv_enable(&s_reconnect, 0);
  prv_connect(PHONE_HANDLE);
  cl_assert(s_on_air == nullptr);

  pbl_bt_adv_enable(&s_pump_adv, 0);
  cl_assert(s_on_air == &s_pump_adv);
}

void test_adv__nothing_is_tried_with_every_slot_taken(void) {
  pbl_bt_adv_enable(&s_pump_adv, 0);
  pbl_bt_adv_enable(&s_reconnect, 0);
  prv_connect(PHONE_HANDLE);
  const int starts = s_num_starts;

  prv_connect(PUMP_HANDLE);
  cl_assert(s_on_air == nullptr);
  cl_assert_equal_i(s_num_starts, starts);
  cl_assert(fake_work_get_next() == nullptr);

  prv_disconnect(PUMP_HANDLE);
  cl_assert(s_on_air == &s_pump_adv);
}
