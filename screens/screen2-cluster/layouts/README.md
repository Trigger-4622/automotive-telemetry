# Cluster-screen layouts

Two complete layouts for the 480x272 landscape cluster display, each uploaded
from Gauge Studio: **Device -> Layout file -> Upload to the display...**, then
let it restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password).

Both are for this car, the 2010 Legacy BM 2.0 NA with the TR690 CVT, and use
only what its master publishes (config26: broadcast frames checked against the
drives, the ECU's SSM2 and OBD-II values): no boost or oil temperature tiles
(it has neither), knock from the fine knock correction (0x2002 - the ECU does
not answer the coarse one the knock lamp watched), consumption from the
cluster's own figures over each kilometre (0x1024 this km, 0x1025 the last),
power and converter slip worked out on the master (0x1026, 0x1027).

In the owner's car the rectangle runs `race.json` on the centre console, out of
the driver's sight, beside two round displays that are in it (a regular one
and a race one, which carry every alert). It holds the rest of the
information: nothing comes up by itself and it never puts up a card.

| File | For | What it does |
|---|---|---|
| `daily.json` | a rectangle on its own | Swipe: the BM's digital dash (coolant, CVT fluid, outside, battery left; this km's and the last km's consumption, torque and fuel right; the CVT gear with M and its arrows); the analog dash (battery, CVT fluid, outside, consumption underneath); **economy** (consumption this km and last, flow, fuel, odometer, oil change due, outside, battery); the **CVT**; attitude; G-meter; timers; diagnostics. By themselves: the CVT screen in the **manual gate** or with its fluid at 115 °C, the attitude indicator on a **steep road**, the cylinders' **roughness on a misfire** (bars with knock and lambda; not in the swipe order), the car with its path in **R**, the car from above in **P** or with a door open. Lamps: ICE RISK, CVT HOT, knock. |
| `race.json` | the console, beside the two round ones | Swipe: the track dash (15-LED shift bar 4200-6200, RPM strip to 7000, speed, RPM, the CVT gear with M and its arrows; coolant, CVT fluid, IAT, battery left; knock, torque, throttle and brake bars right); **car info** (consumption this km and last, flow, fuel, odometer, oil change due, outside, battery); **powertrain** (torque made and asked, power, throttle, pedal, MAF, timing, lambda); **chassis** (the four wheel speeds, lateral and longitudinal G, steering, brake); the **roughness** bars with knock and lambda; **driver inputs** (pedal, throttle and brake over 30 s); the **CVT**; attitude; G-meter; timers; diagnostics. No rule and no card (`"popups": false`, no watchdog); the lamps still light on the strip. AP named `Telemetry-Dash-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above - on the race layout, that no event moves the dash or puts a card
over it (the LVGL pool is 2 MB in PSRAM: ~79 and ~88 KB used).
