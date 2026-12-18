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
| `daily.json` | the regular round | Home: the **dash**. Swipe: **economy** (this km, last km, fuel flow, fuel level); the **CVT** (gear and step, ratio, converter, CVT fluid); **temperatures** (coolant, CVT fluid, outside, battery); the **trip** (odometer, oil change due, torque); attitude; G-meter; diagnostics. By themselves: the CVT screen in the **manual gate** (held 300 ms; stays while M is used, back 3 s after) or with the CVT fluid at 115 °C; the attitude indicator on a **steep road** (12 % either way, held 3 s, at most 15 s); the cylinders' **roughness on a misfire** (any cylinder at 10 for 0.5 s - this engine reads 0; not in the swipe order); in **R** (held 300 ms, so passing through R on the gate never flashes it) the car with its path, back 5 s after or at once in P or above 10 km/h; in **P** or with a door, boot or bonnet open (`match: "any"`, `max_s: 8`) the car from above, back 2 s after. The cards: the lamps, **ICE RISK** at 3 °C outside (once), **CVT HOT** at 115 °C, knock at -2.5°, the watchdog's coolant and CVT fluid. No network block. |
| `race.json` | the race round | Home: the **RPM tach** (to 7000, amber at 6200, OVER-REV at 6500). Swipe: the race dash (speed, gear, shift light 5000-6200); **power** (torque, power, throttle, knock); **temperatures** (coolant, CVT fluid, IAT, battery); the cylinders' **roughness**; the **CVT**; coolant; G-meter; timers; attitude; diagnostics. By themselves: the G-meter on **sharp G** (braking -0.7 g, accelerating 0.5 g, cornering 0.7 g either way, held 200 ms, back 4 s after), the timers at a **launch** (standing at 2500 rpm), the attitude indicator on a **steep road** (12 %, held 3 s), coolant when **hot** (105 °C), the CVT screen when its **fluid is hot** (115 °C held 2 s), the roughness on a **misfire**. The lamps (SHIFT, OVER-REV, CVT HOT, knock, ENGINE HOT) and the watchdog (RPM, coolant, CVT fluid) on the strip, never a card: the regular round has the cards. Its AP is named `Telemetry-Gauge-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above: LVGL heap ~47.6 and ~45.8 KB of 56 KB.
