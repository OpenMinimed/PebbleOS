# On-Watch MiniMed → Pebble — Progress & Notes

Run the MiniMed pipeline on the Pebble 2 Duo directly, no phone. Spinoff of the working
phone-bridge project (`../minimed-pebble-bridge`). This file is the stable map: current state,
how to build and test, the code map, and what is left. Topic detail lives in its own file.

Mode naming: older entries below and the log vocabulary say **SPIKE** for the pump mode. The toggle
is NORMAL⇄DUAL since v59: NORMAL is phone-only (a full BT stack restart, the kill switch) and DUAL
holds the phone and the pump at once. Read every "SPIKE" here as "the pump mode" — in a pre-v59
entry that means the pump link was up *alone* (the phone disconnected), and since v59 it is DUAL. The
current build, flash, emulator and log commands are in `../AGENTS.md`; this file keeps the state and
the history.

| File | What is in it |
|---|---|
| [`BATTERY.md`](BATTERY.md) | Drain measurements, how to run a battery test, ranked hypotheses, remaining experiments |
| [`CONNECTIVITY.md`](CONNECTIVITY.md) | Bonds and pruning, advertising, the single-slot contest, dual connection |
| [`WATCHFACE.md`](WATCHFACE.md) | The launch-crash saga (dormant) and the launch-gap gotcha |
| [`TESTING.md`](TESTING.md) | The build/flash/test loop, pump and watchface test procedures |
| [`VERSIONS.md`](VERSIONS.md) | Every build vN, newest first, plus the chronological dev log |
| [`../Documentation/`](../Documentation/) | Pump protocol source of truth - update eagerly |

## Context & scope (read first)

- Personal DIY-diabetes project: Morten (type 1) reads **his own** glucose from **his own**
  Medtronic 780G, offline, onto his own watch. No cloud, no third party.
- **Read-only by design, and always will be.** Only read/report requests (glucose, IOB, status,
  history). No path to any command/settings characteristic; the only control-point write is the
  standard RACP "report stored records" query. Cannot dose, calibrate, or change settings.
- Built on public open-source RE (OpenMinimed, GPL-3.0) with published model-static keys — same as
  the working phone bridge. Same category as OpenAPS/Loop/xDrip (decade of precedent).
- Pump + CGM remain the authoritative devices; this is a supplementary display.

## Status

**Current tree: the fork rebased onto upstream `v4.41.1` (2026-10-13, branch `dev/v4.41.1`).**
Builds are identified by their `git describe` string or commit hash. The `vNN` numbers below belong
to the pre-rebuild line (tag `archive/pre-rebuild-v4.41.0`, branches `archive-v4.36.2` /
`archive-v4.24.0`) and are kept as history: in those entries read `SPIKE` as "the pump mode" (the
pump link alone before v59, DUAL after), `./waf test` as `pbl test`, and `minimed_sake_read.c` as
`minimed_session.c`. On asterix the build turns on LTO and stubs out voice so the image fits the
flash region (see `../AGENTS.md`).

The bullets below are dated build notes, newest first, each one as it stood when written. Where a
later bullet or `VERSIONS.md` entry supersedes one, the newer statement wins.

- **2026-10-10, set-reminder MVP built, awaiting hardware test.** On calendar age day 3 after a
  detected reservoir increase, the watchface status line shows `INF SET N DAYS OLD` from 07:00–09:00
  only when the pump status is empty; a normal notification fires at 20:00 if unchanged and
  repeats daily. The first reservoir reading establishes a baseline; reminders start after the
  next observed increase because the prior set date is unavailable. Details: VERSIONS.md.
- **2026-10-10, sensor-reminder MVP built, awaiting hardware test.** Sensor expiry uses the pump's
  session start (`0x2AAA`) plus its expiration offset (`0x0202`). The status line shows the local
  expiry countdown; one notification is scheduled without overnight vibration. A new sensor
  session rearms it. Details: VERSIONS.md and `../Documentation/cgm-service.md`.

> **Battery is the current fight, and the first decisive number is in.** A night on stock 4.31.1
> (2026-08-02/03) drained **0.165 %/h** against **0.57–0.72 %/h** for our firmware in nearby SoC
> bands — roughly 3.5–4×. Combined with Morten's experience of good battery on older stock builds,
> that puts the cost in **our diff**, not in the 4.24 base we forked from and not in the hardware.
> v44 adds hourly `hb` log lines (drain at 0.01% resolution plus CPU-sleep, per-task CPU,
> advertising and connection-interval seconds, flash writes) so the next pump-attached night can say *what*
> costs it. Everything battery: [`BATTERY.md`](BATTERY.md).

- **End-to-end PROVEN on real HW (2026-07-21):** advertise as "Mobile PB" → pump connects → SAKE
  handshake → GATT-client CGM read → decrypt → continuous auto-updating BG in mmol/L, matching the
  pump's display exactly. Feasibility fully settled; the rest is productization.
- **2026-09-26, HW-VERIFIED (build `acb488d07`): the watchface was always one CGM cycle behind.**
  A push scheduled from the trend setter ran before `send_bg` had updated the BG string, and the
  correct push was then swallowed by the coalesce window. Setters are now state-only and
  `minimed_sake_sender_commit()` emits exactly one frame per completed read op (`prv_op_complete`).
  Details: VERSIONS.md entry; the model is in the code map below.
- **2026-09-26, HW-VERIFIED (build `3d27714fc`): the two-hour graph backfill works.** It had never
  run since it landed: the history dispatch returned early for non-annunciation records, so the
  backfill and meal parsers only ever saw malformed ones. On connect the watch now logs
  `backfill 25 of 32 samples ... anchor=match` and the watchface's `graph=` count fills to the
  window. Details: VERSIONS.md entry.
- **v66 BUILT 2026-09-06, awaiting HW: watch fetches BG as soon as the sensor recovers.** It used
  to wait for the pump's "new CGM" push bit or the 6-minute fallback, so a pump that resumed on an
  existing record left the watch blank for minutes. Details: VERSIONS.md v66 entry.
- **v65 BUILT 2026-09-05, awaiting HW: pump connectivity events now reach the flash log.** They
  were ring-only, which is why the v63/v64 bug took two nights — `pump adv job FAIL` was being
  logged all along and was invisible to `dump_flash_logs.py`. The per-poll read path and the
  ~1 Hz advert-rotation lines are deliberately left on the ring. Details: VERSIONS.md v65 entry.
- **v64 BUILT 2026-09-05, awaiting HW: the real fix for the pump not returning after a BT restart.**
  The DUAL re-arm ran inside `bt_driver_start`, but `gap_le_init()` runs right after and resets the
  advert scheduler — the pump's advert job was freed before it could ever air. Moved to
  `minimed_sake_bt_started()`, called from `bluetooth_ctl.c` after `gap_le_init()`. v63 was the
  wrong diagnosis. Details: VERSIONS.md v64 entry.
- **v63 (2026-09-04) did NOT fix the post-restart pump reconnect** — superseded by v64. The
  advert scheduler stops advertising on connect and never re-airs, so under DUAL the pump's job
  went off air whenever the phone connected after it was scheduled — twice overnight, costing 86
  and 160 minutes of pump link. Re-air from `gap_le_advert_handle_connect_as_slave` when
  advertise-while-connected is set. Details: VERSIONS.md v63 entry.
- **DUAL LINK HW-VERIFIED 2026-09-03 (v62): phone and pump connected at once on asterix.** BG and
  IOB flow from the pump while the phone session stays up, so `pebble logs` / sideload no longer
  cost the pump link — the tooling unblock that motivated this whole item. Capture:
  `../logs/watch/2026-09-03-g0-v62-dual-link-first.txt`. v58's DIS sweep fix verified in the same
  session. Details: VERSIONS.md v62 entry.
- **v62 fixes the v61 boot hang (PRF).** v61 read the bonding DB
  from inside `for_each_ble_pairing`'s callback, which holds a non-recursive mutex -- self-deadlock
  on the BT host task during init, croak, reboot loop, PRF. Filter after the iteration (as
  `settings/bluetooth.c:157` already documents) and move the lookup to KernelMain. Details:
  VERSIONS.md v62 entry.
- **v61 BOOT-LOOPED TO PRF, do not flash (superseded by v62): pump identity actually persists.** v59's `pumpaddr` key was
  never written on an already-paired watch, so the pump's first connect of every boot was
  classified as the phone and its disconnect then swallowed, leaking a GAPLEConnection. Persist on
  handshake, and recover from the bond store for watches paired before the key existed. Details:
  VERSIONS.md v61 entry.
- **v60 BUILT 2026-09-03, awaiting HW: v59's dual link ported to asterix.** v59 raised
  `BLE_MAX_CONNECTIONS` only on sf32lb52, so DUAL had no second connection slot on this watch;
  the nrf52 syscfg now matches (gated on `CONFIG_MINIMED_SAKE`, +640 B KERNEL_RAM). Also fixes a stock-build compile
  break in `advert.c` and restores the asterix recipe to `minimed-build.sh` as a board profile
  (default asterix, `--pt2` for obelix). Details + what to suspect first: VERSIONS.md v60 entry.
- **v59 BUILT 2026-08-30, awaiting HW: dual link (phone + pump at once) PoC.** Toggle is now
  NORMAL⇄DUAL; NORMAL is a full `bt_ctl_reset_bluetooth()` restart (kill switch for sideload).
  `BLE_MAX_CONNECTIONS` 2, pump's own advert job, swallowed pump link, pump-identity persistence,
  pump-pairing window. Details + HW checklist: VERSIONS.md v59 entry.
- Reconnect **HW-VERIFIED 2026-07-22** (v16): after a NORMAL⇄DUAL toggle the pump reconnected by
  itself, re-ran the handshake, BG resumed.
- **Rebased onto upstream v4.36.0 (v54, HW-VERIFIED 2026-08-24).** The 4.24 base capped the
  installable-app SDK version at `0x66`, so watchfaces built with SDK 4.33.1 (stamped `0x6a`)
  were rejected with "This app requires a newer version of the Pebble firmware"; v4.33.1+ firmware
  raises the constant. Pump pipeline and the existing bond came through the flash intact; pairing
  from scratch is untested on this base. Rebase recipe (three conflicts, `rerere`, the silent
  `logging.h` move) in the VERSIONS.md v54 entry.
  The base also carried one upstream regression: an hourly assert-reboot in the analytics
  heartbeat, fixed in v55 (HW-verified overnight 2026-08-25, 7h37m uptime). It presented as
  "SPIKE reverts to NORMAL after a while" because `s_mode` is RAM-only — worth remembering as a
  diagnosis pattern: an unexplained mode revert means look for a reboot first.
- **Pump firmware revision is `8.12.2`** (v56, HW-VERIFIED 2026-08-29). The baseline for comparing
  against a newer, Simplera-Sync-capable pump; OpenMinimed's `todo.md` lists the characteristic as
  never captured, so it is also a doc contribution once compared against the pump's own menus.
- **v58 BUILT 2026-08-29, awaiting flash** (`build/sake-spike-v58-devinfo-safe.pbz`): reads all
  nine Device Information characteristics once per boot. Replaces **v57, which hard-faulted twice
  and dropped the watch to PRF** — losing the pump bond. Root cause unproven (the coredump is
  unreachable); v58 removes the suspected cause, a stack-hungry GATT callback. Evidence and the
  ruled-out theories are in the VERSIONS.md v58 entry.
  **A logging change in a BLE callback can cost a re-pair — treat that path as risky.**
- **v49 BUILT 2026-08-17, awaiting flash** (`build/sake-spike-v49-iob-log.pbz`): logs raw IOB
  milliunits to the flash log on every SRCP read (previously UI-ring-log only, so dumps had no
  IOB values) — data for recovering the pump's insulin decay curve. Carries v48 unchanged;
  checklist in the VERSIONS.md v49 entry.
- **Pump alarms on the watch: HW-VERIFIED (v48, 2026-08-19), UI settled (v52, BUILT 2026-08-22,
  awaiting flash).** Annunciations read via IDD history on the 0x101 annunciation bit; shown as
  native notifications, title = pump wording, body = latest BG. The v51 Quick View banner
  worked but was dropped — revive instructions in the VERSIONS.md v52 entry.
- **v45 BUILT 2026-08-16, awaiting flash** (`build/sake-spike-v45-sg-markers.pbz`): 0 mg/dL CGM
  records are markers, not readings — off-scale shows LO/HI (band dropped), other sensor states
  let the BG go stale instead of showing 0.0 / graphing a 0-cliff. HW checklist in the
  VERSIONS.md v45 entry (a CHANGE SENSOR state is live right now — good first test).
- **v41 pump status — HW-VERIFIED 2026-07-28, 23 h soak** (pre-rebuild, carried into the v4.41.1
  line; `build/sake-spike-v41-pump-status.pbz`). Full bridge mirror on the watchface: BG + IOB +
  status band (suspend/temp-target/warm-up countdowns, BG "---" blanking) — details in the
  version log. Carries v40 pump push (HW-verified, 10 h soak). Everything v36 verified still
  holds: pump pairs, **neither bond is ever lost** — reboot and phone re-pair both verified.
  The watchface launch crash did NOT reproduce on v36+ (see OPEN→DORMANT below).

## Hardware facts

- Pebble 2 Duo = board **`asterix`** (nRF52840, B&W 144x168). BLE = **NimBLE**
  (`subsys/bluetooth/`), host + controller on the same chip.
- Pebble Time 2 = `obelix`, Round 2 = `getafix` (SiFli): same NimBLE host, different controller —
  re-verify before trusting.

## Build / flash / test

**→ See `TESTING.md`** for the full loop and `../AGENTS.md` for the build, flash, emulator and log
commands. Quick facts kept here:

- No local toolchain; build in Docker image **`pebbleos-minimed:v13`** (the official CI image plus
  the Python requirements and SDL2; see `tools/minimed/Dockerfile`). `minimed-build.sh` wraps the
  whole invocation and takes the target: `-t asterix`, `-t obelix` or `-t getafix`.
- Everything is behind Kconfig `CONFIG_MINIMED_SAKE`; boots NORMAL (ordinary Pebble).
  MiniMed app: a menu with Log, Mode (NORMAL⇄DUAL and the pump link state), Pump alerts, the
  reminders, the forecast toggles and Forget pump.
- Crypto changes: run `tools/minimed_sake_hosttest/` (`make run`) before reflashing.

### PT2 (obelix) port — verified build recipe

The firmware now builds and boots on the Pebble Time 2 (`obelix@pvt`, SiFli SF32LB52) and the Pebble
Round 2 (`getafix@dvt2`). The working recipe is exacting; see `TESTING.md` for the full failure
table. Essentials:

- Build **release** (`CONFIG_RELEASE=y`) and produce ONE correctly-linked single-slot bundle per
  slot — no dual-slot repack, no manifest rewrite. `minimed-build.sh` emits `_slot0.pbz` and
  `_slot1.pbz` and shares both with `--push`.
- Keep a **release-form annotated git tag** (default `v4.47.9`) on HEAD so the manifest versionTag
  parses in the Pebble app and encodes as release band.
- The app targets the slot NOT running (`1 - runningSlot`) and requires `firmware.slot` to match,
  so flash whichever slot bundle the app asks for — the "does not parse" that appeared after a
  working slot0 flash was this slot race, not a build regression.
- Verify band 0x01 and a version above the script's stock floor (v4.36.2) before flashing.

### After-the-fact logs (`tools/dump_flash_logs.py`)

**This is the debugging unblock.** Every `PBL_LOG` line is written to flash continuously
(`flash_logging_set_enabled(true)` at init) and kept per boot *generation*, so a session with no
phone attached — or a crash that never reached the phone — is still fully recorded. Reproduce a
problem, get the phone connected (NORMAL or DUAL both work since v62), and pull the history:

    adb forward tcp:9000 tcp:9000
    tools/dump_flash_logs.py              # this boot
    tools/dump_flash_logs.py -g 1         # previous boot
    tools/dump_flash_logs.py -g 2 --dict build/minimed-asterix-<describe>-<desc>.loghash.json

Verified on hardware: recovered the complete SAKE handshake (`pump WRITE conn=1 len=20 …`) from a
no-phone session, dehashed and readable, over the phone afterwards. Watchface and app `APP_LOG`
lines are in the same log, tagged `WF:` / `APP:`.

Details worth knowing:

- It needs `libpebble2`, which lives only in the pebble-tool venv, so the script re-executes
  itself with that interpreter when the import fails — any `python3` works. `pyelftools` is needed
  there too, for the dehasher. It is a `uv`-managed tool venv, so a `uv tool` upgrade/reinstall
  rebuilds it and drops anything pip-installed by hand — the symptom is
  `Could not import logdehash (No module named 'elftools')` and every line coming back as
  `NL:xxxx`. Reinstall it as a recorded extra so it survives:
  `uv tool install pebble-tool --with pyelftools`.
- **The dict is per build.** Log lines are stored hashed and the hashes change every build, so an
  older generation needs that firmware's dictionary. `minimed-build.sh` now archives one next to each
  `.pbz` as `minimed-<board>-<describe>-<desc>.loghash.json` (`<describe>` = `git describe --dirty
  --always` for that build; `_slot0` / `_slot1` before `.loghash` on obelix and getafix, because the
  two slots' dicts differ: use the one of the slot that ran); pass it with `--dict`. Without the right dict the lines come back as
  raw `NL:xxxx`.
- Requires **Developer Connection** enabled in the Pebble app, and a live phone session — NORMAL or
  DUAL, no toggle needed since v62. Re-pairing
  the watch turns Developer Connection off — that cost time once; the symptom is
  "Connection to remote host was lost" while port 9000 still accepts, i.e. the server is up but has
  no watch. `pebble screenshot` working does **not** mean Developer Connection is on.
- Useful forensic line at every boot: `debug.c:211 Last launched app: <…>`.

### Host unit tests (`pbl test`) -- worth using

The firmware has a real clar unit-test suite that builds for the host and runs in about
a minute once built. `tests/pebble/services/bluetooth/test_bluetooth_persistent_storage.c` in
particular covers the bonding DB, so bond-storage work can be genuine TDD with no hardware. Run it
in the `pebbleos-minimed:v13` image like everything else:

    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp/home -v "$PWD":/pebbleos -w /pebbleos \
      pebbleos-minimed:v13 bash -lc "
        git config --global --add safe.directory /pebbleos
        pbl test -R bluetooth_persistent_storage"

- `-R REGEX` selects tests by name (it is ctest's flag; everything `pbl test` does not recognise
  goes to ctest). `pbl test` builds into `build-test/`, so it never touches a firmware build.
- `--no-images` skips the image fixtures, the slow part of a clean build. The rendering and bitmap
  suites need them and fail without, so leave it off when running the whole suite.

### How to build (Docker)

`./minimed-build.sh` does it all (see TESTING.md). `ghcr.io/coredevices/pebbleos-docker:v13` is the
official CI image; `tools/minimed/Dockerfile` adds the Python requirements and SDL2 on top as
`pebbleos-minimed:v13`. Submodules must be checked out (`resources/iconography` is required or the
resource build dies).


## Code map

Paths are relative to the repository root. `../AGENTS.md` has the one-paragraph version; the
per-file detail is here.

**Pure C, host-testable — `pebble/services/minimed/core/`.** libc only: no PebbleOS, no NimBLE, so
`tools/minimed_sake_hosttest` links the same sources. This is what a watchapp or a standalone
library would reuse.

- `minimed_sake_aes.{c,h}`, `minimed_sake_crypto.{c,h}` — AES-128, plus the SAKE server-role
  handshake and session cipher (CMAC/CTR, SeqCrypt, key-DB parse, 6-message state machine).
  Byte-verified against a captured 780G trace.
- `minimed_idd_flags.{c,h}` — parse/encode the IDD Status Changed flag field (`0x101`, also the
  operand of SRCP Reset Status `0x030C`): self-extending little-endian 16-bit blocks.
- `minimed_iob.{c,h}` — IOB decode (medfloat32 → milliunits, overflow-guarded) and the SRCP
  `0x03FC` response parse.
- `minimed_status.{c,h}` — pump status: IDD Status `0x102` plus the TAS SRCP `0x03FD`/`0x03FE` →
  the single label and optional timer the watchface shows (key 15).
- `minimed_graph.{c,h}` — the BG history the watchface plots and its wire encoding.
- `minimed_history.{c,h}` — IDD History Data records other than annunciations (SG measurements,
  NGP reference times, meals) — the backfill and meal sources.
- `minimed_annunciation.{c,h}` — IDD History Data → pump alarms/alerts (type/id/status/silenced)
  and the type → name table (from PythonPumpConnector's `AnnunciationType`).
- `minimed_glucose_announce.{c,h}` — parser for the Pebble Glucose Protocol capability
  announcement, which doubles as the "is this watchface one of ours?" test.
- `minimed_predict.{c,h}` + `minimed_predict_model.h` — the 30-minute glucose predictor
  (sugar_predictor's `c20_h32`: 20 terms → 32 int8 units, ~1.5 KB).
- `minimed_hypo.{c,h}` + `minimed_hypo_model.h` — treat-or-wait scoring for a falling low, reusing
  the 4-hour window the predictor builds.
- `minimed_meal.{c,h}` + `minimed_meal_model.h` — meal detector: 25 features from the same window
  (the insulin of the last 45 minutes is hidden on purpose) into a 32-16-1 int8 net (~1.4 KB of
  weights), trained on MetaboNet subjects in `sugar_predictor/meal`. Score as a percentage, the alert
  gate (no bolus in 45 minutes, no reading under 70 mg/dL in the last hour) and the host test against
  `meal_testvec.bin`. On held-out subjects 1.5 ungated alerts a day (0.8 past the gate) find 42 % of
  meals that rose 40 mg/dL or more, against 37 % for a 20-minute rise rule; unbolused meals that
  rose: 48 % at 1 gated alert a day. Alert off until switched on in the menu.
- `minimed_set_reminder.{c,h}`, `minimed_sensor_reminder.{c,h}` — the two reminder state machines.
- `pebble_glucose_protocol.h` — a verbatim copy of the spec's generated header; must stay
  byte-identical to the watchface's `src/c/protocol.h`.

**Firmware service — `pebble/services/minimed/`.**

- `minimed_task.c` — `PebbleTask_Minimed`: the event queue and timers. Deliberately **not** under
  the task watchdog: the task must never be able to take the watch down.
- `minimed_session.c` — the pump session, and the hub for all of the above: the exchange
  serialiser (one op at a time, busy flag + pending mask), the setup chain, the CGM/IOB/status
  reads, the history/backfill path, and the alarm, reminder, predictor and hypo plumbing.
  Event-driven; never calls NimBLE.
- `minimed_meal_check.c` — runs the meal detector on every live reading and pops up "Meal detected?"
  (score, rise over 15 and 30 minutes) past the level set in the menu (default 21 %), one alert per
  2 hours at most. Compiled out with `CONFIG_MINIMED_MEAL` (needs the predictor).
- `minimed_transport.h` — the GATT-client ops on named characteristics; results are posted back as
  events. Mirrors the SDK's `ble_client_*` API on purpose.
- `minimed_sake_sender.c` — the watchface sink: a loopback CommSession, one push per completed op
  (BG/IOB/status/graph are separate setters, `*_commit()` emits the frame). Injects
  `[PP hdr 0x0030][CMD_PUSH][target UUID][dict: announced keys only]` with
  `comm_session_receive_router_write` on KernelMain under `bt_lock`. `send_next` drains the
  watchface's outbox: an announcement → ACK + immediate push, anything else → NACK + blacklist;
  ACKs of our own pushes are swallowed (loop guard). The target UUID and the key set are learned
  from the announcement, not hardcoded (item 10). Protocol: `pebble-glucose-protocol/PROTOCOL.md`.
- `minimed_settings.{c,h}` — user settings, persisted to flash and set from the watchface's Clay
  page; see "User-facing settings" in `TESTING.md`.
- `stubs/` — link stand-ins for upstream code a MiniMed build leaves out, each behind its own
  `CONFIG_MINIMED_STUB_*`. Today only voice (`voice_stubs.c`), which asterix needs to fit flash.

**NimBLE side — `subsys/bluetooth/`.** Only what needs NimBLE.

- `minimed_transport_nimble.c` — the transport.
- `minimed_sake_service.c` — the SAKE Port GATT server (svc SIG `0xFE82`, char **vendor**
  `0000fe82-…-009132591325`) plus the required vendor-`0x0900` DIS, the handshake driver, the
  FE82/FE81 advert payload builder, the pump's **own** advert job (fast-then-slow back-off), and
  the runtime Security Manager flip (`minimed_sake_apply_sm_config`).
- `minimed_fake_pump.c` — replaces the transport and the cipher on radio-less boards
  (`CONFIG_BT_HCI_FAKE`, i.e. QEMU).
- Hooks in `advert.c`, `init.c`, `nimble_store.c`, and the ordering-critical
  `minimed_sake_bt_started()` call from `pebble/services/bluetooth/bluetooth_ctl.c`.

**UI.**

- `pebble/apps/system/minimed_sake_app.{c,h}` — the launcher app: mode toggle, on-watch log, and the
  pinned forecast score line.
- `pebble/popups/minimed_sake_ui.{c,h}` — the log ring buffer, the mode flag, the published forecast
  score, stage reports, and the app↔BT-layer seam (`force_readvertise`, `pump_paired`,
  `forget_pump`, `sender_set_mode`).
- `pebble/popups/minimed_alert_popup.{c,h}` — alarm and reminder notifications (BT task → KernelMain →
  `notifications_add_notification`; native popup/vibe, raise-only, silenced raises skipped).

**Enabled by `CONFIG_MINIMED_SAKE`** (`subsys/bluetooth/Kconfig`); everything above compiles out
without it. The boot-mode/settings default is NORMAL.

Two protocol details that live in the GATT layer, easy to get wrong: the SAKE port char is on the
**vendor** UUID base (`-0000-1000-0000-009132591325`, variant `0000`, not `8000`) while the
service is SIG (mismatches → the pump finds the service but not the char), and the watch's own
vendor-`0x0900` DIS is served with placeholder values so the pump agrees to pair (`0x2A26` there is
that DIS, unrelated to the pump's own firmware revision read).

## Protocol facts confirmed on HW (mirror into `../Documentation/`!)

- SAKE is purely symmetric AES (ECB key-derivation, CTR payload, CMAC tags). No ECDH.
- UUID bases: SIG `-0000-1000-8000-00805f9b34fb`; Medtronic vendor `-0000-1000-0000-009132591325`
  (variant `0000`, not `8000`). SAKE service = SIG; SAKE char = vendor (mixups → pump finds the
  service but not the char).
- Advertising: pump scans svc class `0xFE82` first-pair / `0xFE81` reconnect; name in mfr data
  (company `0x01F9`), not GAP name; **ignores adverts slower than ~150ms**; only *reconnects* to an
  RPA, and needs our IRK + identity distributed at pairing to resolve it (HW-confirmed 2026-07-22;
  noted in `Documentation/bluetooth.md`). Handshake re-runs fresh on every reconnect — no resume.
- Pairing: legacy Just Works, NoInputNoOutput (pump requests MITM but has no SC → falls back).
- Pump refuses to pair without the vendor `0x0900` DIS (standard `0x180A` is not enough).
- **IOB read HW-confirmed (2026-07-24):** IDD service `0x100`, SRCP char `0x105` (write+indicate,
  CCCD = val+1). Request = SAKE-encrypted `0xF3 0x03` (opcode 0x03F3), **no E2E-CRC**; response =
  SAKE-encrypted single indication, opcode `0x03FC` + flags + medfloat32 IOB, **no E2E trailer**.
  Confirms the 780G leaves E2E off for the IDD service (already in `Documentation/idd-service.md`)
  and that watch→pump SRCP requests are just SAKE-encrypted with no wrapper. Same machinery should
  serve the other SRCP gets (pump status 0x102, active basal 0x0365, SmartGuard/TAS 0x03FD).
- SAKE init: pump subscribes → watch notifies 20 zero bytes (**deferred, never synchronously in
  the subscribe callback** or the pump misses it) → pump writes 20 zeros → 6-msg handshake. Keys
  per device-type pair; DB format in `Documentation/key_databases.md`.


## Gotchas

Topic-specific ones have moved: the watchface launch-gap crash is in
[`WATCHFACE.md`](WATCHFACE.md); the single-slot rule, the FE81/FE82 pairing-state reconciliation
and the phone-bond loop are in [`CONNECTIVITY.md`](CONNECTIVITY.md).

- **The host tests are blind to locks — `stubs_mutex.h` makes `mutex_lock()` a no-op.** So a
  lock-ordering or reentrancy bug passes the whole suite and then hangs the watch. Specifically: the
  bonding DB's `s_db_mutex` is **non-recursive** (`mutex_create()`, not `mutex_create_recursive()`),
  and `prv_file_each` holds it across the *entire* iteration — so calling any
  `bt_persistent_storage_*` reader from inside a `for_each_ble_pairing` callback self-deadlocks.
  This was caught by review in v36 before flashing (it would have frozen the watch on opening
  Settings → Bluetooth). Do per-bond lookups in a **second pass** after the iteration returns;
  `prv_add_ble_remotes` in `settings/bluetooth.c` is the worked example.
- **Kernel heap and incoming calls (asterix).** The kernel heap gets the RAM left after all
  statics (`fw/linker/sections/kernel-ram.ld`). The incoming-call UI loads its animated icon
  (`TIMELINE_RESOURCE_INCOMING_PHONE_CALL`, 13 617 B) in one block, after ~3 KB of other call
  allocations, so it needs a largest free block of ~16.8 KB. Idle use is ~15 KB. On 2026-10-18/19
  every call rebooted the watch (`CROAK OOM: Failed to alloc 13617 bytes`); the phone re-sent the
  ringing call after each reboot, and three in a row dropped the watch to recovery. Fixed on
  `minimed/ram-trim` (MiniMed task stack 2 KB when the predictor is off, one SAKE log buffer,
  int16 backfill mg/dL): heap 31 424 -> 34 272 B, `max_free` 18 852 B after a call. Guards: the
  build's `HEAP_FLOOR` (35 000 B, raised from 33 000 B with ram-trim-2) and a heap-log warning when `max_free` is below 16 800 B.
  Measured stack peaks (25 min with reconnects and a backfill, predictor off): MiniMed task 1028 B,
  NimBLE host 1312 B of 5000.
  Phone reconnects fragment the heap by 1-2.6 KB (instrumented coredump, 2026-10-20): the stock
  GATT discovery keeps the phone's services in long-lived blocks (`gatt_client_discovery.c:130`)
  placed above transient send buffers (`default_kernel_sender.c`), which leave holes when freed.
  Not MiniMed code. `minimed/ram-trim-2` added margin for it: 3 h of graph on asterix
  (`MINIMED_GRAPH_MAX_HOURS`) and 48 B alert bodies without the hypo model, heap 36 736 B.
- clangd floods the MiniMed files with false errors (missing NimBLE include paths). Trust `pbl build`.
- Don't `docker system prune` without asking (~100GB of other images on this machine).

## Remaining work (usability order)

1. ✅ **Reconnect — HW-verified 2026-07-22** (v16); `Documentation/bluetooth.md` updated. Paired
   flag persisted in v17. Later maybe: watchdog if advertising ever stalls.
2. ✅ **Real watchface — DONE, HW-VERIFIED** (v20 for live BG, then the additive keys: IOB, status,
   graph, trend, forecast). The firmware injects **local AppMessages** into the stock
   `../pebble-glucose-watchface`, unmodified — one watchface for the phone bridge and the on-watch
   link. As built:
   - One loopback CommSession, opened only in DUAL, as `TransportDestinationApp` — a `Hybrid`
     destination counts as a "system" session and would evict the real phone session. See
     `CONNECTIVITY.md`.
   - One frame per completed read op: `[PP hdr 0x0030][CMD_PUSH][target UUID][dict of announced
     keys]` → `comm_session_receive_router_write` under `bt_lock`, on KernelMain only (the router
     keeps per-session reassembly state, so it must be one task).
   - Delivery hops to the app task via the inbox service, so the watchface receives a 100%
     ordinary AppMessage. The target UUID must equal the running app's, so the sender injects only
     while one is foreground (otherwise a clean NACK/drop, never a crash). Workers cannot receive
     AppMessages.
   - The watchface's *outbound* capability announcement decides the key set (item 10), which is
     what makes an arbitrary third-party glucose watchface work.
   Long-term: BLE peripheral APIs in the public SDK (beyond issue #853's client-only ask).
3. **IOB — DONE, HW-VERIFIED (v30, 2026-07-24). Pump status — DONE, HW-VERIFIED (v41,
   2026-07-28, 23 h soak).** IOB reads via IDD SRCP `0x03F3`→`0x03FC`, watchface key 14. Status
   reads IDD
   Status `0x102` + TAS `0x03FD` and drives watchface key 15 with the bridge's full label set +
   countdowns — see the v41 version-log entry. Reservoir IU is parsed and flash-logged but not
   displayed (bridge parity).
3b. ✅ **Event-driven push instead of the 60 s poll — DONE, HW-VERIFIED 2026-07-27 (v40, 10 h
   soak).** Stage C (act on more bits: therapy/status/fingerstick) remains open and overlaps
   item 3. The researched facts below are the reference material behind the v40 design.
   The mechanism is **IDD Status Changed `0x101`** (vendor UUID, IDD service `0x100`, Read +
   **Indicate**), the same service we already discover for IOB. Three things the obvious mental
   model gets wrong:
   - It is an **indication**, not a notification (CCCD `0x02 0x00`, pump awaits a confirmation).
   - The flags are a **variable-width self-extending bitfield**: little-endian 16-bit blocks, bit 15
     of each meaning "another block follows", 16/32/48 bits (`Documentation/idd-service.md:143-149`).
     Field capture: all 296 observed indications were 7 bytes on the wire = 4 plaintext + the 3-byte
     SeqCrypt trailer. No length prefix, no fragmentation, no E2E on the 780G.
   - **The bits LATCH.** You must write Reset Status (SRCP `0x030C` + the exact flags to clear) or
     the pump indicates once and goes silent forever. So the cycle is receive → read → *write back*,
     an extra encrypted SRCP exchange. This is the bridge's gotcha #2 (`../minimed-pebble-bridge/
     docs/PUMP-DATA.md:33-35`), implemented at `.../ble/read/IddStatusReader.kt:129-135`.
   Bits the bridge acts on: 0 therapy-control, 3 annunciation, 16 therapy-algorithm, 17 IOB,
   18 new-CGM, plus the fingerstick family {20,21,26,27}.
   **The SAKE cipher is NOT a problem** — this was the feared blocker and it is settled. The inbound
   counter is recovered per-frame from a wire byte (`minimed_sake_crypto.c:132-147`) and committed
   only after the MAC verifies, so a bad frame is dropped rather than poisoning the session; all
   pump→watch frames share one ordered ATT bearer and NimBLE dispatches them synchronously on the
   host task. An async push therefore cannot desynchronise anything. The bridge relies on the same
   invariant and has run all three producers concurrently for months.
   What *does* need serialising is the **reassembly buffers**: `prv_do_poll` unconditionally zeroes
   `s_rec_len` (so two overlapping RACP exchanges truncate a record), and `s_srcp` has a single
   IOB-specific "complete at 7 bytes" rule that a Reset Status reply would break. That is a small
   explicit state machine (one busy flag + a pending-work mask) — the only genuinely new structure.
   Also correct a stale comment while there: `minimed_session.c` claims a second concurrent gattc
   op returns `BLE_HS_EBUSY`. It does not in this build — ops queue FIFO at the ATT layer with
   `BLE_GATT_MAX_PROCS=8`. The real hazard is that the 30 s unresponsive timer starts when a proc is
   *queued*, not sent, so a burst can time out without ever going on air. Deferring is still right,
   for a different reason than we wrote down. Related: NimBLE sends an indication's confirmation
   *after* the handler returns, so a gattc write issued synchronously from a push handler goes out
   ahead of the confirmation the pump is waiting for — keep using the callout defer.
   **Stage A — ANSWERED NO (overnight capture 2026-07-26/27).** The pump does **not** notify CGM
   unsolicited: all 427 measurement notifications arrived within 0–3 s of one of our 428 RACP polls,
   and zero arrived on their own. There is no free shortcut; event-driven BG requires the `0x101`
   machinery. (Analysis trap worth avoiding on a re-run: pair notifications to polls in *file* order,
   not by sorting timestamps — same-second events sort `notify` before `poll` and every notification
   then appears to belong to the poll 59 s earlier, which reads convincingly like unsolicited pushes.)
   **`0x101` latch behaviour CONFIRMED on this pump, and it is stricter than "once".** Exactly two
   indications all night — one per pump connection, each ~1 s after subscribing, both carrying
   identical flags — and nothing at all during steady state. So without Reset Status you get one
   indication *per subscription*, not one per session, carrying the accumulated latched bits.
   Observed value: raw `ef 81 4f 00` → bits {0,1,2,3,5,6,7,8, 16,17,18,19,22} (remember bits 15/31
   are the block-continuation markers, not real flags). That covers therapy-control (0), annunciation
   (3), therapy-algorithm (16), IOB (17), new-CGM (18), 19 (rides every CGM push) and sensor
   connectivity (22) — exactly the "nothing has ever been cleared" set.
   **Stage B:** the port proper (~a few hundred lines). **Stage C:** act on more bits, which overlaps
   with pump status in item 3.
4. ✅ **Graph and pump-side backfill — DONE, HW-VERIFIED 2026-09-26.** The graph is drawn from
   readings the watch accumulates itself, and on connect the pump's event log (IDD history,
   `0x108`) fills the recent past in: `backfill N of M samples ... anchor=match` in the log, with
   meals forwarded to the watchface too. The backfill had never actually run until then — the
   history dispatch returned early for non-annunciation records, so the SG, NGP reference-time and
   meal parsers only ever saw `Bad` records. The parsers now run *before* the research logging,
   which is skipped during a backfill. Pure parts are host-tested (`core/minimed_history.c`).
   `GRAPH_HOURS` selects the serialized window: up to 24 h retained plus a 30-minute margin, with a
   300-point cap, so a faster-than-five-minute source is still limited by the buffer. One known
   unknown left: the exact-multiple short-PDU ambiguity the bridge never fully pinned
   (HistoryReader TODO 48.A2).
5. ✅ **Dual pump+phone — DONE, HW-VERIFIED 2026-09-03 (v62, the first dual link on asterix).**
   The three blockers (connection pool size, the two connected booleans, the pump having no advert
   job of its own), the retracted "radio scheduling starves the link" verdict and the properties of
   the shipped link are in [`CONNECTIVITY.md`](CONNECTIVITY.md).
6. **Battery — the current job.** Stock 4.31.1 drains ~3.5–4× less than our firmware over matched
   SoC bands, so the cost is in our diff. v43/v44 log the hourly metrics that can attribute it.
   Numbers, method, confounds and remaining experiments: [`BATTERY.md`](BATTERY.md).
6b. **Idea: stop servicing the minute-cadence IOB pushes (battery, unmeasured).** The 2026-08-17
   flash dump (`../watch-captures/2026-08-17-g0-v46-sensor-change.txt`) shows ~1400 `0x101`
   pushes/day, of which only ~320 carry New CGM; the bulk are IOB/therapy-algorithm ticks
   (`0x28000` ×487, `0x18000` ×143, …) arriving ~every minute, each costing a decrypt + IOB SRCP
   exchange + Reset Status write for a value the watchface can't visibly resolve at that rate.
   The latch is a built-in rate limiter: withhold bits 16/17 from the Reset Status write and the
   pump stops re-indicating them (pump-side TX included); reset them with the CGM bits so IOB
   rides the 5-min pushes. Trade-off: IOB lags ≤5 min; check bolus pushes still show promptly
   (the ×27 `0x280c4` pattern suggests boluses touch bits 2/6 too). Do after the battery baseline
   (item 6) so the effect is measurable.
7. ✅ **Phone-bond papercut — resolved.** v33 stopped the pump's bond evicting the phone's, and the
   v36 coexistence checks (HW-verified 2026-07-26) confirmed the phone reconnects across
   DUAL↔NORMAL without a re-pair prompt; the repeat-pairing recovery stays as a fallback. One
   leftover, never independently verified: that the phone's pairing dialog is a numeric-confirm
   (LESC) rather than a silent Just Works. See [`CONNECTIVITY.md`](CONNECTIVITY.md).
8. ✅ **Full phone+pump bond coexistence — DONE, HW-VERIFIED 2026-07-26 (v36).** A flash now costs
   zero pairings. Detail in [`CONNECTIVITY.md`](CONNECTIVITY.md).
9. **Retire the "spike" terminology (queued cleanup, agreed 2026-08-16).** The feasibility question
   was answered around v20; this is the product now, and "spike" actively misleads. **Partly done:**
   the mode labels are now `MODE: NORMAL` / `MODE: DUAL` (`minimed_sake_app.c`) and the launcher app
   is "MiniMed App". Still carrying the old name: the `minimedsake` settings file, the
   `minimed_sake_*` file names, `CONFIG_MINIMED_SAKE`, and the word in comments and docs. Defer the
   rest to a natural boundary — the upstream-isolation cleanup or the library factoring — since
   renaming mid-flight breaks grep-continuity with the dev log and the loghash dicts are keyed to
   old bundle names. Do NOT touch `minimed_sake_build_adv`'s advertised name bytes (load-bearing,
   see the v34/v35 lesson).

10. **Glucose protocol: honour the announcement — DONE, HW-VERIFIED 2026-09-08 (v68).** The sender
    used to push to one hardcoded watchface UUID and ignore the capability announcement entirely, so
    installing any other glucose watchface broke the link. It now claims the *foreground watchface's*
    UUID (`prv_claimed_uuid`, gated on `ProcessTypeWatchface`), confirms it with
   `minimed_glucose_parse_announce`, and sends only the announced fields. A watchface that fails
   the parse is NACKed and blacklisted, so it gets out of the way after a single message. The
   protocol header is now a copy of the spec's (`pebble_glucose_protocol.h`) instead of ad-hoc key
   defines.

   **The announcement-only regression, found and fixed (v67 → v68).** v67 sent nothing until an
   announcement arrived, and on HW nothing ever did: log
   `../logs/watch/2026-09-08-g0-v67-wf-caps-no-ready-ping.txt` shows the pump reading fine (BG 129
   mg/dL) with nowhere to send it. The watchface only calls `send_ready()` at init and from
   `pebble_app_connection_handler` (`../pebble-glucose-watchface/src/c/main.c:792` and `:612`), so
   on a boot that starts in NORMAL the announcement goes out ~3 min before `mode -> DUAL` creates
   the loopback, routes to the phone's Hybrid session, and is never repeated. Relaunching the
   watchface fixes it (HW-confirmed both ways). **Fix taken (C):** with no target yet,
   `prv_push_bg_cb` sends every field it has to the foreground watchface using the same claim rule,
   and the first announcement narrows it permanently. A watchface that does not speak the protocol
   ignores keys it doesn't know, and in practice anyone running this firmware has a glucose
   watchface installed. Fixed alongside: the negative cache was cleared on *any* announcement, so
   alternating watchfaces re-NACKed a known non-match on every switch (returning to a watchface
   relaunches it — there is one app slot); it now clears only for the matching UUID.

   **The (E) alternative, and why the v19 objection does not apply to it.** v19 backed out
   `PEBBLE_BT_CONNECTION_EVENT`, which drives the system connection banner
   (`settings/bluetooth.c:225`). The watchface's `bluetooth_callback` is a different path, hanging
   off `PEBBLE_COMM_SESSION_EVENT` (`connection_service.c:28-39`) — and that event **already
   fires** when the loopback opens: `comm_session_open` emits it (`session.c:221`) with
   `is_system = (destination != TransportDestinationApp)`. Ours is App-destination (deliberately,
   so it doesn't evict the phone session), so `is_system` is false and it routes to
   `pebblekit_connection_handler`, which the watchface doesn't subscribe. The two real options were
   **E1**, emit an extra event with `is_system = true` — rejected, since that event also drives
   `debounced_connection_service`, `put_bytes`, and an `app_run_state_send_update` to the phone
   (`event_loop.c:516-527`), and in DUAL there is a real phone session to confuse; and **E2**, have
   the watchface subscribe `pebblekit_connection_handler` too — one line, zero firmware risk, worth
   doing in Morten's own watchface so the announcement arrives promptly on a mode toggle, but not a
   substitute for C, which is what makes an arbitrary third-party watchface work.

   **v68 on HW (2026-09-08, log `../logs/watch/2026-09-08-g0-v68-wf-caps-fallback-ready-ping-ok.txt`):
   works — `mode -> DUAL` 08:34:15, `wf sender up`, `wf ready ping` 08:34:17, BG 100 mg/dL at
   08:34:43. Note what that does and does not prove: the *announcement* path is verified, the
   fallback never fired. Mode is NORMAL on boot and the only way into DUAL is the MiniMed app, so
   every entry into DUAL is followed by exiting to the watchface, which relaunches it and
   re-announces (one app slot). The fallback is therefore near-dead code in normal use — kept as
   insurance for a watchface that doesn't announce at init, and for any future path that enters
   DUAL without leaving the watchface (persisted mode across reboot, a button shortcut). It also
   explains why v67 looked broken: the log dump happened while still in the app, before the
   relaunch that would have fixed it.

   **Still unsent:** DELTA_STRING (12), TREND_ARROW (13), SENDER_BATTERY (16), GRAPH_HIGH_LINE
   (31), GRAPH_LOW_LINE (32). Delta and trend have no pump source — the pump gives neither, so both
   would have to be derived from `MinimedGraph` the way the bridge does it (2-point extrapolation,
   see the trend-arrow-soak note). `GRAPH_HOURS` now selects the serialized graph window; PebbleOS
   retains up to 24 hours plus a 30-minute margin. Faster-than-five-minute sources are still
   limited by the 300-point buffer.

11. **Three things the protocol spec itself needs** (`../pebble-glucose-protocol/`, propagate to all
   three implementations — watchface, bridge, PebbleOS — and reflash both sides together):
   - **A magic number.** Identifying a glucose watchface currently leans on value constraints
     (version == 1, capability word non-zero with no undefined bits), because keys 0 and 1 are the
     most likely keys for any hand-rolled watchface to use. The SDK auto-assigns declared
     `messageKeys` from 10000 (`sdk/waftools/process_message_keys.py:95`), so the collision
     population is only watchfaces using raw low keys — but a MAGIC value in a reserved key (3-9)
     would make the test exact instead of probabilistic.
   - **Warn senders that `pebble_app_connection_handler` does not fire for them.** An on-watch or
     otherwise App-destination sender appears as a PebbleKit-class connection, so a watchface
     subscribing only `pebble_app_connection_handler` (the obvious choice, and what the reference
     watchface does) never gets its reconnect trigger. Watchfaces should subscribe both handlers;
     senders should not assume the announcement gets re-sent on session open. See item 10.
   - **Margin semantics:** resolved. The protocol now allows a sender to include a reasonable
     margin before the requested `GRAPH_HOURS` window; PebbleOS uses 30 minutes.

## References

- `../Documentation/` — protocol source of truth. **Update eagerly** with confirmed facts.
- `../minimed-pebble-bridge/glycemicgpt/plugins/shipped/medtronic/` — the working Kotlin impl to
  port (peripheral, SAKE, reads, history parser) + tests.
- `../xdrip-pebble-archive/PythonPumpConnector/PythonSake/pysake/` — readable SAKE reference +
  public test vectors (`constants.py`).
- Do NOT comment on GitHub/upstream — Morten does that himself (plans to update PebbleOS #853).
