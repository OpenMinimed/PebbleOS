# MiniMed fork: state, code map and open work

Read this first. It holds the current state, the code map, the pump facts confirmed on hardware
and the open work. Build, flash, emulator and log commands are in `../AGENTS.md`. Procedures are
in `TESTING.md`. Paths are relative to the repository root.

| File | Contents |
|---|---|
| `TESTING.md` | Build recipe failures, flash, on-hardware checks, reading logs |
| `CONNECTIVITY.md` | Bonds, advertising, the dual link, Stand-By Mode |
| `WATCHFACE.md` | Watchface integration, launch failures |
| `BATTERY.md` | Drain measurements, method, open experiments |
| `VERSIONS.md` | Branch and tag history, how to resolve an old build hash |
| `../minimed-docs/` | One page per user-facing feature, with flags and flash and RAM cost |
| `../Documentation/` | Pump protocol source of truth (sibling checkout). Update it with confirmed facts. |

## Scope

- A personal DIY-diabetes project. The wearer reads their own glucose from their own Medtronic 780G,
  offline, on their own watch. No cloud, no third party.
- **No therapy command, by design.** The watch reads and reports (glucose, IOB, status, history).
  It never sends a bolus, a basal change, a calibration or a setting. What it does write to the pump:
  the RACP "report stored records" queries, the SRCP get requests (IOB, therapy algorithm state), the
  SRCP **Reset Status** that clears the pump's latched change flags (without it the pump goes
  silent). A once-per-boot Snooze and Confirm Annunciation probe, sent with the non-existent ID `0xFFFF`
  on the IDD Command Control Point, was removed on 2026-12-15 together with the transport's handles
  for the IDD Command CP, Command Data and Annunciation Status. The code has no path to a command
  characteristic. Do not add one.
- The pump and the sensor stay the authoritative devices. This is a supplementary display.
- Built on public open-source reverse engineering (OpenMinimed, GPL-3.0).

## State (2026-12-15)

- Branch `dev/v4.48.3`, on upstream `v4.48.3`. Builds carry the fork's own release tag `v4.48.9`
  (`VERSIONS.md`).
- **obelix (Pebble Time 2): the daily watch.** Pump link, live data, graph and backfill, alerts,
  reminders, statistics, history export, inventory, forecast, hypo model and meal detector all run
  on it.
- **getafix (Pebble Round 2):** builds, same recipe as obelix. Not worn.
- **asterix (Pebble 2 Duo): builds on 4.48 with the console off.** The build script turns the UART
  console off, which frees 6.9 KiB of RAM and 30.7 KiB of flash: the kernel heap is 40 064 B
  against the `HEAP_FLOOR` of 35 000 B (33 024 B with the console on, which fails). Not yet
  flashed or run on a watch on 4.48.
- The history of `dev/v4.48.3` is clean: every commit builds for obelix and asterix and passes the
  host tests. `archive-v4.48-wip` holds the older, unrewritten line.

### Open work

1. **asterix on 4.48:** flash and run the console-off build on a watch (see "Kernel heap and
   incoming calls"). The heap margin over the floor is 5 064 B.
2. **Log observations not examined yet** (2026-12-15 log, build `914ce75`):
   - `Can't call app_message_outbox_begin() now` every ~5 minutes, from the watchface or the
     sender. Possibly a push that overlaps the previous one.
   - `No AppInbox for tag <0>` now and then.
   - One CGM sample offset without a `BG new` line (seen during a backfill).
3. **Meal floor 7.0 mmol/L** (`mealfloor7` build): wait for a few mornings on the wrist.
4. **Retire the word "spike"** in file names and Kconfig (`minimed_sake_*`, `CONFIG_MINIMED_SAKE`).
   Do it at a natural boundary, such as a library factoring. Do not touch the advertised name
   bytes of `minimed_sake_build_adv` (see `CONNECTIVITY.md`).
5. **Idea, unmeasured: stop servicing the minute-cadence IOB pushes** (battery). About 1400 `0x101`
   pushes a day, of which about 320 carry a new CGM reading. The latch is a built-in rate
   limiter: withhold bits 16 and 17 from the Reset Status write and the pump stops re-indicating
   them. Measure the baseline first (`BATTERY.md`).
6. **Pump status bits not acted on** (therapy, status, fingerstick). Item "stage C" of the
   event-driven push. The IDD flag handling is in `core/minimed_idd_flags.c`.
7. **Protocol spec follow-ups** (`../pebble-glucose-protocol/`, change all implementations and
   flash both sides together): a magic number to identify a glucose watchface exactly, and a
   warning that `pebble_app_connection_handler` does not fire for an on-watch sender.

## Features

Each has a page in `../minimed-docs/`. The code is under `pebble/services/minimed/`.

| Feature | Flag | Notes |
|---|---|---|
| Pump link, NORMAL and DUAL | `CONFIG_MINIMED_SAKE` | SAKE handshake, GATT client, loopback to the watchface |
| Live data, graph, backfill | (part of SAKE) | BG, IOB, status, trend, graph from the watch's own buffer plus the pump event log |
| Forecast | `CONFIG_MINIMED_PREDICTOR` | 30-minute net, score logged against the real reading |
| Hypo model | `CONFIG_MINIMED_HYPO` | Treat-or-wait score and alert, fast-fall early gate |
| Meal detector | `CONFIG_MINIMED_MEAL` | See below |
| Pump alerts, reminders, statistics | (part of SAKE) | Set, sensor and tank reminders |
| History export | `CONFIG_MINIMED_EXPORT` | Raw records to a watchface that announces `CAP_HISTORY_EXPORT` |
| Inventory | `CONFIG_MINIMED_INVENTORY` | Stock per place, asks at a new reservoir or sensor |
| Smiley | `CONFIG_MINIMED_SMILEY` | A face for 24 hours and for 7 days, popup at 100 % in range |

**Meal detector.** A 25-feature, 32-16-1 int8 net (~1.4 KB of weights) trained on MetaboNet in
`sugar_predictor/meal`. It scores every live reading for "a meal started in the last 30 minutes".
The net does not see the insulin of the last 45 minutes, so a bolus given with the meal cannot
explain the rise away. The alert gate (`core/minimed_meal.c`) stays closed after a carb entry above
15 g for 4 hours, after any carb entry for 45 minutes, after a reading under 3.9 mmol/L for 30
minutes, after a hypo-model alert for 30 minutes, and while the newest reading is under 7.0 mmol/L.
A bolus alone does not close it, because the pump's auto corrections follow a rise. One alert per
2 hours at most. The alert is off until switched on in the app. Default level 15 %.
Measured on held-out MetaboNet subjects (215): 2.15 alerts a day find 77 % of the meals that were
not bolused and rose 40 mg/dL or more, within 90 minutes of the entry. The 7.0 mmol/L floor cuts
the alerts to 1.47 a day and the found meals to 72 %, with a median delay of 30 instead of 20
minutes.

## Hardware facts

- Pebble 2 Duo = board `asterix` (nRF52840, black and white 144x168). Pebble Time 2 = `obelix`
  and Pebble Round 2 = `getafix` (SiFli SF32LB52). All three use the NimBLE host
  (`subsys/bluetooth/`). The SiFli boards have a different controller: re-verify controller
  behaviour before trusting a result from asterix.
- The pump's firmware revision is `8.12.2` (read from its Device Information service).

## Code map

**`pebble/services/minimed/core/`: plain C, host-testable.** libc only. No PebbleOS and no NimBLE
include is allowed here. `tools/minimed_sake_hosttest` links the same sources, and a watchapp or
a standalone library would reuse them.

- `minimed_sake_aes.*`, `minimed_sake_crypto.*`: AES-128 and the SAKE server-role handshake and
  session cipher (CMAC and CTR, SeqCrypt, key-DB parse, 6-message state machine). Verified against
  a captured 780G trace.
- `minimed_idd_flags.*`: the IDD Status Changed flag field (`0x101`, also the operand of SRCP Reset
  Status `0x030C`): self-extending little-endian 16-bit blocks.
- `minimed_iob.*`, `minimed_basal_iob.*`: IOB decode (medfloat32 to milliunits) and the total IOB.
- `minimed_status.*`: IDD Status `0x102` plus the TAS SRCP `0x03FD`/`0x03FE`, reduced to the one
  label and optional timer the watchface shows (key 15).
- `minimed_graph.*`: the BG history the watchface plots, and its wire encoding.
- `minimed_history.*`: IDD History Data records other than annunciations (SG measurements, NGP
  reference times, meals). The backfill and meal sources.
- `minimed_annunciation.*`: IDD history to pump alarms and the type to name table.
- `minimed_glucose_announce.*`: parser for the Pebble Glucose Protocol capability announcement. It
  doubles as the "is this watchface one of ours?" test.
- `minimed_predict.*`, `minimed_hypo.*`, `minimed_meal.*` and their `*_model.h`: the three nets.
  Model headers are generated by `sugar_predictor`; do not edit them.
- `minimed_export.*`, `minimed_inventory.*`, `minimed_stats.*`, `minimed_glucose_format.*`: the export
  framing, the stock model, the statistics and the BG text.
- `minimed_days.*`: the face rule and the per-day counters behind the 7-day history.
- `minimed_expiry_alert.*`, `minimed_set_reminder.*`, `minimed_sensor_reminder.*`: the reminder
  timing and the two reminder state machines.
- `pebble_glucose_protocol.h`: a verbatim copy of the spec's generated header. It must stay
  byte-identical to the watchface's `src/c/protocol.h`.

**`pebble/services/minimed/`: the firmware service.**

- `minimed_task.c`: `PebbleTask_Minimed` (priority 1), the event queue and timers. Deliberately not
  under the task watchdog: this task must never be able to take the watch down.
- `minimed_session.c`: the pump session and the hub of everything above. The exchange serialiser
  (one op at a time, a busy flag and a pending mask), the setup chain, the CGM, IOB and status
  reads, the history and backfill path, alarms, reminders and the nets' plumbing. Event-driven,
  never calls NimBLE.
- `minimed_forecast.c`, `minimed_hypo_check.c`, `minimed_meal_check.c`: run the nets on every live
  reading and pop up the alerts. Each can be compiled out (`pebble/services/minimed/Kconfig`); the
  session then calls empty inline stand-ins from their headers.
- `minimed_inventory_service.c`, `minimed_carb_store.c`, `minimed_days_store.c`: the inventory, the
  carb log and the day counters.
- `minimed_transport.h`: GATT client ops on named characteristics, results posted back as events.
  Mirrors the SDK's `ble_client_*` API on purpose.
- `minimed_sake_sender.c`: the watchface sink. A loopback CommSession opened as
  `TransportDestinationApp`, one push per completed read op. The setters only store state;
  `minimed_sake_sender_commit()` emits the frame. The target UUID and the key set come from the
  watchface's announcement, not from constants. `WATCHFACE.md` has the details.
- `minimed_settings.*`: user settings, persisted to flash, set in the MiniMed app.
- `stubs/`: link stand-ins for upstream code a MiniMed build leaves out, each behind its own
  `CONFIG_MINIMED_STUB_*`. Today only voice, which asterix needs to fit its flash.

**`subsys/bluetooth/`: only what needs NimBLE.**

- `minimed_transport_nimble.c`: the transport.
- `minimed_sake_service.c`: the SAKE Port GATT server (service SIG `0xFE82`, characteristic on the
  vendor base), the required vendor-`0x0900` DIS, the handshake driver, the advert payload, the
  pump's own advert job, and the runtime Security Manager flip (`minimed_sake_apply_sm_config`).
- `minimed_fake_pump.c`: replaces the transport and the cipher on radio-less boards (QEMU).
- Hooks in `advert.c`, `init.c` and `store.c` (the bond store), and the ordering-critical
  `minimed_sake_bt_started()` call from `pebble/services/bluetooth/bluetooth_ctl.c`.

**UI.** `pebble/apps/system/minimed_sake_app.c` (the MiniMed app), `pebble/popups/minimed_sake_ui.c`
(log ring, mode, seam to the Bluetooth layer, the auto-DUAL timer) and
`pebble/popups/minimed_alert_popup.c` (alarm and reminder notifications) and
`pebble/popups/minimed_inventory_popup.c` (the supply question at a new reservoir or sensor).
The smiley: `pebble/popups/minimed_smiley.c` (pixel art), `minimed_smiley_popup.c` and
`pebble/apps/system/minimed_summary_ui.c`.

All of it compiles out without `CONFIG_MINIMED_SAKE`. Two details in the GATT layer are easy to get
wrong: the SAKE port characteristic is on the vendor UUID base (`-0000-1000-0000-009132591325`,
variant `0000`, not `8000`) while the service is SIG, and the watch's own vendor-`0x0900` DIS is
served with placeholder values so that the pump agrees to pair.

## Protocol facts confirmed on hardware

Mirror new ones into `../Documentation/`.

- SAKE is symmetric AES (ECB key derivation, CTR payload, CMAC tags). No ECDH. The handshake runs
  fresh on every reconnect, with no resume.
- UUID bases: SIG `-0000-1000-8000-00805f9b34fb`, Medtronic vendor `-0000-1000-0000-009132591325`.
- Advertising: the pump scans service class `0xFE82` for a first pair and `0xFE81` for a reconnect.
  The name sits in manufacturer data (company `0x01F9`), not in the GAP name. The pump ignores
  adverts slower than ~150 ms. It only reconnects to a resolvable private address, so it needs the
  watch's IRK and identity, distributed at pairing.
- Pairing: legacy Just Works, NoInputNoOutput. The pump asks for MITM but has no secure connections
  and falls back. It refuses to pair without the vendor `0x0900` DIS.
- SAKE init: the pump subscribes, the watch notifies 20 zero bytes (deferred, never inside the
  subscribe callback, or the pump misses it), the pump writes 20 zeros, then the 6-message
  handshake. Keys are per device-type pair (`../Documentation/key_databases.md`).
- IDD service `0x100`, SRCP characteristic `0x105` (write and indicate, CCCD = value handle + 1).
  Requests are SAKE-encrypted with no E2E-CRC, and so are the responses. The 780G leaves E2E off
  for IDD.
- The pump does not notify CGM readings on its own: every measurement notification follows one of
  our RACP polls. Event-driven BG needs IDD Status Changed `0x101`.
- `0x101` is an **indication**, a variable-width self-extending bitfield (16-bit blocks, bit 15
  means another block follows). **The bits latch.** Without a Reset Status write (`0x030C` plus the
  flags to clear) the pump indicates once per subscription and goes silent. So the cycle is
  receive, read, write back.
- The pump's Time Offset in a CGM record is a per-reading minute counter.
- A CGM record of 0 mg/dL is a marker, not a reading (off-scale, or a sensor state).

## Gotchas

- **The tests are blind to locks.** The fakes (`tests/fakes/fake_mutex.h`) never block, so a
  lock-ordering or reentrancy bug passes the suite and hangs the watch. The bond DB's mutex is
  non-recursive and held across the whole `for_each_ble_pairing` iteration. Never call a
  `bt_persistent_storage_*` reader from inside its callback; do per-bond lookups in a second pass
  (`prv_add_ble_remotes` in `pebble/apps/system/settings/bluetooth.c` is the worked example).
- **A logging change in a BLE callback can cost a re-pair.** A stack-hungry callback hard-faulted
  the watch twice and dropped it to recovery, which lost the pump bond. Treat that path as risky.
- **An unexplained mode revert means a reboot.** The mode is RAM-only. Look for a reboot first.
- **Kernel heap and incoming calls (asterix).** The kernel heap is the RAM left after all statics
  and fixed stacks. An incoming call needs a largest free block of ~16.8 KB on top of ~15 KB idle
  use: the call UI loads a 13 617 B icon in one block. Below that the watch croaks with
  `OOM: Failed to alloc 13617 bytes` on every call, and three reboots in a row drop it to
  recovery. Phone reconnects fragment the heap by 1 to 2.6 KB (stock GATT discovery keeps the
  phone's services in long-lived blocks above transient send buffers). Guards: the build's
  `HEAP_FLOOR` (35 000 B) and a heap-log warning when `max_free` is under 16 800 B. Measured stack
  peaks: MiniMed task 1028 B, NimBLE host 1312 B of 5000. Levers already used: a 2 KB MiniMed
  task stack with the predictor off, one SAKE log buffer, int16 backfill, 3 h of graph on asterix
  (`MINIMED_GRAPH_MAX_HOURS`), 48 B alert bodies without the hypo model.
- **The flash log is a ring.** It keeps about 8 hours of this firmware's output, not the whole boot.
  Pull it the same day.
- `clangd` floods the MiniMed files with false errors (missing NimBLE include paths). Trust
  `pbl build`.
- Do not run `docker system prune` without asking. The machine holds other images.
- After switching branches, run `git submodule update --init` for the submodules that moved.
  The 4.47 and 4.48 lines pin different `moddable`, `mynewt-nimble` and `pebbleos-nonfree`.
