# MiniMed app and settings

The **MiniMed** launcher app is the control panel of the fork. The Bluetooth work runs in the
firmware whether the app is open or not. The app only shows state and changes settings.

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))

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
| `pebble/apps/system/minimed_sake_app.c` | The app |
| `pebble/popups/minimed_sake_ui.c` | The log, the mode flag, the seam to the Bluetooth layer |
| `pebble/services/minimed/minimed_settings.c` | Settings and their persistence |
