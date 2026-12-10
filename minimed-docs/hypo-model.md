# Hypo model (treat or wait)

The hypo model looks at a glucose that falls towards a low and scores whether the wearer should
treat it now or can wait. The watchface shows the result. Above a threshold, the watch also raises
an alert.

- Build flag: `CONFIG_MINIMED_HYPO` (default on)
- Depends on: `CONFIG_MINIMED_PREDICTOR`, because the model reads the forecast's 4-hour window
- Runtime switches, in the **Hypo model** menu of the MiniMed app: the model on or off, the alert
  on or off, the alert in Quiet Time on or off, and the treat score threshold

## How it works

The model runs on the forecast's 4-hour window of glucose and insulin. It produces a score in
percent. When the score reaches the treat threshold, the watchface shows the TREAT band, and the
watch pops up a notification.

- The default threshold is 32%, the validated cut-off of the model. The menu accepts any whole
  percent from 0 to 100. A value of 0 treats on every score.
- A low is a glucose below 70 mg/dL (3.9 mmol/L).
- The alert can ring through Quiet Time. It is on by default, because a predicted low should wake
  the wearer like a real pump alarm.
- The model runs only when the glucose falls fast enough to matter.

## Limits

- The model is a supplementary display. The pump and the sensor stay the authoritative devices.
- The model has no knowledge of exercise, alcohol or a meal the pump did not log.

## Cost

The weights are in `core/minimed_hypo_model.h`. See the [cost table](README.md#flash-and-ram-cost)
for the measured size.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/minimed_hypo_check.c` | Runs the model, sends the result, raises the alert |
| `pebble/services/minimed/core/minimed_hypo.c` | The model |
| `pebble/services/minimed/core/minimed_hypo_model.h` | The weights |
