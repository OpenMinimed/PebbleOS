# Sensor debug view

The **Sensor debug** row of the MiniMed app shows what the pump says about its sensor, with the
raw bytes and flags behind the one label the watchface shows. It is there to find out why the
sensor does what it does, "Sensor updating" above all.

- Build flag: `CONFIG_MINIMED_DEBUG` (default on, off in the asterix build)
- Cost: about 0.9 KB of RAM (872 B of state), 4 KB of flash. The app takes about 2 KB of its own
  heap while it runs.

The pump gives no reason for "Sensor updating". The Medtronic pages only say that the sensor
signals are outside the expected range, or that the system is checking that the sensor is
reliable. This view collects every signal the pump does send, so that the cause can be read from
the pattern. Nothing here is confirmed as a cause.

## Pages

Select **Sensor debug** in the menu, then a page. A page refreshes every two seconds. Times are
ages, such as `45s`, `12m`, `1h05m` and `2d03h`.

| Page | What it shows |
|---|---|
| State | The Sensor Message State, with its name and how long it has had that value. The Sensor Connectivity State as four letters: `O` on, `P` paired, `L` signal lost, `D` detached. Therapy, operational state, the SmartGuard state and its readiness, the temp target, the label the watchface gets, whether the pump has no glucose, and the age of the read. |
| CGM record | The newest CGM Measurement record as the pump sent it, in hex, and decoded: flags, glucose, time offset, the three status octets with bit names, the trend and the quality. How many new records, how many re-reads and how many came without a glucose value, and the run of such records now. The last real value and its age. |
| SG history | The newest SG Measurement records of the pump's event log, with the raw SG code (`0301` starting, `0303` updating, `0308` above, `030d` below), the ISIG and the V counter. |
| Pushes | The newest IDD Status Changed pushes, with the names of the bits: `ther`, `oper`, `annun`, `hist`, `algo`, `iob`, `cgm`, `eol`, `smsg` (sensor status message), `sconn` (sensor connectivity), `schg` (sensor changed), `warm`, `cali`, `early`. A bit without a name shows as its number. |
| Alarms | The newest pump alerts, with the type, the name, the status and the aux data as sent. For "Sensor updating" the pump's wait estimate. |
| Timeline | The changes in order, newest first: a new Sensor Message State or Connectivity State, the pump having no glucose or having it again, a run of records without a value starting or ending, and each alarm. |
| Session | When the sensor started and when it ends, and the transmitter and pump batteries. |
| Extra reads | The bytes of the sensor characteristics that the normal poll does not read. See below. |
| Link | The link and its MTU, the push mode, the number of pushes and the age of the last, the age of the last traffic, the decrypt and GATT error counters, and the kernel heap. |

The last row of the list, **Write to log**, writes every page to the flash log, one line per row,
tagged `minimed: dbg`. Read it with `tools/dump_flash_logs.py` (see `AGENTS.md`). The screen is
small, and a log line can be kept and compared.

The history holds the newest 8 SG records, 8 pushes, 6 alarms and 16 timeline entries. It lives in
RAM, so a reboot clears it.

## What to look for in "Sensor updating"

- **State** shows `02 updating` while the pump says "Sensor updating", and how long it has. The
  Connectivity row shows whether the transmitter was out of range (`L`) at the time.
- **CGM record** and **SG history** show the records the pump kept sending: a 0 marker in the live
  record, and the `0303` code and the ISIG in the log. If the ISIG is there the sensor kept
  measuring; the pump held the value back.
- **Pushes** shows which bits the pump raised around the change.
- **Alarms** shows the alert and its wait estimate (`up to 30 min` to `up to 3 h`), and whether the
  pump raised it again with a new estimate.
- **Extra reads** shows the Algorithm Data, if the pump gives it.
- **Timeline** puts the above in order.

## Extra reads

The watch reads these characteristics of the pump's CGM service about 30 seconds after the link
comes up, and again whenever the Sensor Message State changes or the pump pushes a sensor status
or sensor change bit. The reads are plain GATT reads. The pump does not say which of them are
encrypted, so the watch tries to decrypt each answer, and shows `d` in front of the bytes when it
worked and `p` when it did not (the bytes are then shown as sent).

| Row | Characteristic |
|---|---|
| CGM status | CGM Status, 0x2AA9 |
| CGM feature | CGM Feature, 0x2AA8 (read once, when the link comes up) |
| Run time | CGM Session Run Time, 0x2AAB |
| 0x0202 exp | Time Of Sensor Expiration, as the pump pushes it |
| 0x0200 | CGM Measurement, Medtronic extension |
| 0x0201 conn | Sensor Connected State |
| 0x0203 cal | Sensor Calibration Time |
| 0x0204 next | Time Of Next Calibration Recommended |
| 0x0205 algo | Algorithm Data |

A row says `not read` before the read, `not on the pump` if the pump has no such characteristic,
and `error 0x....` with the stack status if the read failed.

The Algorithm Data row is also decoded: a flag byte, then the sensor error word and the
change-sensor error word. The names (`artifact`, `invalid`, `range`, `noisy`, `outlier`, `fast`,
`cal-err`, `cal-exp`, `sg-range`, `warm-up`; `noise`, `eis`, `blanking`, `cal-errs`, `quad`,
`cf-var`, `eol`) come from a reading of the Guardian 4 transmitter's messages in the OpenGuardian
project. Whether the 780G fills this characteristic, and whether its layout is the same, is not
known. The raw bytes are always shown beside the names.

## What it does not do

The view only reads. It does not send the pump anything beyond the reads above. In particular it
does not write to the CGM Specific Ops Control Point, so the "Get Sensor Details" command (opcode
0x90) is not used.

## Files

| File | Contents |
|---|---|
| `pebble/services/minimed/core/minimed_debug.c`, `.h` | The state, the histories and the text of every page. Plain C, host-tested |
| `pebble/services/minimed/minimed_session.c` | The hooks that feed it, the extra reads, `minimed_session_get_debug` and `minimed_session_debug_dump` |
| `pebble/apps/system/minimed_sake_app.c` | The Sensor debug window |
| `subsys/bluetooth/minimed_transport_nimble.c` | The UUIDs of the extra characteristics |
