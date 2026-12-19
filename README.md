# Automotive Telemetry

[![CI](https://github.com/Trigger-4622/automotive-telemetry/actions/workflows/ci.yml/badge.svg)](https://github.com/Trigger-4622/automotive-telemetry/actions/workflows/ci.yml)
[![GitHub Pages](https://github.com/Trigger-4622/automotive-telemetry/actions/workflows/pages.yml/badge.svg)](https://trigger-4622.github.io/automotive-telemetry/)
[![GitHub Stars](https://img.shields.io/github/stars/Trigger-4622/automotive-telemetry?style=flat&color=00e5ff)](https://github.com/Trigger-4622/automotive-telemetry/stargazers)
[![GitHub Forks](https://img.shields.io/github/forks/Trigger-4622/automotive-telemetry?style=flat)](https://github.com/Trigger-4622/automotive-telemetry/network/members)
[![Open Issues](https://img.shields.io/github/issues/Trigger-4622/automotive-telemetry?style=flat)](https://github.com/Trigger-4622/automotive-telemetry/issues)
[![Last Commit](https://img.shields.io/github/last-commit/Trigger-4622/automotive-telemetry?style=flat)](https://github.com/Trigger-4622/automotive-telemetry/commits/main)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-34d399.svg)](https://github.com/Trigger-4622/automotive-telemetry/pulls)

**100% Free & Open Source · No Cloud · Build It Yourself**  
**Interactive Docs, Simulator Gallery & Roadmap:** **[trigger-4622.github.io/automotive-telemetry](https://trigger-4622.github.io/automotive-telemetry/)**

An open-source wireless vehicle telemetry, diagnostics, and automation **platform** built on cheap ESP32 boards. One **Master Node** on the OBD port decodes the car's bus (passive CAN listening, OBD-II on any CAN car, and Subaru SSM2 on Subarus — expanding to K-Line) and broadcasts clean engineering units over **ESP-NOW** up to **~100 meters** line-of-sight to **any number of wireless listener nodes**.

```text
                                                ┌─► Screen 1: 1.28" Round Pod (ESP32-C3, cabin)
 Vehicle OBD-II Port ──► Master Node (ESP32-S3) ├─► Screen 2: 4.3" Dash Cluster (ESP32-S3, cabin)
 (CAN / SSM2 / OBD-II)    connectionless        ├─► Wireless Car Relays / Shift Lights / Sprayers (chassis)
                          ESP-NOW broadcast     └─► Home / Garage Station (~100 m -> Home Assistant / MQTT!)
```

---

## More Than Gauges — Why It's a Platform

Because the Master broadcasts connectionless packets to `FF:FF:FF:FF:FF:FF` using a single shared header ([`MasterPacket.h`](master/include/MasterPacket.h)) with **zero pairing handshake and zero extra airtime per listener**, adding new wireless nodes never touches the Master:

- **Home / Garage Base Station (~100 m Vicinity):** Put a \$4 ESP32 in your garage tied to **Home Assistant / MQTT**. The instant your car pulls within ~100 m of home (long before phone Wi-Fi associates), your home station receives live fuel level, battery voltage, oil-change countdown, and immediate alerts if a check-engine trouble code (DTC) appeared — or triggers driveway/garage automations automatically.
- **Around-the-Car Wireless Automation (Zero Firewall Wiring):** Drop slave ESP32 nodes under the hood or in the trunk to trigger intercooler water sprayers (`BOOST` + `IAT`), auxiliary transmission/radiator fans (`ATF_TEMP`), active exhaust valves, or action cameras on standing launches without running wires through the bulkhead.
- **Unlimited In-Cabin Displays & Pit-Wall Receivers:** Run multiple displays side by side, build a custom LED shift light or HUD, or place a receiver on the track pit wall to catch live temps, knock correction, and alerts on every fly-by.

---

## Simulator & Hardware Gallery

Every screen below is rendered directly by compiling the unmodified C++ display firmware and LVGL 8 engine on PC (`python scripts/test_all.py`).

### 4.3" Widescreen Dash Cluster (`screens/screen2-cluster`)

| Instrument Cluster | Top-Down Car & Trajectory | Auto-Reverse Steering |
|:---:|:---:|:---:|
| ![4.3-inch Hero Cluster](docs/assets/sim/cluster/hero_cluster.png) | ![4.3-inch Car Overview](docs/assets/sim/cluster/car_overview.png) | ![4.3-inch Parking Steering](docs/assets/sim/cluster/parking_wheel.png) |
| **8-Cell Powertrain Grid** | **G-Meter Friction Circle** | **Global Watchdog Alert** |
| ![4.3-inch Powertrain Grid](docs/assets/sim/cluster/powertrain_grid.png) | ![4.3-inch G-Meter](docs/assets/sim/cluster/gmeter.png) | ![4.3-inch Watchdog Overheat](docs/assets/sim/cluster/watchdog_overheat.png) |

### 1.28" Round Display (`screens/screen1-round`) & 3D-Printable Dash Pod

| Round Dash (`240×240`) | Needle Tachometer | Car & Corner Path | Perf Timers (`0–100` / `1/4 mi`) | OpenSCAD Dash Pod |
|:---:|:---:|:---:|:---:|:---:|
| <img src="docs/assets/sim/round/dash.png" width="150" alt="Round Dash"> | <img src="docs/assets/sim/round/tachometer.png" width="150" alt="Round Tachometer"> | <img src="docs/assets/sim/round/car_overview.png" width="150" alt="Round Car Overview"> | <img src="docs/assets/sim/round/perf_timers.png" width="150" alt="Round Performance Timers"> | <img src="docs/assets/enclosure/assembly.png" width="170" alt="3D Printable Dash Housing"> |

### Self-Hosted Browser Portals (`http://192.168.4.1`)

| CAN Master Portal (`Telemetry-Master-Config`) | Gauge & Dash Studio (`Telemetry-Gauge-Config`) |
|:---:|:---:|
| ![CAN Master Web Portal](docs/assets/portals/master_portal.png) | ![Gauge Studio Web App](docs/assets/portals/gauge_studio.png) |

---

## Feature Status — Verified vs. Experimental

Full technical matrix: **[`docs/FEATURES.md`](docs/FEATURES.md)**

### Verified (Tested in Simulators + Live Car)

- **Connectionless ESP-NOW Firehose (`MasterPacket.h`):** Multi-frame bursts (`<= 250 B`), 240 standardized metric IDs, change-driven updates + 300 ms keep-alive, and 3× burst repeats on discrete state changes.
- **Listen-First Hybrid CAN Engine (`DIAG_MODE_AUTO`):** Reads native broadcast CAN frames at 50–100 Hz with zero bus load; polls OBD-II and Subaru SSM2 only for values not broadcast passively.
- **Subaru SSM2 over ISO-TP CAN (`0x7E0` / `0x7E8`):** Queries ECU `0xAA` capability bitmap and RomRaider ROM Calibration ID; reads knock correction, fine knock learn, A/F trims, injector duty, target boost, VVT/OCV, and ECU switches via `0xA8`.
- **Priority OBD-II Poller & Single-Flight Bus Lock:** Overdue-first PID scheduler (`obdPickNext`), multi-ECU functional `0x7DF` ISO-TP Flow Control, and strict `P2CAN` pacing.
- **Autonomous Signal Learner & Periodic ECU Recheck:** Discovers passive CAN bitfields against ECU ground truth, filters out coarse/accidental correlations, and periodically re-checks learned signals (`learn_recheck_s`) while driving.
- **Interactive "Teach by Doing" Wizard:** Guided portal workflow for steady switches, left/right/hazard flashers, multi-bit gear lever truth tables (`P R N D`), and lateral/longitudinal G sensors.
- **Bus Safety & Power Protection:** Error-passive transmit confinement (`tx_passive`, `TEC >= 128` — never emits active error flags), Espressif listen-only erratum register pinning, IRAM panic/reset recessive TX hold, quiet-bus abort, 10 s power-on settle wait, and deep sleep after 90 s parked with CAN RX wake.
- **Trouble Codes (DTC), Clear & Oil Service Countdown:** Reads stored/pending/permanent ECM & TCM codes with plain-English `DtcText.h` descriptions on both screens and in the portal, stationary DTC clear, VIN/Cal-ID readout, and live SSM2 odometer oil-change reminder.
- **8 MB Drive Logger & Raw Wire-Level CAN Recorder:** Logs up to 24 channels at 20 Hz to `.tlg` with browser CSV export (`DriveLog`), or captures delta-compressed full-bus traffic + TWAI error-code-capture events for offline `candump` analysis (`RawRec` + [`master/tools/canrec.py`](master/tools/canrec.py)).
- **Wi-Fi OTA Updates with Automatic Rollback:** Dual-slot (`app0`/`app1`) stationary firmware upload on the Master Node with a 30 s live portal confirmation trial and bootloader rollback on crash.
- **Reference Wireless Displays & Embedded Gauge Studio:**
  - **Screen 1 (`1.28"` Round ESP32-C3)** & **Screen 2 (`4.3"` Cluster ESP32-S3 QSPI)** running 50 fps LVGL 8.
  - **Driving Views & AutoScreen Rules:** G-meter, `0–100` / `80–120` / `1/4 mile` timers, steering wheel lock arc, top-down car & corner path view, and `show_when` conditional screen triggers (`daily.json` & `race.json`).
  - **Global Watchdog & Live Backlight:** Background raw-value limit policing with mute-on-tap + escalation, vehicle-linked Day/Night dimming, and ~1.5 KB RAM streamed Studio layout saves.

### Experimental (Simulator-Tested, Car Validation Pending)

- **Smart Bluetooth LE ELM327 Bridge ([`master/src/Elm327.h`](master/src/Elm327.h), [`master/ELM327_SMART_BRIDGE.md`](master/ELM327_SMART_BRIDGE.md)):** Exposes dual-profile BLE GATT (`0xFFF0` Veepeak/Vgate + `0xFFE0` HM-10/Car Scanner/Torque) directly on the Master alongside ESP-NOW. Synthesizes SAE J1979 Mode `01` single/multi-PID responses from passive CAN & `MasterTelemetry` with **zero CAN frames transmitted**, coalesces cache-miss ISO-TP/UDS/KWP queries under `diagBusLock()`, blocks broadcast-ID collisions, and lets an app change a computer (clear codes, reset, writes, outputs, routines) only with the car standing and never reprogram one. Off by default (`elm_on`).
- **Any Car with CAN OBD-II (ISO 15765-4):** Finds the bus's bitrate by listening (500, 250, 125 or 1000 kbit/s, listen-only with the transmitter off until frames come in clean; remembered), the car's identifiers (11-bit `0x7DF`/`0x7E0`, or 29-bit `0x18DB33F1`/`0x18DA10F1`) and its make from the VIN. Subaru SSM2 is asked only of Subarus. The learner, teach by doing, trouble codes and the computers' scan work on any make. Not yet: K-line / J1850 cars (other hardware) and cars whose OBD port stays silent until asked (a gateway). Settings: `bitrate_kbps` 0 = Auto, `obd_id_bits`.
- **Generic Multi-ECU Discovery & Block Scanner ([`master/src/Computers.h`](master/src/Computers.h)):** Sweeps `0x700–0x7F7` (skipping active broadcast IDs) and 29-bit `0x18DB33F1`, searches KWP2000 `21 <lid>` & read-only `30 <id> 01` outputs, and feeds polled blocks into the Learner and Teach-by-Doing.
- **5th-Gen Subaru BIU (`0x750`) Gateway, Customizer & Actuator Suite ([`master/src/Biu.h`](master/src/Biu.h)):** Decodes BM/BR BIU blocks (`21 40–54`), UDS `22 10 17` Lineartronic CVTF temp, stationary KOEO `3B` comfort customization writes, bounded KOEO `30` output tests, and raw ISO-TP hex console.
- **Impreza / Forester / SGP Passive CAN Profiles:** Replayed in dual-core ESP32-S3 QEMU against 2012 Impreza and 2017 Forester drives; hardware verification and 12-vs-14-bit RPM learner fix scheduled in Phase 1.
- **Top-Down `car` Screen on 4.3" Cluster (`screen2-cluster`):** Opt-in via Gauge Studio to keep LVGL heap margin comfortable on 11-screen cluster layouts.

---

## Multi-Vehicle & Platform Roadmap

Detailed engineering plan: **[`docs/ROADMAP.md`](docs/ROADMAP.md)**

1. **Phase 1 — Broader Subaru CAN Fleet (`2005–2024+`):** Ready-to-upload CAN presets across Gen 1 (`BL`/`BP` Legacy, `GR`/`GV` WRX/STI, `SH` Forester), Gen 2 (`BM`/`BR`), Gen 3 (`GP`/`GJ` Impreza, `SJ` Forester, `VA` WRX/STI, `ZC6` BRZ), and Gen 4 (`SGP` gatewayed platforms), plus learner bit-width/wheel-speed fixes and automatic ECU/CAN preset detection.
2. **Phase 2 — More SSM Protocol Versions:** Split `Ssm2.cpp` into transport-independent `Ssm2Codec`, add `0x7E1` TCM/CVT SSM2 polling, expand FA20/FA24 DIT & diesel parameters, and add **SSM-III / SSM4 over UDS (`ISO 14229` `0x22` / `0x2A`)** (plus optional legacy pre-1999 SSM1).
3. **Phase 3 — Unified CAN + K-Line Master Node (`1999–2008` Subarus + ISO 9141 / KWP2000):** Add an `L9637D` / `MC33660` UART1 K-Line transceiver (OBD Pin 7 + 12 V ADC wake sense) alongside CAN on the ESP32-S3 Master to support **4800-baud SSM2-over-K-Line** (`GD`/`GG` WRX/STI, `SG` Forester, `BE`/`BH` Legacy) plus **ISO 14230-4 KWP2000** (Fast & 5-Baud Init) and **ISO 9141-2**.
4. **Phase 4 — Generic Multi-Make OBD-II & Wireless Listener Ecosystem:** CAN bitrate and 11/29-bit detection done (simulator-tested); still to come: K-Line arbitration, gateway cars, packed multi-PID CAN Mode `01` queries (3–5× faster generic refresh), `opendbc` `.dbc` importer, and reference slave firmwares (`nodes/`) for **Home Assistant / MQTT garage receivers** and wireless car relays.

---

## Contributing & Community

Contributions, vehicle configs, bus captures, and new wireless slave nodes are very welcome! You do **not** need physical hardware to contribute — all 348 host simulator checks compile and run natively on Linux/Windows:

- **Share a Vehicle Config:** Mapped signals on another car with Teach-by-Doing? Submit a PR adding `<make>_<model>_<year>.json` to [`master/configs/`](master/configs/).
- **Build a New Wireless Slave Node:** Include [`MasterPacket.h`](master/include/MasterPacket.h) on any ESP32 to build a Home Assistant MQTT bridge, shift light, HUD, or relay controller.
- **Test Experimental Features:** Try the multi-ECU scanner or BIU gateway on your car and report results in [Issues](https://github.com/Trigger-4622/automotive-telemetry/issues).

---

## Repository & Documentation Map

| Path | What It Is |
|---|---|
| [`docs/`](docs/) | **GitHub Pages site** ([`index.html`](docs/index.html)), [`FEATURES.md`](docs/FEATURES.md), [`ROADMAP.md`](docs/ROADMAP.md), [`ARCHITECTURE.md`](docs/ARCHITECTURE.md), and simulator renders |
| [`master/`](master/) | **Master Node firmware** (ESP32-S3 + SN65HVD230 or Adafruit CAN Pal): [`BRINGUP.md`](master/BRINGUP.md), [`MASTER_NODE_BLUEPRINT.md`](master/MASTER_NODE_BLUEPRINT.md), [`ELM327_SMART_BRIDGE.md`](master/ELM327_SMART_BRIDGE.md), [`P1718_DIAGNOSIS.md`](master/P1718_DIAGNOSIS.md), [`configs/`](master/configs/README.md) |
| [`screens/screen1-round/`](screens/screen1-round/) | **Screen 1 firmware** (ESP32-C3, 1.28" 240×240 GC9A01 + CST816S): [`README.md`](screens/screen1-round/README.md), [`layouts/`](screens/screen1-round/layouts/README.md), [`enclosure/`](screens/screen1-round/enclosure/README.md) |
| [`screens/screen2-cluster/`](screens/screen2-cluster/) | **Screen 2 firmware** (Guition JC4827W543 ESP32-S3, 4.3" 480×272 QSPI + GT911): [`README.md`](screens/screen2-cluster/README.md) |
| [`scripts/`](scripts/) | [`test_all.py`](scripts/test_all.py) unified simulator runner, [`check_sync.py`](scripts/check_sync.py) contract gate, [`cloud-setup.sh`](scripts/cloud-setup.sh) Linux setup |

---

## Build, Flash & Simulate

```bash
# Build & flash via PlatformIO (preserves saved settings, learned signals, and touch_cal)
pio run -d master -t upload
pio run -d screens/screen1-round -t upload
pio run -d screens/screen2-cluster -t upload
```

> **Never run `pio run -t uploadfs` on a display** — it overwrites the LittleFS settings partition.

```bash
# Run host simulators & LVGL screenshot harnesses on PC
SKIP_PIO=1 bash scripts/cloud-setup.sh --force   # First-time Linux host setup
python3 scripts/test_all.py                      # Everything: sync + master + screen1 + screen2
python3 scripts/test_all.py master               # Or individual suite: sync / master / screen1 / screen2
```

GitHub Actions ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs every test suite and builds all three firmwares on each pull request and push to `main`, attaching the LVGL screen renders and OTA-ready `master-firmware` binary.

### Cloud Coding Sessions (Claude / Remote VMs)

Each cloud session reads [`CLAUDE.md`](CLAUDE.md) and runs `scripts/cloud-setup.sh` automatically so host tests work out of the box (allow `*.platformio.org` if you also want full ESP32 cross-compilation inside a restricted cloud network). Pull tested branches locally on your PC to flash over USB, or update the Master over Wi-Fi from CI's `master-firmware` artifact.
