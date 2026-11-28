# Round-screen layouts

Two complete layouts for the round display, each uploaded to a display from
Gauge Studio: **Device -> Layout file -> Upload to the display...**, then let it
restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password), so
an upload never takes a screen off the master.

| File | For | What it does |
|---|---|---|
| `daily.json` | every day | The shipped screens to swipe through (dash, tach, coolant, electrical, powertrain, overview, G-meter, timers, diagnostics). The car seen from above comes up only when needed: in **R** (held 300 ms, so passing through R on a P-R-N-D gate never flashes it) the car with its trajectory ladder, back 5 s after R or at once in P or above 10 km/h; in **P** or whenever a door, boot or bonnet opens (`match: "any"`, `max_s: 8` so idling in Park never traps the screen) the car overview, back 2 s after shutting or at once in D/R or above 5 km/h. Neither is in the swipe order. No network block. |
| `race.json` | the track | The watchdog guards only **RPM over** (shift 6200, over-rev 6500) and **coolant over** (105 / 112 °C) and never draws a card over the screen. They show instead on the lamp strip (SHIFT, OVER-REV, ENGINE HOT; the strip stays up) and by bringing their screens up: the big tach at over-rev (`hold_ms: 150`, back below 5500 rpm), the coolant gauge when hot (`hold_ms: 800`, `max_s: 15` so sustained heat returns the dash while ENGINE HOT stays lit, or back at <= 98 °C). A launch (standing, engine >= 2500 rpm) brings the timers (0-100, 80-120, quarter mile; exits in P/R or below 1100 rpm); hard braking (-0.7 g) the G-meter (exits on throttle > 0.15 g). Its AP is named `Telemetry-Gauge-Race`. |

Oil pressure and charging lamps still pop up on the race layout: losing either
on a track ends the engine. The shift points are for a petrol EJ with a 6500
rpm redline - change `RPM` in the watchdog, the lamps `custom_1`/`custom_2`,
the tach's thresholds and the dash's `shift_light` for yours (or in the
studio).

The screen harness boots both (`layout_daily`, `layout_race`):
LVGL heap ~44.1 and ~36.3 KB of 56 KB, and every rule above driven.
