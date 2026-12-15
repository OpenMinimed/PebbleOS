/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

/* The MiniMed pump's SAKE Port subscription is never restored from the bond. */

#include "bluetooth/store.h"

#include <pbl/bluetooth/bond.h>

#include <clar.h>
#include <host/ble_hs.h>
#include <host/ble_store.h>

#define OTHER_HANDLE 0x10
#define PORT_HANDLE  0x20

struct ble_hs_cfg ble_hs_cfg;

static const struct ble_store_value_cccd s_cccds[] = {
  {.chr_val_handle = OTHER_HANDLE, .flags = 1},
  {.chr_val_handle = PORT_HANDLE, .flags = 1},
};

/* As the NimBLE store: the idx-th record, of the key's handle if it has one. */
int ble_store_config_read(int obj_type, const union ble_store_key *key,
                          union ble_store_value *value) {
  int skipped = 0;

  for (size_t i = 0; i < 2; i++) {
    if (key->cccd.chr_val_handle != 0 && key->cccd.chr_val_handle != s_cccds[i].chr_val_handle) {
      continue;
    }
    if (skipped++ == key->cccd.idx) {
      value->cccd = s_cccds[i];
      return 0;
    }
  }

  return BLE_HS_ENOENT;
}

int ble_store_config_write(int obj_type, const union ble_store_value *val) {
  return 0;
}

int ble_store_config_delete(int obj_type, const union ble_store_key *key) {
  return 0;
}

void ble_store_config_init(void) {
}

void ble_store_key_from_value_sec(struct ble_store_key_sec *out_key,
                                  const struct ble_store_value_sec *value) {
}

int ble_store_util_status_rr(struct ble_store_status_event *event, void *arg) {
  return 0;
}

int ble_store_util_delete_peer(const ble_addr_t *peer_id_addr) {
  return 0;
}

uint16_t minimed_sake_port_val_handle(void) {
  return PORT_HANDLE;
}

static void prv_bond_added(const struct pbl_bt_bond_info *info) {
}

PBL_BT_BOND_LISTENER_DEFINE(test, .added = prv_bond_added);

static int prv_read_cccd(uint16_t handle, uint8_t idx) {
  const union ble_store_key key = {.cccd = {.chr_val_handle = handle, .idx = idx}};
  union ble_store_value value;

  return ble_hs_cfg.store_read_cb(BLE_STORE_OBJ_TYPE_CCCD, &key, &value);
}

void test_store__initialize(void) {
  pbl_bt__store_init();
}

void test_store__pump_subscription_is_not_restored(void) {
  // NimBLE restores a peer's subscriptions by index, with no handle in the key.
  cl_assert_equal_i(prv_read_cccd(0, 0), 0);
  cl_assert_equal_i(prv_read_cccd(0, 1), BLE_HS_ENOENT);
  cl_assert_equal_i(prv_read_cccd(PORT_HANDLE, 0), BLE_HS_ENOENT);
  cl_assert_equal_i(prv_read_cccd(OTHER_HANDLE, 0), 0);
}
