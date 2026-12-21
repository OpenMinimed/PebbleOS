/* SPDX-FileCopyrightText: 2025 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "hci_alloc.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include <pbl/bluetooth/id_addr.h>
#include <pbl/board.h>
#include <pbl/drivers/mbox.h>
#include <pbl/drivers/remoteproc/sf32lb.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/barrier.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/fatal.h>
#include <pbl/kernel/idle.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/timer.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>
#include <pbl/soc/sf32lb/idle.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>

#include <kernel/event_loop.h>
// NOTE: transport.h needs os_mbuf.h to be included first
// clang-format off
#include <os/os_mbuf.h>
// clang-format on
#include <nimble/hci_common.h>
#include <nimble/nimble_port_pebble.h>
#include <nimble/transport.h>
#include <nimble/transport/hci_h4.h>
#include <nimble/transport_impl.h>

#include <lpsys.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

#define HCI_WRITE_TIMEOUT_MS 100U

#define BLE_HCI_EXT_SF32LB52_BLE_READY 0xFC11U

// Controller NVDS, read by the LCPU ROM on boot, in its SRAM region
#ifdef CONFIG_SOC_SF32LB57
#define NVDS_OFFSET 0x13600U
#else
#define NVDS_OFFSET 0xfe00U
#endif
#define NVDS_MAGIC   0x4e564453UL
#define NVDS_HDR_LEN 8U

#define NVDS_TAG_BD_ADDR     0x01U
#define NVDS_TAG_WAKEUP_TIME 0x0dU
#define NVDS_TAG_SLEEP_ENABLE 0x11U
#define NVDS_BD_ADDR_LEN     6U

#define NVDS_WAKEUP_TIME_US 4500U

// Maximum sleep duration (10 s), controller logs off, scheduling
static const uint8_t s_nvds_defaults[] = {0x12U, 0x01U, 0x01U, 0x2fU, 0x04U, 0x20U,
                                          0x00U, 0x00U, 0x00U, 0x15U, 0x01U, 0x01U};

// HCI ring layout, fixed by the LCPU ROM. Indexes: offset in the upper half, a mirror flag
// toggled on each wrap in the lower half (same offset: empty if mirrors match, full otherwise).
struct ring {
  uint32_t rd_buf;
  uint32_t wr_buf;
  uint32_t rd_idx;
  uint32_t wr_idx;
  int16_t size;
};

static_assert(sizeof(struct ring) == 20U);

#define RING_IDX_MASK    PBL_GENMASK(31, 16)
#define RING_MIRROR_MASK PBL_GENMASK(15, 0)

#define RING_POOL_SIZE(region_size) (((region_size) - sizeof(struct ring)) & ~3U)

// LCPU to HCPU ring, in the LCPU SRAM region
#ifdef CONFIG_SOC_SF32LB57
#define RX_RING_OFFSET 0x13a00U
#else
#define RX_RING_OFFSET 0x2800U
#endif
#define RX_RING_SIZE      512U
#define RX_RING_POOL_SIZE RING_POOL_SIZE(RX_RING_SIZE)

static struct pbl_thread s_hci_thread;
PBL_THREAD_STACK_DEFINE(s_hci_task_stack, CONFIG_NIMBLE_HCI_THREAD_STACK_SIZE);
static PBL_SEM_DEFINE(s_hci_data_ready, 0, 1);
// Given once the LCPU runs, and given back by each waiter
static PBL_SEM_DEFINE(s_lcpu_ready, 0, 1);
static atomic_bool s_lcpu_up;
// Held while a packet is written, so that packets of two threads do not mix.
static PBL_MUTEX_DEFINE(s_tx_lock);
static struct hci_h4_sm s_hci_h4sm;

// Faults of the transport, counted for the life of the watch: the flash log keeps a few hours, and
// a fault that comes once a week needs weeks to judge a fix. Stored when it happens, from the
// kernel task, so the count is in flash before anything that follows can take the watch down.
#define DIAG_FILE      "/hcidiag"
#define DIAG_FILE_SIZE 128 // twice the record: an overwrite holds the old and the new one

struct hci_diag {
  uint32_t lock_cmd;     // a command found the TX lock busy
  uint32_t lock_acl;     // ACL data found the TX lock busy
  uint32_t db_stuck;     // the LCPU did not take a doorbell
  uint32_t db_recovered; // the LCPU took the data again after that
  uint32_t last;         // time of the last, UTC seconds
};

static const char s_diag_key[] = "hciDiag";
static struct hci_diag s_diag;

static void prv_diag_store_cb(void *data) {
  const struct hci_diag d = s_diag;
  struct pbl_settings_file fd;

  if (pbl_settings_open(&fd, DIAG_FILE, DIAG_FILE_SIZE) != 0) {
    PBL_LOG_WRN("hci: diag open failed");
    return;
  }
  if (pbl_settings_set(&fd, s_diag_key, sizeof(s_diag_key), &d, sizeof(d)) != 0) {
    PBL_LOG_WRN("hci: diag store failed");
  }
  pbl_settings_close(&fd);
}

// Not from an interrupt
static void prv_diag_note(uint32_t *counter) {
  (*counter)++;
  s_diag.last = (uint32_t)pbl_realtime();
  launcher_task_add_callback(prv_diag_store_cb, NULL);
}

static void prv_diag_load(void) {
  struct pbl_settings_file fd;

  if (pbl_settings_open(&fd, DIAG_FILE, DIAG_FILE_SIZE) != 0) {
    return;
  }
  (void)pbl_settings_get(&fd, s_diag_key, sizeof(s_diag_key), &s_diag, sizeof(s_diag));
  pbl_settings_close(&fd);

  PBL_LOG_INFO("hci: faults so far: lock busy cmd %lu acl %lu, doorbell stuck %lu recovered %lu",
               (unsigned long)s_diag.lock_cmd, (unsigned long)s_diag.lock_acl,
               (unsigned long)s_diag.db_stuck, (unsigned long)s_diag.db_recovered);
}

//! Lifetime fault counts: lock busy cmd, lock busy acl, doorbell stuck, doorbell recovered, and
//! the time of the last.
void pbl_hci_sf32lb_get_diag(uint32_t out[5]) {
  out[0] = s_diag.lock_cmd;
  out[1] = s_diag.lock_acl;
  out[2] = s_diag.db_stuck;
  out[3] = s_diag.db_recovered;
  out[4] = s_diag.last;
}

// Take the TX lock. A busy lock is a write that would have interleaved: count and log it.
static void prv_tx_lock(const char *what) {
  if (pbl_mutex_lock(&s_tx_lock, PBL_NO_WAIT) != 0) {
    PBL_LOG_WRN("hci: TX lock busy (%s)", what);
    prv_diag_note(what[0] == 'C' ? &s_diag.lock_cmd : &s_diag.lock_acl);
    pbl_mutex_lock(&s_tx_lock, PBL_FOREVER);
  }
}

// Written data the LCPU has yet to take; sleep is blocked meanwhile
static bool s_busy;
// Data from the LCPU yet to read; it may sleep once there is none, so its RAM stays untouched
static volatile uint32_t s_rx_pending;
// Doorbell counters and times (ms uptime), read by pbl_hci_sf32lb_dump_state() after a failure
static volatile uint32_t s_tx_kicks, s_tx_dones, s_rx_kicks, s_last_tx_ms, s_last_rx_ms;

/* The last packets either way, kept for a post-mortem: when the controller stops answering, the
 * last command it took and the last event it sent tell where it stopped. In RAM, so a core dump
 * holds them (s_hist), and dump_state() logs them.
 */
#define HIST_N 16U

struct hist_entry {
  uint32_t ms;    // uptime
  uint16_t code;  // command opcode, event code, or ACL handle
  uint16_t extra; // opcode a command event answers, LE subevent, or the length of an ACL packet
  char kind;      // 'c' command out, 'a' ACL out, 'e' event in, 'A' ACL in
};

static struct hist_entry s_hist[HIST_N];
static volatile uint32_t s_hist_n;

static void prv_hist_add(char kind, uint16_t code, uint16_t extra) {
  pbl_irq_lock();
  struct hist_entry *e = &s_hist[s_hist_n % HIST_N];
  e->ms = (uint32_t)pbl_uptime_ms();
  e->code = code;
  e->extra = extra;
  e->kind = kind;
  s_hist_n++;
  pbl_irq_unlock();
}

static inline volatile struct ring *prv_tx(void) {
  return (volatile struct ring *)pbl_rproc_sf32lb_get_ipc_mem(BT_CONTROLLER)->base;
}

static inline volatile struct ring *prv_rx(void) {
  return (volatile struct ring *)(pbl_rproc_sf32lb_get_sram(BT_CONTROLLER)->base + RX_RING_OFFSET);
}

static uint32_t prv_ring_used(uint32_t rd, uint32_t wr, uint32_t size) {
  uint32_t rd_idx = PBL_FIELD_GET(RING_IDX_MASK, rd);
  uint32_t wr_idx = PBL_FIELD_GET(RING_IDX_MASK, wr);

  if (rd_idx == wr_idx) {
    return ((rd ^ wr) & RING_MIRROR_MASK) == 0U ? 0U : size;
  }

  return (wr_idx > rd_idx) ? (wr_idx - rd_idx) : (size - (rd_idx - wr_idx));
}

static uint32_t prv_ring_advance(uint32_t ptr, uint32_t len, uint32_t size) {
  uint32_t idx = PBL_FIELD_GET(RING_IDX_MASK, ptr) + len;
  uint32_t mirror = PBL_FIELD_GET(RING_MIRROR_MASK, ptr);

  if (idx >= size) {
    idx -= size;
    mirror ^= RING_MIRROR_MASK;
  }

  return PBL_FIELD_PREP(RING_IDX_MASK, idx) | mirror;
}

static bool prv_ring_empty(volatile struct ring *ring) {
  return prv_ring_used(ring->rd_idx, ring->wr_idx, (uint32_t)ring->size) == 0U;
}

static void prv_ring_reset_tx(void) {
  const struct pbl_mem_region *mem = pbl_rproc_sf32lb_get_ipc_mem(BT_CONTROLLER);
  volatile struct ring *tx = prv_tx();

  tx->rd_idx = 0U;
  tx->wr_idx = 0U;
  tx->wr_buf = mem->base + sizeof(struct ring);
  tx->rd_buf = pbl_rproc_sf32lb_da(BT_CONTROLLER, tx->wr_buf);
  tx->size = (int16_t)RING_POOL_SIZE(mem->size);
  pbl_wmb();
}

static size_t prv_ring_put(volatile struct ring *ring, const uint8_t *data, size_t len) {
  uint32_t size = (uint32_t)ring->size;
  uint32_t wr = ring->wr_idx;
  uint32_t idx = PBL_FIELD_GET(RING_IDX_MASK, wr);
  uint8_t *pool = (uint8_t *)ring->wr_buf;
  uint32_t space = size - prv_ring_used(ring->rd_idx, wr, size);
  size_t first;

  len = PBL_MIN(len, space);
  if (len == 0U) {
    return 0U;
  }

  pbl_mb();

  first = PBL_MIN(len, size - idx);
  memcpy(&pool[idx], data, first);
  memcpy(pool, &data[first], len - first);

  pbl_wmb();
  ring->wr_idx = prv_ring_advance(wr, len, size);

  return len;
}

// Contiguous data from the LCPU, in place
static size_t prv_ring_peek(const uint8_t **data) {
  volatile struct ring *rx = prv_rx();
  uint32_t wr, rd, size, idx, used;

  if (s_rx_pending == 0U) {
    return 0U;
  }

  wr = rx->wr_idx;
  rd = rx->rd_idx;
  size = (uint32_t)rx->size;
  idx = PBL_FIELD_GET(RING_IDX_MASK, rd);

  if (size == 0U || size > RX_RING_POOL_SIZE || idx >= size) {
    return 0U;
  }

  used = prv_ring_used(rd, wr, size);
  if (used == 0U) {
    return 0U;
  }

  pbl_rmb();
  *data = (const uint8_t *)rx->rd_buf + idx;

  return PBL_MIN(used, size - idx);
}

static void prv_ring_consume(size_t len) {
  volatile struct ring *rx = prv_rx();
  uint32_t size = (uint32_t)rx->size;

  pbl_mb();

  pbl_irq_lock();
  s_rx_pending = prv_ring_used(rx->rd_idx, rx->wr_idx, size) - len;
  rx->rd_idx = prv_ring_advance(rx->rd_idx, len, size);
  pbl_irq_unlock();
}

static void prv_set_busy(bool busy) {
  if (s_busy == busy) {
    return;
  }

  s_busy = busy;
  if (busy) {
    pbl_idle_state_block(SOC_SF32LB_IDLE_WFI);
  } else {
    pbl_idle_state_release(SOC_SF32LB_IDLE_WFI);
  }
}

/* A doorbell can be lost: the LCPU may sleep, or be waking, as it rings, and then never takes it.
 * The doorbell stays in flight, the ones behind it wait, and the data sits in the ring until the
 * host times out a command and resets. So watch the ring after each write: with the LCPU not
 * reading it for DB_STUCK_MS, wake LPSYS and ring again, every DB_STUCK_MS until it reads.
 *
 * The timer runs in the tick interrupt, so it only counts. The HCI task does the rest.
 */
#define DB_WD_PERIOD_MS 25U
#define DB_STUCK_TICKS  2U

static void prv_db_wd_expired(struct pbl_timer *timer);
static struct pbl_timer s_db_wd = PBL_TIMER_INITIALIZER(prv_db_wd_expired);
static volatile uint32_t s_db_wd_rd;
static volatile uint32_t s_db_wd_ticks;
static volatile bool s_db_stuck;          // the LCPU is not reading, since a retry or more
static volatile uint32_t s_db_retry_req;  // retries the timer asks the HCI task for
static volatile uint32_t s_db_ev_stuck;   // stuck episodes started, and the ones reported
static volatile uint32_t s_db_ev_recover; // episodes ended, and the ones reported
static uint32_t s_db_rep_stuck, s_db_rep_recover;

static void prv_db_wd_expired(struct pbl_timer *timer) {
  volatile struct ring *tx = prv_tx();

  if (!atomic_load_explicit(&s_lcpu_up, memory_order_acquire)) {
    return;
  }

  if (prv_ring_empty(tx) || tx->rd_idx != s_db_wd_rd) {
    s_db_wd_rd = tx->rd_idx;
    s_db_wd_ticks = 0;
    if (s_db_stuck) {
      s_db_stuck = false;
      s_db_ev_recover++;
      pbl_sem_give(&s_hci_data_ready);
    }
    if (prv_ring_empty(tx)) {
      return; // idle: the next write starts the watch again
    }
  } else if (++s_db_wd_ticks >= DB_STUCK_TICKS) {
    s_db_wd_ticks = 0;
    if (!s_db_stuck) {
      s_db_stuck = true;
      s_db_ev_stuck++;
    }
    s_db_retry_req++;
    pbl_sem_give(&s_hci_data_ready);
  }

  pbl_timer_start(timer, PBL_MSEC(DB_WD_PERIOD_MS));
}

static void prv_db_wd_start(void) {
  if (pbl_timer_is_active(&s_db_wd)) {
    return;
  }
  s_db_wd_rd = prv_tx()->rd_idx;
  s_db_wd_ticks = 0;
  pbl_timer_start(&s_db_wd, PBL_MSEC(DB_WD_PERIOD_MS));
}

// In the HCI task: ring again what the timer found stuck, and note it
static void prv_db_wd_service(void) {
  uint32_t retries;

  pbl_irq_lock();
  retries = s_db_retry_req;
  s_db_retry_req = 0U;
  pbl_irq_unlock();

  if (retries > 0U && atomic_load_explicit(&s_lcpu_up, memory_order_acquire)) {
    int ret;

    soc_sf32lb_lpsys_wake();
    ret = pbl_mbox_retry(pbl_rproc_sf32lb_get_tx_chan(BT_CONTROLLER));
    if (ret == -EINVAL) { // the LCPU took the doorbell but not the data
      ret = pbl_mbox_send(pbl_rproc_sf32lb_get_tx_chan(BT_CONTROLLER), nullptr);
    }
    soc_sf32lb_lpsys_release();
    PBL_LOG_WRN("hci: LCPU is not reading the TX ring, rang again (%d)", ret);
  }

  while (s_db_rep_stuck != s_db_ev_stuck) {
    s_db_rep_stuck++;
    prv_diag_note(&s_diag.db_stuck);
  }
  while (s_db_rep_recover != s_db_ev_recover) {
    s_db_rep_recover++;
    prv_diag_note(&s_diag.db_recovered);
    PBL_LOG_WRN("hci: LCPU is reading the TX ring again");
  }
}

static void prv_mbox_rx(const struct pbl_mbox_client *cl, const void *msg) {
  volatile struct ring *rx = prv_rx();

  s_rx_pending = prv_ring_used(rx->rd_idx, rx->wr_idx, (uint32_t)rx->size);
  s_rx_kicks++;
  s_last_rx_ms = (uint32_t)pbl_uptime_ms();
  pbl_sem_give(&s_hci_data_ready);
}

static void prv_mbox_tx_done(const struct pbl_mbox_client *cl, const void *msg, int ret) {
  s_tx_dones++;
  pbl_irq_lock();
  if (prv_ring_empty(prv_tx())) {
    prv_set_busy(false);
  } else {
    // the LCPU took the doorbell before draining the ring
    (void)pbl_mbox_send(pbl_rproc_sf32lb_get_tx_chan(BT_CONTROLLER), nullptr);
  }
  pbl_irq_unlock();
}

static const struct pbl_mbox_client s_mbox_cl = {
  .rx_callback = prv_mbox_rx,
  .tx_done = prv_mbox_tx_done,
};

// The last packets, newest first
static void prv_hist_dump(uint32_t now) {
  const uint32_t n = s_hist_n;

  for (uint32_t i = 0U; i < HIST_N && i < n; i++) {
    const struct hist_entry *e = &s_hist[(n - 1U - i) % HIST_N];

    PBL_LOG_ERR("hci: -%lu ms %c %04x %04x", (unsigned long)(now - e->ms), e->kind,
                (unsigned)e->code, (unsigned)e->extra);
  }
}

void pbl_hci_sf32lb_dump_state(void) {
  volatile struct ring *tx = prv_tx();
  volatile struct ring *rx = prv_rx();
  const uint32_t now = (uint32_t)pbl_uptime_ms();

  PBL_LOG_ERR("hci: lcpu_up %d busy %d rx_pending %lu",
              atomic_load_explicit(&s_lcpu_up, memory_order_acquire), s_busy,
              (unsigned long)s_rx_pending);
  PBL_LOG_ERR("hci: tx rd %08lx wr %08lx, rx rd %08lx wr %08lx", (unsigned long)tx->rd_idx,
              (unsigned long)tx->wr_idx, (unsigned long)rx->rd_idx, (unsigned long)rx->wr_idx);
  PBL_LOG_ERR("hci: tx kicks %lu done %lu, rx kicks %lu", (unsigned long)s_tx_kicks,
              (unsigned long)s_tx_dones, (unsigned long)s_rx_kicks);
  PBL_LOG_ERR("hci: last tx %lu ms ago, last rx %lu ms ago", (unsigned long)(now - s_last_tx_ms),
              (unsigned long)(now - s_last_rx_ms));

  struct pbl_rproc_sf32lb_regs regs;
  pbl_rproc_sf32lb_read_regs(BT_CONTROLLER, &regs);
  PBL_LOG_ERR("hci: issr %08lx, tx mbox ier %08lx itr %08lx isr %08lx misr %08lx",
              (unsigned long)regs.issr, (unsigned long)regs.tx_mbox[0],
              (unsigned long)regs.tx_mbox[1], (unsigned long)regs.tx_mbox[2],
              (unsigned long)regs.tx_mbox[3]);
  if (regs.lpsys_valid) {
    PBL_LOG_ERR("hci: rx mbox ier %08lx itr %08lx isr %08lx misr %08lx",
                (unsigned long)regs.rx_mbox[0], (unsigned long)regs.rx_mbox[1],
                (unsigned long)regs.rx_mbox[2], (unsigned long)regs.rx_mbox[3]);
    PBL_LOG_ERR("hci: lpsys pmr %08lx slp_ctrl %08lx anacr %08lx", (unsigned long)regs.lp_pmr,
                (unsigned long)regs.lp_slp_ctrl, (unsigned long)regs.lp_anacr);
  } else {
    PBL_LOG_ERR("hci: lpsys asleep, its registers are not read");
  }
  prv_hist_dump(now);
}

// Nothing of a packet is written until all of it fits: one that times out half written would
// leave the controller out of frame for good.
static int prv_tx_begin(size_t len, const char *what) {
  volatile struct ring *tx = prv_tx();
  uint32_t size = (uint32_t)tx->size;
  uint64_t start = pbl_uptime_ms();

  if (len > size) {
    return -EMSGSIZE;
  }

  if (!atomic_load_explicit(&s_lcpu_up, memory_order_acquire)) {
    pbl_sem_take(&s_lcpu_ready, PBL_FOREVER);
    pbl_sem_give(&s_lcpu_ready);
  }

  prv_tx_lock(what);

  while (size - prv_ring_used(tx->rd_idx, tx->wr_idx, size) < len) {
    if (pbl_uptime_ms() - start >= HCI_WRITE_TIMEOUT_MS) {
      pbl_mutex_unlock(&s_tx_lock);
      return -ETIMEDOUT;
    }

    pbl_sleep_ms(1U);
  }

  return 0;
}

static void prv_tx_put(const void *data, size_t len) {
  size_t written = prv_ring_put(prv_tx(), data, len);

  PBL_ASSERTN(written == len);
}

static void prv_tx_end(void) {
  pbl_irq_lock();
  prv_set_busy(true);
  pbl_irq_unlock();

  s_tx_kicks++;
  s_last_tx_ms = (uint32_t)pbl_uptime_ms();
  prv_db_wd_start();
  (void)pbl_mbox_send(pbl_rproc_sf32lb_get_tx_chan(BT_CONTROLLER), nullptr);

  pbl_mutex_unlock(&s_tx_lock);
}

static int prv_hci_frame_cb(uint8_t pkt_type, void *data) {
  struct ble_hci_ev *ev;
  struct ble_hci_ev_command_complete *cmd_complete;

  switch (pkt_type) {
    case HCI_H4_EVT:
      ev = data;
      cmd_complete = (void *)ev->data;

      if (ev->opcode == BLE_HCI_EVCODE_COMMAND_COMPLETE) {
        prv_hist_add('e', ev->opcode, cmd_complete->opcode);
      } else if (ev->opcode == BLE_HCI_EVCODE_COMMAND_STATUS && ev->length >= 4U) {
        prv_hist_add('e', ev->opcode, (uint16_t)(ev->data[2] | (ev->data[3] << 8)));
      } else {
        prv_hist_add('e', ev->opcode, ev->length > 0U ? ev->data[0] : 0U);
      }

      if (ev->opcode == BLE_HCI_EVCODE_COMMAND_COMPLETE) {
        PBL_LOG_DBG("CMD complete %x", cmd_complete->opcode);
        // NOTE: do not confuse NimBLE with SF32LB52 vendor specific command
        if (cmd_complete->opcode == BLE_HCI_EXT_SF32LB52_BLE_READY) {
          break;
        }
      }

      return ble_transport_to_hs_evt(data);
    case HCI_H4_ACL:
      if (((struct os_mbuf *)data)->om_len >= 2U) {
        const uint8_t *hdr = ((struct os_mbuf *)data)->om_data;

        prv_hist_add('A', (uint16_t)(((hdr[1] << 8) | hdr[0]) & 0x0fffU),
                     (uint16_t)OS_MBUF_PKTLEN((struct os_mbuf *)data));
      }
      return ble_transport_to_hs_acl(data);
    default:
      pbl_panic();
      break;
  }

  return -1;
}

static void prv_nvds_config(const uint8_t *bd_addr) {
  uint8_t *nvds = (uint8_t *)(pbl_rproc_sf32lb_get_sram(BT_CONTROLLER)->base + NVDS_OFFSET);
  uint8_t *p = nvds + NVDS_HDR_LEN;

  if (bd_addr != nullptr) {
    *p++ = NVDS_TAG_BD_ADDR;
    *p++ = NVDS_BD_ADDR_LEN;
    memcpy(p, bd_addr, NVDS_BD_ADDR_LEN);
    p += NVDS_BD_ADDR_LEN;
  }

  *p++ = NVDS_TAG_WAKEUP_TIME;
  *p++ = 2U;
  *p++ = (uint8_t)NVDS_WAKEUP_TIME_US;
  *p++ = (uint8_t)(NVDS_WAKEUP_TIME_US >> 8);

#ifdef CONFIG_NIMBLE_HCI_SF32LB_NO_SLEEP
  *p++ = NVDS_TAG_SLEEP_ENABLE;
  *p++ = 1U;
  *p++ = 0U;
#endif

  memcpy(p, s_nvds_defaults, sizeof(s_nvds_defaults));
  p += sizeof(s_nvds_defaults);

  *(volatile uint32_t *)nvds = NVDS_MAGIC;
  *(volatile uint16_t *)(nvds + 4) = (uint16_t)(p - (nvds + NVDS_HDR_LEN));
  *(volatile uint16_t *)(nvds + 6) = 0U;
}

static void prv_controller_config(void) {
#ifdef CONFIG_NIMBLE_ID_ADDR
  ble_addr_t addr;
  int rc;

  rc = pbl_bt_id_addr_get(&addr);
  if (rc == -ENOENT) {
    // The ROM default is shared by every part: leave the controller without
    // one, so the host takes a random static address.
    addr = (ble_addr_t){.type = BLE_ADDR_PUBLIC};
  } else {
    PBL_ASSERT(rc == 0, "No identity address (%d)", rc);
  }

  prv_nvds_config(addr.type == BLE_ADDR_PUBLIC ? addr.val : nullptr);
#else
  prv_nvds_config(nullptr);
#endif
}

// Booting the LCPU calibrates the radio for about a second, so it is not done by the caller
static void prv_lcpu_boot(void) {
  int ret;

  pbl_rproc_sf32lb_sram_get(BT_CONTROLLER);
  prv_controller_config();
  pbl_rproc_sf32lb_sram_put(BT_CONTROLLER);

  ret = pbl_rproc_boot(BT_CONTROLLER);
  PBL_ASSERT(ret == 0, "LCPU boot failed (%d)", ret);

  atomic_store_explicit(&s_lcpu_up, true, memory_order_release);
  pbl_sem_give(&s_lcpu_ready);
}

static void prv_hci_task_main(void *unused) {
  prv_lcpu_boot();

  while (true) {
    const uint8_t *data;
    size_t len;

    pbl_sem_take(&s_hci_data_ready, PBL_FOREVER);

    prv_db_wd_service();

    while ((len = prv_ring_peek(&data)) > 0U) {
      int consumed;

      // The allocators wait for a buffer, so this is not expected to fail.
      consumed = hci_h4_sm_rx(&s_hci_h4sm, data, len);
      if (consumed <= 0) {
        PBL_LOG_ERR("hci_h4_sm_rx returned %d", consumed);
        consumed = (int)len;
      }

      prv_ring_consume((size_t)consumed);
    }
  }
}

void ble_transport_ll_init(void) {
  prv_diag_load();

  int ret;

  // The role may name any remote processor; the getters below take the SF32LB driver's
  PBL_ASSERTN(BT_CONTROLLER->ops == &pbl_rproc_sf32lb_ops);

  nimble_hci__alloc_init();
  hci_h4_sm_init(&s_hci_h4sm, &nimble_hci__allocs_from_ll, prv_hci_frame_cb);

  prv_ring_reset_tx();

  ret = pbl_mbox_request(pbl_rproc_sf32lb_get_rx_chan(BT_CONTROLLER), &s_mbox_cl);
  PBL_ASSERT(ret == 0, "LCPU RX doorbell request failed (%d)", ret);

  ret = pbl_mbox_request(pbl_rproc_sf32lb_get_tx_chan(BT_CONTROLLER), &s_mbox_cl);
  PBL_ASSERT(ret == 0, "LCPU TX doorbell request failed (%d)", ret);

  struct pbl_thread_attr attr = {
    .name = "NimbleHCI",
    .entry = prv_hci_task_main,
    .prio = CONFIG_NIMBLE_HCI_THREAD_PRIO,
    .privileged = true,
    .stack = s_hci_task_stack,
    .stack_size = sizeof(s_hci_task_stack),
  };

  PBL_ASSERTN(pbl_thread_create(&s_hci_thread, &attr) == 0);
}

static int prv_write_mbuf(uint8_t h4_type, struct os_mbuf *om) {
  int ret;

  ret = prv_tx_begin(1U + OS_MBUF_PKTLEN(om), h4_type == HCI_H4_ACL ? "ACL" : "ISO");
  if (ret == 0) {
    if (h4_type == HCI_H4_ACL && om->om_len >= 2U) {
      prv_hist_add('a', (uint16_t)(((om->om_data[1] << 8) | om->om_data[0]) & 0x0fffU),
                   (uint16_t)OS_MBUF_PKTLEN(om));
    }
    prv_tx_put(&h4_type, 1U);
    for (struct os_mbuf *x = om; x != NULL; x = SLIST_NEXT(x, om_next)) {
      prv_tx_put(x->om_data, x->om_len);
    }
    prv_tx_end();
  }

  os_mbuf_free_chain(om);

  return ret;
}

/* APIs to be implemented by HS/LL side of transports */
int ble_transport_to_ll_cmd_impl(void *buf) {
  struct ble_hci_cmd *cmd = buf;
  uint8_t h4_cmd = HCI_H4_CMD;
  int ret;

  ret = prv_tx_begin(1U + sizeof(*cmd) + cmd->length, "CMD");
  if (ret == 0) {
    prv_hist_add('c', cmd->opcode, cmd->length);
    prv_tx_put(&h4_cmd, 1U);
    prv_tx_put(cmd, sizeof(*cmd) + cmd->length);
    prv_tx_end();
  }

  ble_transport_free(buf);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI CMD (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf *om) {
  int ret;

  ret = prv_write_mbuf(HCI_H4_ACL, om);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI ACL (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}

int ble_transport_to_ll_iso_impl(struct os_mbuf *om) {
  int ret;

  ret = prv_write_mbuf(HCI_H4_ISO, om);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI ISO (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}

struct pbl_thread *nimble_port_pebble_hci_thread(void) {
  return &s_hci_thread;
}
