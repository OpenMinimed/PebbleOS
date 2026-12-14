/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/bluetooth/bond.h>
#include <pbl/bluetooth/gap.h>
#include <pbl/bluetooth/prf_store.h>
#include <pbl/drivers/rng.h>
#include <pbl/logging/logging.h>
#include <pbl/util/size.h>

#include <pebble/services/bluetooth/advertising.h>
#include <pebble/services/bluetooth/bluetooth_ctl.h>
#include <pebble/services/bluetooth/bonding.h>
#include <pebble/services/bluetooth/link.h>
#include <pebble/services/bluetooth/pairability.h>
#include <syscfg/syscfg.h>

#ifdef CONFIG_MINIMED_SAKE
extern bool minimed_sake_addr_is_pump(const ble_addr_t *addr);
extern bool minimed_sake_pump_pairing_window(void);
#endif

PBL_LOG_MODULE_DECLARE(service_bluetooth, CONFIG_SERVICE_BLUETOOTH_LOG_LEVEL);

static bool prv_get_prf_pairing(struct pbl_bt_bond_keys *keys, char *name) {
  memset(keys, 0, sizeof(*keys));

  return pbl_bt_prf_store_get_pairing(&keys->peer, &keys->our, name);
}

struct others {
  const ble_addr_t *keep;
  ble_addr_t addrs[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
  size_t count;
};

static void prv_collect_others_cb(const struct pbl_bt_bond_info *info, void *user_data) {
  struct others *others = user_data;

  if (ble_addr_cmp(&info->addr, others->keep) == 0) {
    return;
  }
#ifdef CONFIG_MINIMED_SAKE
  // Never prune the pump's bond: the one-bond policy is about gateways (one phone), and the pump
  // is not competing for that role. Pruning it deleted the pump bond on every boot and on every
  // phone re-pair, forcing a pump re-pair each time.
  if (minimed_sake_addr_is_pump(&info->addr)) {
    return;
  }
#endif
  if (others->count < PBL_ARRAY_SIZE(others->addrs)) {
    others->addrs[others->count++] = info->addr;
  }
}

static void prv_delete_others(const ble_addr_t *keep) {
#ifdef CONFIG_MINIMED_SAKE
  // The pump's bond is not a gateway competing for the single-bond slot. When it is the one
  // kept - the PRF mirror holds the last bond written, which may be the pump's - deleting the
  // others would delete the phone bond. Both bonds are legitimate; keep both.
  if (minimed_sake_addr_is_pump(keep)) {
    return;
  }
#endif
  struct others others = {
    .keep = keep,
  };

  pbl_bt_foreach_bond(prv_collect_others_cb, &others);

  for (size_t i = 0U; i < others.count; i++) {
    (void)pbl_bt_unpair(&others.addrs[i]);
  }
}

struct first_bond {
  ble_addr_t addr;
  bool found;
};

static void prv_first_bond_cb(const struct pbl_bt_bond_info *info, void *user_data) {
  struct first_bond *first = user_data;

  if (!first->found) {
    first->addr = info->addr;
    first->found = true;
  }
}

// The stack's store shares its bond with the PRF store: that is the one kept.
void bt_bonding_init(void) {
  struct first_bond first = {};
  struct pbl_bt_bond_keys keys;

  if (prv_get_prf_pairing(&keys, nullptr) && pbl_bt_bond_get(&keys.peer.peer_addr, nullptr) == 0) {
    prv_delete_others(&keys.peer.peer_addr);
    return;
  }

  pbl_bt_foreach_bond(prv_first_bond_cb, &first);
  if (first.found) {
    prv_delete_others(&first.addr);
  }
}

int bt_bonding_get_root_keys(uint8_t keys[][PBL_BT_PRF_STORE_KEY_SIZE]) {
  if (pbl_bt_prf_store_get_root_key(PBL_BT_PRF_STORE_ROOT_KEY_ER,
                                    keys[PBL_BT_PRF_STORE_ROOT_KEY_ER]) &&
      pbl_bt_prf_store_get_root_key(PBL_BT_PRF_STORE_ROOT_KEY_IR,
                                    keys[PBL_BT_PRF_STORE_ROOT_KEY_IR])) {
    return 0;
  }

  for (size_t i = 0U; i < PBL_BT_PRF_STORE_ROOT_KEY_NUM; i++) {
    if (pbl_rng_read(RNG, keys[i], sizeof(keys[i])) != 0) {
      return -EIO;
    }
  }

  // They still serve until the next boot.
  if (pbl_bt_prf_store_set_root_keys(keys) != 0) {
    PBL_LOG_ERR("Could not store the root keys");
  }

  return 0;
}

bool bt_bonding_get_peer_name(const ble_addr_t *addr, char *name) {
  struct pbl_bt_bond_keys stored;

  return prv_get_prf_pairing(&stored, name) && ble_addr_cmp(&stored.peer.peer_addr, addr) == 0 &&
         name[0] != '\0';
}

void bt_bonding_set_peer_name(const ble_addr_t *addr, const char *name) {
  char stored_name[PBL_BT_DEVICE_NAME_BUFFER_SIZE];
  struct pbl_bt_bond_keys stored;

  if (!prv_get_prf_pairing(&stored, stored_name) ||
      ble_addr_cmp(&stored.peer.peer_addr, addr) != 0 ||
      strncmp(stored_name, name, sizeof(stored_name)) == 0) {
    return;
  }

  (void)pbl_bt_prf_store_set_pairing_name(name);
}

static void prv_bond_added(const struct pbl_bt_bond_info *info) {
#ifdef CONFIG_MINIMED_SAKE
  // A bond stored while the pump-pairing window is open is presumed the pump's, whose identity is
  // not known until its handshake completes: deleting the others here would delete the phone.
  if (!minimed_sake_pump_pairing_window()) {
    prv_delete_others(&info->addr);
  }
#else
  prv_delete_others(&info->addr);
#endif

  if (!bt_ctl_is_bluetooth_running()) {
    return;
  }

  bt_link_handle_bond_added();
  bt_advertising_set_reconnectable(true);
  bt_pairability_update_due_to_bonding_change();
}

static void prv_bond_deleted(const ble_addr_t *addr) {
  // The peer paired again since.
  if (pbl_bt_bond_get(addr, nullptr) == 0) {
    return;
  }

  if (!bt_ctl_is_bluetooth_running()) {
    return;
  }

  bt_link_handle_bond_deleted();
  bt_advertising_set_reconnectable(pbl_bt_bond_count() > 0);
  bt_pairability_update_due_to_bonding_change();
}

PBL_BT_BOND_LISTENER_DEFINE(bonding, .added = prv_bond_added, .deleted = prv_bond_deleted);
