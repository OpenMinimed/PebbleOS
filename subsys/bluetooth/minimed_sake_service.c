/* SPDX-FileCopyrightText: 2026 Morten Fyhn Amundsen */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_sake_service.h"

#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_hs_hci.h"
#include "host/ble_uuid.h"
#include "minimed_sake_crypto.h"
#include "nimble/nimble_npl.h"
#include "nimble/nimble_port.h"

#include <stdio.h>
#include <string.h>
#ifdef CONFIG_NIMBLE_HCI_FAKE
#include "minimed_fake_pump.h"
#endif
#include "kernel/event_loop.h"
#include "minimed_sake_sender.h"
#include "minimed_task.h"
#include "minimed_transport.h"
#include "minimed_transport_nimble.h"

#include <pbl/bluetooth/adv.h>
#include <pbl/bluetooth/bond.h>
#include <pbl/bluetooth/gap.h>
#include <pbl/bluetooth/prf_store.h>
#include <pbl/kernel/work.h>
#include <pbl/settings/settings.h>
#include "pbl/util/size.h"
#include "popups/minimed_sake_ui.h"

#include <pbl/logging/logging.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

#define SAKE_MESSAGE_SIZE 20

// Advertised as 16-bit Service Class UUID 0xfe82 (Medtronic SAKE, pairing).
static const ble_uuid16_t s_sake_svc_uuid = BLE_UUID16_INIT(0xfe82);

// SAKE Port characteristic 0000fe82-0000-1000-0000-009132591325 -- Medtronic's
// custom 128-bit base (NOT the standard BT base). Little-endian byte order.
static const ble_uuid128_t s_sake_port_chr_uuid = BLE_UUID128_INIT(
    0x25, 0x13, 0x59, 0x32, 0x91, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x82, 0xfe, 0x00, 0x00);

static uint16_t s_sake_port_val_handle;

// Server replies (and the initial wake-up) are always notified from a callout on the BT task,
// never synchronously inside the GATT write/subscribe callback: sending before the peer's
// write-response goes out makes the pump miss it and drop the link (disc 0x13).
static struct ble_npl_callout s_notify_co;
static uint16_t s_notify_conn;
static uint8_t s_notify_buf[SAKE_MESSAGE_SIZE];

// SAKE server-role handshake state. The crypto + state machine live in minimed_sake_crypto.c and
// are byte-verified on the host against OpenMinimed's captured 780G trace
// (tools/minimed_sake_hosttest). KEYDB_PUMP_EXTRACTED: the 780G-model-static key database (same
// bytes the working Android bridge uses at runtime via org.openminimed.sake.Constants).
static const uint8_t s_pump_keydb_bytes[] = {
  0xf7, 0x59, 0x95, 0xe7, 0x04, 0x01, 0x01, 0x1b, 0xc1, 0xbf, 0x7c, 0xbf, 0x36, 0xfa, 0x1e,
  0x23, 0x67, 0xd7, 0x95, 0xff, 0x09, 0x21, 0x19, 0x03, 0xda, 0x6a, 0xfb, 0xe9, 0x86, 0xb6,
  0x50, 0xf1, 0x41, 0x79, 0xc0, 0xe6, 0x85, 0x2e, 0x0c, 0xe3, 0x93, 0x78, 0x10, 0x78, 0xff,
  0xc6, 0xf5, 0x19, 0x19, 0xe2, 0xea, 0xef, 0xbd, 0xe6, 0x9b, 0x8e, 0xca, 0x21, 0xe4, 0x1a,
  0xb5, 0x9b, 0x88, 0x1a, 0x0b, 0xea, 0x02, 0x86, 0xea, 0x91, 0xdc, 0x75, 0x82, 0xa8, 0x6a,
  0x71, 0x4e, 0x17, 0x37, 0xf5, 0x58, 0xf0, 0xd6, 0x6d, 0xc1, 0x89, 0x5c,
};
static sake_keydb s_keydb;
static bool s_keydb_ok;
static sake_server s_server;

// True once a SAKE handshake has completed, i.e. the pump holds a bond (LTK + our IRK) to this
// watch. Selects the FE81 (reconnect) advert instead of FE82 (first-pair). Cleared by "forget
// pump" in the MiniMed app. Written on the BT host task, read on the BT task and the app task --
// a bool, torn reads impossible. Persisted to a settings file so a reboot/reflash goes straight
// back to FE81 and the pump reconnects unattended (the NimBLE bond already persists).
static bool s_pump_paired;

// Pump identity address, captured (RAM-only) at handshake completion so the v29 advert diagnostics
// can label a later connection PUMP vs phone. Not persisted: the pump re-runs the full SAKE
// handshake on every reconnect, so it is re-captured each cycle. Written and read on the NimBLE
// host task, so no locking.
static ble_addr_t s_pump_id_addr;
static bool s_pump_addr_known;
// True once flash holds the address currently in s_pump_id_addr. The paired flag cannot stand in
// for this: prv_set_pump_paired short-circuits when the flag does not change, so a watch that was
// already paired before the address was persisted would never write it.
static bool s_pump_addr_persisted;

// The pump link's connection handle, and one we rejected in NORMAL (terminated on connect; its
// disconnect must be swallowed too, as it was never routed to the firmware stack).
static uint16_t s_sake_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_rejected_pump_conn = BLE_HS_CONN_HANDLE_NONE;
static bool s_pump_addr_loaded;

// Cached identity of the phone (gateway) bond, captured when the pump-pairing window opens so a
// reconnecting phone during the window is not misclassified as the pump (whose identity is unknown
// until its first handshake). RAM-only, refreshed on every DUAL entry and on stack re-init.
static bool s_gateway_addr_known;
static ble_addr_t s_gateway_addr;

#define MINIMED_SETTINGS_FILE     "/minimedsake"
#define MINIMED_SETTINGS_MAX_SIZE 256
static const char s_paired_setting_key[] = "paired";
static const char s_pump_addr_key[] = "pumpaddr";

static void prv_load_pump_paired(void) {
  struct pbl_settings_file fd;
  s_pump_addr_loaded = true;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    return; // no file yet -> stay unpaired (FE82)
  }
  uint8_t v = 0;
  if (pbl_settings_get(&fd, s_paired_setting_key, sizeof(s_paired_setting_key), &v, sizeof(v)) ==
      0) {
    s_pump_paired = (v != 0);
  }
  // The pump's identity address rides along so the pump link is recognised (and, in NORMAL,
  // rejected) even right after a cold boot, before the first handshake of the boot.
  ble_addr_t addr;
  if (pbl_settings_get(&fd, s_pump_addr_key, sizeof(s_pump_addr_key), (uint8_t *)&addr,
                        sizeof(addr)) == 0) {
    s_pump_id_addr = addr;
    s_pump_addr_known = true;
    s_pump_addr_persisted = true;
  }
  pbl_settings_close(&fd);
}

// Flash write deferred to KernelMain: the flag flips on the BT host task (handshake) or the app
// task (forget), neither of which should block on filesystem I/O.
static void prv_store_pump_paired_cb(void *data) {
  struct pbl_settings_file fd;
  if (pbl_settings_open(&fd, MINIMED_SETTINGS_FILE, MINIMED_SETTINGS_MAX_SIZE) != 0) {
    minimed_sake_log_evt("persist open fail");
    return;
  }
  uint8_t v = (data != NULL) ? 1 : 0;
  if (pbl_settings_set(&fd, s_paired_setting_key, sizeof(s_paired_setting_key), &v, sizeof(v)) !=
      0) {
    minimed_sake_log_evt("persist set fail");
  }
  if (s_pump_addr_known) {
    if (pbl_settings_set(&fd, s_pump_addr_key, sizeof(s_pump_addr_key), (uint8_t *)&s_pump_id_addr,
                          sizeof(s_pump_id_addr)) != 0) {
      minimed_sake_log_evt("persist addr fail");
    } else {
      s_pump_addr_persisted = true;
    }
  }
  pbl_settings_close(&fd);
}

static void prv_set_pump_paired(bool paired) {
  if (s_pump_paired == paired) {
    return; // no change -> no flash write (handshake re-runs on every reconnect)
  }
  s_pump_paired = paired;
  launcher_task_add_callback(prv_store_pump_paired_cb, paired ? (void *)1 : NULL);
}

// -------------------------------------------------------------------------------------------------
// Pump advert (DUAL mode)
// -------------------------------------------------------------------------------------------------
// The advertising subsystem has a single advertising instance and airs the first enabled
// advertisement, so this one airs ahead of the phone's reconnection advertisement and hands it
// a slice of airtime each second while nothing is connected, like the old advertising scheduler
// round-robined its jobs. While a connection is up it airs on its own (while_connected), which
// is the DUAL case that matters: the pump must find the watch while the phone holds a link.

// How long the pump advert stays at the fast (100 ms) interval before backing off to 500 ms.
// Same 30 s window as the phone's reconnection advert.
#define PUMP_ADVERT_FAST_DURATION_SECS (30)
#define PUMP_ADVERT_FAST_MS            100
#define PUMP_ADVERT_SLOW_MS            500

static int prv_pump_adv_set_data(void) {
  uint8_t buf[BLE_HS_ADV_MAX_SZ];
  const uint8_t len = minimed_sake_build_adv(buf, sizeof(buf));
  int rc = ble_gap_adv_set_data(buf, len);
  if (rc != 0) {
    return rc;
  }
  // No scan response: a stale one from a phone advert would make the watch answer active scans
  // as a Pebble while impersonating a Medtronic peripheral.
  return ble_gap_adv_rsp_set_data(NULL, 0);
}

// The pump advertisement, in the advertising config's list between discovery and reconnection.
struct pbl_bt_adv minimed_sake_adv = {
  .set_data = prv_pump_adv_set_data,
  .resume_short_secs = PUMP_ADVERT_FAST_DURATION_SECS,
  .short_interval_ms = PUMP_ADVERT_FAST_MS,
  .long_interval_ms = PUMP_ADVERT_SLOW_MS,
  .while_connected = true,
};

static bool s_pump_adv_slice_on;

extern bool bt_link_is_connected(void);

static void prv_pump_adv_rotate_work_fn(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_pump_adv_rotate_work, prv_pump_adv_rotate_work_fn);

static void prv_pump_adv_rotate_work_fn(struct pbl_work *work) {
  if (minimed_sake_get_mode() != MinimedSakeModeDual) {
    return;
  }
  // Phone and pump both connected: the connection pool is full, so no advertisement can start
  // and each cycle would only wake the work queue to be rejected. Either link dropping re-arms
  // this through the disconnect handler's advert update.
  if (bt_link_is_connected() && minimed_sake_pump_connected()) {
    return;
  }
  if (bt_link_is_connected() || minimed_sake_pump_connected()) {
    // A link is up: the pump advert airs on its own alongside it (while_connected).
    if (!s_pump_adv_slice_on) {
      pbl_bt_adv_enable(&minimed_sake_adv, PUMP_ADVERT_FAST_DURATION_SECS);
      s_pump_adv_slice_on = true;
    }
  } else if (s_pump_adv_slice_on) {
    pbl_bt_adv_disable(&minimed_sake_adv);
    s_pump_adv_slice_on = false;
  } else {
    pbl_bt_adv_enable(&minimed_sake_adv, PUMP_ADVERT_FAST_DURATION_SECS);
    s_pump_adv_slice_on = true;
  }
  pbl_delayed_work_schedule_next(&s_pump_adv_rotate_work, pbl_ms_to_ticks(1000));
}

static void prv_pump_advert_rebuild(void) {
  if (minimed_sake_get_mode() != MinimedSakeModeDual) {
    pbl_delayed_work_cancel(&s_pump_adv_rotate_work);
    pbl_bt_adv_disable(&minimed_sake_adv);
    s_pump_adv_slice_on = false;
    return;
  }
  s_pump_adv_slice_on = true;
  // enable re-airs an already-enabled advert, so a payload change (FE81/FE82) reaches the
  // controller instead of being skipped as unchanged.
  pbl_bt_adv_enable(&minimed_sake_adv, PUMP_ADVERT_FAST_DURATION_SECS);
  char line[32];
  snprintf(line, sizeof(line), "adv job FE8%c", s_pump_paired ? '1' : '2');
  minimed_sake_log_evt(line);
  pbl_delayed_work_reschedule(&pbl_sys_workq, &s_pump_adv_rotate_work, PBL_MSEC(1000));
}

void minimed_sake_pump_advert_start(void) {
  prv_pump_advert_rebuild();
}
void minimed_sake_pump_advert_stop(void) {
  prv_pump_advert_rebuild();
}
void minimed_sake_pump_advert_update(void) {
  prv_pump_advert_rebuild();
}

// The pump-pairing window: while in DUAL mode with the pump not yet bonded, any incoming
// connection is presumed to be the pump (its identity is unknown until the handshake completes)
// and pairing must use legacy Just Works. Closes once the pump is paired.
bool minimed_sake_pump_pairing_window(void) {
  return minimed_sake_get_mode() == MinimedSakeModeDual && !s_pump_paired;
}

// Cache the phone (gateway) identity so a reconnecting phone during the pump-pairing window is not
// misclassified as the pump. Called on the app/KernelMain task (toggle to DUAL, forget-pump) and
// on the BT host task from minimed_sake_service_init. The settings read is safe on either --
// prv_load_pump_paired below already reads the same way from service_init.
void minimed_sake_cache_gateway_addr(void) {
  s_gateway_addr_known = false;
  // The PRF store mirrors the gateway (phone) pairing: its peer is the phone.
  struct ble_store_value_sec peer;
  struct ble_store_value_sec our;
  char name[PBL_BT_DEVICE_NAME_BUFFER_SIZE];
  if (!pbl_bt_prf_store_get_pairing(&peer, &our, name)) {
    return;
  }
  s_gateway_addr = peer.peer_addr;
  s_gateway_addr_known = true;
}

// True if the peer is the cached phone (gateway) identity.
bool minimed_sake_addr_is_gateway(const uint8_t addr[6], uint8_t addr_type) {
  if (!s_gateway_addr_known || s_gateway_addr.type != addr_type) {
    return false;
  }
  return memcmp(s_gateway_addr.val, addr, 6) == 0;
}

// Recover the pump identity from the bond store. Needed on a watch that paired before the address
// was persisted: flash has the paired flag but no pumpaddr, and prv_set_pump_paired short-circuits
// on an unchanged flag, so nothing would write it. Until the address is known the first connect of
// every boot is classified as the phone -- addr_is_pump is false and the pairing window is shut
// once paired -- which routes the pump into the fw stack and later swallows its disconnect.
// The pump is the only bond that is not the PRF (gateway) pairing.
#define PUMP_BOND_SEARCH_MAX 4
typedef struct {
  int count;
  ble_addr_t addrs[PUMP_BOND_SEARCH_MAX];
} PumpBondSearch;

static void prv_adopt_pump_bond_cb(const struct pbl_bt_bond_info *info, void *context) {
  PumpBondSearch *search = (PumpBondSearch *)context;
  if (search->count >= PUMP_BOND_SEARCH_MAX) {
    return;
  }
  search->addrs[search->count++] = info->addr;
}

// Runs on KernelMain, never on the BT host task: this reads the bond store, and doing that from
// inside minimed_sake_service_init hangs BT init. Scheduling it also keeps the read off whatever
// init ordering the bond store itself needs. The pump cannot connect before the user toggles to
// DUAL, so landing a beat later is soon enough.
static void prv_adopt_pump_bond_cb2(void *unused) {
  if (!s_gateway_addr_known) {
    minimed_sake_cache_gateway_addr();
  }
  PumpBondSearch search = {0};
  pbl_bt_foreach_bond(prv_adopt_pump_bond_cb, &search);
  int found = 0;
  ble_addr_t addr = {0};
  for (int i = 0; i < search.count; i++) {
    if (s_gateway_addr_known && ble_addr_cmp(&search.addrs[i], &s_gateway_addr) == 0) {
      continue; // the phone
    }
    found++;
    addr = search.addrs[i];
  }
  if (found != 1) {
    return; // no pump bond, or ambiguous -- leave it to the next handshake
  }
  s_pump_id_addr = addr;
  s_pump_addr_known = true;
  minimed_sake_log_evt("pump addr from bond");
}

static void prv_adopt_pump_bond(void) {
  launcher_task_add_callback(prv_adopt_pump_bond_cb2, NULL);
}

static void prv_rng(void *ud, uint8_t *out, size_t n) {
  (void)ud;
  ble_hs_hci_rand(out, (int)n); // the NimBLE host's CSPRNG (also used for SM pairing randoms)
}

static void prv_defer_notify(uint16_t conn, const uint8_t payload[SAKE_MESSAGE_SIZE],
                             uint32_t delay_ms) {
  s_notify_conn = conn;
  memcpy(s_notify_buf, payload, SAKE_MESSAGE_SIZE);
  ble_npl_callout_reset(&s_notify_co, ble_npl_time_ms_to_ticks32(delay_ms));
}

// Medtronic's custom Device Information service on the VENDOR base:
// 00000900-0000-1000-0000-009132591325. The pump matches this during discovery and refuses to
// pair when only the standard 0x180A DIS is present. Its characteristics use standard SIG 16-bit
// UUIDs; values are placeholders (the pump doesn't validate them -- SAKE is the real auth).
static const ble_uuid128_t s_dis_svc_uuid = BLE_UUID128_INIT(
    0x25, 0x13, 0x59, 0x32, 0x91, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00);

static const ble_uuid16_t s_dis_manuf_uuid = BLE_UUID16_INIT(0x2A29);
static const ble_uuid16_t s_dis_model_uuid = BLE_UUID16_INIT(0x2A24);
static const ble_uuid16_t s_dis_serial_uuid = BLE_UUID16_INIT(0x2A25);
static const ble_uuid16_t s_dis_fw_uuid = BLE_UUID16_INIT(0x2A26);
static const ble_uuid16_t s_dis_hw_uuid = BLE_UUID16_INIT(0x2A27);
static const ble_uuid16_t s_dis_sw_uuid = BLE_UUID16_INIT(0x2A28);
static const ble_uuid16_t s_dis_sysid_uuid = BLE_UUID16_INIT(0x2A23);
static const ble_uuid16_t s_dis_pnp_uuid = BLE_UUID16_INIT(0x2A50);
static const ble_uuid16_t s_dis_reg_uuid = BLE_UUID16_INIT(0x2A2A);

static int prv_sake_port_access(uint16_t conn_handle, uint16_t attr_handle,
                                struct ble_gatt_access_ctxt *ctxt, void *arg) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
    return BLE_ATT_ERR_UNLIKELY;
  }

  uint8_t buf[SAKE_MESSAGE_SIZE] = {0};
  uint16_t len = 0;
  int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len);
  if (rc != 0) {
    PBL_LOG_ERR("minimed: write copy failed 0x%04x", (uint16_t)rc);
    return BLE_ATT_ERR_UNLIKELY;
  }

  // The pump's first handshake write is 20 zero bytes (per SAKE init sequence).
  bool all_zero = true;
  for (uint16_t i = 0; i < len; i++) {
    if (buf[i] != 0) {
      all_zero = false;
      break;
    }
  }
  PBL_LOG_INFO("minimed: pump WRITE conn=%d len=%u%s [%02x %02x %02x %02x]", conn_handle, len,
               all_zero ? " (all-zero)" : "", buf[0], buf[1], buf[2], buf[3]);
  char line[32];
  if (all_zero) {
    // The first (stage 0) write is the milestone that proved the initial implementation; keep its
    // distinct report.
    minimed_sake_report(MinimedSakeStageWrote);
  }
  snprintf(line, sizeof(line), "wrote %u:%02x %02x %02x %02x", len, buf[0], buf[1], buf[2], buf[3]);
  minimed_sake_log_evt(line);

  if (!s_keydb_ok) {
    return 0; // no key DB -> stay inert (initial implementation behavior: log the write, don't
              // handshake)
  }

  // Advance the handshake. The wake-up (20 zeros on subscribe) is NOT fed here -- only pump writes.
  uint8_t reply[SAKE_MESSAGE_SIZE];
  sake_result r = sake_server_handshake(&s_server, buf, reply);
  int stage = s_server.stage;
  if (r == SAKE_RESULT_MSG) {
    prv_defer_notify(conn_handle, reply, 30);
    snprintf(line, sizeof(line), "sent reply (st%d)", stage);
    minimed_sake_log_evt(line);
  } else if (r == SAKE_RESULT_DONE) {
    prv_set_pump_paired(true);  // pump is bonded now -> advertise FE81 (reconnect) from here on
    struct ble_gap_conn_desc d; // remember who the pump is, for the v29 PUMP/phone conn label
    if (ble_gap_conn_find(conn_handle, &d) == 0) {
      const bool changed =
          !s_pump_addr_known || memcmp(&s_pump_id_addr, &d.peer_id_addr, sizeof(s_pump_id_addr));
      s_pump_id_addr = d.peer_id_addr;
      s_pump_addr_known = true;
      // Persist here, not only via prv_set_pump_paired: on a watch that was already paired the
      // flag never changes, so that path never fires and the address would stay RAM-only. Then
      // every cold boot classifies the pump's first connect as the phone (the pairing window is
      // closed once paired), routing a link into the fw stack whose disconnect is later swallowed.
      if (changed || !s_pump_addr_persisted) {
        launcher_task_add_callback(prv_store_pump_paired_cb, s_pump_paired ? (void *)1 : NULL);
      }
    }
    minimed_sake_report(MinimedSakeStageHandshakeComplete);
    minimed_sake_sender_send_pump_link_state(PUMP_LINK_READY);
    minimed_sake_sender_commit();
    minimed_transport_nimble_link_up(conn_handle); // the session starts its GATT client reads
    // The pump is bonded now: close the pump-pairing window (back to strict LESC for the phone)
    // and re-air the pump advert as FE81.
    minimed_sake_apply_sm_config(false);
    minimed_sake_pump_advert_update();
  } else {
    snprintf(line, sizeof(line), "sake ERR (st%d)", stage);
    minimed_sake_log_evt(line);
  }
  return 0;
}

static int prv_dis_access(uint16_t conn_handle, uint16_t attr_handle,
                          struct ble_gatt_access_ctxt *ctxt, void *arg) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) {
    return BLE_ATT_ERR_UNLIKELY;
  }

  static const uint8_t zeros[8] = {0};
  const ble_uuid_t *u = ctxt->chr->uuid;
  const uint8_t *val = zeros;
  uint16_t len = 0;

  if (ble_uuid_cmp(u, &s_dis_manuf_uuid.u) == 0) {
    val = (const uint8_t *)"Pebble";
    len = 6;
  } else if (ble_uuid_cmp(u, &s_dis_model_uuid.u) == 0) {
    val = (const uint8_t *)"Mobile";
    len = 6;
  } else if (ble_uuid_cmp(u, &s_dis_serial_uuid.u) == 0) {
    val = (const uint8_t *)"PB";
    len = 2;
  } else if (ble_uuid_cmp(u, &s_dis_fw_uuid.u) == 0 || ble_uuid_cmp(u, &s_dis_hw_uuid.u) == 0 ||
             ble_uuid_cmp(u, &s_dis_sw_uuid.u) == 0) {
    val = (const uint8_t *)"0";
    len = 1;
  } else if (ble_uuid_cmp(u, &s_dis_sysid_uuid.u) == 0) {
    len = 8; // System ID: 8 zero bytes
  } else if (ble_uuid_cmp(u, &s_dis_pnp_uuid.u) == 0) {
    len = 7; // PnP ID: 7 zero bytes
  } else if (ble_uuid_cmp(u, &s_dis_reg_uuid.u) == 0) {
    len = 0; // Regulatory cert list: empty
  }

  int rc = os_mbuf_append(ctxt->om, val, len);
  return (rc == 0) ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

#define DIS_READ_CHR(uuid_ptr) \
  {.uuid = (uuid_ptr), .access_cb = prv_dis_access, .flags = BLE_GATT_CHR_F_READ}

static const struct ble_gatt_svc_def s_sake_svcs[] = {
  {
    // Medtronic custom Device Information service (required for pairing).
    .type = BLE_GATT_SVC_TYPE_PRIMARY,
    .uuid = &s_dis_svc_uuid.u,
    .characteristics =
        (struct ble_gatt_chr_def[]){
          DIS_READ_CHR(&s_dis_manuf_uuid.u),
          DIS_READ_CHR(&s_dis_model_uuid.u),
          DIS_READ_CHR(&s_dis_serial_uuid.u),
          DIS_READ_CHR(&s_dis_fw_uuid.u),
          DIS_READ_CHR(&s_dis_hw_uuid.u),
          DIS_READ_CHR(&s_dis_sw_uuid.u),
          DIS_READ_CHR(&s_dis_sysid_uuid.u),
          DIS_READ_CHR(&s_dis_pnp_uuid.u),
          DIS_READ_CHR(&s_dis_reg_uuid.u),
          {
            0, /* no more characteristics */
          },
        },
  },
  {
    .type = BLE_GATT_SVC_TYPE_PRIMARY,
    .uuid = &s_sake_svc_uuid.u,
    .characteristics =
        (struct ble_gatt_chr_def[]){
          {
            .uuid = &s_sake_port_chr_uuid.u,
            .access_cb = prv_sake_port_access,
            .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
            .val_handle = &s_sake_port_val_handle,
          },
          {
            0, /* no more characteristics */
          },
        },
  },
  {
    0, /* no more services */
  },
};

// Runs on the BT host task; sends whatever prv_defer_notify staged (wake-up or a handshake reply).
static void prv_notify_cb(struct ble_npl_event *ev) {
  struct os_mbuf *om = ble_hs_mbuf_from_flat(s_notify_buf, sizeof(s_notify_buf));
  if (!om) {
    minimed_sake_log_evt("notify mbuf fail");
    return;
  }
  int rc = ble_gatts_notify_custom(s_notify_conn, s_sake_port_val_handle, om);
  char line[24];
  snprintf(line, sizeof(line), "notify rc=0x%04x", (uint16_t)rc);
  minimed_sake_log_evt(line);
}

uint16_t minimed_sake_port_val_handle(void) {
  return s_sake_port_val_handle;
}

void minimed_sake_handle_subscribe(uint16_t conn_handle, uint16_t attr_handle, bool notify) {
  if (attr_handle != s_sake_port_val_handle || !notify) {
    return;
  }

  minimed_sake_report(MinimedSakeStageSubscribed);
  // A new handshake starts: no data until it completes, whatever the link did before.
  minimed_sake_sender_send_pump_link_state(PUMP_LINK_UP);
  minimed_sake_sender_commit();
  // Start a fresh handshake for this subscription -- the pump restarts from stage 0 on every
  // pairing attempt, so re-init the server (and draw new server key material) each time.
  if (s_keydb_ok) {
    sake_server_init(&s_server, &s_keydb, SAKE_DEV_MOBILE_APPLICATION, prv_rng, NULL);
  }
  // Defer the 20-zero wake-up ~120ms. Sending it synchronously here is too early -- it can go out
  // before the CCCD write-response, so the pump never registers notifications, waits, then drops
  // (disc reason 0x13). The working Android bridge likewise posts it to a worker thread.
  uint8_t wakeup[SAKE_MESSAGE_SIZE] = {0};
  prv_defer_notify(conn_handle, wakeup, 120);
}

// The stand-in link (minimed_fake_pump.c) has no handshake and brings its own cipher.
#ifndef CONFIG_NIMBLE_HCI_FAKE
bool minimed_sake_decrypt(const uint8_t *in, uint16_t n, uint8_t *out, uint16_t out_cap,
                          uint16_t *out_len) {
  if (!s_keydb_ok || !sake_server_is_complete(&s_server)) {
    return false;
  }
  // sake_decrypt_from_pump writes n-3 plaintext bytes unconditionally; `n` is an external device's
  // frame length and the MTU is not clamped to 20, so bound it against the caller's buffer here.
  if (n < 3 || (uint16_t)(n - 3) > out_cap) {
    return false;
  }
  size_t out_n = 0;
  if (!sake_decrypt_from_pump(&s_server, in, n, out, &out_n)) {
    return false;
  }
  *out_len = (uint16_t)out_n;
  return true;
}

bool minimed_sake_encrypt(const uint8_t *in, uint16_t n, uint8_t *out, uint16_t *out_len) {
  if (!s_keydb_ok || !sake_server_is_complete(&s_server)) {
    return false;
  }
  sake_encrypt_for_pump(&s_server, in, n, out);
  *out_len = (uint16_t)(n + 3); // SeqCrypt appends a 1-byte counter + 2-byte MAC
  return true;
}
#endif // !CONFIG_NIMBLE_HCI_FAKE

uint8_t minimed_sake_build_adv(uint8_t *buf, uint8_t buf_len) {
  // Flags: LE General Discoverable + BR/EDR not supported.
  // Complete 16-bit Service Class UUID list: 0xfe82 (SAKE, first-pair) or 0xfe81 (reconnect --
  // what an already-bonded pump scans for; it ignores the rest of the payload then).
  // Manufacturer data: Medtronic company 0x01f9, payload = 0x00 + "Mobile PB" + 0x00.
  // Matches the working Android bridge; the pump reads the name from mfr data, not the GAP name.
  //
  // Do NOT lengthen the name without testing pairing on hardware. "Mobile Pebble" was tried in v34
  // and the pump then reported "device not found", even though a laptop scanner confirmed the
  // advert was well-formed (FE82 present, flags 0x06, -34 dBm) and the name is legal per
  // Documentation/bluetooth.md ("Mobile " + 0-7 chars). Reverted to these exact bytes, which have
  // paired reliably since v10. Unexplained, so treat the payload as load-bearing.
  static const uint8_t adv[] = {
    0x02,
    0x01,
    0x06,
    0x03,
    0x03,
    0x82,
    0xfe,
    // mfr data (company 0x01f9): 0x00 + name + 0x00. Name "Mobile PB" (9 chars) -> payload
    // len 0x0e.
    0x0e,
    0xff,
    0xf9,
    0x01,
    0x00,
    'M',
    'o',
    'b',
    'i',
    'l',
    'e',
    ' ',
    'P',
    'B',
    0x00,
  };
  if (buf_len < sizeof(adv)) {
    return 0;
  }
  memcpy(buf, adv, sizeof(adv));
  if (s_pump_paired) {
    buf[5] = 0x81; // service class low byte: 0xfe82 -> 0xfe81
  }
  return sizeof(adv);
}

bool minimed_sake_pump_paired(void) {
  return s_pump_paired;
}

bool minimed_sake_addr_is_pump(const ble_addr_t *addr) {
  if (!s_pump_addr_loaded) {
    // Bonding pruning asks before service init has loaded the persisted address.
    prv_load_pump_paired();
  }
  return s_pump_addr_known && ble_addr_cmp(addr, &s_pump_id_addr) == 0;
}

// True if this connection is the pump's: a tracked pump or rejected-pump handle, the known pump
// identity, or any peer while the pump-pairing window is open that is not the cached phone.
bool minimed_sake_conn_is_pump(uint16_t conn_handle, const ble_addr_t *addr) {
  if (conn_handle == s_sake_conn_handle || conn_handle == s_rejected_pump_conn) {
    return true;
  }
  if (addr == NULL) {
    return false;
  }
  return minimed_sake_addr_is_pump(addr) ||
         (minimed_sake_pump_pairing_window() &&
          !minimed_sake_addr_is_gateway(addr->val, addr->type));
}

bool minimed_sake_pump_connected(void) {
  return s_sake_conn_handle != BLE_HS_CONN_HANDLE_NONE;
}

// Drop recorded link handles. Called before a NORMAL kill-switch restart so a stale handle from
// before the restart cannot alias a later phone connection.
void minimed_sake_clear_link_state(void) {
  s_sake_conn_handle = BLE_HS_CONN_HANDLE_NONE;
  s_rejected_pump_conn = BLE_HS_CONN_HANDLE_NONE;
  minimed_sake_sender_send_pump_link_state(PUMP_LINK_OFFLINE);
  minimed_sake_sender_commit();
}

// Re-air the pump advert under the current payload and drop the live pump link, if any. The phone
// link is never touched.
void minimed_sake_force_readvertise(void) {
  if (s_sake_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
    ble_gap_terminate(s_sake_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
  }
  minimed_sake_pump_advert_update();
}

// Connection interval / peripheral latency / supervision timeout, in milliseconds, to the
// on-watch log. Interval x (latency + 1) is how often the radio actually has to wake.
static void prv_log_conn_params(const struct ble_gap_conn_desc *desc) {
  char line[32];
  snprintf(line, sizeof(line), "prm %ums lat%u sv%ums",
           (unsigned)(desc->conn_itvl * BLE_HCI_CONN_ITVL / 1000), (unsigned)desc->conn_latency,
           (unsigned)(desc->supervision_timeout * BLE_HCI_CONN_SPVN_TMO_UNITS));
  minimed_sake_log_evt(line);
}

// The GAP events, on the BT host task. The pump link is driver-private: the firmware stack's link
// handler skips pump connections (see link.c), and this listener records the pump link, rejects
// it in NORMAL, and hands its notifications to the transport. The phone link is only logged.
static struct ble_gap_event_listener s_gap_listener;

static int prv_gap_event(struct ble_gap_event *event, void *arg) {
  char line[64];
  struct ble_gap_conn_desc desc;

  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
      if (event->connect.status != 0 || ble_gap_conn_find(event->connect.conn_handle, &desc) != 0) {
        return 0;
      }
      const bool is_pump = minimed_sake_conn_is_pump(event->connect.conn_handle, &desc.peer_id_addr);
      if (minimed_sake_get_mode() == MinimedSakeModeNormal && is_pump) {
        // In NORMAL we advertise for the phone, so a pump connection here would run SAKE and
        // squat a slot, blocking the phone. Reject it; the marker makes its disconnect be
        // swallowed by the link handler instead of routed as a phone disconnect.
        minimed_sake_log_evt("pump conn in NORMAL -> drop");
        s_rejected_pump_conn = event->connect.conn_handle;
        int rc = ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        if (rc != 0) {
          snprintf(line, sizeof(line), "pump drop FAIL 0x%04x", (uint16_t)rc);
          minimed_sake_log_evt(line);
        }
        return 0;
      }
      if (minimed_sake_get_mode() == MinimedSakeModeDual && is_pump) {
        s_sake_conn_handle = event->connect.conn_handle;
        minimed_sake_sender_send_pump_link_state(PUMP_LINK_UP);
        minimed_sake_sender_commit();
        minimed_sake_report(MinimedSakeStageConnected);
        snprintf(line, sizeof(line), "conn PUMP m=D %02x:%02x t%u", desc.peer_id_addr.val[5],
                 desc.peer_id_addr.val[0], desc.peer_id_addr.type);
        minimed_sake_log_evt(line);
        prv_log_conn_params(&desc);
        // The controller stopped advertising for this connection; re-air the pump advert so the
        // pump can be found again alongside the phone link.
        minimed_sake_pump_advert_update();
        return 0;
      }
      if (minimed_sake_get_mode() == MinimedSakeModeDual) {
        snprintf(line, sizeof(line), "conn phone m=D %02x:%02x t%u", desc.peer_id_addr.val[5],
                 desc.peer_id_addr.val[0], desc.peer_id_addr.type);
        minimed_sake_log_evt(line);
        prv_log_conn_params(&desc);
      }
      // A phone connection reusing a handle a pump link used before a stack restart: drop the
      // stale markers, or this phone's disconnect would be swallowed as the pump's.
      if (event->connect.conn_handle == s_sake_conn_handle) {
        s_sake_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        minimed_sake_sender_send_pump_link_state(PUMP_LINK_OFFLINE);
        minimed_sake_sender_commit();
      }
      if (event->connect.conn_handle == s_rejected_pump_conn) {
        s_rejected_pump_conn = BLE_HS_CONN_HANDLE_NONE;
      }
      break;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
      const uint16_t conn_handle = event->disconnect.conn.conn_handle;
      snprintf(line, sizeof(line), "disc hdl=%u r=0x%02x sake=%u rej=%u %02x:%02x", conn_handle,
               (uint8_t)event->disconnect.reason, s_sake_conn_handle, s_rejected_pump_conn,
               event->disconnect.conn.peer_id_addr.val[5],
               event->disconnect.conn.peer_id_addr.val[0]);
      minimed_sake_log_evt(line);
      if (conn_handle == s_rejected_pump_conn) {
        s_rejected_pump_conn = BLE_HS_CONN_HANDLE_NONE;
        minimed_sake_log_evt("pump drop done -> re-advertise");
        return 0;
      }
      if (conn_handle == s_sake_conn_handle ||
          minimed_sake_addr_is_pump(&event->disconnect.conn.peer_id_addr)) {
        s_sake_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        minimed_sake_sender_send_pump_link_state(PUMP_LINK_OFFLINE);
        minimed_sake_sender_commit();
        minimed_transport_nimble_link_down();
        snprintf(line, sizeof(line), "disc pump reason=0x%02x", (uint8_t)event->disconnect.reason);
        minimed_sake_log_evt(line);
        minimed_sake_report(MinimedSakeStageDisconnected);
        minimed_sake_pump_advert_update();
        return 0;
      }
      snprintf(line, sizeof(line), "disc UNTRACKED r=0x%02x %02x:%02x",
               (uint8_t)event->disconnect.reason, event->disconnect.conn.peer_id_addr.val[5],
               event->disconnect.conn.peer_id_addr.val[0]);
      minimed_sake_log_evt(line);
      break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
      if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0 && desc.sec_state.encrypted) {
        minimed_sake_report(MinimedSakeStageEncrypted);
      }
      break;
    case BLE_GAP_EVENT_CONN_UPDATE:
      if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0 &&
          minimed_sake_conn_is_pump(event->conn_update.conn_handle, &desc.peer_id_addr)) {
        prv_log_conn_params(&desc);
      }
      break;
    case BLE_GAP_EVENT_MTU:
      if (event->mtu.conn_handle == s_sake_conn_handle) {
        snprintf(line, sizeof(line), "mtu %u ch%u", event->mtu.value, event->mtu.channel_id);
        minimed_sake_log_evt(line);
      }
      break;
    case BLE_GAP_EVENT_SUBSCRIBE:
      if (event->subscribe.conn_handle == s_sake_conn_handle) {
        snprintf(line, sizeof(line), "sub a%u r%u n%u>%u i%u>%u", event->subscribe.attr_handle,
                 event->subscribe.reason, event->subscribe.prev_notify, event->subscribe.cur_notify,
                 event->subscribe.prev_indicate, event->subscribe.cur_indicate);
        minimed_sake_log_evt(line);
      }
      minimed_sake_handle_subscribe(event->subscribe.conn_handle, event->subscribe.attr_handle,
                                    event->subscribe.cur_notify);
      break;
    case BLE_GAP_EVENT_NOTIFY_RX:
      // The transport copies what it needs out of the mbuf, so the clients' own listener can
      // still run on the same event.
      if (minimed_sake_get_mode() == MinimedSakeModeDual) {
        (void)minimed_transport_nimble_handle_notify(event->notify_rx.conn_handle,
                                                     event->notify_rx.attr_handle, event->notify_rx.om);
      }
      break;
    case BLE_GAP_EVENT_NOTIFY_TX:
      if (event->notify_tx.conn_handle == s_sake_conn_handle) {
        snprintf(line, sizeof(line), "ntx a%u st%d i%u", event->notify_tx.attr_handle,
                 event->notify_tx.status, event->notify_tx.indication);
        minimed_sake_log_evt(line);
      }
      break;
    default:
      snprintf(line, sizeof(line), "gap evt unhandled %d", (int)event->type);
      minimed_sake_log_evt(line);
      break;
  }
  return 0;
}

void minimed_sake_forget_pump(void) {
  prv_set_pump_paired(false);
  minimed_sake_log_evt("forget pump -> FE82");
  if (minimed_sake_get_mode() == MinimedSakeModeDual) {
    // Open the pump-pairing window: legacy JW for the next pair, FE82 advert, and drop any live
    // pump link so the pump re-pairs fresh. The phone link is untouched.
    minimed_sake_cache_gateway_addr();
    minimed_sake_apply_sm_config(true);
    minimed_sake_pump_advert_update();
    minimed_sake_force_readvertise();
  }
}

void minimed_sake_apply_sm_config(bool pump_window) {
  // The pump and the phone want opposite Security Manager settings, and NimBLE reads ble_hs_cfg
  // live when it builds each pairing request -- so flip at runtime instead of baking one
  // compromise into syscfg. The phone keeps the stock strict-LESC bond (no re-pair dance on every
  // reflash) while the pump pairs legacy Just Works -- only during the pump-pairing window (DUAL
  // mode with the pump not yet bonded).
  if (pump_window) {
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT; // pump: no MITM -> Just Works
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_our_key_dist = 3; // + IRK/identity so the pump can resolve our RPA on reconnect
    ble_hs_cfg.sm_their_key_dist = 3;
    minimed_sake_log_evt("SM: pump (legacy JW)");
  } else {
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_YESNO; // phone: stock LESC + numeric-compare MITM
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_our_key_dist = 1;
    ble_hs_cfg.sm_their_key_dist = 3;
  }
}

int minimed_sake_service_init(void) {
  ble_npl_callout_init(&s_notify_co, nimble_port_get_dflt_eventq(), prv_notify_cb, NULL);
  /* Listeners outlive the stack: a second registration is refused. */
  (void)ble_gap_event_listener_register(&s_gap_listener, prv_gap_event, NULL);
  minimed_task_init();

  // Re-arm DUAL state after a Bluetooth stack restart that was triggered while in DUAL (the
  // pump-liveness watchdog's recovery, or a manual DUAL-keep restart). s_mode survives the
  // restart (it is a static), but the loopback session and the driver's link state were torn down
  // with the stack -- re-create them.
  // The advert half of the re-arm is NOT done here. This runs inside pbl_bt_start, and
  // bluetooth_ctl.c calls bt_advertising_init() immediately afterwards, which disables every
  // advert in the config. Anything enabled here would be discarded before it can ever air.
  // minimed_sake_bt_started() does that part, after it.
  if (minimed_sake_get_mode() == MinimedSakeModeDual) {
    minimed_sake_clear_link_state();
    minimed_sake_cache_gateway_addr();
    minimed_sake_apply_sm_config(minimed_sake_pump_pairing_window());
    minimed_sake_sender_set_mode(true);
  } else {
    // Boot mode is NORMAL: make sure the phone gets the stock strict config even though we compile
    // with the permissive legacy gates (SC_ONLY 0 / LEGACY 1) the pump needs.
    minimed_sake_apply_sm_config(false);
  }

  prv_load_pump_paired();
  if (s_pump_paired) {
    minimed_sake_log_evt("paired (persisted): FE81");
    if (!s_pump_addr_known) {
      prv_adopt_pump_bond(); // paired before pumpaddr existed; the handshake will persist it
    }
  }

  s_keydb_ok = sake_keydb_parse(&s_keydb, s_pump_keydb_bytes, sizeof(s_pump_keydb_bytes));
  if (s_keydb_ok) {
    sake_server_init(&s_server, &s_keydb, SAKE_DEV_MOBILE_APPLICATION, prv_rng, NULL);
  } else {
    PBL_LOG_ERR("minimed: key DB parse failed (CRC/length) -- handshake disabled");
  }

  int rc = ble_gatts_count_cfg(s_sake_svcs);
  if (rc != 0) {
    PBL_LOG_ERR("minimed: count_cfg failed 0x%04x", (uint16_t)rc);
    return rc;
  }
  rc = ble_gatts_add_svcs(s_sake_svcs);
  if (rc != 0) {
    PBL_LOG_ERR("minimed: add_svcs failed 0x%04x", (uint16_t)rc);
    return rc;
  }
  PBL_LOG_INFO("minimed: service registered (MiniMed)");
  minimed_sake_report(MinimedSakeStageAdvertising);
#ifdef CONFIG_NIMBLE_HCI_FAKE
  minimed_fake_pump_start();
#endif
  return 0;
}
