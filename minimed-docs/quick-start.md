# Quick start

This guide takes a watch from a stock firmware to glucose on the watchface. It covers the Pebble
Time 2 (`obelix`) and the Pebble Round 2 (`getafix`). The Pebble 2 Duo (`asterix`) differs in
the build, see [asterix-build.md](asterix-build.md).

The link only reads. The watch never doses, calibrates or changes a pump setting. The pump and the
sensor stay the authoritative devices, and this is a supplementary display.

## You need

- A Medtronic MiniMed 780G pump. Other pump models are not supported.
- A supported Pebble watch and the Pebble app on your phone, paired with the watch.
- A MiniMed firmware build for your watch (see [Build](#build)).
- A glucose watchface that speaks the Pebble Glucose Protocol, such as
  [palmarci/pebble-glucose-watchface](https://github.com/palmarci/pebble-glucose-watchface).

## Build

```sh
./minimed-build.sh -t obelix <name>     # Pebble Time 2
./minimed-build.sh -t getafix <name>    # Pebble Round 2
```

Each build writes two files, `..._slot0.pbz` and `..._slot1.pbz`. `AGENTS.md` has the details and
the requirements.

## 1. Flash the firmware

The watch has two firmware slots. The Pebble app only accepts the file for the slot that is not
running, so keep both files on the phone.

1. Copy both `.pbz` files to the phone.
2. In the Pebble app open Settings, then the debug options, then Devices, then your watch, then
   Firmware Update Debug, then Sideload FW.
3. Pick one file. If the app says it did not parse, pick the other slot.
4. Wait for the watch to restart.

The next update goes to the other slot, so it needs the other file.

## 2. Install the watchface

Install the glucose watchface from the Pebble app, and make it the active watchface. Launch it
once with the phone connected. The watch then knows which fields the watchface wants.

## 3. Pair the pump

1. On the pump, open its Bluetooth pairing menu and add a new device.
2. On the watch, open the **MiniMed** app and open **Pump link**. Select it so it reads `On`.
   By default the watch also turns it on by itself a few minutes after boot.
3. Pick `Mobile PB` on the pump and confirm the pairing.

The row subtitle changes from `On, not paired` to `On, searching` and then `On, connected`. After
the first connection the watch reads the pump history, so the graph is filled at once.

If the pump cannot find the watch later, choose **Forget pump** in the app, remove `Mobile PB` on
the pump, and pair again. [pump-link.md](pump-link.md#pairing-and-forgetting) explains why.

## 4. Check it works

- The watchface shows a glucose value and a trend arrow within a few minutes.
- The MiniMed app, opened from Quick Launch, shows the [home screen](minimed-app.md#home-screen):
  the smiley of the last 24 hours, and how much of the sensor and the infusion set is used up.
- **Details** in the app lists the numbers behind them, and **Pump info** at its end shows the
  pump model, serial, hardware and firmware revision. A dash means the watch has not read the value
  yet.

## Settings worth a look

| Row in the app | What it does |
|---|---|
| Glucose unit | mmol/L or mg/dL |
| Pump alerts | Which pump alerts reach the watch as notifications ([pump-alerts.md](pump-alerts.md)) |
| Reminders | Infusion set, sensor and tank reminders ([reminders.md](reminders.md)) |
| Low prediction | The treat-or-wait alert before a low ([hypo-model.md](hypo-model.md)) |
| Meal detector | "Meal detected?" for a meal nobody has bolused ([meal-detector.md](meal-detector.md)) |
| Forecast | The 30-minute forecast and its accuracy score ([forecast.md](forecast.md)) |

[minimed-app.md](minimed-app.md) lists every row.

To open the app straight on the home screen, give it a Quick Launch button in the watch settings.
From the launcher the app opens on the menu instead, with an **Overview** row for the home screen.

## When something is missing

- **No data on the watchface:** open the watchface once with the phone connected, and check that
  **Pump link** reads `On, connected`.
- **`On, searching` for long:** the pump is out of range, or the watch is in Stand-By Mode, which
  stops Bluetooth after 30 minutes without motion. Move the watch.
- **The Log row** in the app shows the last lines of the connection log. For flash logs and
  coredumps, see `AGENTS.md`.
