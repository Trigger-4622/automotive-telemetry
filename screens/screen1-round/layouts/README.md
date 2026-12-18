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

The owner's car has three displays at once. The two round ones are in the
driver's sight and carry every alert; the rectangle sits on the centre console,
out of sight, and holds the rest of the information.

| File | For | What it does |
|---|---|---|
| `daily.json` | the regular round | Home: the **dash**. Swipe: **economy** (this km, last km, fuel flow, fuel level); the **CVT**; **temperatures** (coolant, CVT fluid, outside, battery); the **trip**; attitude; G-meter; diagnostics. It comes up by itself only for **the car's own condition** (the race round has the road and the driving): temperatures with the **coolant at 105 °C** (back at 98), the CVT screen with its **fluid at 115 °C** (held 2 s, back at 105), the cylinders' roughness on a **misfire** (any cylinder at 10 for 0.5 s; not in the swipe order), economy with the **fuel at 10 %** (held 5 s, shown 10 s, once); and in **R** the car with its path, in **P** or with a door, boot or bonnet open the car from above (at most 8 s). The cards: the lamps (low fuel, charging, check engine, belt, doors...), **ICE RISK**, **CVT HOT**, knock, the watchdog's coolant and CVT fluid. No network block. |
| `race.json` | the race round | Home: the **RPM tach** (to 7000, amber at 6200, OVER-REV at 6500). Swipe: the race dash; power; temperatures; the roughness; the CVT; coolant; G-meter; timers; attitude; diagnostics. It comes up by itself only for **the road and the driving** (the regular round has the car's own faults): the G-meter on **sharp G** (braking -0.7 g, accelerating 0.5 g, cornering 0.7 g either way, held 200 ms, back 4 s after), the timers at a **launch** (standing at 2500 rpm), the attitude indicator on a **steep road** (12 %, held 3 s), the CVT screen in the **manual gate**. Lamps and the watchdog on the strip, never a card. AP `Telemetry-Gauge-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above: LVGL heap ~47.6 and ~45.8 KB of 56 KB.
