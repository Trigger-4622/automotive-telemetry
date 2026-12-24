# Round-screen layouts

Two complete layouts for the round display, each uploaded to a display from
Gauge Studio: **Device -> Layout file -> Upload to the display...**, then let it
restart. The display keeps its own touch calibration, and every network
setting the file does not mention (the master's channel, its AP password), so
an upload never takes a screen off the master.

Both are for this car, the 2010 Legacy BM 2.0 NA with the TR690 CVT, and use
only what its master publishes (config26: broadcast frames checked against the
drives, the ECU's SSM2 and OBD-II values): no boost, oil temperature or oil
pressure (it has none of them), knock from the fine knock correction (0x2002 -
the ECU does not answer the coarse one the knock lamp watched), consumption
from the cluster's own figures over each kilometre (0x1024 this km, 0x1025 the
last), power and converter slip worked out on the master (0x1026, 0x1027).
The computers' page knows each of them by values only it sends: the engine's
torque, the gearbox's turbine speed, the brakes' wheel speeds, the handbrake,
the dash's fuel flow, the body's belt and lights, the steering sensor (0x3027).
On the three recorded drives (Dec 2 and 4, two key-offs) it names nobody.

## The three in the car

The owner's car has three displays at once. The two round ones are in the
driver's sight and carry every alert; the rectangle sits on the centre console,
out of sight, and holds the rest of the information
(`screens/screen2-cluster/layouts/`). Each comes up by itself only for its own
kind of event:

| What happens | Regular round (`daily.json`) | Race round (`race.json`) | Rectangle (its `race.json`) |
|---|---|---|---|
| always | the dash: speed, gear, RPM, fuel, coolant | the RPM tach | the track dash |
| coolant 103 °C, held 3 s | the big coolant gauge, its card at once | - | its tile red, ENGINE HOT at 108 |
| CVT fluid 110 °C, held 5 s | the CVT screen, its card at once | - | its tile amber, CVT HOT at 115 |
| a misfire, a single one, at once (up for 10 s after the ECU's counter is back at 0; 20 s at most while it goes on) | the drive's misfires, cylinder by cylinder | - | - (its own screen to swipe to) |
| the ECU has pulled 4° of timing for three readings (3.2 s) above 1000 rpm | knock, timing, A/F learning, load | - | the knock lamp |
| fuel at 12 %, held 10 s | fuel and economy, for 10 s | - | - |
| 12.8 V or less above 1500 rpm, held 10 s | the vitals; CHARGING at 20 s | - | - |
| over 15.2 V | VOLTAGE HIGH card | - | its lamp |
| one of the car's computers stops talking while the others go on, some 13 s after its last word | the car's computers, the silent one red, for up to 30 s | - | its lamp (its page to swipe to) |
| R | the car with its path | - | - |
| P, a door open | the car from above, 8 s | - | car info, while in P |
| 0.45 g across or braking, 0.25 s | - | the G-meter | - |
| a launch: the throttle 60 % open under 10 km/h | - | the timers, for the run | - |
| a 10 % slope, held 3 s | - | the attitude indicator | - |
| the manual gate | - | the race dash: gear, arrows, shift light | - |
| 6200 / 6500 rpm | - | SHIFT / OVER-REV under any screen | - |

The thresholds come from the car's own drives (Dec 2 and Dec 4: everyday
driving peaked at 0.44 g across, 0.25 g braking, 0.30 g speeding up and a
9.6 % slope held 3 s; coolant at 96 °C, the fans' point; the charging voltage
14.0-14.5 V, and 12.9-13.4 V for the first minute at idle - the CHARGING lamp
waits for 12.6 V for 20 s). Fine knock is the correction the ECU has learned,
not knock as it happens: on Dec 2 it went on showing -3.0° for 73 s at the
lights, and the one real pull was -5 to -6.75° at 1500 rpm under load. The
master repeats a reading until the next, so a time held counts repeats: 3.2 s
is three readings with the master's settings of 2026-12-23 (one every 1.2 s;
every 4 to 8 s before, when 500 ms was one). Played over the drives
(`master/tools/drive_stats.py --layout`) the rule comes up once on Dec 2, for
that pull, and never on Dec 4; at 500 ms and -3° it came up 7 times. The pedal
reading stops at 44 % with the pedal down, so a launch is the throttle's 60 %
(78 % is wide open).

| File | For | What it does |
|---|---|---|
| `daily.json` | the regular round | Home: the **dash**. Swipe: **coolant** (the big gauge), **vitals** (coolant, CVT fluid, battery, intake air), **fuel** (this km, last km, level, flow), the **CVT** (gear and step, ratio, converter, CVT fluid), **engine** (knock, timing, A/F learning, load), the **trip** (odometer, oil change due, outside, trouble codes), diagnostics; the misfire screen, the car's computers, the reversing path and the car from above come up only by themselves. The only one of the three that pops a card: the car's lamps (check engine, belt, doors, parking brake, low fuel, charging), the watchdog's coolant (103 / 108) and CVT fluid (110 / 120), **ICE RISK** at 3 °C, **VOLTAGE HIGH**. The knock lamp waits for three readings and shows no card. No shift light (the race round's) and no indicator arrows (this car's bus has none). No network block. |
| `race.json` | the race round | Home: the **RPM tach** (to 7000, amber at 6200, OVER-REV at 6500). Swipe: the **G-meter** (rim 0.8 g), the **timers**, the **race dash** (speed, gear with the manual gate's arrows, shift light 4700-6200), **power** (torque, power, throttle, brake), the **four wheels**, attitude, the CVT, diagnostics. By itself only for the road and the driving, as above; a launch's acceleration does not bring up the G-meter over the timers. Only SHIFT and OVER-REV light, under whatever screen is up; no card, no watchdog. Its AP is named `Telemetry-Gauge-Race`. |

The screen harness boots both (`layout_daily`, `layout_race`) and drives every
rule above, the everyday cases that must bring up nothing included, and draws
every screen of each while cruising (`layout_tour_daily`, `layout_tour_race`:
`test_host/shots/tour_*.png`). LVGL heap: ~47.8 and ~39.7 KB of 56 KB.

The trip's OIL DUE reads "--" until the master knows the last oil change: the
master's portal, Car tab, "Oil changed now" (or `oil_at_km` in its settings).
