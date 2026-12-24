# The Home Assistant node

An ESP32 at home, by a window. It hears the car's master over ESP-NOW and
tells Home Assistant everything there is to know about the car - and, once the
car is parked, fetches the drives the master has recorded. Nothing of it is in
the car, and it needs no Wi-Fi out there.

![The dashboard](../../docs/assets/home-assistant.png)

## What Home Assistant gets

- **Every value the car gives**, each as an entity of its own (some 140 on the
  owner's car): engine, gearbox, chassis, body, health. Live while the car is
  in reach; fuel, odometer, doors, codes and the like keep their last value.
- **What the node works out itself:**
  - where the car is, when it left and came back, since when it is parked;
  - every drive: when, how far, how long, moving and standing, litres, average, cost, top speed, hardest braking, starts and corners, warm-up, coasting, lowest voltage, hottest coolant and gearbox, misfires, timing pulled - and a picture of its route and speed;
  - totals (days and months in Home Assistant's own statistics), engine hours, CO2;
  - the car's self-tests in words ("7 of 8 done, open: Catalyst"): what an inspection asks for;
  - the tank: litres left, range, average, this one and the one before, fill-ups;
  - a trip meter with a reset button.
- **Events** to act on: drive finished, filled up, new trouble code (with its name), codes cleared, self-tests all done, check-engine light, misfire, overheating.
- **A dashboard and messages for your phone** to paste in: the node's page hands them out.

## Setting it up

You need any ESP32 board with 4 MB of flash (ESP32, C3 or S3), and in Home
Assistant an MQTT broker: the *Mosquitto broker* add-on, then *Settings >
Devices & services > MQTT*.

1. **Flash it once** over USB: `pio run -d nodes/home-assistant -t upload` (`-e esp32c3` or `-e esp32s3` for those). Later updates go over Wi-Fi, on its page.
2. **Join its Wi-Fi**, "Car home node", with your phone. The page opens by itself (else `192.168.4.1`): choose your home Wi-Fi, type Home Assistant's address and a Home Assistant user, save.
3. **Let it read the car.** On the master's page the Home tab says "A node asks to read this master by radio". Compare the address with the one on the node's page and press **Allow it** (Settings, *The node at home*).
4. **Let the master record drives**: *Car > Drive Logs > Record every drive*. For all of the above it wants among its values: engine speed, road speed, fuel rate (or MAF), coolant, battery voltage, fuel level, turn rate (yaw), both G, gearbox temperature, fine knock correction and the four misfire counters. What is not recorded is left out of the drives.
5. Open its page on the home network, `http://car-home-node.local` (or *Visit* on its device in Home Assistant), and copy the dashboard.

Its own Wi-Fi comes back when you hold the board's BOOT button for 3 seconds.

## The way to the car

- **By a window towards the car.** With a clear view 100 m are within reach; walls and coated glass take most of it. The page shows how loud the car is: above -82 dBm is good, below -90 it comes and goes.
- A board with an **external antenna** hears further. On the master, *Radio transmit power* (13 dBm out of the box, 20 at most) and *ESP-NOW radio rate* 1 Mbps reach further too.
- **One radio, two networks.** If your router's 2.4 GHz network is on the car's channel (1 out of the box), the node is on both at once and everything is live. On another channel it listens to the car and visits Home Assistant for a second or two: every 30 s while the car is on, every 5 minutes when it is parked, at once when something happens. With several access points it prefers one on the car's channel. Its page is reachable for the first three minutes after a start then.

## How a drive comes home

The master already records every drive in its own flash (`master/src/DriveLog.h`).
The node asks for them as the master's web page would - `/api/logs`,
`/api/log?f=00012.tlg` - only over ESP-NOW (`AirPacket.h`, `master/src/AirApi.h`),
15 seconds after the car was switched off. The rows go packed against the one
before, bit for bit what was recorded in about a third of the bytes: a quarter
of an hour is some 250 KB, a few seconds of radio. A piece that is lost is
asked for again; a drive that breaks off goes on where it was the next time.
Then it runs the drive through the same log book it would have kept in the car.

The master only reads out: it works out nothing for the node, the node can
change no setting and ask the car nothing, the Wi-Fi password and the car's
number are left out, and nobody but the one node you allowed gets an answer.
ESP-NOW is not encrypted: what the car broadcasts anybody near can hear, as
with the displays.

The master does not know the time of day. The node works out when a drive was
from the master's own clock, which it hears (`MasterClock.h`); a drive from
before the master's last restart but one has no times.

## Inside

| File | What |
|---|---|
| `HomeNode` | All of the node but the board's part |
| `LogBook` | Drives, times, tank, events: what it works out |
| `Fetcher`, `AirClient`, `MasterApi`, `MasterClock` | The recorded drives, by radio |
| `Entities`, `Catalogue` (generated), `Own`, `Publisher` | What Home Assistant is told, and when |
| `Picture` | A drive's route and speed as SVG |
| `RadioPlan` | When to be on which network |
| `main`, `NodePage`, `Store`, `Settings` | The board: Wi-Fi, broker, page, flash |

Tested without a board (`python scripts/test_all.py nodes`): the logic, and the
whole firmware on a stand-in board with a car, a home network, a broker and a
phone at its page. `python nodes/test_ha/run.py` runs it against a real Home
Assistant, `master/test_host/run.py air_api air_home` against the master's own
code. **Not yet tried on a real board**: the range, the radio's behaviour on
two networks, how long a drive really takes.
