# MiniMed app and settings

The **MiniMed** launcher app is the control panel of the fork. The Bluetooth work runs in the
firmware whether the app is open or not. The app only shows state and changes settings.

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))

## Home screen

With `CONFIG_MINIMED_SMILEY` the app has a home screen, an overview of the numbers that matter.
How the app opens depends on how it was started:

- **From Quick Launch:** the home screen opens first. The Down button opens the menu below, and
  Back in the menu returns to the home screen. Back on the home screen leaves the app.
- **From the launcher:** the menu opens first, with **Overview** as its first row. Overview opens
  the home screen, and Back returns to the menu.

- **Top:** the [face](smiley.md) of the last 24 hours, and beside it the time in range, the
  coefficient of variation and the mean glucose of the same 24 hours. Before there is a reading,
  it says "No data yet".
- **Bottom:** two gauges that show how much is used up, to the percent. Each row shows the name,
  the time left in the middle and the percent.

| Gauge | 100 % is | Unknown until |
|---|---|---|
| Sensor | The end of the sensor session. The pump reports the length of the session. | The pump has reported the session start |
| Tank | A reservoir with 300 units, empty. The pump reports the level and not the size of the reservoir, so a 180-unit reservoir starts at 60 %. The time in the middle is the [estimate of the stats view](stats.md). | The pump has reported the reservoir level |

A gauge with no value shows a dash and an empty bar. The fill of each gauge changes colour with
its percent, one step per percent: green up to 50 %, then through lime to yellow at 80 %, and
through orange to red at 100 %. The watch shows 64 colours, so the colour moves in fewer steps
than the number does.

Without `CONFIG_MINIMED_SMILEY` (the asterix build) the app opens on the menu, and there is no
Overview row.

## Menu

The rows run from the most used to the rarest, with the risky one last.

| Row | What it does |
|---|---|
| Overview | Opens the home screen. Only when the app was started from the launcher, and only with `CONFIG_MINIMED_SMILEY`. |
| Details | Opens the [details view](stats.md). Its first row, **Last 7 days**, lists the seven days before today, one row each: a small [face](smiley.md), the time in range, the coefficient of variation and the mean. |
| Supplies | Opens the [supply inventory](inventory.md). Present only with `CONFIG_MINIMED_INVENTORY`. |
| Sensor debug | Opens the [sensor debug view](sensor-debug.md): the raw sensor state, flags and records, page by page. Present only with `CONFIG_MINIMED_DEBUG`. It sits above **Log**. |
| Pump alerts | Opens the [alert switches](pump-alerts.md) |
| Low prediction | Opens the [hypo model](hypo-model.md) switches and the treat threshold. Present only with `CONFIG_MINIMED_HYPO`. |
| Meal detector | Opens the [meal detector](meal-detector.md) switches and the alert level. Present only with `CONFIG_MINIMED_MEAL`. |
| Reminders | Opens the switches of the three [reminders](reminders.md): **Set**, **Sensor** and **Tank**. The subtitle lists the ones that are on. |
| Forecast | Opens the [forecast](forecast.md) switch and the score reset. Present only with `CONFIG_MINIMED_PREDICTOR`. |
| Glucose unit | Toggles mmol/L and mg/dL for every glucose number the watch writes as text |
| Pump link | Switches the pump link off (`Off (phone only)`, the Normal mode) or on (the Dual mode), see [pump-link.md](pump-link.md). The subtitle shows the state: not paired, searching or connected. |
| Log | Shows the last lines of the connection log |
| Forget pump | Forgets the paired pump, see [pump-link.md](pump-link.md) |

## Settings storage

The settings persist in one small settings file (`/minimedsake`), shared with the pump pairing
state, so a reboot or reflash keeps them. The values are cached in RAM. The Bluetooth task never
touches the flash on the hot path. A setting is written to flash only when its value changes.

Features can be switched off at run time with the **feature mask**. The mask stores the features
that are switched off, so a feature added later defaults to on. A feature that is switched off
skips its calculation, not only its output, where that is possible.

## On-watch log

The **Log** row shows the last connection events, for example a handshake stage, a disconnect
reason or a pairing change. Important lines also go to the durable flash log, which a phone can
read with the Developer Connection. Lines that repeat on every poll never go to the flash log.

## Code

| Path | Role |
|---|---|
| `pebble/apps/system/minimed_sake_app.c` | The app and its menu |
| `pebble/apps/system/minimed_home_ui.c` | The home screen |
| `pebble/services/minimed/core/minimed_gauge.c` | The percent used and the gauge colour |
| `pebble/popups/minimed_sake_ui.c` | The log, the mode flag, the seam to the Bluetooth layer |
| `pebble/services/minimed/minimed_settings.c` | Settings and their persistence |
