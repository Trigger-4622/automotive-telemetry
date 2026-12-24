# Features and test status

Everything here is grouped by whether it has been run on the 2010 Subaru Legacy B4 (BM, EJ204, TR690 CVT, 500 kbps HS-CAN) or only inside the PC host simulator and QEMU.

- **On-car**: passing the host simulator suites and used on the Legacy B4.
- **Experimental**: built and passing the host simulator (or Espressif QEMU), still waiting on full car validation.

---

## Summary

| Feature | Where | Status | Notes |
|---|---|---|---|
| ESP-NOW broadcast (`MasterPacket.h`) | Master + listeners | **On-car** | `<= 205 B` frames, multi-frame bursts, ~100 m line-of-sight range, 3x repeat on switch/gear changes |
| Passive CAN decoding (500 kbps) | Master | **On-car** | Listen-first, 50-100 Hz native frame rate |
| Subaru SSM2 over CAN (`0x7E0`/`0x7E8`) | Master | **On-car** | `0xAA` init bitmap and ROM ID, adaptive `0xA8` batch reads |
| OBD-II polling and bus arbiter | Master | **On-car** | Overdue-first scheduler, `0x7DF` multi-ECU flow control, `P2CAN` wait, single-flight lock |
| Autonomous signal learner | Master | **On-car** | Linear fits against ECU answers, coarse/false match rejection, 30 s recheck |
| Teach-by-Doing wizard | Master portal | **On-car** | Switches, flashing indicators/hazards, gear lever truth tables, G/yaw sensors |
| Derived power and converter slip | Master | **On-car** | `POWER_KW` (torque x rpm / 9549) and `TC_SLIP` (engine rpm minus turbine rpm) |
| Master Web Portal (5 tabs) | Master | **On-car** | Gzipped in flash, served at `192.168.4.1`, polls only active tab |
| Bus safety suite | Master | **On-car** | `tx_passive` (`TEC >= 128`), listen-only erratum pin, IRAM reset TX hold, 250 ms quiet-bus abort, settle wait, storm breaker |
| Deep sleep and CAN wake | Master | **On-car** | Sleeps after 90 s silence, wakes on `GPIO 4` CAN RX |
| Drive logger (`.tlg` to CSV) | Master | **On-car** | Separate 8 MB `logs` LittleFS partition, up to 24 channels at 1-20 Hz |
| Raw CAN recorder (`RawRec` v3) | Master | **On-car** | Every frame, error-code capture, and flash blind window; `canrec.py` outputs `candump` |
| DTC reader, clearer, VIN, Cal-ID | Master + displays | **On-car** | Services `03`/`07`/`0A`/`09`, shared `DtcText.h`, stationary clear (`04`) |
| Oil-change countdown | Master + displays | **On-car** | From SSM2 odometer (`0x10E`), amber spanner under 500 km |
| Master Wi-Fi OTA with rollback | Master | **On-car** | Dual `app0`/`app1` slots, `FW_MARK` check, stationary-only, 30 s live trial |
| 1.28" round display and pod | Screen 1 | **On-car** | ESP32-C3, 240x240 GC9A01, CST816S, side button discovery, OpenSCAD housing |
| 4.3" dash cluster | Screen 2 | **On-car** | Guition JC4827W543 (ESP32-S3, NV3041A QSPI, GT911, 2 MB LVGL pool in PSRAM) |
| Three-display car layouts | Screens 1 & 2 | **On-car** | Regular round (alerts), race round (tach/road), console 4.3" (extra info) |
| Driving views and AutoScreen rules | Screens 1 & 2 | **On-car** | G-meter, 0-100 / 80-120 / 1/4-mi timers, parking wheel, car path, CVT screen, `show_when` |
| Gauge Studio and backlight | Screens 1 & 2 | **On-car** | Compiled-in web editor, themes, live day/night sliders, streamed ~1.5 KB saves |
| Any car with CAN OBD-II | Master | **Experimental** | Finds the bitrate (500/250/125/1000 kbps, listen-only until proven) and 11/29-bit OBD-II IDs; make from the VIN; SSM2 only on Subarus |
| Car-type forks | Master + screens | **Experimental** | generic -> subaru -> the owner's Legacy, each a firmware build (`vehicles/`); the owner's car checked frame for frame against `main` |
| Gateway cars (a quiet OBD port) | Master | **Experimental** | `obd_wake`: asked while the supply on a GPIO says the engine runs, or on a switched supply; 30 s timer wake |
| K-line and J1850 cars | Master | **Experimental** | An ELM327-type chip on UART2 (`chip_on`): K-line then J1850 search, never CAN; PIDs, VIN, codes. Or a K-line transceiver (`chip_kind` 1): ISO 9141-2 and KWP2000 by the master itself |
| A car's DBC (opendbc) | Master | **Experimental** | `master/tools/dbc_to_config.py`: signals by name, units converted, levers' letter tables; merged into the master's own settings |
| Learner rules from other cars | Master | **Experimental** | Generic and Subaru forks: a field at its full width, the car's speed over one wheel's, speed and RPM zero at rest (not the owner's car) |
| Smart Bluetooth ELM327 bridge | Master | **Experimental** | BLE (`0xFFF0`/`0xFFE0`) and HC-05 Classic (UART1); zero-CAN-TX RAM cache; off by default |
| PSRAM black box | Master | **Experimental** | Continuous ~10 min ring (~5.1 MB on N16R8); saves to `/bb/blackbox.rec` on MIL, new DTC, or Keep |
| Computer discovery and reads | Master | **Experimental** | Scans `0x700`-`0x7F7` (skipping heard IDs) and 29-bit, reads `21`, `22 hh00`, and `30 xx 01` |
| Talk to one computer & console | Master | **Experimental** | Byte-diff block reader, bounded KOEO `30` output test, raw ISO-TP hex console |
| Road slope and bank (`horizon`) | Master + displays | **Experimental** | `ROAD_PITCH`, `ROAD_ROLL`, `ROAD_GRADE` from VDC accelerometers + "Level here" offset |
| Adafruit CAN Pal & CAN pin config | Master | **Experimental** | `TJA1051T/3` `SLNT` pin tracking TX pad; configurable `can_tx` / `can_rx` GPIOs |
| Non-BM Subaru CAN profiles | Master | **Experimental** | Replayed in QEMU from 2012 Impreza and 2017 Forester candump logs |
| Home Assistant node | `nodes/home-assistant` | **Experimental** | At home, by a window: every value of the car as an entity over MQTT discovery; the recorded drives fetched over ESP-NOW, with route picture, fuel, times, tank and events; set up on its own page |
| The car's health in five pages | Screens 1 & 2 | **Experimental** | Engine map, battery, fuel test, inspection check, silent computers: worked out and remembered on the display (`CarBook.*`), tested on made-up and on three recorded drives |
| The portal's API by radio | Master | **Experimental** | Read-only over ESP-NOW, to the one node the owner allows (`air_node`); drives only with the car standing |
| Relay controller | `nodes/relay-controller` | **Experimental** | Relays and PWM from the car's values: hysteresis, minimum on time, pulses, fan ramps; safe state when data stops |

---

## Master node

### On-car

- **Listen-first decoding (`DIAG_MODE_AUTO`):** Uses passive broadcast CAN frames at 50-100 Hz first. Polls OBD-II only for values not broadcast passively, and Subaru SSM2 only for manufacturer values OBD-II does not expose.
- **Subaru SSM2 over ISO-TP CAN (`0x7E0`/`0x7E8`):** Sends `0xAA` once to read SYS ID, ROM ID (matches RomRaider definitions), and the capability bitmap. Adaptive `0xA8` batch size backs off if an ECU rejects large multi-frame reads. On an ECU that takes one address a read, like the reference car's, each value's period says how often it comes round: fine knock, cylinder roughness and the A/F correction about every 1.2 s, the rest every 2-5 s (`ssm_alert_pace`). An answer that never comes is waited for 150 ms, not a second, once the ECU's pace is known (`ssm_lost_answers`). Where such an ECU takes SSM2's block read (`0xA0`), which the master tries once while standing, neighbouring values come six addresses at a time and the alerts' about every 0.7 s (`ssm_block_reads`; whether the reference car's does is not known yet).
- **OBD-II poller and bus arbiter:** `obdPickNext` schedules the PID most overdue for its period. One shared lock (`diagBusLock`) serializes OBD-II, SSM2, DTC reads, and computer scans, waiting for every responder on `0x7DF` and honoring `P2CAN` and NRC `0x78`. Up to six PIDs go in one request where the ECU answers that (`obd_multi`), as many as it does take otherwise.
- **Signal learner and ECU recheck:** Checks 8-bit and 16-bit LE/BE fields against ECU values, rejects coarse or dithering matches, and re-verifies active learned signals against the ECU every `learn_recheck_s` (30 s default).
- **Teach-by-Doing wizard:** Portal flow using latency-compensated time slots to find switches, flashing left/right/hazard bits (ignoring rolling counters and load-affected bytes), multi-bit gear lever truth tables (`P R N D`), and G/yaw frames.
- **Derived power and converter slip:** Publishes `POWER_KW` from ECU torque and RPM, and `TC_SLIP` from engine RPM minus turbine RPM when both inputs are fresh.
- **Bus safety:** Error-passive transmit confinement (`tx_passive`, `TEC >= 128`) prevents active error flags. Listen-only mode detaches the TX pad and pins `TEC`/`REC` directly via registers to work around the ESP32 TWAI erratum. `__wrap_esp_restart_noos` latches TX recessive across software restarts and panics. Transmission stops after 250 ms of silence and waits `start_delay_s` (10 s) at key-on.
- **Sleep and wake:** Enters deep sleep after 90 s of bus silence (with a portal client cap so a phone cannot drain the battery) and wakes on `GPIO 4` CAN RX.
- **Drive log and raw recorder:** `DriveLog` writes up to 24 channels at 1-20 Hz onto `/log/NNNNN.tlg` on the 8 MB `logs` partition and converts to CSV in the browser. Rows come on their own clock whatever is being written, one flash erase per 4 KB; with PSRAM they wait there for the car to stand still, a minute at most (`drive_log_no_holes`). `RawRec` v3 writes every frame (11-bit, 29-bit, remote, odd DLC), error-code-capture events, and blind windows into self-contained 4 KB sectors; [`master/tools/canrec.py`](../master/tools/canrec.py) turns downloads into `candump` logs.
- **Trouble codes and oil service:** Reads `03`/`07`/`0A` from ECM (`0x7E0`) and TCM (`0x7E1`/`0x7DF`), reads VIN/Cal-ID/CVN (`09`), clears codes (`04`) only when stationary, and counts down to the next oil change from SSM2 odometer `0x10E`.
- **Wi-Fi OTA updates:** Stationary upload into the spare `app0`/`app1` slot with `FW_MARK` check and a 30 s portal trial window. Any crash before confirmation rolls back automatically. Settings on `/config.json` never move, and the ones before the last save are kept beside them for a boot that cannot read it (`config_unreadable`).
- **Portal:** One gzipped page in the firmware; every action answers or says why not, a phone that goes out of range in the middle of an upload or a download is let go within 13 s (`portal_phone_gone`), and the whole of it runs in a PC browser against the simulated car (`master/test_host/portal_live.py`).

### Experimental

- **Any car with CAN OBD-II (ISO 15765-4):** `bitrate_kbps` 0 (Auto, a new master's default) listens at 500, 250, 125 and 1000 kbps in turn with the transmitter off (TX pad detached, CAN Pal `SLNT` high) until frames come in clean, then remembers the rate in NVS. A settings file from an older master keeps its 500. `obd_id_bits` 0 (Auto) tries the 29-bit form (`0x18DB33F1`, `0x18DA10F1`, answers on `0x18DAF1xx`) once the 11-bit one went unanswered; the poller, the code reader and the ELM327 pass-through all use the car's form. The make comes from the VIN's manufacturer code, and in Auto SSM2 is asked only of a Subaru (a car not known to be one gets at most three tries a drive). Gateway cars (an OBD port silent until asked) work with `obd_wake`: asked while the supply on an ADC GPIO says the engine runs (13.2 V held 2 s), or on a switched supply, with a 30 s timer wake from sleep to look at the supply. K-line and J1850 cars work through an ELM327-compatible chip on UART2 (`chip_on`): it searches the K-line and J1850 protocols (never CAN), reads the PIDs at their periods, the VIN and the stored codes. The car types are forks - generic, Subaru, the owner's 2010 Legacy - each its own firmware build ([`vehicles/`](../vehicles/README.md)).
- **Smart Bluetooth ELM327 bridge (`master/src/Elm327.*`, [`master/ELM327_SMART_BRIDGE.md`](../master/ELM327_SMART_BRIDGE.md)):** Off by default (`elm_on`). Supports dual-profile BLE (`0xFFF0` / `0xFFE0`) and HC-05 Bluetooth Classic on UART1 (Android). Answers Mode `01` single/multi-PID requests and SSM2 `0xAA`/`0xA8` reads from RAM with zero CAN TX, coalesces cache misses behind `diagBusLock()`, blocks writes while moving, and refuses reprogramming services (`34`-`38`, `3D`, `10 02`, `10 85`).
- **PSRAM black box (`master/src/RawRec.*`):** Keeps the raw recorder stream continuously in PSRAM (~5.1 MB on an N16R8, ~10 min of traffic). Saves `/bb/blackbox.rec` beside drive logs when the MIL turns on, a new DTC appears, Keep is clicked, or before sleep/restart.
- **Computer discovery and block reads (`master/src/Computers.*`):** Hardcodes no addresses, blocks, or layouts. Probes `0x700`-`0x7F7` (skipping active broadcast IDs) and 29-bit `0x18DB33F1` with `3E 00` and `22 F1 00`, asks who answered (`01 00`, `AA`, `1A 80`, `1A A0`, `22 F1 97`/`F1 87`), searches `21 01`-`FE` blocks, walks `22 hh00` identifier bitmaps, reads `30 <id> 01` output states, and feeds polled rows into the learner and Teach-by-Doing.
- **Talk to one computer (`master/src/Biu.*`):** Reads blocks from any discovered or typed request/reply pair, highlights changed bytes on refresh, runs bounded KOEO `30 <id> 07 <val>` output tests (auto-released with `30 <id> 00`), and exposes a safety-gated ISO-TP hex console.
- **Road slope and bank (`attitudeDerive()`, `horizon`):** Uses gravity in taught longitudinal/lateral VDC accelerometers to publish `ROAD_PITCH`, `ROAD_ROLL`, and `ROAD_GRADE`, subtracting `att_pitch0`/`att_roll0` set by the Car tab's "Level here" button.
- **Adafruit CAN Pal and configurable CAN pins:** `can_xcvr = 1` drives a `TJA1051T/3` `SLNT` pin high whenever the TX pad is off the controller. `can_tx` and `can_rx` can be moved to supported RTC GPIOs.
- **Non-BM Subaru CAN profiles:** Tested in dual-core QEMU with real 2012 Impreza (CANdid) and 2017 Forester candump logs. See [ROADMAP.md](ROADMAP.md) Phase 1 for the 12-vs-14-bit RPM width and speed tie-breaker fixes.

---

## Displays and Gauge Studio

All display code shares [`MasterPacket.h`](../master/include/MasterPacket.h), [`DtcText.h`](../master/include/DtcText.h), [`Palette.h`](../screens/screen1-round/include/Palette.h), `Telltales.*`, `PerfTimer.*`, `DriveViews.*`, and `AutoScreen.*` between both boards.

- **Screen 1 (`screens/screen1-round/`):** ESP32-C3, 1.28" 240x240 GC9A01 IPS, CST816S touch, 56 KB LVGL heap, runtime-discoverable side button (default `GPIO 9`), OpenSCAD magnetic stalk/wedge housing (`enclosure/`).
- **Screen 2 (`screens/screen2-cluster/`):** Guition JC4827W543 (ESP32-S3-WROOM-1-N4R8), 4.3" 480x272 NV3041A QSPI IPS, GT911 touch with measured-axis calibration, 2 MB LVGL pool in PSRAM, extra widescreen types (`cluster`, `race_dash`, `bars`, `canvas`, 8-cell `quad`), and themes.
- **Three-display setup on the Legacy B4:** `daily.json` (round) carries alerts, coolant, vitals, fuel, CVT, engine, trip, misfire, reverse path, and doors; `race.json` (round) carries tach, G-meter, timers, shift/over-rev, power, wheels, horizon, and CVT; `race.json` (cluster) sits on the console with track dash, car info (auto in P), bars, AVCS, chassis, roughness, and input chart. Thresholds are tuned from real Dec 2026 drives via [`master/tools/drive_stats.py`](../master/tools/drive_stats.py).
- **The car's health (`engine_map`, `battery`, `fuel_test`, `inspection`, `computers`; experimental):** what takes more than the reading of the moment, worked out on the display from what the master passes on (`CarBook.*`, `HealthViews.*`): the ECU's learned fuel correction, the timing it pulled and the misfires, each where in the revs and the load it happened; the battery's current since the start and what the last stop cost; one tank against the three before; the engine computer's self-tests (PID 01, `0x0501`) as an inspection reads them; and a computer that goes silent while the others talk on, named within seconds on any page (the `silent` lamp). Kept in `/carbook.bin` over the ignition; the studio's Device tab shows, saves and clears it. 680 bytes of LVGL heap a page.
- **AutoScreen, watchdog, and telltales:** `show_when` / `back_now_when` rules switch screens on gear or metric thresholds. The watchdog checks raw unsmoothed values across all screens; tap to mute for 30 s, with new faults or escalations re-arming immediately.
- **Gauge Studio (`data/www/index.html`):** Compiled straight into each firmware image (`192.168.4.1`). Streamed layout saves peak at ~1.5 KB RAM and keep `touch_cal` and omitted `network` keys intact.
