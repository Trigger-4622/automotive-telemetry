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

| File | For | What it does |
|---|---|---|
| `daily.json` | every day | Swipe: the BM's digital dash (coolant, CVT fluid, outside, battery left; this km's and the last km's consumption, torque and fuel right; the CVT gear with M and its arrows); the analog dash (battery, CVT fluid, outside, consumption underneath); **economy** (consumption this km and last, flow, fuel, odometer, oil change due, outside, battery); the **CVT**; attitude; G-meter; timers; diagnostics. By themselves, the same rules as the round daily layout: the CVT screen in the **manual gate** or with its fluid at 115 °C, the attitude indicator on a **steep road**, the cylinders' **roughness on a misfire** (bars with knock and lambda; not in the swipe order), the car with its path in **R**, the car from above in **P** or with a door open. Lamps: ICE RISK, CVT HOT, knock. |
| `race.json` | the track | Swipe: the track dash (15-LED shift bar 4200-6200, RPM strip to 7000, speed, RPM, the CVT gear; coolant, CVT fluid, IAT, battery left; knock, torque, throttle and brake bars right); **powertrain** (torque made and asked, power, throttle, pedal, MAF, timing, lambda); **chassis** (the four wheel speeds, lateral and longitudinal G, steering, brake); the **roughness** bars; **driver inputs** (pedal, throttle and brake over 30 s); the **CVT**; the big tach; coolant; G-meter; timers; attitude; diagnostics. Never a card: the same watchdog, lamps and rules as the round race layout. AP named `Telemetry-Dash-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above (the LVGL pool is 2 MB in PSRAM: ~79 and ~81 KB used).
