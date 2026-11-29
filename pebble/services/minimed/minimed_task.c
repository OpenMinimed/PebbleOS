/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

#include "minimed_task.h"

#include <pbl/kernel/time.h>
#include "kernel/pebble_tasks.h"
#include "minimed_session.h"
#include "pbl/mcu/fpu.h"
#include <pbl/kernel/timer.h>

#include <pbl/kernel/assert.h>
#include <pbl/kernel/msgq.h>
#include <pbl/kernel/thread.h>
#include <pbl/logging/logging.h>

PBL_LOG_MODULE_DECLARE(bt, CONFIG_BT_LOG_LEVEL);

// Deep enough for a 0x101 burst (a fingerstick fires ~5 indications in 15 s) plus the history
// fragments of a read, with the session a little behind.
#define QUEUE_DEPTH 24

// Timer and link events must never be dropped: the poll and watchdog timers re-arm only from
// their own handler, so a lost expiry would stop polling for good. Each timer has at most one
// expiry outstanding and link changes are rare, so this many slots are held back for them. A
// transport result that finds only the reserve left is dropped instead; the op timeout and the
// fallback poll recover from that.
#define RESERVED_SLOTS (MINIMED_TIMER_COUNT + 2)

// PBL_LOG is stack-hungry, and the models run here. The host task these came from had 5000.
// Without the models the peak measured 1028 B (2026-10-19, reconnects and a backfill included).
// Every byte here comes out of the kernel heap, which the incoming-call UI needs 13.6 KB of.
#ifdef CONFIG_MINIMED_PREDICTOR
#define STACK_BYTES 4096
#else
#define STACK_BYTES 2048
#endif

// Below apps and KernelMain: nothing here is latency-critical at the millisecond scale (the pump
// works on seconds), and the watchface UI must never wait on a model run.
#define TASK_PRIORITY (PBL_PRIO_IDLE + 1)

// Deliberately NOT under the task watchdog: a stalled pump session must cost glucose data, never
// a watch reset. An event that takes this long is logged instead.
#define SLOW_EVENT_MS 1000

static PBL_MSGQ_DEFINE(s_queue, sizeof(MinimedEvent), QUEUE_DEPTH);
PBL_THREAD_STACK_DEFINE(s_stack, STACK_BYTES);
static bool s_started;
static struct pbl_timer s_timers[MINIMED_TIMER_COUNT];
static uint32_t s_dropped;

// A timer can fire and queue its event just before the session stops or restarts it. Each start
// and stop bumps the timer's generation, the event carries the generation it was armed with, and
// the loop drops one that no longer matches -- otherwise a stale op timeout would kill the next op.
static uint8_t s_timer_gen[MINIMED_TIMER_COUNT];

static bool prv_timer_event_is_current(const MinimedEvent *event) {
  return event->type != MinimedEventTimer || event->tag >= MINIMED_TIMER_COUNT ||
         event->len == s_timer_gen[event->tag];
}

static void prv_task_main(void *unused) {
  minimed_session_task_started();
  for (;;) {
    static MinimedEvent s_event; // one task, one event at a time: keep it off the stack
    if (pbl_msgq_get(&s_queue, &s_event, PBL_FOREVER) != 0 ||
        !prv_timer_event_is_current(&s_event)) {
      continue;
    }
    const uint64_t start = pbl_uptime_ticks();
    minimed_session_handle_event(&s_event);
    mcu_fpu_cleanup(); // the models use the FPU; don't carry its context into the next wait
    const uint32_t ms = (uint32_t)(((pbl_uptime_ticks() - start) * 1000) / PBL_TICK_HZ);
    if (ms >= SLOW_EVENT_MS) {
      PBL_LOG_WRN("minimed: event type %u took %lu ms", (unsigned)s_event.type, (unsigned long)ms);
    }
    if (s_dropped != 0) {
      PBL_LOG_WRN("minimed: event queue full, dropped %lu", (unsigned long)s_dropped);
      s_dropped = 0;
    }
  }
}

// Runs in the tick ISR, so it only queues the event. The timer id is its index in s_timers.
static void prv_timer_cb(struct pbl_timer *timer) {
  const uint8_t id = (uint8_t)(timer - s_timers);
  const MinimedEvent event = {
    .type = MinimedEventTimer,
    .tag = id,
    .len = s_timer_gen[id], // the generation; timer events carry no data
  };
  minimed_task_post(&event);
}

void minimed_task_init(void) {
  if (s_started) {
    return;
  }
  // Synchronously, before anything can post: the settings must be loaded before the first
  // watchface announcement can change them.
  minimed_session_init();
  for (unsigned i = 0; i < MINIMED_TIMER_COUNT; i++) {
    pbl_timer_init(&s_timers[i], prv_timer_cb);
  }
  s_started = true;
  struct pbl_thread_attr attr = {
    .name = "Minimed",
    .entry = prv_task_main,
    .prio = TASK_PRIORITY,
    .privileged = true,
    .stack = s_stack,
    .stack_size = sizeof(s_stack),
  };
  static struct pbl_thread s_thread;
  PBL_ASSERTN(pbl_thread_create(&s_thread, &attr) == 0);
  pebble_task_register(PebbleTask_Minimed, &s_thread);
}

bool minimed_task_post(const MinimedEvent *event) {
  if (!s_started) {
    return false;
  }
  const bool reserved = event->type == MinimedEventTimer || event->type == MinimedEventLinkUp ||
                        event->type == MinimedEventLinkDown;
  if ((!reserved && pbl_msgq_num_free(&s_queue) <= RESERVED_SLOTS) ||
      pbl_msgq_put(&s_queue, event, PBL_NO_WAIT) != 0) {
    s_dropped++;
    return false;
  }
  return true;
}

void minimed_task_timer_start(uint8_t timer, uint32_t ms) {
  if (timer >= MINIMED_TIMER_COUNT || !s_started)
    return;
  s_timer_gen[timer]++;
  pbl_timer_start(&s_timers[timer], PBL_MSEC(ms));
}

void minimed_task_timer_stop(uint8_t timer) {
  if (timer >= MINIMED_TIMER_COUNT || !s_started)
    return;
  s_timer_gen[timer]++;
  pbl_timer_stop(&s_timers[timer]);
}
