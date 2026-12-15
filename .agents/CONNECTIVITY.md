# Connectivity: bonds, advertising and the dual link

How the watch is found and who it is bonded to: advertising, bond storage and pruning, and the dual
link that holds the phone and the pump together. Pump protocol facts belong in `../Documentation/`.
Battery effects of the link are in `BATTERY.md`. Procedures to check all of this are in `TESTING.md`.

## The dual link

- NORMAL is phone-only. DUAL holds the phone and the pump at once. `BLE_MAX_CONNECTIONS` is 2
  (`CONFIG_MINIMED_SAKE`; the SiFli boards raise it in their own syscfg). The pump link is
  *swallowed*: the rest of the firmware sees one connection.
- The pump has its own advert job, so the phone connecting does not take the pump off air. Two
  scheduled jobs round-robin once a second, so the pump sees its fast advert about half the time.
  That costs discovery latency, not function.
- The three blockers that had to be cleared: NimBLE refuses connectable advertising when the
  connection pool is full; `s_is_connected` (`gap_le_advert.c`) and `s_is_connected_as_slave`
  (`gap_le_connect.c`) are booleans, not counters, so the first disconnect re-enabled advertising
  while a peer was still connected; and the pump used to repaint the phone's reconnection job,
  which is unscheduled when the phone connects.
- The watchface loopback opens as `TransportDestinationApp`. A `Hybrid` loopback counts as a
  system session, and `comm_session_open` closes an existing system session ("last system session
  wins"), which would tear down the phone's session and with it logs and sideload. The cost: the
  watchface's outbound messages have two candidate sessions, so its ready ping can reach the phone
  instead of the loopback (see `WATCHFACE.md`).
- The SAKE GATT server has no per-connection visibility, and `prv_sake_port_access` has no peer
  guard. Under dual the phone discovers the Medtronic services too, and a write to the SAKE port
  from any connection advances the handshake. Not observed as a problem. It is the known exposure
  of sharing one GATT server between the peers.
- The pump-pairing window: strict LESC stays the default. `minimed_sake_apply_sm_config` flips to
  legacy Just Works only for a user-initiated pump first pair, and flips back when the handshake is
  done, so a phone that pairs is not stored as a non-gateway bond.
- Do not repeat "radio scheduling starves the pump link". It was retracted: the same `0x08`
  supervision timeout reproduced on a single-connection build, and the cause was the FE81/FE82
  bond mismatch.

## Bonds

Rules that keep the pump bond alive. All three changes must stay together: the first two alone leave
the watch unable to pair a phone.

1. The prune collector must skip non-gateway bonds. Every prune path (both boot paths and the phone
   pair and re-pair prune) goes through `prv_collect_other_ble_bondings_itr`, so one guard covers
   them. The pump's bond is non-gateway.
2. `bt_persistent_storage_delete_ble_pairing_by_id` must not erase the shared PRF pairing slot for a
   non-gateway bond. Read `is_gateway` before the delete runs, or the record is already gone.
3. Settings -> Bluetooth offers pairing only when the bonded list is empty, so that list must not
   count the pump.

`bt_persistent_storage_is_ble_ancs_bonding(id)` answers "is this the gateway", as long as it is
called after the iteration, never inside its callback (non-recursive mutex, `PROGRESS.md`). The bond
store (`subsys/bluetooth/store.c`; `nimble_store.c` on 4.47) clears `is_gateway` for any bond formed
while the watch is in pump mode.

**Restored CCCDs.** NimBLE restores stored CCCDs by index with the handle left out of the search key
(`ble_gatts_bonding_restored`). A filter that skips the SAKE Port subscription must therefore check
the handle of the *record it found*, not the key. The pump has to subscribe afresh on every
reconnect, because that subscribe starts the handshake. A filter on the key silently never matches,
and the handshake never starts. `tests/subsys/bluetooth/test_store.c` covers it.

## Advertising

- **The advert bytes are load-bearing.** The pump found the watch for first pairing only with the
  exact payload that had worked since the first build. A cosmetic rename ("Mobile Pebble" for
  "Mobile PB") shipped together with a scan-response fix, and the pump could no longer find the
  watch. Which of the two caused it was never separated. Do not change the advertised name or the
  payload shape in passing, and do not lengthen the name.
- The pump-mode advert must clear the scan response (`ble_gap_adv_rsp_set_data(NULL, 0)`). Left
  alone, the watch answered active scans with Pebble manufacturer data (company `0x0eea`) and its
  serial number while it posed as a Medtronic peripheral.
- To see what the watch really advertises, scan it from a laptop with `bluetoothctl`. It settled in a
  minute what the on-watch log could not.

## FE81 and FE82

The watch advertises FE82 for a first pair and FE81 for a reconnect. The paired flag lives in the
app's own settings file (`minimedsake`), apart from the SM bond. Neither side corrects the other,
and the fix is always to make both do a first pair. `TESTING.md` has the symptoms and the steps. A
smarter fallback (try FE82 when FE81 draws no connection for N seconds) is a possible improvement.

A phone bond can also loop connect and terminate (`0x13`) after an SM change. The repeat-pairing
recovery usually heals it. If not, forget and re-pair the phone in NORMAL.

## Stand-By Mode

Stock "Stand-By Mode" (Settings -> System, the `stationary` service) drops the watch to
`RunLevel_Stationary` after 30 minutes without motion. That stops Bluetooth outright: both links go
down with a clean `reason=0x16`, and they come back on the next shake. Observed 2026-12-15: the
pump connected 6 s after the shake and finished the handshake after 18 s. One stationary episode
that night meant 14 minutes without pump data.

The wearer has Stand-By Mode **on**, by choice. A pump gap while the watch lies still is expected,
not a bug. Notes for anyone changing that:
- It is a plain user setting (`stationary_set_enabled()`). It never engages while charging.
- The countdown is a once-a-minute accelerometer position sample, not a vibration detector. A watch
  on a desk next to someone typing still goes stationary. The shake handler that wakes it is only
  subscribed after it sleeps.
- The middle option is to teach `RunLevel_Stationary` to keep Bluetooth alive, so the display and
  sensors sleep and the pump link survives. That edits the runlevel table, a stock file.

## Lessons from the single-connection era

Before the dual link the phone and the pump took turns, and every flash and every watchface install
cost a pump re-pair. That tax is the reason dual exists. Habits that came out of it and still hold:

- **One change per flash.** A cosmetic advert change bundled with four functional ones cost a flash
  and an evening.
- **Review every change that hardware alone can test**, before flashing. It caught a watch-faulting
  bug twice.
- **Prefer evidence to inference.** A laptop scan and the watchface in the emulator each settled
  in a minute what hours of guessing had not.
- **Compare artifact time to source time, not to the commit time.**
- For anything with the phone, `adb forward tcp:9000 tcp:9000` and `--phone 127.0.0.1` beats an IP
  that changes with the network.
