# Build recipe, flash and on-hardware checks

Command summaries are in `../AGENTS.md` (build, flash, logs, emulator). This file holds what those
summaries leave out: why the build recipe is exact, how to check a flash, and the on-watch checks.
State and code map: `PROGRESS.md`.

## Modes

NORMAL is phone-only and a full Bluetooth stack restart. It is the kill switch. DUAL holds the
phone and the pump at once, and it is the working mode. The watch boots in NORMAL and enters DUAL
by itself after `CONFIG_MINIMED_AUTO_DUAL_SECS` (300 s) unless the mode was changed by hand. The
delay leaves time to sideload a different firmware if a DUAL build misbehaves. The mode is RAM-only.

The phone session survives in DUAL, so `pebble logs`, `dump_flash_logs.py` and sideloading all work
mid-session. The MiniMed app's mode line reads `MODE: NORMAL` or `MODE: DUAL (FE81|FE82)`.

## The obelix and getafix build recipe

Only RAW single-slot bundles built release (`CONFIG_RELEASE=y`) from a release-form annotated git
tag both parse in the Pebble app and boot. `minimed-build.sh` builds one bundle per slot and moves
the tag `RELEASE_TAG` (default `v4.48.9`) to HEAD each run. It then checks release band 0x01 and a
version above the stock floor (v4.36.2), unless `--allow-dirty` skips the check.

**Slot race, or why a working file suddenly "does not parse".** The app flashes to the slot that is
not running (`updateToSlot = 1 - runningSlot`) and requires `firmware.slot == updateToSlot`. A
slot 0 file parses while the watch runs slot 1. Once the watch boots it, the app asks for slot 1,
and the same file fails. Keep both files on the phone and flash the one the app asks for.

| Variant | Symptom | Why |
|---|---|---|
| Non-release build | black screen, no splash | non-release paths hang the obelix boot and display |
| Both slots repacked into one pbz | black screen | the repacked slot 1 copy is the slot 0 image, mislinked |
| Manifest `versionTag` rewrite | "did not parse" | a manifest-only patch breaks what the app expects |
| Dirty or non-release `git describe` | "did not parse" | the app's version parser needs a release-form tag |
| The slot that is already running | "did not parse" | the slot race above, not a build fault |

One correctly linked bundle per slot, release, release-form tag. Do not repack, do not edit the
manifest, do not build non-release.

**asterix** builds one bundle, no release band, and no voice. Stock firmware already fills about
97 % of the 992 KB flash region, so the build turns the voice endpoint off and links the stand-ins
in `pebble/services/minimed/stubs/`. It also turns the predictor off, for RAM, and the UART console
off, for RAM, flash and battery (this is not a release build, so the console would run). Logs and
coredumps come over the phone link. Pass `-DCONFIG_CONSOLE=y` for a bench with a serial cable;
that build fails the heap floor on 4.48. `PROGRESS.md` has the sizes.

The build identity is the commit. The file name carries `git describe`, but the watch always
reports the bare short hash (`Commit: <hash>` in the boot log, top line of the MiniMed app). Trust
that one for "what is this watch running".

## Adding a user setting

Anything the wearer should change lives in `minimed_settings.*`, is persisted to flash and is set
in the MiniMed app's menu (`pebble/apps/system/minimed_sake_app.c`). For a new on/off feature add a
`MINIMED_FEATURE_*` bit (the stored mask holds the switched-off ones, so features default on),
check it with `minimed_settings_feature_enabled()` and add a row to `s_root_items`.

A feature too big for asterix also gets a Kconfig symbol in `pebble/services/minimed/Kconfig`.
Turn it off for one build on the build script's command line. The build's `.config` is saved next to
the `.pbz`.

A developer knob can stay a plain `#define` that a gitignored `subsys/bluetooth/minimed_local_overrides.h`
overrides (picked up through `__has_include`). No knob uses it today.

## Flash

1. Run a host-test and a smoke-test pass first (`../AGENTS.md`).
2. Pebble app -> Settings -> debug options -> Devices -> the watch -> Firmware Update Debug ->
   Sideload FW. Pick the slot the app asks for.
3. After the reboot the watch is in NORMAL and enters DUAL by itself after 5 minutes. To go sooner,
   set Mode to Dual in the MiniMed app.
4. **Launch the glucose watchface once while the phone is connected.** A flash, and the phone's
   follow-up app-DB flush, leave the watchface binary off the watch. The first launch has to fetch
   it from the phone. See `WATCHFACE.md`.

A flash costs no pairing: the pump bond and the phone bond both survive it. The pass condition is
the pump reconnecting on its own: `paired (persisted): FE81`, then `HANDSHAKE OK!`.
Recovery from a bad build: factory reset, or PRF recovery mode (a separate slot).

## On-hardware checks

Run the matching one after any change in its area.

**Pump link.** MiniMed app -> Mode -> Dual. Expect `paired (persisted): FE81`, `adv EN FE81`,
`connected`, `HANDSHAKE OK!`, then a BG line for every new reading (about every 5 minutes). The
first pairing, or a pairing after a mismatch, is done on the pump: add the device "Mobile PB".
After a long absence the pump's reconnect scan backs off and can take about 15 minutes.

**Bond storage.** Re-run after any change to bond storage or pruning:
1. Reboot with the pump paired. The pump reconnects with no re-add.
2. Forget the watch on the phone and pair it again. The pump bond still survives.
3. With the pump bonded, Settings -> Bluetooth does not list the pump, does not count it, and still
   offers to pair a new phone.

**NORMAL must not talk to the pump.** The bug: NORMAL once kept advertising the FE81 payload, so the
pump connected, ran SAKE and blocked the phone. A bonded pump that connects anyway is now rejected
by its persisted identity. The tell is unambiguous: `HANDSHAKE OK`, `discovering CGM svc`, `polling
BG` and `wrote N:..` come only from the pump path. `connected` alone does not count, because any
device produces it. The bug depended on timing, so one clean cycle proves nothing:
1. From DUAL with BG flowing, switch to NORMAL and watch about 2 minutes. No new SAKE lines may
   appear (old ones linger in the 8-line buffer). The phone reconnects on its own.
2. Provoke it: enter DUAL, and while the pump loops connect and disconnect, switch straight to
   NORMAL. Still no SAKE lines.
3. Repeat 1 and 2 about five times.

**Pump cannot see the watch (FE81/FE82 mismatch).** The watch's paired flag and the pump's bond can
disagree, and neither corrects the other:
- `adv EN FE81` in the log and the pump cannot find the watch: the pump side is unpaired. Use
  **Forget pump** in the MiniMed app (the watch drops to FE82), then add "Mobile PB" on the pump.
- `adv EN FE81`, `connected`, silence, then `disc reason=0x08` in a loop: the watch advertises as
  paired but has no key for the pump. Same fix. Do not read it as a radio problem.
- A watch on FE82 that a bonded pump ignores: remove and re-add the device on the pump.
- Forget the pump only with the app's **Forget pump** item. The Bluetooth menu deletes the bond but
  not the app's paired flag, and that produces the mismatch above. The watch is also pairable only
  on the Settings -> Bluetooth screen, and only when its bond list is empty.

Rule of thumb: pump cannot see the watch, so make both sides do a first pair.

**IOB.** After the BG line expect an IOB line. Compare it with the pump's own "Active Insulin": a
match is proof of the whole encrypt, write, decrypt and parse path. Triage by log line: `IOB encrypt
failed` (cipher not ready), `SRCP write err` (write rejected), `SRCP decrypt failed` (cipher counter
desync or an unexpected E2E trailer), `IOB bad N:..` (wrong opcode or length; compare the hex with
`fc 03 00 <medfloat32>`). BG keeps working through any of them.

**Connection parameters.** After `conn PUMP` expect a `prm <interval> lat<latency> sv<timeout>`
line. Interval times (latency + 1) is how often the radio must wake, which matters for battery
(`BATTERY.md`).

**Watchface.** Set the glucose watchface active in DUAL. Expect `wf sender up` and `wf ready ping`,
then each new reading as the big number plus its age. The age must climb to about 5 minutes and
reset. A gap longer than 15 minutes draws as a break in the graph, not a straight bridge. A blank
graph after several BG lines: look for `wf dict fail`.

**Phone pairing dialog (never verified).** With the runtime Security Manager flip, a phone pairing
should show a numeric confirm prompt (strict LESC). A silent Just Works pair means the flip did not
take effect. The pump is the opposite by design: legacy Just Works inside the pairing window.

The advertised name "Mobile PB" is read by the pump at pairing time. Do not lengthen it
(`CONNECTIVITY.md`).

## Reading logs

- The 8-line log in the MiniMed app is the debugger when no phone is near. Everything important
  also goes to the flash log (`minimed_sake_log_evt()`), and `tools/dump_flash_logs.py` reads it.
  Lines that repeat on every poll stay out of the flash log on purpose.
- The flash log needs the dictionary of the firmware that wrote it, one per slot on obelix and
  getafix. Without it lines stay as `NL:xxxx`.
- `tools/dump_flash_logs.py` needs `libpebble2` and `pyelftools`. It re-runs itself under the
  pebble-tool venv when that exists. Without it, install both into any venv. A `uv tool` reinstall
  drops anything installed by hand; install it with `uv tool install pebble-tool --with pyelftools`.
- Developer Connection must be on in the Pebble app. Re-pairing the watch, flashing and restarting
  the app turn it off. "Connection refused" on port 9000 means that. "Connection to remote host was
  lost" while the port accepts means the server is up but has no watch. A working `pebble
  screenshot` does not prove Developer Connection is on.
- A useful line at every boot: `debug.c: Last launched app: <...>`. A real watchface crash logs
  `Watchface crashed (id=...)` and `PC:`/`LR:`.
- Vocabulary: `adv EN FE8x tN` (advertising, service and address type), `adv START FAIL 0xNNNN`,
  `HANDSHAKE OK!`, `BG new N mg/dL offset=N`, `sync ok, +N/5m`, `wf sender up`, `wf ready ping`,
  `paired (persisted): FE81` (boot with a remembered pump).
