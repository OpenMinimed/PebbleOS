# Pump link (SAKE)

The pump link connects the watch directly to a Medtronic MiniMed 780G pump over Bluetooth LE. It is
the base of every other MiniMed feature: without it the watch has no pump data.

The link only reads. The watch reads glucose, insulin on board, status, alerts and history. It never
sends a therapy command: no bolus, no basal change, no calibration, no setting. Its writes to the pump
are the "report stored records" queries, the requests for insulin on board and therapy state, and the
Reset Status that clears the pump's change flags after the watch has read them. The watch cannot
snooze or confirm a pump alarm.

- Build flag: `CONFIG_MINIMED_SAKE` (off by default, on in every MiniMed build)
- Depends on: the NimBLE Bluetooth stack, two simultaneous connections
- Runtime switch: the **Pump link** row of the MiniMed app

## How it works

The pump treats the watch like the phone app it normally pairs with:

1. The watch advertises the pump service `0xFE82` (first pairing) or `0xFE81` (reconnect) under the
   device name `Mobile PB`.
2. The pump connects and pairs with the legacy pairing method.
3. The watch and the pump run the SAKE handshake. SAKE is the pump's own authenticated key
   exchange. After it, every message is encrypted and counted.
4. The watch then acts as a GATT client on the same connection. It reads the pump's CGM and
   insulin delivery (IDD) services and subscribes to their notifications.

The pump data goes to the watchface as local AppMessages. See [live-data.md](live-data.md).

### Modes

The **Pump link** row of the MiniMed app switches between them: Normal is `Off (phone only)`, Dual is
`On`.

| Mode | What it does |
|---|---|
| Normal | The watch behaves like a normal Pebble. It advertises as a Pebble and connects to the phone only. This is the mode at every boot. |
| Dual | The watch holds the phone link and the pump link at the same time. The pump link is hidden from the rest of the firmware, which sees one connection. |

The watch starts in Normal. `CONFIG_MINIMED_AUTO_DUAL_SECS` (default 300) sets how many seconds
after boot the watch enters Dual by itself, unless the mode was changed by hand. A value of 0 keeps
Normal until the mode is changed by hand.

The delay is a safety net. If a Dual mode build misbehaves, the first minutes after boot leave
time to sideload a different firmware over the phone link. Switching back to Normal restarts the
Bluetooth stack, which returns the watch to a clean phone-only state.

### Pairing and forgetting

For the first pairing, add the device `Mobile PB` in the pump's own pairing menu. After the SAKE
handshake completes, the watch stores the pump as paired and advertises `0xFE81` (reconnect) from
then on.

The watch's paired state and the pump's bond can disagree, and neither corrects the other. If the
pump cannot find the watch, make both sides pair from scratch: choose **Forget pump** in the
MiniMed app (the watch advertises `0xFE82` again), remove `Mobile PB` on the pump, and add it
again.

## Build flag and cost

`CONFIG_MINIMED_SAKE` compiles in everything of the MiniMed fork: the link, the session, the
watchface sender, the app and the popups. Without it the firmware is a stock PebbleOS build.

See the cost table in [README.md](README.md#flash-and-ram-cost).

## Limits

- The link needs a 780G pump with the SAKE service. Other pump models are not supported.
- The pump keeps its own limit of paired devices. Pairing the watch uses one slot.
- The stock Stand-By Mode of PebbleOS stops Bluetooth after 30 minutes without motion, which takes
  down the phone link and the pump link until the next movement. Stand-By Mode is on by default, in
  MiniMed builds too. Switch it off in Settings -> System to keep the pump link up while the watch
  lies still.

## Code

| Path | Role |
|---|---|
| `subsys/bluetooth/minimed_sake_service.c` | SAKE GATT server, handshake driver, advertising payload |
| `subsys/bluetooth/minimed_transport_nimble.c` | GATT client transport |
| `pebble/services/minimed/core/minimed_sake_*.c` | AES-128, CMAC, SAKE state machine, session cipher |
| `pebble/services/minimed/minimed_session.c` | The pump session |
| `pebble/popups/minimed_sake_ui.c` | Mode flag, on-watch log, seam to the Bluetooth layer |
