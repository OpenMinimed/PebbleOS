# MiniMed fork: feature documentation

This fork adds a direct Bluetooth LE link from a Pebble watch to a Medtronic MiniMed 780G insulin
pump. The watch reads the pump data and forwards it to a companion watchface. The link is
read-only: the watch never doses, calibrates or changes a pump setting. The pump and the sensor
stay the authoritative devices. Everything here is a supplementary display.

Each feature has its own page. A page explains how the feature works, which build flag controls it,
which runtime switch controls it and how much flash and RAM it costs.

Start with the [quick start](quick-start.md) to get a watch running.

## Features

| Feature | Page | Build flag |
|---|---|---|
| Pump link (SAKE), Normal and Dual mode | [pump-link.md](pump-link.md) | `CONFIG_MINIMED_SAKE` |
| Live data, glucose graph, backfill | [live-data.md](live-data.md) | part of `CONFIG_MINIMED_SAKE` |
| 30-minute forecast and accuracy score | [forecast.md](forecast.md) | `CONFIG_MINIMED_PREDICTOR` |
| Hypo model (treat or wait) | [hypo-model.md](hypo-model.md) | `CONFIG_MINIMED_HYPO` |
| Meal detector | [meal-detector.md](meal-detector.md) | `CONFIG_MINIMED_MEAL` |
| Pump alerts as notifications | [pump-alerts.md](pump-alerts.md) | part of `CONFIG_MINIMED_SAKE` |
| Reminders: infusion set, sensor, tank | [reminders.md](reminders.md) | part of `CONFIG_MINIMED_SAKE` |
| Statistics view | [stats.md](stats.md) | part of `CONFIG_MINIMED_SAKE` |
| Smiley of the day and its popup | [smiley.md](smiley.md) | `CONFIG_MINIMED_SMILEY` |
| History export | [history-export.md](history-export.md) | `CONFIG_MINIMED_EXPORT` |
| Supply inventory | [inventory.md](inventory.md) | `CONFIG_MINIMED_INVENTORY` |
| Sensor debug view | [sensor-debug.md](sensor-debug.md) | `CONFIG_MINIMED_DEBUG` |
| MiniMed app and settings | [minimed-app.md](minimed-app.md) | part of `CONFIG_MINIMED_SAKE` |
| Pebble 2 Duo (asterix) build | [asterix-build.md](asterix-build.md) | `CONFIG_MINIMED_STUB_VOICE` |
| Emulator support | [emulator.md](emulator.md) | `CONFIG_BT_HCI_FAKE` |

For the build, flash and test procedure, see `AGENTS.md` and the fork notes in `.agents/`.

## Build flags

| Flag | Default | Depends on | What it does |
|---|---|---|---|
| `CONFIG_MINIMED_SAKE` | off | | The whole MiniMed fork. Without it the build is stock PebbleOS. |
| `CONFIG_MINIMED_AUTO_DUAL_SECS` | 60 | `MINIMED_SAKE` | Seconds after boot until the watch enters Dual mode. 0 keeps Normal. |
| `CONFIG_MINIMED_PREDICTOR` | on | `MINIMED_SAKE` | The 30-minute forecast. |
| `CONFIG_MINIMED_HYPO` | on | `MINIMED_PREDICTOR` | The hypo model. |
| `CONFIG_MINIMED_MEAL` | on | `MINIMED_PREDICTOR` | The meal detector. Its alert is off until switched on in the app. |
| `CONFIG_MINIMED_EXPORT` | on | `MINIMED_SAKE` | The history export. |
| `CONFIG_MINIMED_INVENTORY` | on | `MINIMED_SAKE` | The supply inventory. |
| `CONFIG_MINIMED_SMILEY` | on | `MINIMED_SAKE` | The smiley, its history and popup. |
| `CONFIG_MINIMED_DEBUG` | on | `MINIMED_SAKE` | The sensor debug view and the extra sensor reads behind it. |
| `CONFIG_NIMBLE_HCI_SF32LB_NO_SLEEP` | off | SiFli boards | Experiment: tells the Bluetooth controller not to sleep, to test a stall after its wake-up. Costs battery. |
| `CONFIG_MINIMED_STUB_VOICE` | automatic | `MINIMED_SAKE` | Link stand-ins for voice. On when a MiniMed build removes voice. |

Set extra flags on the command line of the build script:

```sh
./minimed-build.sh -t obelix -DCONFIG_MINIMED_PREDICTOR=n my-build
```

### Defaults of the build script

| Target | Board | Flags |
|---|---|---|
| `obelix` | Pebble Time 2 | `MINIMED_SAKE`, with the other flags at their defaults |
| `getafix` | Pebble Round 2 | `MINIMED_SAKE`, with the other flags at their defaults |
| `asterix` | Pebble 2 Duo | `MINIMED_SAKE`, voice endpoint off, `MINIMED_PREDICTOR` off, `MINIMED_EXPORT` off, `MINIMED_INVENTORY` off, `MINIMED_SMILEY` off, `MINIMED_DEBUG` off, `CONSOLE` off |

## Flash and RAM cost

The numbers come from differential builds of the same source, with only one flag changed. Flash is
the text and data size of the linked firmware (`arm-none-eabi-size`). RAM is the data and BSS size, which is the static
use. The heap and the task stacks are in the BSS of the task they belong to.

### Pebble Time 2 (obelix), release build

| Configuration | Flash | RAM |
|---|---|---|
| Stock PebbleOS | 1.81 MiB | 178.8 KiB |
| `MINIMED_SAKE`, forecast, hypo and export off | +49.0 KiB | +12.9 KiB |
| + `MINIMED_PREDICTOR` | +5.9 KiB | +3.6 KiB |
| + `MINIMED_HYPO` | +6.8 KiB | +0.4 KiB |
| + `MINIMED_EXPORT` | +2.1 KiB | +0.7 KiB |
| + `MINIMED_SMILEY` | +4.2 KiB | +0.4 KiB |

The rows after the first are the added cost on top of the `MINIMED_SAKE` row. The forecast and the
hypo model cost about 12.7 KiB of flash and 4.0 KiB of RAM together.

### Pebble 2 Duo (asterix)

| Configuration | Flash | RAM |
|---|---|---|
| Stock PebbleOS (voice on) | 983.4 KiB | 97.4 KiB |
| `MINIMED_SAKE`, voice endpoint off | 988.1 KiB | 108.6 KiB |

The rows above are from 4.47, with the console on. On 4.48 the same configuration, measured on one
commit:

| Configuration | Flash | RAM | Kernel heap |
|---|---|---|---|
| `MINIMED_SAKE`, voice endpoint off, `CONSOLE` on | 933.9 KiB | 115.5 KiB | 33 024 B |
| the same, `CONSOLE` off (the build script's default) | 903.3 KiB | 108.6 KiB | 40 064 B |

The console costs 30.7 KiB of flash and 6.9 KiB of RAM, and its UART stays powered on a build that is
not a release build. Without it, 88.7 KiB of the 992 KiB flash region are free, and the heap is above
the 35 000 B floor. On 4.47, with the console on, 3.9 KiB of flash remained, so the forecast (5.9 KiB)
did not fit. The history export needs 2.1 KiB, and fits. The voice endpoint and its speex codec cost about 44 KiB
of flash. This is derived: it is the MiniMed cost on obelix minus the measured MiniMed cost on
asterix.

## Features without a build flag

These features are always built with `CONFIG_MINIMED_SAKE`. The size is the code size of the
feature's own functions in the linked obelix firmware, glue code included. It comes from the symbol
table (`arm-none-eabi-nm --size-sort`).

| Feature | Code | Why it has no flag |
|---|---|---|
| [Statistics](stats.md) | 3.6 KiB, and about 1.2 KiB of RAM | The first backfill reads a longer span of pump history to fill the insulin day. The tank alert uses its numbers. |
| [Reminders](reminders.md) | 1.5 KiB | The sensor session start also gives the clock offset of every history record, so that part must stay. |
| [Pump alerts](pump-alerts.md) | 1.5 KiB | The annunciation reader is also the cursor of the history read, which the backfill and the export use. |
| [MiniMed app](minimed-app.md) | 6.3 KiB (object size) | It holds every runtime switch. |

A flag for one of these features would save at most its code size. The statistics are the only one
above 2 KiB. They can be switched off at run time, but a runtime switch skips the calculation and
keeps the code in the flash.

## Run-time switches

The MiniMed app stores two masks in flash. The **alert mask** holds the low alerts, the other
alerts, the hypo model alert, the Quiet Time bypass and the meal alert. The **feature mask** holds
the hypo model, the meal detector, the forecast, and the three reminders. Both are described in [minimed-app.md](minimed-app.md).
