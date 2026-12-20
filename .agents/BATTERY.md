# Battery drain of the MiniMed firmware

Numbers, method and open experiments for the watch's power use. Pump protocol facts belong in
`../Documentation/`. The big measurements below come from the Pebble 2 Duo in 2026-07 and 2026-08,
on a 4.24-based build with a single connection. Only the last table is newer.

## Findings

- **Our firmware drained about 3.5 to 4 times more than stock.** A controlled night on stock 4.31.1
  (charged to 80 %, phone connected, watchface in front, no pump) drained 0.165 %/h, about 25 days.
  Our firmware drained 0.57 to 0.72 %/h in nearby SoC bands, about 6 to 8 days. The base and the
  hardware are not the cause, because the wearer saw comparable life on earlier stock builds. The
  cost is in the fork's diff.
- **The pump link is not a big factor.** A night in NORMAL with no pump link drained 0.65 %/h, a
  pump-connected night 0.96 %/h and an ordinary pump-connected day 0.63 %/h. That is inside the
  spread of the method.
- **CPU, tasks and flash writes were innocent** on the first hourly-attribution day: about 98 % of
  every hour in stop-mode sleep, tasks at or under 0.1 %, 2 to 9 KB of flash writes an hour. Whatever
  costs the factor does not run code.
- **Both radio states cost the same.** An hour spent mostly advertising at the fast pump interval
  drained 0.80 %/h, the same as fully connected hours (0.62 to 1.06).
- **The pump link runs at 125 ms, slave latency 0, supervision 3000 ms**, and it is never
  renegotiated: the pump refuses `ble_gap_update_params` (HCI `0x3B`) for the mechanism, not the
  value. Stock's phone link is 45 ms at latency 3 (180 ms effective). That is 1.4 times the wake
  rate, which does not explain a factor of 4.
- **The SoC dependence is strong.** One pump-connected window went 0.34 %/h at 93 to 89 %, 0.57 at
  89 to 83 % and 0.64 at 82 to 76 %. Never compare windows from different SoC bands.
- **The UART console is a suspect for the Pebble 2 Duo numbers above.** Those asterix builds were
  not release builds, so the console (shell, UART log backend, 1 Mbaud, receiver on) ran all the
  time. Stock is a release build and has none of it. On 2026-12-19 the wearer reported that
  `-DCONFIG_CONSOLE=n` felt "noticeably better". That is an impression, not a measurement. The
  obelix and getafix builds are release builds and never had the console. The build script now
  turns it off for asterix. A controlled night against the old numbers is still open.

Newest data point, and the first on the Pebble Time 2 in DUAL (build `914ce75`, 2026-12-15,
`hb bat` lines, SoC 48.8 to 45.1 % between 02:30 and 09:30, Stand-By Mode on):

| Heartbeat at | 03:30 | 04:30 | 05:30 | 06:30 | 07:30 | 08:30 | 09:30 |
|---|---|---|---|---|---|---|---|
| Drop over the hour before (%/h) | 0.86 | 1.15 | 0.43 | 0.51 | 0.39 | 0.10 | 0.25 |

Seven hours cost 3.7 %, which is 0.53 %/h or about 8 days. The last four hours ran at 0.31 %/h.
The hour to 05:30 included 14 minutes of Stand-By. Connection time split about 550 s at the short
interval and 3000 s at the middle one every hour. Treat it as one sample.

## How to measure

The watch already records everything needed. No firmware change is required for a battery test.

1. **The `Percent:` line** (`pebble/services/battery/*/battery_state.c`, INFO). Above 10 % SoC it logs only when the integer
   percent changes, so the flash log holds a free discharge curve. The sample period is a minute.
   Anchor a window on step lines, never on wall-clock endpoints: a step to step window has an exact
   change in percent and a time good to one minute.
2. **The hourly `hb` lines** (`subsys/analytics/analytics.c`, INFO). Four to six lines an hour:
   `hb bat soc <x.xx> drop <x.xx>` (SoC and the drop since the last line, in 0.01 % steps),
   `hb cpu` (run and sleep time), `hb ble advs / conns` (seconds advertising and seconds at the
   short, middle and long connection interval, with host and controller CPU), `hb task` (main,
   background, timer and app CPU) and `hb sys` (`stat` stationary seconds, `lowp`, flash written
   and erased, uptime). Read `drop` as an hourly rate. They attribute an hour's drain instead of
   only measuring it. They do not fix the fuel-gauge nonlinearity below.
3. **The full analytics heartbeat** (`include/pbl/analytics/analytics.def`, about 91 metrics, logged to the data logging
   service every hour) is richer, but the records are not decoded. The phone app empties the session
   when it takes them, so a pump-only night can be gone before anyone downloads it. The flash log has
   no such problem.

Retrieval: pull the flash log after the stretch, with the dictionary of the firmware that wrote it
(`../AGENTS.md`, "Logs and coredumps"), then grep `Percent:` or `hb `. Do not try to capture it live.
A flash ends the log generation, so dump before reflashing. The output has no date: walk the file
in order and add a day at each backwards jump in time. Stock builds log through a dictionary we do
not have, so `Percent:` stays hashed, but its arguments are still in hex in order (percent, mV, uA,
mC, charging, plugged).

### How good are the numbers

- The endpoints are accurate. What limits the method is the real variation in what the watch did
  (worn or on a table, backlight, reconnect churn), plus the fuel-gauge model: the SoC model is flat
  over the Li-po plateau, so one percent is not a fixed amount of energy (7.7 mV per percent at
  63 to 54 %, 4.8 mV at 44 to 39 %). The logged current has a 876 uA step and is useless as an
  average.
- Step to step rates spread from 0.38 to 2.07 %/h. With windows of 5 to 10 steps the method cannot
  settle a difference under about 1.5 times. It can say that the pump link is not a factor of 5. It
  cannot say whether it is 30 %.
- Rules: at least 8 hours and 5 steps a window, overnight only, the same SoC band, the SoC range
  written beside every number, and one night counts as one sample.

## Hypotheses, ranked

0. **The stock base: rejected.** See the first finding.
1. **Something in our diff keeps the watch awake (top).** Candidates that fit an always-on cost: the
   UART console running on a non-release asterix build (see the findings), the watch never entering
   stationary or low-power mode (`hb sys stat`, `lowp`), a timer of ours that fires far more often
   than stock's, and the flash writes of our own logging (2688 pump-read lines in a day is not
   free). The `hb task` and `hb sys` lines name the culprit.
2. **The pump link's connection parameters** (125 ms, latency 0). Largely cleared as the main
   cost. Not worth building NOS Observation Mode for battery alone.
3. **Pump-mode advertising during an outage.** It used to hold 100 ms forever while the pump was
   away, against stock's 20 ms for 30 s and then 1022 ms. A conditional cost: nothing on a good night,
   but an all-night drain when the pump is away. Shipped 2026-09-11, **not measured**: the pump's own
   advert job (`prv_pump_advert_rebuild`, `minimed_sake_service.c`) runs 100 ms for 30 s and then
   500 ms forever (`GAPLEAdvertisingInterval_MedtronicSlow`), and re-arms the fast term when the pump
   drops. 500 ms is a judgement, not an optimum: the pump reportedly ignores adverts slower than
   about 150 ms. The roughly 5 times saving is an estimate, not a result.
4. **Vibrations**: fixed. A reconnect's buzz cost more than its handshake.
5. **Not a lever: the 60 s poll.** About 10 GATT PDUs a minute ride connection events that happen
   thousands of times a minute anyway.

## Open experiments, by information per effort

1. **Same firmware on two watches at once**, after one night of the same firmware on both to measure
   how much two batteries differ alone. It removes the SoC band, activity and temperature
   confounds that limit everything above. Then run stock against ours.
2. **A NORMAL night charged to 80 %**, matching the stock night: same band, same anchor, phone
   connected, watchface in front, and read `hb sys stat`. A result near 0.165 %/h would put the
   whole cost in the pump link's radio configuration. A result near 0.7 %/h would put it in
   something of ours that is active even in NORMAL.
3. **Bisect the diff** against what the `hb` lines implicate.
4. **Outage advertising**: a before and after night with the pump away long enough to reach the slow
   term, reading `hb ble advs` and the `Percent:` steps.
5. **NORMAL against DUAL** over matched SoC ranges, if the pump link is still implicated.
6. **Idea:** stop servicing the minute-cadence IOB pushes (`PROGRESS.md`, open work).

Not on the list: a night on stock 4.24 (base exonerated), NOS Observation Mode and
`ble_gap_update_params` (refused by the pump).
