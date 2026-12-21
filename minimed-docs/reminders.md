# Reminders: infusion set, sensor and tank

Three reminders warn before something runs out or gets old. Each has its own switch in the
MiniMed app.

- Build flag: none. They are part of `CONFIG_MINIMED_SAKE` (see [pump-link.md](pump-link.md))
- Runtime switches: **Set**, **Sensor** and **Tank**, in the **Reminders** menu of the MiniMed app (all on by default)

## Infusion set reminder

The pump does not report an infusion set change. The watch infers it: a reservoir that grows by
more than 10 units means the wearer changed the reservoir, and the set is changed with it.

- The first reservoir reading only sets a baseline. The reminders start after the next observed
  increase, because the earlier set date is unknown.
- From the third calendar day after the change, the watchface status line shows
  `INF SET N DAYS OLD`, from 07:00 to 09:00 and only when the pump status is otherwise empty.
- A notification fires at 20:00 if the set is still unchanged, and repeats daily.

## Sensor alert

The watch reads the sensor session start and the session length from the pump. Together they give
the expiry time. A new sensor session re-arms the alerts. A session length of more than two weeks
is ignored: the pump reports 45 days while it changes sensors.

| Alert | When |
|---|---|
| 24 hours | 24 hours before expiry |
| 3 hours | 3 hours before expiry |
| Evening | At 20:00 on the day before, when the sensor runs out between 20:00 and 08:00 |

If several alerts are due at once (the watch was off), only the latest one is sent. Nothing is sent
after the expiry, because the pump alarms for itself then.

## Tank alert

The watch estimates how long the reservoir lasts from the insulin use of the last 24 hours. It
walks forward in hour windows and charges each future hour what the same hour used in the last
24 hours, so night hours cost the night rate and meal hours the meal rate. It raises the same
three alerts as the sensor alert, for the estimated empty time.

- The estimate needs at least 50% coverage of the 24-hour window. Without it, no alert is sent.
- The alerts re-arm when the estimate rises above 26 hours, for example after a reservoir change.

## Limits

- A reservoir increase is the only signal for a set change. A set change without a reservoir
  change is not noticed.
- The tank estimate depends on the [statistics](stats.md) of the insulin use.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_set_reminder.c` | Set age state machine |
| `pebble/services/minimed/core/minimed_sensor_reminder.c` | Sensor session state |
| `pebble/services/minimed/core/minimed_expiry_alert.c` | Which alert is due (24 h, 3 h, evening) |
| `pebble/services/minimed/minimed_session.c` | Checks and notifications |
| `pebble/services/minimed/minimed_settings.c` | The switches and the persisted state |
