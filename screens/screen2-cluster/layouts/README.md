# Cluster-screen layouts

Two complete layouts for the 480x272 landscape cluster display, each uploaded
from Gauge Studio: **Device -> Layout file -> Upload to the display...**, then
let it restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password).

Both are for this car, the 2010 Legacy BM 2.0 NA with the TR690 CVT, and use
only what its master publishes (config26: broadcast frames checked against the
drives, the ECU's SSM2 and OBD-II values): no boost, oil temperature or oil
pressure (it has none of them), knock from the fine knock correction (0x2002 -
the ECU does not answer the coarse one the knock lamp watched), consumption
from the cluster's own figures over each kilometre (0x1024 this km, 0x1025 the
last), power and converter slip worked out on the master (0x1026, 0x1027).

The five pages about the car's health - the **engine map**, the **battery**,
the **fuel test**, the **inspection check** and the car's **computers** - are in
both, right after the car info on the console (what they show is in the round
board's README). The battery's current, its temperature and the alternator's
mode are SSM2 values the master must ask for (0x271, 0x273, 0x272: on in the
settings from config29); without them the page shows the voltage.

In the owner's car the rectangle runs `race.json` on the centre console, out of
the driver's sight, beside two round displays that are in it and carry every
alert (the table of who does what, and the drives the thresholds come from, are
in `screens/screen1-round/layouts/README.md`). It holds the rest of the
information, and comes up by itself only with car info while the car stands in
P - when it is safe to look at it.

| File | For | What it does |
|---|---|---|
| `race.json` | the console, beside the two round ones | Home: the **track dash** (15-LED shift bar 4200-6200, RPM strip to 7000, speed, RPM, the CVT gear - D with its step, M with its arrows; coolant, CVT fluid, IAT, battery left; knock, torque, throttle and brake right). Swipe: **car info** (consumption this km and last, flow, fuel, odometer, oil change due, outside, trouble codes - also by itself after 1 s in P, the track dash back at once in D, R or M), the **five about the car's health**, **vitals** as bars (coolant, CVT fluid, IAT, battery, fuel, outside), **engine** (knock, timing, learned timing, A/F learning and correction, lambda, load, MAP), **AVCS & fuel** (both intake cams and their valves, injector pulse, purge, rear O2, MAF), **powertrain** (torque made and asked, power, throttle, pedal, turbine speed, converter slip, ratio), **chassis** (the four wheels, lateral and longitudinal G, steering, yaw), the drive's **misfires** by cylinder, **driver inputs** over 30 s, the **CVT**, attitude, G-meter, timers, diagnostics. No card (`"popups": false`) and no watchdog; the lamps light on the strip (ENGINE HOT at 108 °C, CVT HOT at 115, knock after three readings, CHARGING, VOLTAGE HIGH). AP named `Telemetry-Dash-Race`. |
| `daily.json` | a rectangle on its own | The BM's digital dash (coolant, CVT fluid, outside, battery; this km and the last, knock, fuel), the analog dash, **economy & trip**, **engine**, the **CVT**, attitude, G-meter, timers, the **five about the car's health**, diagnostics. By themselves: the CVT screen in the **manual gate** or with its fluid at 110 °C, the engine figures on **knock** (4° for three readings, above 1000 rpm), the drive's **misfires** by cylinder on a single one (not in the swipe order), the **computers** when one goes silent, the attitude on a **10 % road** (held 3 s), the car with its path in **R**, the car from above in **P** or with a door open. Cards: the car's lamps, ICE RISK, CVT HOT, VOLTAGE HIGH, the watchdog's coolant and CVT fluid. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above - on the race layout, that no event of the road or the car moves its
dash or puts up a card - and draws every screen of each while cruising
(`layout_tour_daily`, `layout_tour_race`: `test_host/shots/tour_*.png`). The
LVGL pool is 2 MB in PSRAM: ~93 and ~118 KB used.
