# 30-minute glucose forecast

The forecast predicts the sensor glucose 30 minutes ahead and sends the result to the watchface,
which draws it on the graph.

- Build flag: `CONFIG_MINIMED_PREDICTOR` (default on, off in the Pebble 2 Duo build)
- Depends on: `CONFIG_MINIMED_SAKE`
- Runtime switch: **Predictor** in the MiniMed app. A switched-off forecast skips the calculation.

## How it works

A small neural network (20 input terms, 32 int8 hidden units, about 1.5 KB of weights) takes the
recent glucose readings, the insulin the pump delivered and the meals it logged. The network was
trained in the `sugar_predictor` project. The code is plain C in `core/minimed_predict.c`, with the
weights in `core/minimed_predict_model.h`.

The forecast needs a window of history. The backfill after a connect fills it. Until the backfill
gives enough history, the forecast stays off. When the pump link goes down, the forecast stops
until the next backfill.

## Accuracy score

The watch scores each forecast when it comes due, 30 minutes after it was made. It keeps a running
root mean square error (RMSE) of the forecast, and the RMSE of a "carry the last value forward"
baseline. The forecast is useful when its RMSE is lower than the baseline.

The score survives reboots, in a small file on flash. The **Predictor** menu of the MiniMed app
resets it. The same menu shows the score line.

## Limits

- The forecast is a supplementary display. It does not know about exercise, illness or a meal
  that the pump did not log.
- The first score appears 30 minutes after the first forecast.

## Cost

See the [cost table](README.md#flash-and-ram-cost). The hypo model reads the window of this
feature, so [`CONFIG_MINIMED_HYPO`](hypo-model.md) depends on it.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/minimed_forecast.c` | Feeds the model, keeps the score, sends the result |
| `pebble/services/minimed/core/minimed_predict.c` | The model |
| `pebble/services/minimed/core/minimed_predict_model.h` | The weights |
