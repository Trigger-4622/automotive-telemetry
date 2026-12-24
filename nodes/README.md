# Listener nodes

The master broadcasts every value it reads over ESP-NOW, to anyone in range
on its channel (`MasterPacket.h`). The screens are listeners. These boards are
two more, each a plain ESP32 that never joins the car's network:

| Node | What it does | Build |
|---|---|---|
| [`home-assistant/`](home-assistant/README.md) | At home, by a window: the car, its drives and trips, the tank and its trouble codes to Home Assistant | `pio run -d nodes/home-assistant` |
| [`relay-controller/`](relay-controller/) | In the car: relays and PWM outputs from the car's values - an intercooler sprayer, a fan, an exhaust valve, a reversing camera, a dash camera's event button | `pio run -d nodes/relay-controller` |

Both use [`lib/TelemetryListener/`](lib/TelemetryListener/): the master's
messages from the radio into a store of the latest value of every metric. A
value not heard for 1.5 s is not known any more, as on the screens.
`MasterPacket.h` and `AirPacket.h` there are the master's, byte for byte
(`scripts/check_sync.py`).

## The Home Assistant node

[Its own page](home-assistant/README.md): what it shows, how to set it up, how
it works.

## The relay controller

`relay-controller/src/rules.h` is the table to edit. Each rule has:

- **Conditions:** up to three, all of which must hold. Each has its own hysteresis, for example on above 100 °C and off again below 95 °C.
- **An output kind:**
  - a switch that stays on at least `minOnMs`;
  - one pulse of `pulseMs` when the conditions come to hold;
  - a PWM duty that follows a value, from `dutyMin` to `dutyMax` %.
- **A safe state:** whenever a value the rule needs has not been heard for 1.5 s, the output goes to its safe state (off, unless `staleOn`) and its conditions start again from scratch.

Every output is set off before the radio starts. Relay boards often switch on
a low input (`activeLow`). Power the controller from a switched supply: with
the car off, nothing is heard, and every output stays in its safe state.

## Tests

`python nodes/test_host/run.py` (or `python scripts/test_all.py nodes`)
compiles the listener, the rules and all the Home Assistant node works out
with g++ and checks them on a PC:

- the listener: frames, bursts, stale values, frames lost on the air;
- the rules: hysteresis, minimum on time, the pulse, the PWM ramp, the safe state;
- the Home Assistant node: its log book (drives, tank, times, codes), the drives fetched by radio from a master that loses messages and drives off, the picture, the entities, what is sent when, the radio's plan and the settings.

`python nodes/test_ha/run.py` runs the same node against a real Home Assistant
and a real broker, and `master/test_host` (the `air_*` scenarios) against the
master's own code. `pio run` builds the rest: the radio, Wi-Fi, MQTT, the page
and the pins. None of it has run on a board yet.
