# Statistics view

The **Details** view of the MiniMed app shows rolling 24-hour numbers computed on the watch.

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))

## What it shows

| Row | Meaning |
|---|---|
| Last 7 days | The seven days before today, one row each: a small [face](smiley.md), the time in range, the coefficient of variation and the mean. Select opens it. |
| Last server sync | State of the [history export](history-export.md) |
| Tank left | Insulin left in the reservoir, and the estimated time to empty |
| Sensor left | Time until the sensor expires |
| Set running | Age of the infusion set |
| Time in range | Percent in, under and over the range. The range is 3.9 to 10.0 mmol/L (70 to 180 mg/dL). |
| Average, CV | Mean glucose and the coefficient of variation |
| Sensor battery, Pump battery | |
| Basal 24h, Bolus 24h | Insulin of the last 24 hours |
| Carbs last 24h | Carbohydrates the pump logged in the last 24 hours |
| Carbs average per day | Average over up to 7 days |
| Pump info | Opens the pump's [identity](#pump-info) |
| Commit | The firmware build |

A value prefixed with `~` is approximate, because the data does not cover the whole window.

## Pump info

The **Pump info** row, above the last one, opens a list of what the pump says about itself in its
Device Information service. The watch reads it once after each boot, about 20 seconds after the
pump link comes up, so the rows show a dash until then.

| Row | Example |
|---|---|
| Model | MMT-1885 |
| Serial | NG3671504H |
| Hardware | A2.01 |
| Firmware | 8.12.2 |
| System ID | The eight bytes of the standard System ID, as hex |

A value the pump gives empty shows as `none`. The pump's software revision is always empty on the
780G, so it is not listed.

## How it works

The statistics are a pure calculation in `core/minimed_stats.c`. Glucose goes into 5-minute slots
(one byte each, 40 to 294 mg/dL). Insulin and carbohydrates go into 15-minute slots. A second ring
of hourly carbohydrate slots covers the 7 days of the average.

The hourly carbohydrate ring survives a reboot in a small file of its own. Without it, the
multi-day average would restart from the single day the first backfill reads.

## Cost

The statistics hold about 1.2 KiB of RAM (one `MinimedStats` structure). The pump info adds 69 B. See the [cost table](README.md#flash-and-ram-cost) for
the code size.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_stats.c` | The calculation |
| `pebble/services/minimed/minimed_carb_store.c` | The persisted carbohydrate ring |
| `pebble/apps/system/minimed_sake_app.c` | The view |
