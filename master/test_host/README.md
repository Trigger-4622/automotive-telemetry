# Host test harness

Runs the **unmodified master firmware** (`src/main.cpp`, `Ssm2.cpp`, `Learner.cpp`,
`MasterConfig.cpp`) on the PC, inside a simulated car, with undefined-behaviour
trapping and bounds-checked containers.

```
python test_host/run.py                # build + every scenario (about 30 s)
python test_host/run.py auto guard     # just these
python test_host/run.py auto -v        # one scenario with the full firmware log
SIM_SEED=5 python test_host/run.py     # a differently shaped drive
python test_host/run.py portal_teach   # just the portal's teach-by-doing analysis (Node, no build)
```

A full run ends with `portal_teach`: `portal_tests.js` runs, in Node.js, the
portal page's own teach-by-doing analysis (every block of
`tools/portal_page.html` marked `teach-core`) on made-up traffic, read the way
the page reads it - requests answered after a delay, late answers dropped by
the page's own `teachSlot`, a driver who reacts late: a flashing turn signal
from a fast or a slow master, the indicators' left/right/hazard run, a steady
switch, a counter, a gear lever in its own field, scattered or spread over
separate bits. Node is needed on the PATH, like g++.

Needs `g++` (WinLibs GCC: `winget install BrechtSanders.WinLibs.POSIX.UCRT`) and a
`pio run` done once (for ArduinoJson in `.pio/libdeps`). Debug a failure with
`gdb --args test_host/build/sim.exe <scenario>`.

`device_config` replays every settings file read off the car (`fixtures/`, one
run each, shown as `device_config[<file>]`); `DEVICE_CONFIG=path` replays
another one instead. The P1718 scenarios drive with the first fixture.

`traffic/candid_impreza_indicators.json` is real indicator traffic for the
portal's teach tests: an excerpt of two 2012 Subaru Imprezas' "Indicator"
captures from the CANdid dataset (University of Adelaide, CC BY 4.0,
doi.org/10.25909/29068553) - the frames that matter, only where they change,
one stretch per period the teach run needs. Its `source` field says exactly
what was kept. Not a settings file: it stays out of `fixtures/`.

`traffic/legacy_2010_teach_turn.json` is the owner's 2010 Legacy's own
indicator teach run (the portal's "Save these readings", 2026-11-19), cut to
the readings inside the steps and three identifiers (`about` says which and
why): no lamp on its bus, and a value the flashes move that must not be
offered.

| Part | What it is |
| --- | --- |
| `mocks/` | Arduino, FreeRTOS, TWAI, LittleFS, Wi-Fi/ESP-NOW headers, same API as ESP-IDF 4.4 |
| `sim/sim_rtos.cpp` | Deterministic scheduler: one task runs at a time, virtual time jumps to the next wake-up, so a 4-minute drive takes ~2 s and every run is reproducible. It aborts on deadlock, on a task that spins without blocking, and on blocking inside a critical section |
| `sim/sim_bus.cpp` | TWAI controller (modes, error counters that wind down on good frames, bus-off, alerts, a transmit buffer that keeps retransmitting a frame nobody acknowledges until it is aborted, and a transmit into reset mode flagged as the bug it is on the chip), the car's broadcast frames, an engine ECU speaking OBD-II and SSM2 over real ISO-TP, one question at a time (trouble codes, clear, VIN/calibration ID, an odometer; SSM2 answers lost or late if a scenario asks: `ecu.ssmLoseEveryN`, `ecu.ssmSlow`), a transmission ECU on 0x7E1 and 0x7DF that keeps its own codes and watches the engine ECU's broadcasts (it sets P1718 when they thin out, and the ECM P0700), an optional stability unit frame (yaw rate, lateral and longitudinal G), a speed profile a scenario can set, fault injection including a marginal link on which a normal-mode master error-flags - destroys - those broadcasts |
| `sim/sim_platform.cpp` | FreeRTOS queues and semaphores (flags mutex misuse), in-memory LittleFS (short writes, rename quirks, directories, append, a partition size; erases and directory walks counted, and with `simfs::timed` costing what they cost on the car: both cores stopped, frames and answers lost), ESP-NOW decoded as a display would - with packets lost on the way if a scenario asks (`faults.radioLoss`) |
| `tests/scenarios.cpp` | The scenarios and their checks |
| `portal_tests.js` | The portal's teach-by-doing analysis, run in Node (`portal_teach`) |

What it cannot show: preemption in the middle of code that never blocks,
real electrical bus behaviour, and radio timing. Those need the car - except
a race between a clock reading and what another task writes meanwhile: a
scenario can let the other tasks run right after a `millis()` reading
(`simrtos::g_afterMillis`, `sleep_busy_bus_race`). `../test_qemu` runs the
real firmware on both cores of an emulated chip.
