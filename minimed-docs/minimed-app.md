# MiniMed app and settings

The **MiniMed** launcher app is the control panel of the fork. The Bluetooth work runs in the
firmware whether the app is open or not. The app only shows state and changes settings.

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))

## Home screen

With `CONFIG_MINIMED_SMILEY` the app opens on a home screen. The Down button opens the menu below,
and Back in the menu returns to the home screen. Back on the home screen leaves the app.

- **Top:** the [face](smiley.md) of the last 24 hours, and beside it the time in range, the
  coefficient of variation and the mean glucose of the same 24 hours. Before there is a reading,
  it says "No data yet".
- **Bottom:** two gauges that show how much is used up, to the percent.

| Gauge | 100 % is | Unknown until |
|---|---|---|
| Sensor | The end of the sensor session. The pump reports the length of the session. | The pump has reported the session start |
| Set | Three days after the infusion set was started, the day the [set reminder](reminders.md) starts | The watch has seen a reservoir change (see [reminders.md](reminders.md)) |

A gauge with no value shows a dash and an empty bar. The fill of each gauge changes colour with
its percent, one step per percent: green up to 50 %, then through lime to yellow at 80 %, and
through orange to red at 100 %. The watch shows 64 colours, so the colour moves in fewer steps
than the number does.

Without `CONFIG_MINIMED_SMILEY` (the asterix build) the app opens on the menu.

## Menu

| Row | What it does |
|---|---|
| Stats | Opens the [statistics view](stats.md) |
| Inventory | Opens the [supply inventory](inventory.md). Present only with `CONFIG_MINIMED_INVENTORY`. |
| Mode | Switches between Normal and Dual, see [pump-link.md](pump-link.md). The subtitle shows the link state (not paired, searching, connected). |
| Glucose unit | Toggles mmol/L and mg/dL for every glucose number the watch writes as text |
| Pump alerts | Opens the [alert switches](pump-alerts.md) |
| Set reminder, Sensor alert, Tank alert | Switch each [reminder](reminders.md) on or off |
| Hypo model | Opens the [hypo model](hypo-model.md) switches and the treat threshold. Present only with `CONFIG_MINIMED_HYPO`. |
| Meal detector | Opens the [meal detector](meal-detector.md) switches and the alert level. Present only with `CONFIG_MINIMED_MEAL`. |
| Predictor | Opens the [forecast](forecast.md) switch and the score reset. Present only with `CONFIG_MINIMED_PREDICTOR`. |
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
