# PebbleOS

PebbleOS is the operating system running on Pebble smartwatches.

## Organization

- `docs`: project documentation
- `drivers`: hardware drivers
- `fw`: firmware source
- `resources`: firmware resources (icons, fonts, etc.)
- `sdk`: application SDK generation files
- `subsys`: OS subsystems, e.g. logging
- `tests`: tests
- `third_party`: third-party code in git submodules, also includes glue code
- `tools`: a variety of tools or scripts used in multiple areas, from build
  system, tests, etc.
- `tools/libs`: Python packages used in multiple areas, e.g. log dehashing,
  console, etc.
- `tools/libs/pbl-cli`: the `pbl` developer CLI
- `tools/cmake`: generators the CMake builds shell out to
- `sdk/waftools`: waf plugins bundled into the SDK app developers build with

## Documentation

Contributor documentation lives in `docs/` (published at
https://pebbleos-core.readthedocs.io). Prefer pointing to or extending those
pages over duplicating knowledge here: `docs/development/contributing.md`
(DCO, commit and AI-usage rules), `docs/development/pbl.md` (the `pbl`
CLI, and how to extend it), `docs/development/sdk_export.md` (SDK export
machinery), `docs/development/qemu.md` (emulator workflow),
`docs/development/integration_tests.md` (pytest suite on QEMU and devices).

## Code style

- clang-format for C code, the version pinned in `requirements.txt`; other
  versions format some lines differently and fail CI
- ruff for Python code
- Keep code comments short and concise. Extended descriptions can be kept in
  the Git commit message.
- Do not put references to issues in the code, only add those to the Git commit message.

## Logging

- `PBL_LOG_WRN` / `PBL_LOG_ERR` are for warnings and errors — use them as
  the names suggest.
- Default to `PBL_LOG_DBG` for routine lifecycle / state-transition logs.
  Reserve `PBL_LOG_INFO` for events that genuinely warrant attention in a
  default-level log capture; if a code path can fire repeatedly under
  normal use (e.g. play/pause spam, frequent state changes), it must not
  log at INFO.

## Firmware development

- Configure: `pbl configure --board BOARD_NAME`

  - Board names can be obtained from `pbl configure --help`
  - `-DCONFIG_RELEASE=y` enables release mode
  - `-DCONFIG_MFG=y` enables manufacturing mode
  - `--variant=normal|prf` selects build variant (default: normal)

- Build firmware: `pbl build`
- Run tests: `pbl test`

## Submodules in agent workspaces

The submodules are large. In disposable or isolated agent workspaces, do not
initialize every submodule recursively. Initialize only the submodule needed
for the current build or task, using a shallow clone:

```
git submodule update --init --depth 1 -- path/to/submodule
```

Add `--recursive` only when that specific submodule requires its own nested
submodules. If a task needs submodule history, deepen only that submodule.
Workspace providers should reuse local Git object stores and copy-on-write
checkouts when available; agents must not symlink a writable submodule checkout
from another workspace because that breaks workspace isolation.

## Adding a new SDK function

Exposing a function to third-party apps requires three coordinated changes
(applib wrapper + syscall, `exported_symbols.json` registration, SDK
revision bump) — the firmware build alone won't surface it to apps. Follow
`docs/development/sdk_export.md` whenever an `applib/` function should
become callable from user apps.

## Git rules

Main rules:

- Commit using `-s` git option, so commits have `Signed-Off-By`
- Always indicate commit is co-authored by the current AI model
- Commit in small chunks, trying to preserve bisectability
- Commit format is `area: short description`, with longer description in the
  body if necessary
- Run `gitlint` on every commit to verify rules are followed

Others:

- If fixing Linear or GitHub issues, include in the commit body a line with
  `Fixes XXX`, where XXX is the issue number.

## MiniMed fork (OpenMinimed/PebbleOS)

This is the OpenMinimed fork: a direct watch <-> Medtronic MiniMed 780G pump link, with no phone
bridge. The watch advertises as a pump peripheral, runs the SAKE handshake, then reads the
pump's CGM and IDD services as a GATT client while the phone stays connected ("DUAL"). The data goes
to an unmodified watchface over the Pebble Glucose Protocol, injected as local AppMessages. The
long-term plan is to move all of it into a watchapp once the SDK exposes BLE, so keep new code
portable. The watch never sends a therapy command (bolus, basal, setting). Its writes to the pump are
queries and the Reset Status that clears latched flags; `.agents/PROGRESS.md` ("Scope") lists them.
The code has no path to the IDD command characteristics. Do not add one.

### Where things are

| File | Contents |
|---|---|
| `.agents/PROGRESS.md` | **Read first.** State, open work, code map, confirmed pump facts, gotchas |
| `.agents/TESTING.md` | Why the build recipe is exact, flash, on-hardware checks, reading logs |
| `.agents/CONNECTIVITY.md` | Bonds, advertising, the dual link, Stand-By Mode |
| `.agents/WATCHFACE.md` | Watchface integration and launch failures |
| `.agents/BATTERY.md` | Drain measurements, method, open experiments |
| `.agents/VERSIONS.md` | Naming a build, resolving an old hash, timeline |
| `minimed-docs/` | One user-facing page per feature, with flags and flash and RAM cost |

`.agents/` is changed only in separate `docs:` commits, never together with code. `minimed-docs/`
changes with the feature commit it describes. Paths in both are relative to the repository root.

### Rules

- Work in this one checkout. Do not add worktrees unless asked.
- Every commit must build for asterix and obelix and pass the host tests and
  `pbl test --no-images`, so that history stays bisectable.
- New files carry `SPDX-FileCopyrightText: <year> <your name>`. When substantially rewriting someone
  else's file, add your line under theirs; never replace it.
- No AI attribution anywhere in this fork: no `Co-Authored-By` line, no "generated with" tag, no AI
  disclaimer in commits, issue comments or PR text. This is the maintainer's rule and it overrides
  "Always indicate commit is co-authored" above. A patch meant for `coredevices/PebbleOS` follows
  `docs/community/contributing.md` instead, which requires an `Assisted-by: LLM` trailer; read its
  AI rules first and ask before sending one.
- Do not comment on GitHub issues or upstream; the maintainer does that personally. Never link the
  `Documentation` repository from an issue or PR.
- Generic fixes (not MiniMed specific) go in their own commits so they can be sent upstream.
- When a rebase shows that you and another contributor fixed the same bug, keep theirs unless it is a
  workaround and yours fixes the cause. Say which one was kept in the commit message.
- Keep the fork easy to rebase (see the end of this section).

### Branches and remotes

- `origin` = OpenMinimed/PebbleOS. **`dev/v4.48.3` is the main branch and the GitHub default.** It
  stands on upstream `v4.48.3`. Features branch off it and are merged back with
  `git merge --no-ff --signoff`, so each merge leaves a merge commit. Keep merged feature branches,
  and do not keep working on one after its merge.
- Archives: `archive-v4.47.3` (the 4.47 line), `archive-v4.48-wip` (the 4.48 port before its history
  was cleaned), `archive-v4.41.1`, `archive-v4.36.2`, `archive-v4.24.0`,
  `archive-rebase-4.47-wip` (an unfinished 4.47 rebase, 125 commits found nowhere else) and the tag
  `archive/pre-rebuild-v4.41.0`. `.agents/VERSIONS.md` says which archive resolves which build hash.
- Unmerged work: `asterix/flash-opt` (Pebble 2 Duo flash-size work with LTO), `feature/ins-act`
  (insulin activity). `fix/touch-backlight-timeout-upstream` is a patch prepared for upstream.
- `upstream` = coredevices/PebbleOS. Each upstream release is integrated by rebasing the dev branch
  onto the new release tag, not by merging the release in. After switching between lines, run
  `git submodule update --init` for the submodules that moved.
- A local `dev/v4.47.3` may still exist. It is the pre-archive copy; do not work on it.

### Build

```sh
./minimed-build.sh -t obelix <desc>    # Pebble Time 2 (SiFli), _slot0.pbz + _slot1.pbz
./minimed-build.sh -t getafix <desc>   # Pebble Round 2 (SiFli), _slot0.pbz + _slot1.pbz
./minimed-build.sh -t asterix <desc>   # Pebble 2 Duo (nRF52840), one bundle; see the RAM note
# add --push to share the .pbz to a phone over adb, else KDE Connect
```

- Needs a committed tree: the build identity is the commit (`--allow-dirty` overrides).
- Runs `pbl configure/build/bundle` in the Docker image `pebbleos-minimed:v13` (built on first use
  from `tools/minimed/Dockerfile`), one build directory per board and slot (`build-asterix`,
  `build-pt2-slot0`, `build-pt2-slot1`, `build-getafix-slot0`, `build-getafix-slot1`). Every run
  reconfigures, so a Kconfig change needs no flag.
- Outputs `build/minimed-<board>-<describe>[-<desc>][_slotN].pbz` (`<board>` is `asterix`, `pt2` for
  obelix, or `getafix`), and archives the `.elf` in `build/elfs/` and the `.loghash.json` per slot
  (the two slots' dictionaries differ). **Keep them**: coredumps and flash logs from that build can
  only be decoded with them.
- `obelix` and `getafix` must be release builds from a release-form tag, one bundle per slot. The
  script moves the annotated tag `RELEASE_TAG` (default `v4.48.9`, the fork's own, not an upstream
  tag) to HEAD, then checks release band 0x01 and a version above the stock floor (v4.36.2).
  `.agents/TESTING.md` explains why every shortcut (repacking, manifest edits) fails.
- `asterix` is tight. The build turns the voice endpoint off (`-DCONFIG_SERVICE_VOICE_ENDPOINT=n`)
  and links the stand-ins in `pebble/services/minimed/stubs/` (`CONFIG_MINIMED_STUB_VOICE`, on by
  itself in such a build) to fit the flash, and turns the predictor off by default for RAM (~3.7 KB).
  It also turns the UART console off (`-DCONFIG_CONSOLE=n`): the build is not a release build, so
  the console would otherwise stay powered and cost battery. Pass `-DCONFIG_CONSOLE=y` for a bench
  with a serial cable.
- **asterix RAM.** The kernel heap is the RAM left after all statics and fixed stacks, and an incoming
  call needs ~17 KB of it on top of ~15 KB idle use. The build fails when the heap is below
  `HEAP_FLOOR` (35 000 B) and prints the size every build. Treat each new static buffer, table or
  stack as coming out of that heap: prefer small types, one copy of a buffer, transient allocations,
  and say in the commit what a change costs in RAM. Do not lower the floor to get a build through.
  On 4.48 the heap is 40 064 B with the console off (the script's default) and 33 024 B with it on,
  which fails the floor. Background in `.agents/PROGRESS.md` ("Kernel heap and incoming calls").
- Extra Kconfig settings go on the script's command line, e.g.
  `./minimed-build.sh -t obelix -DCONFIG_MINIMED_PREDICTOR=n <desc>`. The build's `.config` is saved
  next to the `.pbz`. Every flag is listed in `minimed-docs/README.md`.
- Quick compile check without bundling: `just build [build-asterix|build-pt2-slot0]` runs `pbl build`
  in the same image against a directory `minimed-build.sh` already configured.
- The image has everything preinstalled (pip requirements, SDL2 for QEMU, toolchain and QEMU on
  `PATH`): `docker build -t pebbleos-minimed:v13 -f tools/minimed/Dockerfile .`. Run it with
  `-u "$(id -u):$(id -g)" -e HOME=/tmp/home` so build outputs stay yours.

### Tests

- Host tests of `core/` (no watch, no ARM toolchain): `make -C tools/minimed_sake_hosttest run`. They
  must pass before any firmware build.
- Unit tests of the firmware, in the image:

  ```sh
  docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp/home -v "$PWD":/pebbleos -w /pebbleos \
    pebbleos-minimed:v13 bash -lc "pbl test --no-images"
  ```

  `pbl test` builds into `build-test/`, so it never touches a firmware build. `--no-images` skips the
  slow image fixtures, so the rendering suites fail; that set (110 tests) is the expected baseline.
  `-R REGEX` selects tests by name.
- `tools/minimed/qemu_smoke_test.sh [seconds]`: run it before flashing any change to the MiniMed task,
  session or transport. It builds `qemu_emery` with MiniMed on, boots it headless against the
  stand-in pump link, and fails on any assert, fault, watchdog or reboot in `build-qemu/qemu_uart*.log`
  (screenshot in `build-qemu/qemu_shot.ppm`). The MiniMed task must never be able to take the watch
  down: it is deliberately not under the task watchdog, and its init degrades to "pump link off"
  instead of asserting.
- `tools/minimed/flag_matrix.sh` builds the flag combinations nobody builds by hand and prints each
  size.

### Emulator (QEMU)

`docs/development/emulation/emulator.md` is the full workflow. In short:

```sh
pbl configure -b build-qemu --board qemu_emery   # qemu_flint / qemu_gabbro too; emery = PT2
pbl build -b build-qemu
pbl qemu                           # --keep-flash-image keeps installed apps and bondings
pbl console                        # serial prompt (TCP localhost:12345)
pbl screenshot                     # writes <build dir>/screenshot.png; read it to check UI changes
```

- Drive the UI over the socket monitor (`build/qemu-mon.sock`) with `sendkey` (left = back, right =
  select, up, down). Touch boards: `pbl touch X Y`, `pbl swipe X1 Y1 X2 Y2 [--steps N --duration S]`
  in screen pixels, one touch at a time. Phone-dependent features get data from `pbl feed <feed>`
  (`weather`, `music`, `calendar`, `notifications`). UART1 output goes to `uart1.log`.
- QEMU has no Bluetooth. NimBLE runs against a fake controller that never forms a link. With
  `CONFIG_MINIMED_SAKE` the build starts the MiniMed task against a stand-in link
  (`subsys/bluetooth/minimed_fake_pump.c`) that only proves the task plumbing boots and survives.
  The real pump link needs a watch.

### Flash

- `minimed-build.sh --push` sends the `.pbz` files over adb, else KDE Connect. Over adb they land in
  `Download/minimed-<board>/` as `<git describe>[-desc][_slotN].pbz`. If KDE Connect says "no
  reachable device" while the phone is on the LAN, add the phone as a custom device:
  `busctl --user set-property org.kde.kdeconnect /modules/kdeconnect org.kde.kdeconnect.daemon
  customDevices as 1 <phone-ip>`, then call `forceOnNetworkChange` on the same interface. The build
  has then already finished; share the two files with `kdeconnect-cli --share`.
- Two firmware slots (A/B): the watch runs from one and an update is written to the other. Each `.pbz`
  is linked for one slot, which is why every obelix and getafix build makes `_slot0` and `_slot1`.
  The Pebble app only accepts the image for the slot that is **not** running, so the file that
  worked last time is refused ("did not parse") once the watch has booted it. Flash the other one.
  The running slot is in the boot log (`Boot slot: N`). Keep both files on the phone, and never
  repack both into one bundle or edit the manifest.
- On the phone: Pebble app -> Settings -> debug options -> Devices -> the watch -> Firmware Update
  Debug -> Sideload FW, and pick the slot the app asks for. From the PC instead:
  `tools/flash_firmware.py build/minimed-...-<desc>` picks the right slot.
- After a flash, launch the glucose watchface once with the phone connected
  (`.agents/WATCHFACE.md`).

### Logs and coredumps

All of these go through the Pebble app's Developer Connection (Settings -> Developer Connection), a
WebSocket on port 9000. Over USB: `adb forward tcp:9000 tcp:9000`. Over Wi-Fi, pass
`--phone <phone-ip>`. A flash or an app restart usually turns it off again; a refused connection on
port 9000 means that.

- Flash logs: `tools/dump_flash_logs.py --phone <ip> -g 0 --dict build/<build>.loghash.json`. `-g 0`
  is the current boot, `-g 1` the previous one (empty after a crash reboot, so then the core is the
  only record of the crashed boot). The dictionary must belong to the firmware that wrote
  the log, or lines stay as `NL:xxxx`; the boot line `Commit: <hash>` says which build. The log is a
  ring that holds about 8 hours, so pull it the same day. Watchface and app `APP_LOG` lines are in it
  too, tagged `WF:` and `APP:`.
- Coredumps: `tools/fetch_coredump.py --phone <ip> -o <file>`. A complete fetch marks the dump read on
  the watch, so the next crash gets a fresh one. Decode with `tools/analyze_coredump.py <elf> <core>`
  using the archived ELF whose build ID matches (`arm-none-eabi-readelf -n <elf>`); the dump can be
  from an older build than the running one. The host has neither `construct` nor an ARM GDB, so run
  `tools/readcore.py` and `arm-none-eabi-gdb` (`/opt/pebbleos-sdk/arm-none-eabi/bin`) inside the
  image. After one real failure every later reset, a flash included, writes a core and flags it
  unread, and an unread core under 24 hours old blocks the next real crash's core. Re-run
  `fetch_coredump.py` (it acknowledges) after every flash.
- The MiniMed app's own log shows the last few lines without a phone.

### Watchface (separate repo)

The companion watchface is `pebble-glucose-watchface` (`pebble build`). Its `src/c/protocol.h` must
stay byte-identical to `pebble/services/minimed/core/pebble_glucose_protocol.h`. The spec is
mortenfyhn/pebble-glucose-protocol (`PROTOCOL.md` is the source; the headers are generated from it).
New protocol keys and capability bits use experimental numbers (keys >= 1000), outside the reserved
ranges. The code map is in `.agents/PROGRESS.md`.

### Keeping the fork easy to rebase

- Put fork code in new files and directories (`pebble/services/minimed/`,
  `subsys/bluetooth/minimed_*`, `pebble/popups/minimed_*`, `tools/minimed*`), not in upstream files.
- Change upstream files only with small hooks, such as one include and one call guarded by
  `#ifdef CONFIG_MINIMED_SAKE`. Prefer upstream extension points (a Kconfig default, a CMake exclude,
  a callback) over editing upstream logic.
- `pebble/services/minimed/core/` is plain C with libc only. No PebbleOS or NimBLE include is allowed
  there. It is what a watchapp or a standalone library will reuse.
- Do not reformat, reorder or rename upstream code, and do not fix upstream style in passing.
- Before refactoring fork code, make sure tests cover it (the host tests for `core/`, `pbl test` for
  upstream code). Add the tests first if they are missing, and keep them passing.
- Keep the upstream sections of this file as they are. Fork rules go in this section.

### Environment gotchas

- The pebble tool, gitlint and libpebble2 need Python 3.13. If the system Python moved on, reinstall
  the uv tools with `uv tool install --reinstall --python 3.13 pebble-tool --with construct==2.5.3
  --with pyelftools` (and `gitlint-core`), and recreate the SDK's `.venv` under
  `~/.local/share/pebble-sdk/SDKs/<ver>/` from `sdk-core/requirements.txt`.
- `git clang-format` refuses to run with unstaged changes. Stage first, or pass `HEAD~1` after the
  commit and amend.
- gitlint's UC3 rule rejects the maintainers' `users.noreply.github.com` author address. That warning
  is expected on every commit in this fork.
- The phone's IP changes between networks; ask for it rather than guessing.
- The tests are blind to locks: the fakes (`tests/fakes/fake_mutex.h`) never block, and the `core/`
  host tests take no locks, so a lock-ordering or reentrancy bug passes the suite and hangs the watch. Do per-bond lookups in a second pass after a
  `for_each_ble_pairing` iteration returns, never from inside its callback.

### Sibling checkouts

Some notes cite files in sibling checkouts that are not part of this repository. Their paths move;
check before trusting one.

- `../Documentation/`: the pump protocol source of truth (`sake.md`, `idd-service.md`,
  `cgm-service.md`, `bluetooth.md`, `key_databases.md`, ...). Update it with confirmed facts.
- `../xdrip-pebble-archive/PythonPumpConnector/PythonSake/pysake/`: a readable SAKE reference with
  public test vectors (`constants.py`).
- `../minimed-pebble-bridge/glycemicgpt/plugins/shipped/medtronic/`: the working Kotlin bridge to port
  from.
- Public: [mortenfyhn/pebble-glucose-protocol](https://github.com/mortenfyhn/pebble-glucose-protocol)
  (the wire format and its `PROTOCOL.md` source) and
  [mortenfyhn/pebble-glucose-watchface](https://github.com/mortenfyhn/pebble-glucose-watchface) (a
  sibling checkout when changing the watchface side).
