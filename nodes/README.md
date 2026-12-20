# Listener nodes

The master broadcasts every value it reads over ESP-NOW, to anyone in range
on its channel (`MasterPacket.h`). The screens are two listeners. These
reference boards are two more, each a plain ESP32 that never transmits and
never joins the car's network:

| Node | What it does | Build |
|---|---|---|
| [`home-station/`](home-station/) | In the garage: the car's fuel, battery, odometer, oil change, check-engine light and trouble codes to Home Assistant over MQTT | `pio run -d nodes/home-station` |
| [`relay-controller/`](relay-controller/) | In the car: relays and PWM outputs from the car's values - an intercooler sprayer, a fan, an exhaust valve, a reversing camera, a dash camera's event button | `pio run -d nodes/relay-controller` |

Both use [`lib/TelemetryListener/`](lib/TelemetryListener/): the master's
frames from the radio into a store of the latest value of every metric. A
value not heard for 1.5 s is not known any more, as on the screens.
`MasterPacket.h` there is the master's, byte for byte (`scripts/check_sync.py`).

## The home station

**Settings.** Put them in `home-station/src/config_local.h` (git ignores it)
as `#define`s. These are read from `config.h`:

- `WIFI_SSID`, `WIFI_PASS`: your home network.
- `MQTT_HOST` (default `homeassistant.local`), `MQTT_PORT`, `MQTT_USER`, `MQTT_PASS`: the broker, for example Home Assistant's Mosquitto add-on.
- `CAR_CHANNEL`: the master's ESP-NOW channel.
- `MASTER_MAC`: only that master's frames. Empty means any master.
- `NODE_ID`, `DEVICE_NAME`: how the car appears in Home Assistant.

**One radio, two networks.** The radio listens on one channel at a time.

- If your home network is on the car's channel, the station joins it and stays on it. It publishes every 30 s.
- Otherwise it listens to the car and goes over to the home network only to publish:
  - once the car has been quiet for 20 s (parked);
  - every 5 minutes while the car is heard (it misses a few seconds of the car each time);
  - within a minute of the check-engine light, a new code or low fuel.

The timings are in `config.h`. It never joins the car's network.

**In Home Assistant.** The sensors appear by themselves, through MQTT discovery:

- fuel level;
- battery voltage;
- coolant;
- outside temperature;
- odometer (OBD-II's, or SSM2's on a Subaru);
- oil change due in;
- the number of trouble codes, with each code's name, computer and kind as attributes;
- the check-engine light;
- a door open;
- when the car was last heard.

The states are retained, so a parked car's last values outlast Home Assistant's own restarts.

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
compiles the listener, the rules and the home station's publishing with g++
and checks them on a PC:

- the listener: frames, bursts, stale values, frames lost on the air;
- the rules: hysteresis, minimum on time, the pulse, the PWM ramp, the safe state;
- the home station's publishing: the discovery payloads, the states, the codes, and when it publishes.

`pio run` builds the rest: the radio, Wi-Fi, MQTT and the pins. None of it
has run on a board yet.
