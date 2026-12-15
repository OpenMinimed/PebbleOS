# Watchface integration

The firmware injects AppMessages into an unmodified glucose watchface: the reference
[mortenfyhn/pebble-glucose-watchface](https://github.com/mortenfyhn/pebble-glucose-watchface) or the
fork [palmarci/pebble-glucose-watchface](https://github.com/palmarci/pebble-glucose-watchface)
(sibling checkout `../pebble-glucose-watchface`). The wire format is
`../pebble-glucose-protocol/PROTOCOL.md`. The firmware side is `minimed_sake_sender.c`
(`PROGRESS.md`). The display checks are in `TESTING.md`.

## How the sender chooses its target

- It claims the UUID of the **foreground watchface** (`prv_claimed_uuid`, only for
  `ProcessTypeWatchface`) and confirms it with `minimed_glucose_parse_announce`. It sends only the
  fields the watchface announced. A watchface that fails the parse is NACKed and put on a negative
  cache, so it gets out of the way after one message. The cache clears only for the UUID that
  matches, so alternating watchfaces do not re-NACK a known non-match.
- With no announcement yet, the sender pushes every field it has to the foreground watchface, and
  the first announcement narrows that for good. A watchface that does not speak the protocol
  ignores keys it does not know. This fallback exists because the watchface only announces at init
  and from `pebble_app_connection_handler`, so an announcement sent before the loopback opens goes
  to the phone's session and is never repeated. In normal use it is nearly dead code: entering DUAL
  exits to the watchface, which relaunches and re-announces.
- The watchface also re-announces from `window_appear`, which the sender answers with an ACK and an
  immediate push. Without that, a menu round trip left the graph stale until the next reading. A
  notification overlay does not trigger `.appear` and was never the source of staleness.
- Do not emit an extra connection event with `is_system = true` to wake the watchface. That event
  also drives `debounced_connection_service`, `put_bytes` and an `app_run_state_send_update` to the
  phone. A watchface subscribing both `pebble_app_connection_handler` and
  `pebblekit_connection_handler` gets the announcement promptly with no firmware risk.
- One push per completed read op. The setters only store state, and `minimed_sake_sender_commit()`
  emits the frame. A push scheduled from a setter once ran before the BG string was updated, and
  the correct push was swallowed by the 150 ms coalesce window, so the watchface ran one CGM cycle
  behind.
- `send_next` drains the watchface's outbox: an announcement gets an ACK and an immediate push, and
  anything else a NACK. ACKs of our own pushes are swallowed (loop guard). Workers cannot receive
  AppMessages. The sender injects only while a matching app is in the foreground, otherwise a clean
  NACK or drop, never a crash.

## A launch that shows the failure screen is usually an app fetch failure

**Symptom.** Launching the watchface shows a progress bar, then the Pebble failure screen. With a
phone session it launches fine. Without one it does not.

**Cause.** The progress bar is the app-fetch UI (`app_fetch_ui.c`). The watchface binary was not
resident on the watch, so the watch asked the phone for it. The binary stops being resident after a
**firmware flash** and after an **app DB flush** by the phone (`AppDB Flush initiated`), which the
phone runs when the firmware changes. App metadata survives, so the launcher still lists the face.
The log reads `Sent request for app with uuid ...`, `Put bytes failure`, `App Fetch:
prv_app_fetch_failure: 6`.

**So after every flash, launch the watchface once with the phone connected.** NORMAL is the verified
path. Grep before assuming a crash: a real crash logs `Watchface crashed (id=...)` and the fault
handler logs `PC:` and `LR:`. If those are absent and `app_fetch` errors are present, no code is at
fault.

## The launch gap

The sender injects a BG message with almost no latency. If the watchface opens its inbox before
`window_load` creates its layers, a message in that gap hits an unguarded
`text_layer_set_text(NULL, ...)`, a `PBL_ASSERTN` hard fault and the failure screen. It showed up
only in DUAL, because NORMAL has no sender. The fix lives in the watchface: guard every layer access
(bg, ago, iob, time and date). The window is microseconds wide, so it is a per-launch lottery, not a
steady crash. Two fragile spots deserve a comment in the watchface and must not be "fixed":
`prv_ack_and_resend_cb` and `prv_push_bg_cb` share `s_frame` (safe because
`comm_session_receive_router_write` copies synchronously), and `window_unload` leaves the layer
pointers non-NULL.

## The v34/v35 launch crash (unresolved, dormant)

After two flashes the real watchface showed the failure screen on launch, while the on-watch app
read BG and IOB correctly. It never reproduced on later builds. The most likely cause is the app
fetch failure above, since it appeared right after flashes and went away once the binary was
resident. The evidence is gone (the logs rotated out and their dictionaries differ). If it
returns, catch it with the fault log (`PC:`/`LR:`), reproduced in DUAL and dumped with
`dump_flash_logs.py`. Ruled out, so do not repeat them:

- **A stale `.pbw`.** Compare the artifact's time with the *source's* time, not with the commit.
- **A malformed injected dictionary.** `dict_serialize_tuplets_to_buffer`'s size argument is
  capacity in and bytes written out, so the declared length always matches the content. The header
  length and the delivered byte count come from one variable. `s_frame` (214 B) holds the worst
  case (145 B), and an overflow would log `wf dict fail`. The inbox is 2048 B.
- **Memory.** flint shows 56 100 B free heap against a 9 436 B footprint.
- **The graph and trend code.** `trend_slope`, the graph layer update and the parse bounds all
  guard their edge cases.
- **The emulator run clears less than it looks.** Under `TEST_MODE`, `load_state()` is compiled out
  and `new_data_callback` never runs, so the emulator covers rendering and neither launch-time
  function.
