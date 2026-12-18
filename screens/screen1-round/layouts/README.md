# Round-screen layouts

Two complete layouts for the round display, each uploaded to a display from
Gauge Studio: **Device -> Layout file -> Upload to the display...**, then let it
restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password), so
an upload never takes a screen off the master.

Both are for this car, the 2010 Legacy BM 2.0 NA with the TR690 CVT, and use
only what its master publishes (config26: broadcast frames checked against the
drives, the ECU's SSM2 and OBD-II values): no boost or oil temperature tiles
(it has neither), knock from the fine knock correction (0x2002 - the ECU does
not answer the coarse one the knock lamp watched), consumption from the
cluster's own figures over each kilometre (0x1024 this km, 0x1025 the last),
power and converter slip worked out on the master (0x1026, 0x1027).

## The three in the car

The owner's car has three displays at once: this board with `daily.json` (the
**regular** round), a second one with `race.json` (the **race** round), and the
rectangle with its `race.json`. Each has its own job and each event one owner,
so nothing makes all three jump at once:

| Event | Rectangle (race) | Race round | Regular round |
|---|---|---|---|
| always | speed, RPM, shift lights, gear, coolant, CVT fluid, IAT, battery, knock, torque, throttle, brake | the G-meter | economy (this km, last km, fuel, outside) |
| the car's lamps (belt, doors, MIL, charging...) | on its strip | - | strip and card |
| coolant 105 °C | ENGINE HOT lamp | coolant gauge | the watchdog's card |
| CVT fluid 115 °C | CVT HOT lamp | the CVT screen (held 2 s) | CVT HOT card (once) |
| over-rev 6500 rpm | OVER-REV lamp, shift bar | - | - |
| hard braking | - | the G-meter (home) | - |
| a launch (standing, 2500 rpm) | - | the timers | - |
| knock -2.5° | knock lamp | the engine figures (knock, timing, lambda, IAT) | knock lamp |
| a misfire | - | the cylinders' roughness | - |
| M on the gate | M and its arrows on the gear | - | the CVT screen |
| a steep road (12 %, 3 s) | - | - | the attitude indicator |
| R | - | the steering wheel | the car with its path |
| P, a door, boot or bonnet open | - | - | the car from above (8 s) |
| 3 °C outside | - | - | ICE RISK card (once) |

The rectangle's track dash never leaves by itself and no card covers it; the
race round shows no strip and no card; only the regular round speaks up.

| File | For | What it does |
|---|---|---|
| `daily.json` | the regular round | Home: **economy** (this km, last km, fuel level, outside). Swipe: the **trip** (odometer, oil change due, fuel flow); the **CVT** (gear and step, ratio, converter, CVT fluid); attitude; the classic dash; diagnostics. By themselves: the CVT screen in the **manual gate** (held 300 ms; stays while M is used, back 3 s after); the attitude indicator on a **steep road** (12 % either way, held 3 s, at most 15 s); in **R** (held 300 ms, so passing through R on the gate never flashes it) the car with its path, back 5 s after or at once in P or above 10 km/h; in **P** or with a door, boot or bonnet open (`match: "any"`, `max_s: 8`) the car from above, back 2 s after. The only one of the three that pops a card: the lamps (belt, repeating; doors, parking brake, low fuel, check engine, charging...), **ICE RISK** at 3 °C outside (once), **CVT HOT** at 115 °C (once), and the watchdog's coolant (105 / 112) and CVT fluid (110 / 120) with their figures; knock lights its lamp without a card. No network block: the display keeps its own AP name. |
| `race.json` | the race round | Home: the **G-meter** (1 g). Swipe: **power** (torque, power, throttle, brake); **engine** (knock, timing, lambda, IAT); the cylinders' **roughness**; the **CVT**; coolant; timers; diagnostics. By themselves: the timers at a **launch** (standing at 2500 rpm, back 22 s after); the coolant gauge when **hot** (105 °C, `max_s: 15`, back at once at 98); the CVT screen when its **fluid is hot** (115 °C held 2 s, `max_s: 15`, back at 105); the roughness on a **misfire** (any cylinder at 10 for 0.5 s - this engine reads 0); the engine figures on **knock** (-2.5° held 300 ms, `max_s: 10`, back 6 s after); the steering wheel in **R** (not in the swipe order). No lamp strip, no cards, no watchdog (`"warnings": {"enabled": false}`): the rectangle and the regular round carry those. Its AP is named `Telemetry-Gauge-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above, and that the regular round says what the race round only shows:
LVGL heap ~36.4 and ~37.6 KB of 56 KB.
