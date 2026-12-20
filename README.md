<p align="center">
  <img src="docs/_static/images/logo.svg" alt="PebbleOS" width="320">
</p>

<p align="center">
  <a href="https://github.com/coredevices/PebbleOS/actions/workflows/build-firmware.yml?query=branch%3Amain"><img src="https://github.com/coredevices/PebbleOS/actions/workflows/build-firmware.yml/badge.svg?branch=main"></a>
  <a href="https://pebbleos.readthedocs.io/latest"><img src="https://readthedocs.org/projects/pebbleos/badge/?version=latest&style=flat"></a>
  <a href="https://forum.repebble.com/"><img src="https://img.shields.io/discourse/posts?server=https%3A%2F%2Fforum.repebble.com&label=forum"></a>
</p>

## This fork: direct MiniMed pump connection

This fork adds a direct Bluetooth LE link from the watch to a Medtronic MiniMed 780G insulin pump
(no phone bridge required) and forwards live data to a companion watchface over the
[Pebble Glucose Protocol](https://github.com/mortenfyhn/pebble-glucose-protocol). The phone stays
connected at the same time. The link is read-only: the watch never doses, calibrates or changes a
pump setting.

- Live sensor glucose with trend arrow, insulin on board (basal included), reservoir, batteries and
  pump/SmartGuard status, in mmol/L or mg/dL. The graph is filled from the pump's history on
  connect, so it is complete after a reboot or a gap.
- A 30-minute glucose forecast with a running accuracy score that survives reboots, and a hypo
  (treat-or-wait) model that raises an alert before a low.
- A meal detector that pops up "Meal detected?" for a meal nobody has bolused for, and a supply
  inventory (insulin, reservoirs, infusion sets, sensors) that asks where to take stock from.
- Pump alerts mirrored as watch notifications, with separate switches for low and other alerts.
- Reminders for the infusion set age, the sensor expiry and the tank, which the watch estimates
  from the insulin use.
- A Details view in the MiniMed app: time in range, average, coefficient of variation, basal and
  bolus of the last 24 hours, carbohydrates (24 hours and a 7-day average), sensor and pump
  battery, sensor and set age, tank left.
- A history export: the watch reads the pump's event log and hands the records to the watchface,
  which forwards them to a history server.
- Builds for the Pebble 2 Duo (`asterix`), Pebble Time 2 (`obelix`) and Pebble Round 2 (`getafix`).
  The last two have two firmware slots, so every build comes as a slot 0 and a slot 1 file.
- Companion watchface: [palmarci/pebble-glucose-watchface](https://github.com/palmarci/pebble-glucose-watchface)
  ([Pebble Appstore](https://apps.repebble.com/b785c22984c843299e95bba0)). It draws the glucose
  graph with the forecast, meal marks and insulin on board, and forwards the history export. The
  original watchface is [mortenfyhn/pebble-glucose-watchface](https://github.com/mortenfyhn/pebble-glucose-watchface).

New here? The [quick start](minimed-docs/quick-start.md) takes a watch from the firmware flash to
glucose on the watchface.

Each feature has a page in [`minimed-docs/`](minimed-docs/README.md), with its build flag, its
runtime switch and its flash and RAM cost:
[pump link](minimed-docs/pump-link.md),
[live data](minimed-docs/live-data.md),
[forecast](minimed-docs/forecast.md),
[hypo model](minimed-docs/hypo-model.md),
[meal detector](minimed-docs/meal-detector.md),
[pump alerts](minimed-docs/pump-alerts.md),
[reminders](minimed-docs/reminders.md),
[statistics](minimed-docs/stats.md),
[history export](minimed-docs/history-export.md),
[inventory](minimed-docs/inventory.md),
[MiniMed app](minimed-docs/minimed-app.md),
[Pebble 2 Duo build](minimed-docs/asterix-build.md) and
[emulator](minimed-docs/emulator.md).
The [index](minimed-docs/README.md#build-flags) lists every build flag.

Start with `AGENTS.md` (the fork handbook: build, flash, emulator and conventions), then the fork
notes under `.agents/`: `PROGRESS.md` (state, code map, open work), `TESTING.md` (build recipe,
flash, hardware checks), `CONNECTIVITY.md`, `WATCHFACE.md`, `BATTERY.md` and `VERSIONS.md`
(branches, tags, timeline).

- 🐛 [This fork's issue tracker](https://github.com/OpenMinimed/PebbleOS/issues)

## Resources

Here's a quick summary of resources to help you find your way around:

### Getting Started

- 📖 [Documentation](https://pebbleos.readthedocs.io/latest)
- 🚀 [Quickstart](https://pebbleos.readthedocs.io/latest/getting_started/index.html)

### Code and Development

- ⌚ [Source Code Repository](https://github.com/coredevices/PebbleOS)
- 🐛 [Issue Tracker](https://github.com/coredevices/PebbleOS/issues)
- 🤝 [Contribution Guide](CONTRIBUTING.md)

### Community and Support

- 💬 [Discord](https://discordapp.com/invite/aRUAYFN)
- 👥 [Discussions](https://github.com/coredevices/PebbleOS/discussions)
