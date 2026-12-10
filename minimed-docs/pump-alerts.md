# Pump alerts

The watch mirrors the pump's alarms and alerts as native watch notifications. A notification
vibrates the watch and appears in the notification list.

- Build flag: none. It is part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))
- Runtime switches, in the **Pump alerts** menu of the MiniMed app

## How it works

The pump records every alarm and alert as an annunciation in its history. The watch reads new
annunciations when the pump reports a change, and again after a reconnect. For each one it knows the
type, the identifier, the status and whether the pump silenced it. The type names come from a table
in `core/minimed_annunciation.c`.

A notification is raised when an alert becomes active. A silenced alert is skipped. The alert text
shows the alert name, and the latest glucose for the low alerts.

### Categories

| Switch | What it controls | Default |
|---|---|---|
| Low alerts | Predicted low, low and severe low pump alerts | On |
| Other alerts | Every other pump alert (reservoir, battery, sensor, and so on) | Off |
| Hypo model alert | The alert of the [hypo model](hypo-model.md) | On |
| Hypo alert in Quiet Time | Lets the hypo model alert ring through Quiet Time | On |

Quiet Time hides every other notification as usual.

## Limits

- Dismissing a notification on the watch is local. The pump keeps alarming until someone clears
  the alarm on the pump.
- The watch is a mirror. The pump stays the authoritative alarm device.
- At most four alerts queue at once. If more arrive in a burst, the oldest is dropped.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_annunciation.c` | Decodes annunciations, the type names, the low alert test |
| `pebble/popups/minimed_alert_popup.c` | Builds the notification on the kernel task |
| `pebble/services/minimed/minimed_settings.c` | The switches |
