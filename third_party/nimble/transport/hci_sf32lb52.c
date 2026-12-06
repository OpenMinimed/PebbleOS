/* SPDX-FileCopyrightText: 2025 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/bluetooth/id_addr.h>
#include <pbl/board.h>
#include <pbl/drivers/mbox.h>
#include <pbl/drivers/remoteproc/sf32lb52.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/barrier.h>
#include <pbl/kernel/fatal.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/timer.h>
#include <pbl/logging/logging.h>
#include <pbl/settings/settings.h>
#include <pbl/soc/sf32lb/sleep.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>

#include <kernel/event_loop.h>
#include <kernel/pebble_tasks.h>

// NOTE: transport.h needs os_mbuf.h to be included first
// clang-format off
#include <os/os_mbuf.h>
// clang-format on
#include <nimble/hci_common.h>
#include <nimble/transport.h>
#include <nimble/transport/hci_h4.h>
#include <nimble/transport_impl.h>
#include <os/os_mempool.h>

#include <lpsys.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

#define HCI_WRITE_TIMEOUT_MS 10U

#define H4TL_PACKET_HOST 0x61
#define H4TL_PACKET_CTRL 0x62

#define BLE_HCI_EXT_SF32LB52_BLE_READY 0xFC11U

// Controller NVDS, read by the LCPU ROM on boot, in its SRAM region
#define NVDS_OFFSET  0xfe00U
#define NVDS_MAGIC   0x4e564453UL
#define NVDS_HDR_LEN 8U

#define NVDS_TAG_BD_ADDR     0x01U
#define NVDS_TAG_WAKEUP_TIME 0x0dU
#define NVDS_BD_ADDR_LEN     6U

#ifdef SF32LB52_USE_LXT
#define NVDS_WAKEUP_TIME_US 3500U
#else
#define NVDS_WAKEUP_TIME_US 4500U
#endif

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
#define RX_RING_OFFSET    0x2800U
#define RX_RING_SIZE      512U
#define RX_RING_POOL_SIZE RING_POOL_SIZE(RX_RING_SIZE)

static struct pbl_thread s_hci_thread;
PBL_THREAD_STACK_DEFINE(s_hci_task_stack, CONFIG_BT_HCI_THREAD_STACK_SIZE);
static PBL_SEM_DEFINE(s_hci_data_ready, 0, 1);
/* Given by prv_acl_put_signal() whenever an LL-direction ACL mbuf is returned
 * to the transport pool; taken by the HCI RX task when an alloc fails so we
 * unblock as soon as the host has freed something instead of polling.
 */
static PBL_SEM_DEFINE(s_acl_pool_avail, 0, 1);
static struct hci_h4_sm s_hci_h4sm;

// Keeps the pieces of one H4 packet together: commands and ACL data are sent from different threads
static PBL_MUTEX_DEFINE(s_tx_mutex);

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
void pbl_hci_sf32lb52_get_diag(uint32_t out[5]) {
  out[0] = s_diag.lock_cmd;
  out[1] = s_diag.lock_acl;
  out[2] = s_diag.db_stuck;
  out[3] = s_diag.db_recovered;
  out[4] = s_diag.last;
}

// Take the TX lock. A busy lock is a write that would have interleaved: count and log it.
static void prv_tx_lock(const char *what) {
  if (pbl_mutex_lock(&s_tx_mutex, PBL_NO_WAIT) != 0) {
    PBL_LOG_WRN("hci: TX lock busy (%s)", what);
    prv_diag_note(what[0] == 'A' ? &s_diag.lock_acl : &s_diag.lock_cmd);
    pbl_mutex_lock(&s_tx_mutex, PBL_FOREVER);
  }
}

static bool s_open;
// Written data the LCPU has yet to take; sleep is blocked meanwhile
static bool s_busy;
// Data from the LCPU yet to read; it may sleep once there is none, so its RAM stays untouched
static volatile uint32_t s_rx_pending;
// Doorbell counters and times (ms uptime), read by pbl_hci_sf32lb52_dump_state() after a failure
static volatile uint32_t s_tx_kicks, s_tx_dones, s_rx_kicks, s_last_tx_ms, s_last_rx_ms;

static struct os_mbuf *prv_alloc_acl_from_ll(void) {
  struct os_mbuf *om = ble_transport_alloc_acl_from_ll();
  if (om != NULL) {
    return om;
  }

  /* ACL pool exhausted. Block instead of returning NULL (which the H4 state
   * machine would treat as a fatal, unrecoverable framing error). While we
   * wait we stop draining the LCPU->HCPU HCI ring; it fills and backpressures
   * the controller, i.e. transport-level flow control. prv_acl_put_signal()
   * wakes us when the host returns a buffer to the pool; the timeout guards
   * the give-before-wait race and the fact that the from_hs TX path shares
   * mpool_acl, so a freed buffer may be taken before we retry.
   */
  PBL_LOG_DBG("ACL pool empty, waiting for buffer");
  do {
    (void)pbl_sem_take(&s_acl_pool_avail, PBL_MSEC(100));
    om = ble_transport_alloc_acl_from_ll();
  } while (om == NULL);

  return om;
}

static os_error_t prv_acl_put_signal(struct os_mempool_ext *mpe, void *data, void *arg) {
  os_error_t err = os_memblock_put_from_cb(&mpe->mpe_mp, data);
  pbl_sem_give(&s_acl_pool_avail);
  return err;
}

static void *prv_alloc_evt(int discardable) {
  void *buf = ble_transport_alloc_evt(discardable);
  if (!buf) {
    PBL_LOG_ERR("EVT alloc failed (discardable=%d)", discardable);
  }

  return buf;
}

static const struct hci_h4_allocators s_hci_h4_allocs_from_ll = {
  .acl = prv_alloc_acl_from_ll,
  .evt = prv_alloc_evt,
};

#if defined(NIMBLE_HCI_SF32LB52_TRACE_LOG)
#define MAX_HCI_PKT_SIZE 1024
static uint8_t s_hci_buf[MAX_HCI_PKT_SIZE];
#endif

#if defined(NIMBLE_HCI_SF32LB52_TRACE_LOG)
void prv_hci_trace(uint8_t type, const uint8_t *data, uint16_t len, uint8_t h4tl_packet) {
  const char *type_str;

  switch (type) {
    case HCI_H4_CMD:
      type_str = "CMD";
      break;
    case HCI_H4_ACL:
      type_str = "ACL";
      break;
    case HCI_H4_EVT:
      type_str = "EVT";
      break;
    case HCI_H4_ISO:
      type_str = "ISO";
      break;
    default:
      type_str = "UKN";
      break;
  }

  PBL_LOG_DBG("%s, %s %" PRIu16, type_str, (h4tl_packet == H4TL_PACKET_HOST) ? "TX" : "RX", len);
  PBL_LOG_HEXDUMP_DBG(data, len);
}
#else
#define prv_hci_trace(type, data, len, h4tl_packet)
#endif

#if defined(NIMBLE_HCI_SF32LB52_TRACE_LOG)
void prv_hci_trace_mbuf(uint8_t type, struct os_mbuf *om, uint8_t h4tl_packet) {
  PBL_ASSERTN(os_mbuf_len(om) < MAX_HCI_PKT_SIZE);
  os_mbuf_copydata(om, 0, os_mbuf_len(om), s_hci_buf);
  prv_hci_trace(type, s_hci_buf, os_mbuf_len(om), h4tl_packet);
}
#else
#define prv_hci_trace_mbuf(type, om, h4tl_packet)
#endif

static inline volatile struct ring *prv_tx(void) {
  return (volatile struct ring *)LCPU->mem.base;
}

static inline volatile struct ring *prv_rx(void) {
  return (volatile struct ring *)(LCPU->sram.base + RX_RING_OFFSET);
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
  volatile struct ring *tx = prv_tx();

  tx->rd_idx = 0U;
  tx->wr_idx = 0U;
  tx->wr_buf = LCPU->mem.base + sizeof(struct ring);
  tx->rd_buf = pbl_rproc_sf32lb52_da(LCPU, tx->wr_buf);
  tx->size = (int16_t)RING_POOL_SIZE(LCPU->mem.size);
  pbl_wmb();
}

static size_t prv_ring_put(volatile struct ring *ring, const uint8_t *data, size_t len) {
  uint32_t size = (uint32_t)ring->size;
  uint32_t wr = ring->wr_idx;
  uint32_t idx = PBL_FIELD_GET(RING_IDX_MASK, wr);
  uint8_t *pool = (uint8_t *)ring->wr_buf;
  uint32_t space = size - prv_ring_used(ring->rd_idx, wr, size);
  size_t first;

  len = MIN(len, space);
  if (len == 0U) {
    return 0U;
  }

  pbl_mb();

  first = MIN(len, size - idx);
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

  return MIN(used, size - idx);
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
    soc_sf32lb_sleep_block(SOC_SF32LB_WFI);
  } else {
    soc_sf32lb_sleep_release(SOC_SF32LB_WFI);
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

  if (!s_open) {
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

  if (retries > 0U && s_open) {
    int ret;

    soc_sf32lb52_lpsys_wake();
    ret = pbl_mbox_retry(&LCPU->tx_chan);
    if (ret == -EINVAL) { // the LCPU took the doorbell but not the data
      ret = pbl_mbox_send(&LCPU->tx_chan, nullptr);
    }
    soc_sf32lb52_lpsys_release();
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
  if (s_open && prv_ring_empty(prv_tx())) {
    prv_set_busy(false);
  } else if (s_open) {
    // the LCPU took the doorbell before draining the ring
    (void)pbl_mbox_send(&LCPU->tx_chan, nullptr);
  }
  pbl_irq_unlock();
}

static const struct pbl_mbox_client s_mbox_cl = {
  .rx_callback = prv_mbox_rx,
  .tx_done = prv_mbox_tx_done,
};

void pbl_hci_sf32lb52_dump_state(void) {
  volatile struct ring *tx = prv_tx();
  volatile struct ring *rx = prv_rx();
  const uint32_t now = (uint32_t)pbl_uptime_ms();

  PBL_LOG_ERR("hci: open %d busy %d rx_pending %lu", s_open, s_busy, (unsigned long)s_rx_pending);
  PBL_LOG_ERR("hci: tx rd %08lx wr %08lx, rx rd %08lx wr %08lx", (unsigned long)tx->rd_idx,
              (unsigned long)tx->wr_idx, (unsigned long)rx->rd_idx, (unsigned long)rx->wr_idx);
  PBL_LOG_ERR("hci: tx kicks %lu done %lu, rx kicks %lu", (unsigned long)s_tx_kicks,
              (unsigned long)s_tx_dones, (unsigned long)s_rx_kicks);
  PBL_LOG_ERR("hci: last tx %lu ms ago, last rx %lu ms ago", (unsigned long)(now - s_last_tx_ms),
              (unsigned long)(now - s_last_rx_ms));
}

static int prv_write(const void *data, size_t len) {
  const uint8_t *buf = data;
  uint64_t start;

  if (!s_open) {
    return -EINVAL;
  }

  start = pbl_uptime_ms();
  while (len > 0U) {
    size_t written = prv_ring_put(prv_tx(), buf, len);

    if (written > 0U) {
      buf += written;
      len -= written;

      pbl_irq_lock();
      prv_set_busy(true);
      pbl_irq_unlock();

      s_tx_kicks++;
      s_last_tx_ms = (uint32_t)pbl_uptime_ms();
      (void)pbl_mbox_send(&LCPU->tx_chan, nullptr);
      prv_db_wd_start();
      continue;
    }

    if (pbl_uptime_ms() - start >= HCI_WRITE_TIMEOUT_MS) {
      return -ETIMEDOUT;
    }
  }

  return 0;
}

static int prv_hci_frame_cb(uint8_t pkt_type, void *data) {
  struct ble_hci_ev *ev;
  struct ble_hci_ev_command_complete *cmd_complete;

  switch (pkt_type) {
    case HCI_H4_EVT:
      ev = data;
      cmd_complete = (void *)ev->data;

      if (ev->opcode == BLE_HCI_EVCODE_COMMAND_COMPLETE) {
        PBL_LOG_DBG("CMD complete %x", cmd_complete->opcode);
        // NOTE: do not confuse NimBLE with SF32LB52 vendor specific command
        if (cmd_complete->opcode == BLE_HCI_EXT_SF32LB52_BLE_READY) {
          break;
        }
      }

      prv_hci_trace(pkt_type, data, ev->length + sizeof(*ev), H4TL_PACKET_CTRL);

      return ble_transport_to_hs_evt(data);
    case HCI_H4_ACL:
      prv_hci_trace(pkt_type, OS_MBUF_DATA((struct os_mbuf *)data, uint8_t *),
                    OS_MBUF_PKTLEN((struct os_mbuf *)data), H4TL_PACKET_CTRL);

      return ble_transport_to_hs_acl(data);
    default:
      pbl_panic();
      break;
  }

  return -1;
}

static void prv_hci_task_main(void *unused) {
  while (true) {
    const uint8_t *data;
    size_t len;

    pbl_sem_take(&s_hci_data_ready, PBL_FOREVER);

    prv_db_wd_service();

    while ((len = prv_ring_peek(&data)) > 0U) {
      int consumed;

      /* prv_alloc_acl_from_ll() blocks until a buffer is available, so the
       * H4 state machine never reports an OOM on the ACL path; any
       * non-positive return here is unexpected.
       */
      consumed = hci_h4_sm_rx(&s_hci_h4sm, data, len);
      if (consumed <= 0) {
        PBL_LOG_ERR("hci_h4_sm_rx returned %d", consumed);
        consumed = (int)len;
      }

      prv_ring_consume((size_t)consumed);
    }
  }
}

static void prv_nvds_config(const uint8_t *bd_addr) {
  uint8_t *nvds = (uint8_t *)(LCPU->sram.base + NVDS_OFFSET);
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

  memcpy(p, s_nvds_defaults, sizeof(s_nvds_defaults));
  p += sizeof(s_nvds_defaults);

  *(volatile uint32_t *)nvds = NVDS_MAGIC;
  *(volatile uint16_t *)(nvds + 4) = (uint16_t)(p - (nvds + NVDS_HDR_LEN));
  *(volatile uint16_t *)(nvds + 6) = 0U;
}

static void prv_controller_config(void) {
#ifdef CONFIG_BT_ID_ADDR
  struct pbl_bt_addr addr;
  enum pbl_bt_id_addr_type type;
  int rc;

  rc = pbl_bt_id_addr_get(&addr, &type);
  PBL_ASSERT(rc == 0, "No identity address (%d)", rc);

  prv_nvds_config(type == PBL_BT_ID_ADDR_PUBLIC ? addr.octets : nullptr);
#else
  prv_nvds_config(nullptr);
#endif
}

void ble_transport_ll_reinit(void) {
  int ret;

  hci_h4_sm_init(&s_hci_h4sm, &s_hci_h4_allocs_from_ll, prv_hci_frame_cb);

  prv_ring_reset_tx();

  ret = pbl_mbox_request(&LCPU->rx_chan, &s_mbox_cl);
  PBL_ASSERT(ret == 0, "LCPU RX doorbell request failed (%d)", ret);

  ret = pbl_mbox_request(&LCPU->tx_chan, &s_mbox_cl);
  PBL_ASSERT(ret == 0, "LCPU TX doorbell request failed (%d)", ret);

  s_open = true;

  prv_controller_config();

  ret = pbl_rproc_boot(&LCPU->rproc);
  PBL_ASSERT(ret == 0, "LCPU boot failed (%d)", ret);
}

void ble_transport_ll_init(void) {
  prv_diag_load();
  ble_transport_ll_reinit();

  ble_transport_register_put_acl_from_ll_cb(prv_acl_put_signal);

  struct pbl_thread_attr attr = {
    .name = "NimbleHCI",
    .entry = prv_hci_task_main,
    .prio = CONFIG_BT_HCI_THREAD_PRIO,
    .privileged = true,
    .stack = s_hci_task_stack,
    .stack_size = sizeof(s_hci_task_stack),
  };

  PBL_ASSERTN(pbl_thread_create(&s_hci_thread, &attr) == 0);
  pebble_task_register(PebbleTask_BTHCI, &s_hci_thread);
}

void ble_transport_ll_deinit(void) {
  pbl_timer_stop(&s_db_wd);
  pbl_mbox_free(&LCPU->tx_chan);
  pbl_mbox_free(&LCPU->rx_chan);

  pbl_irq_lock();
  s_open = false;
  prv_set_busy(false);
  pbl_irq_unlock();

  pbl_rproc_shutdown(&LCPU->rproc);
}

static int prv_write_mbuf(uint8_t h4_type, struct os_mbuf *om) {
  int ret;

  prv_tx_lock("ACL");

  ret = prv_write(&h4_type, 1U);
  for (struct os_mbuf *x = om; ret == 0 && x != NULL; x = SLIST_NEXT(x, om_next)) {
    ret = prv_write(x->om_data, x->om_len);
  }

  pbl_mutex_unlock(&s_tx_mutex);

  return ret;
}

/* APIs to be implemented by HS/LL side of transports */
int ble_transport_to_ll_cmd_impl(void *buf) {
  struct ble_hci_cmd *cmd = buf;
  uint8_t h4_cmd = HCI_H4_CMD;
  int ret;

  prv_hci_trace(HCI_H4_CMD, (uint8_t *)cmd, sizeof(*cmd) + cmd->length, H4TL_PACKET_HOST);

  prv_tx_lock("CMD");

  ret = prv_write(&h4_cmd, 1U);
  if (ret == 0) {
    ret = prv_write(cmd, sizeof(*cmd) + cmd->length);
  }

  pbl_mutex_unlock(&s_tx_mutex);

  ble_transport_free(buf);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI CMD (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf *om) {
  int ret;

  prv_hci_trace_mbuf(HCI_H4_ACL, om, H4TL_PACKET_HOST);

  ret = prv_write_mbuf(HCI_H4_ACL, om);
  os_mbuf_free_chain(om);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI ACL (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}

int ble_transport_to_ll_iso_impl(struct os_mbuf *om) {
  int ret;

  prv_hci_trace_mbuf(HCI_H4_ISO, om, H4TL_PACKET_HOST);

  ret = prv_write_mbuf(HCI_H4_ISO, om);
  os_mbuf_free_chain(om);

  if (ret != 0) {
    PBL_LOG_ERR("Failed to write HCI ISO (%d)", ret);
    return BLE_ERR_MEM_CAPACITY;
  }

  return 0;
}
