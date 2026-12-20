# Car types

The master is one generic core and **forks** of it. Each fork is its parent
plus that car type's own adaptations, so a fix to the core reaches every car
and nothing in a fork can drift away from it:

```text
generic                      any car with CAN OBD-II (ISO 15765-4)
└── subaru                   + SSM2, 500 kbit/s, 11-bit OBD-II
    └── legacy-bm-2010       + the BM Legacy's body computers
                               (the owner's 2010 Legacy B4 - the reference car)
```

| Fork | Directory | Master firmware | What it adds to its parent |
|---|---|---|---|
| Any car with CAN OBD-II | [`generic/`](generic/) | `pio run -d master -e generic` | - |
| Subaru | [`subaru/`](subaru/) | `pio run -d master -e subaru` | SSM2 asked and never given up on, 500 kbit/s, 11-bit OBD-II |
| 2010 Subaru Legacy B4 (BM) | [`subaru/legacy-bm-2010/`](subaru/legacy-bm-2010/) | `pio run -d master` (the default, `master-bridge`) | the BM Legacy's body and chassis computers read for codes; its learner as it always was, without the rules from other cars' traffic |

Each fork is three things, kept together by `scripts/check_sync.py`:

- **a row in [`master/src/Vehicle.cpp`](../master/src/Vehicle.cpp)**: what its
  firmware does differently from its parent's (a new master's defaults, which
  protocols it asks, which computers it knows);
- **an environment in [`master/platformio.ini`](../master/platformio.ini)**:
  its firmware, built with `-D VEHICLE_PROFILE=...`;
- **its directory here**: what that car type needs besides the firmware -
  layouts for the screens, settings presets for the master, notes on its bus.

The screens run the same firmware on every car: a fork's screens are its
layouts, uploaded with the Gauge Studio's "Upload to the display".

A master built without a fork named is the owner's car, so nothing that
builds it without the flag (an old `platformio.ini`, the simulator) can
change what his car does. `/api/live` (`vehicle`) and the boot log
("boot: firmware for ...") say which fork a master is.

## Making a fork

1. Add its row to `PROFILES` in `master/src/Vehicle.cpp` (an id in
   `Vehicle.h`'s `VehicleId`), with its parent and what it changes.
2. Add an environment to `master/platformio.ini`: `extends = master` and
   `build_flags = ${master.build_flags} -D VEHICLE_PROFILE=<its id>`.
3. Add its directory here, under its parent's, with a README saying what it
   adds and what was checked on a real car.
4. A scenario in `master/test_host/tests/scenarios.cpp` that runs as the fork
   (`vehicleSelect(...)` before `boot()`) and shows what it changes.

## The rule

A fork only adds to its parent or narrows it. A change to the core is a
change for every car, and the owner's car must not change at all:
`python scripts/owner_car_unchanged.py` builds the master simulator from this
checkout and from `main`, runs every scenario `main` has on both, and
compares every CAN frame and ESP-NOW packet the master sends in the scenarios
that run as his car (a scenario run as another fork drives another car, and is
listed apart). Work for other cars is done on the `general` branch and merged
into `main` only when the owner asks; CI runs the comparison on every pull
request from `general`.

## A car whose CAN map is published

opendbc (github.com/commaai/opendbc) and others publish DBC files - which
identifier carries what - for hundreds of cars. `master/tools/dbc_to_config.py`
turns one into the master's signals, so it reads them from the first drive
instead of learning them:

```bash
python master/tools/dbc_to_config.py car.dbc --base my_settings.json -o new_settings.json
```

`my_settings.json` is the master's own (portal: Settings > Advanced >
Configuration JSON > Download); upload the result there and Save. Without
`--base` the tool writes the signals alone, which replace the master's whole
signal list. Engine speed, speed and coolant are checked against the engine
computer's answers before they are used; the rest is published as the DBC
says. A fork's DBC, converted, belongs in its directory here.

## Cars that need more than the master's CAN pins

- **A gateway** (the OBD port says nothing until asked): `obd_wake` with the
  supply wired to a GPIO, or a switched supply.
- **OBD-II that is not CAN** (K-line, J1850 - most cars before 2008): an
  ELM327-type chip on the master's UART2 (`chip_on`).

Both are in the generic core, off by default, and explained in
[`generic/`](generic/).
