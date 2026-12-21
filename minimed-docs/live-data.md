# Live data and the glucose graph

The watch reads the current pump data and sends it to a companion watchface. The watchface draws
it. The firmware itself shows only a few of these values, in the [MiniMed app](minimed-app.md).

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))
- Runtime setting: **Glucose unit** (mmol/L or mg/dL) in the MiniMed app

## What the watch reads

| Value | Source on the pump | Notes |
|---|---|---|
| Sensor glucose and trend arrow | CGM service, measurement notifications | A new reading arrives about every 5 minutes. |
| Insulin on board (IOB) | Insulin delivery (IDD) service | The total includes the basal part. The watch adds the basal part from the pump history. |
| Reservoir | IDD status | Shown as insulin units left. |
| Sensor battery and pump battery | CGM and IDD status | |
| Pump status | IDD status, therapy and operational state | Reduced to one label, with an optional timer. |
| Sensor session | CGM session start and expiry | Used by the [reminders](reminders.md). |
| Past readings, boluses, basal, meals | IDD history | Used for the backfill. |

A **blank value** means the pump has no valid glucose, for example during sensor warm-up or after a
signal loss. The watch then sends `---` immediately and does not keep the last number with a
growing age.

## The graph and the backfill

The watchface plots a history of glucose. After a boot, or after a gap in the pump link, the watch
reads the missing readings from the pump history (the **backfill**). The graph is therefore
complete again within a short time, without anything stored on the watch.

The pump writes a reading it got late, after the transmitter was out of range, behind newer
records, and times it before the reference time they follow. The backfill reads those too and puts
every sample in time order.

A gap in what the pump log returned can be filled by the pump afterwards: when the transmitter has
been out of range, it hands its stored readings to the pump once the signal is back. For a gap that
is less than three hours old, the watch reads the log again, up to four times, ten minutes apart,
until the gap is gone.

The backfill also feeds the [forecast](forecast.md) and the [statistics](stats.md).

## When the pump has no glucose

While the pump says "Sensor updating" (and in warm-up, calibration and the other states with no
reading) the watch sends `---` instead of a value, and clears the trend arrow. The watchface
hides the glucose, the trend arrow and the IOB once the last reading is stale. The
[sensor debug view](sensor-debug.md) shows the pump's own state for it, with the wait estimate the
pump gives with the alert.

## How the data reaches the watchface

The watch sends the data as local AppMessages. It follows the
[Pebble Glucose Protocol](https://github.com/mortenfyhn/pebble-glucose-protocol):

1. The watchface announces which keys it understands, as a capability announcement.
2. The watch sends only the announced keys. A watchface that is not one of ours gets nothing.
3. Each completed read produces one push. The value is a separate setter, and a commit call sends
   the frame.

The new protocol keys use experimental numbers (1000 and above) outside the reserved ranges.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/minimed_session.c` | The pump session, reads, backfill |
| `pebble/services/minimed/minimed_sake_sender.c` | The watchface sink |
| `pebble/services/minimed/core/minimed_graph.c` | The glucose history and its wire encoding |
| `pebble/services/minimed/core/minimed_history.c` | IDD history records (sensor glucose, meals, reference times) |
| `pebble/services/minimed/core/minimed_iob.c`, `minimed_basal_iob.c` | IOB decoding and the basal part |
| `pebble/services/minimed/core/minimed_status.c` | The status label |
| `pebble/services/minimed/core/pebble_glucose_protocol.h` | The protocol header, a copy of the specification |
