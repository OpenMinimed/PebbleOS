# Supply inventory

The inventory keeps the stock of the diabetes supplies at home, per place. When the pump shows a
new reservoir or a new sensor, the watch asks where to take the supplies from, and it warns when
the stock runs low.

- Build flag: `CONFIG_MINIMED_INVENTORY` (default on, off in the Pebble 2 Duo build)
- Depends on: `CONFIG_MINIMED_SAKE`
- Menu: **Inventory** in the MiniMed app

## What it keeps

Four supplies, counted as pieces:

| Supply | Used by |
|---|---|
| Insulin | A new reservoir uses 1 |
| Reservoirs | A new reservoir uses 1 |
| Infusion sets | A new reservoir uses 1, because the set is changed with the reservoir |
| Sensors | A new sensor uses 1 |

A piece is whatever the wearer decides: a vial or a pen counts as 1 insulin. The watch does not
convert units. A wearer with a large vial that lasts for several reservoirs sets the count to match.

The places are fixed, because the watch has no keyboard: **Home**, **Partner** and **Stash**. Each
one is switched on or off in the menu. A place that is off keeps its counts, but takes no part in
the totals or the questions. Without a place that is on, the feature stays quiet.

## How it works

### Setting up

After a pharmacy visit, open **Inventory**, open a place, switch it on, and set the count of each
supply. The **Total stock** row shows the sum over the places that are on.

### A change is seen

| Change | How the watch sees it |
|---|---|
| New reservoir (and infusion set) | The reservoir level rises by more than 10 units. The same signal drives the [infusion set reminder](reminders.md). |
| New sensor | The pump reports a sensor session that starts later than the one seen before. |

The pump does not announce a reservoir change, so the watch infers it from the level. The first
reading after a boot only sets the baseline. A reservoir change while the watch had no link to the
pump, and no reading before it, is therefore not seen. A new sensor is seen at the next read,
because the last session start is stored.

### The question

The watch vibrates and shows a window over the watchface: `New reservoir` or `New sensor`.

| Row | What it does |
|---|---|
| A place (or `Take from Home` when one place is on) | Takes the supplies off that place. The place that fits best is selected: the last one used, if it holds everything. |
| Not now | Closes the window. The use stays pending, and the **Inventory** menu shows `Book pending`. |
| Skip | Drops this use and logs nothing. |

The Back button acts as **Not now**. Pending uses add up: if two reservoirs pass before the wearer
answers, the next booking takes two of each supply. A count never goes below zero.

### Low stock

After a booking, a notification `Low stock` lists the supplies whose total fell to the level below.

| Supply | Warns at or below |
|---|---|
| Insulin | 1 |
| Reservoirs | 3 |
| Infusion sets | 3 |
| Sensors | 1 |

## Storage

The stock is 34 bytes in the settings file `/minimedinv`, together with the last sensor session
start. It is written a moment after each change.

## Limits

- Nothing is booked without an answer. A forgotten prompt only stays pending.
- The counts are the wearer's own entries. The watch cannot see what is in the drawer.
- There is no sync with the phone or any other watch.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_inventory.c` | The stock, the suggestion and the low levels. Pure C, host tested. |
| `pebble/services/minimed/minimed_inventory_service.c` | The stock in RAM and on flash, and the events |
| `pebble/popups/minimed_inventory_popup.c` | The question window |
| `pebble/apps/system/minimed_inventory_ui.c` | The menus of the app |
