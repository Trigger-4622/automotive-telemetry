# Cluster-screen layouts

Two complete layouts for the 480x272 landscape cluster display, each uploaded
from Gauge Studio: **Device -> Layout file -> Upload to the display...**, then
let it restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password).

| File | For | What it does |
|---|---|---|
| `daily.json` | every day | The shipped landscape screens to swipe through (dash, cluster, bars, electrical, powertrain, load trend, G-meter, timers, diagnostics). Two rule-only views (`swipe: false`): in **R** (held 300 ms, so shifting P-R-N-D does not flash it) the reversing trajectory view, exiting 5 s after R or at once in P or above 10 km/h; in **P** or whenever a door, boot or bonnet opens (`match: "any"`, `max_s: 8` so idling in Park never traps the screen) the top-down car overview, exiting 2 s after shutting or at once in D/R or above 5 km/h. |
| `race.json` | the track | Watchdog cards suppressed; **RPM over** (6200 / 6500) and **coolant over** (105 / 112 °C) ride on the always-on lamp strip and bring up their gauges (`shift` at >= 6500 rpm, back below 5500 rpm; `coolant` at >= 105 °C with `max_s: 15` cap and <= 98 °C instant exit). Standing launch (< 3 km/h, >= 2500 rpm) brings up the 3-card performance timers; hard braking (<= -0.7 g) brings up the G-meter and returns on throttle (> 0.15 g). AP named `Telemetry-Dash-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`):
LVGL heap ~69.3 and ~50.4 KB of 80 KB, and every rule above driven.
