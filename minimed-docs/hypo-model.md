# Hypo model (treat or wait)

The hypo model looks at a glucose that falls towards a low and scores whether the wearer should
treat it now or can wait. The watchface shows the result. Above a threshold, the watch also raises
an alert.

- Build flag: `CONFIG_MINIMED_HYPO` (default on)
- Depends on: `CONFIG_MINIMED_PREDICTOR`, because the model reads the forecast's 4-hour window
- Runtime switches, in the **Low prediction** menu of the MiniMed app: the model on or off, the alert
  on or off, the alert in Quiet Time on or off, and the treat score threshold

## How it works

The model runs on the forecast's 4-hour window of glucose and insulin. It produces a score in
percent. When the score reaches the treat threshold, the watchface shows the TREAT band, and the
watch pops up a notification.

- The default threshold is 32%, the validated cut-off of the model. The menu row opens a list of
  four levels to pick from: 50, 40, 32 and 20%. A lower level catches more lows and alerts more
  often without need.
- A low is a glucose below 70 mg/dL (3.9 mmol/L).
- The alert can ring through Quiet Time. It is on by default, because a predicted low should wake
  the wearer like a real pump alarm.
- The model runs when the glucose is at or below 108 mg/dL (6.0 mmol/L) and lower than 15 minutes
  ago. It also runs earlier, when a very fast fall would reach 70 mg/dL within 30 minutes.

## Accuracy

The model estimates the chance that the glucose goes below 70 mg/dL in the next hour if nothing
is eaten. On held-out subjects of the public data (52 813 episodes without treatment, 37.8% of
them went low) the area under the ROC curve (AUROC) is 0.82 (95% interval 0.81 to 0.83). The
chance is calibrated to within 1%. For a fall to below 54 mg/dL the AUROC is 0.86. A trend rule
scores 0.77 and a plain persistence rule 0.70 on the same episodes.

On the wearer's own episodes the sample is small, and the AUROC is about 0.72. A model with three
parameters does as well there. The figures come from the `sugar_predictor` project.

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
