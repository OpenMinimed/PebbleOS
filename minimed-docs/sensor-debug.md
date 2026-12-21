# Sensor debug view

The **Sensor debug** row of the MiniMed app shows what the pump says about its sensor, with the
raw bytes and flags behind the one label the watchface shows. It shows the sensor and the transmitter only, nothing of the pump's own state. It is there to find out why the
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
| Health | A verdict on how the sensor is doing, and what it rests on: how much of its life is used, the raw current (ISIG), its noise, its trend over the last four hours, and the V counter against what the sensor's age usually has. See below. |
| State | The Sensor Message State, with its name and how long it has had that value. The Sensor Connectivity State as four letters: `O` on, `P` paired, `L` signal lost, `D` detached. The calibration readiness, the label the watchface gets, whether the pump has no glucose, and the age of the read. |
| CGM record | The newest CGM Measurement record as the pump sent it, in hex, and decoded: flags, glucose, time offset, the three status octets with bit names, the trend and the quality. How many new records, how many re-reads and how many came without a glucose value, and the run of such records now. The last real value and its age. |
| SG history | The newest eight SG Measurement records of the pump's event log (the watch keeps the newest 48, four hours), with the raw SG code (`0301` starting, `0303` updating, `0308` above, `030d` below), the ISIG and the V counter. |
| Pushes | The newest IDD Status Changed pushes that concern the sensor, with the names of the bits: `cgm`, `eol`, `smsg` (sensor status message), `sconn` (sensor connectivity), `schg` (sensor changed), `warm`, `cali`, `early`. Pushes of the pump's other bits are not kept. |
| Alarms | The newest sensor alerts (sensor, transmitter and calibration alerts, types 0x307 to 0x321 and 0x345 to 0x34c, and 0x365), with the type, the name, the status and the aux data as sent. For "Sensor updating" the pump's wait estimate. Low and high SG alerts and the pump's own are not kept. |
| Timeline | The changes in order, newest first: a new Sensor Message State or Connectivity State, the pump having no glucose or having it again, a run of records without a value starting or ending, and each sensor alert. |
| Session | When the sensor started and when it ends, and the transmitter battery. |
| Extra reads | The bytes of the sensor characteristics that the normal poll does not read. See below. |

The list ends with two rows. **Raw current graph** draws the raw current and the V counter of the
kept samples as two lines, oldest at the left, with the newest value and the range written on each.
**Write to log** writes every page to the flash log, one line per row, tagged `minimed: dbg`, and
then every kept sample, oldest first, tagged `minimed: dbg sample`: its age, its SG code, its raw
current and its V counter. Read it with `tools/dump_flash_logs.py` (see `AGENTS.md`). The screen is
small, and a log line can be kept and compared.

The history holds the newest 8 SG records, 8 pushes, 6 alarms and 16 timeline entries. It lives in
RAM, so a reboot clears it.

## The Health page

The watch keeps the newest 48 samples (four hours), the live ones and what the backfill reads, so
the page works a minute after a boot. It answers three questions.

- **Is the sensor noisy?** The noise is how far a sample sits from the middle of its two
  neighbours (a steady rise or fall of the glucose adds none), typical over the newest two hours,
  as a share of the typical raw current. In 771 two-hour windows of one pump's event log the median
  was 0.5 %, and 1.2 % and 2.0 % were the 95th and 99th percentile. The page says `low` below
  1.2 %, `medium` up to 2.0 % and `high` above.
- **Has it aged?** The V counter moves further from zero over a sensor's life, by about 3 a day
  (from about -46 at the start to about -60 or -80 after a week in that log). The page shows the
  value next to the typical one for the sensor's age, and the verdict says `V high` when it is 20
  further out. `end near` is shown above 95 % of the sensor's life.
- **Is it failing?** The raw current follows the glucose, so a falling current alone says
  nothing. The verdict says `collapsing` when the pump holds the glucose back (a code instead of a
  value, such as "updating") and the newest current is under 60 % of the highest of the twelve
  samples before it. In the one failure of the last days (a sensor that stopped after four days)
  the current jumped by 15 %, the V counter fell by 24 in two hours, and the current then dropped
  from 4055 to 663 in 95 minutes while the pump showed "updating"; the verdict would have said
  `collapsing` 5 minutes after the first held-back sample, 20 minutes before the pump's alert and
  90 minutes before its "Change sensor". The jump and the V counter fall alone were not reliable:
  checked on 19 000 samples, a V counter fall of 8 in 30 minutes, or a 12 % step of the current,
  was followed by a held-back sample or a new sensor within 4 hours in under a third of the cases.
- **How much life is left?** The share of the sensor's life that is used, from the session start
  and end, with the age.

The thresholds come from the event log of one person's pump and are a guide, not a measurement of
the sensor. The raw current is shown as the pump sent it, and as that number divided by 100, the
scale CareLink uses. The meaning of the V counter is not documented by Medtronic. Short-lived
sensors in that log (3 days) showed no V counter rise, a sudden jump of the current, or a stuck V
counter with many `0305` codes, so a verdict of `good` is not a promise.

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
