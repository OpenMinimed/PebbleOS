# Smiley

A face sums up the glucose of a day. The watch keeps the faces of the last seven days.

- Build flag: `CONFIG_MINIMED_SMILEY` (on by default, off in the asterix build)
- Runtime switch: none

## The faces

A face counts the targets met. The targets are the common ones for continuous glucose monitoring.

| Target | Met when |
|---|---|
| Time in range | 70 % or more of the readings are from 3.9 to 10.0 mmol/L (70 to 180 mg/dL) |
| Mean glucose | From 3.9 to 8.6 mmol/L (70 to 154 mg/dL) |
| Coefficient of variation | 36 % or less |

| Face | Meaning |
|---|---|
| Red, crying | No target met |
| Orange, frowning | One target met |
| Yellow, smiling | Two targets met |
| Green, laughing | All three targets met |
| Crown and sunglasses | Every reading in range, with at least 90 % of the readings present |

An empty ring means that there are too few readings.

## Where it shows

- **MiniMed app, home screen:** the face of the last 24 hours, with its time in range, coefficient
  of variation and mean. See [minimed-app.md](minimed-app.md#home-screen).
- **MiniMed app, Stats:** the first row, **Summary**, shows the face of the last 24 hours. Select
  opens the summary view.
- **Summary view:** the face of the last 24 hours, its time in range, coefficient of variation and
  mean, and the faces of the seven calendar days before today. The face of the last 24 hours needs
  one hour of readings. With less than 70 % of them, the title says how much is there.
- **Popup:** when every reading of the last 24 hours is in range, the fifth face fills the screen
  with a double vibration. Any button closes it, and it closes itself after three minutes. The next
  one can come 24 hours later at the earliest, also after a reboot. In Quiet Time it shows without
  vibration and without light.

## How it works

The face of the last 24 hours comes from the [statistics](stats.md). After a reboot the first
connection reads the pump's history for them, which covers more than a day, so the face is there at
once. The days of the history have their own saved counters, because the pump's history read does
not reach a week back. A day needs 70 % of its readings to have a face. The counters mark each
5-minute slot, so a reading that is read again is not counted twice.

The counters are saved every half hour and at the start of a new day. A reboot loses at most the
last half hour, and the next connection reads it again. Without a reboot, a new connection reads
only the last few hours, so a longer gap without a pump link stays a gap until the next reboot.

The popup needs 90 % of the last 24 hours in the watch's memory.

## Cost

About 4.2 KiB of flash and 0.4 KiB of RAM on obelix. The saved file is 2 KiB.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_days.c` | The faces and the day counters |
| `pebble/services/minimed/minimed_days_store.c` | The saved counters |
| `pebble/popups/minimed_smiley.c` | The pixel art and its drawing |
| `pebble/popups/minimed_smiley_popup.c` | The popup |
| `pebble/apps/system/minimed_summary_ui.c` | The summary view |
