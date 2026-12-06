# Feature & Status Matrix (Verified vs. Experimental)

Automotive Telemetry is a **100% free and open-source wireless vehicle platform**. One bus-safe Master Node decodes the car into standardized engineering units ([`MasterPacket.h`](../master/include/MasterPacket.h)) and broadcasts them connectionlessly over **ESP-NOW** (up to **~100 m** line-of-sight) to **any number of wireless listener nodes** — in-cabin displays, underhood/chassis automation relays, trackside receivers, or a home garage base station connected to Home Assistant / MQTT.

Every feature in the repository is graded honestly by its real-world test status:

- **Verified** — Passing deterministic host simulators **and** verified on real hardware in a live car (5th-Gen Subaru Legacy B4 BM, 500 kbps HS-CAN).
- **Experimental** — Built and passing host C++/LVGL/Node simulators (or Espressif QEMU), awaiting full real-car validation or multi-model testing.

---

## Summary Matrix

| Capability | Node | Status | Notes |
|---|---|---|---|
| Connectionless ~100 m ESP-NOW Broadcast Platform | Master + Any ESP32 | **Verified** | Unlimited listeners (gauges, car relays, Home/MQTT station); 0 pairing |
| Listen-First Passive CAN Decoding (500 kbps) | Master | **Verified** | 50–100 Hz zero-bus-load frame decoding |
| Subaru SSM2 over CAN (`0xAA` init + `0xA8` reads) | Master | **Verified** | Auto-reads ECU capability bitmap; knock, IAM, AFR, VVT, duty cycles |
| Standard OBD-II Mode 01/03/04/07/09/0A Polling | Master | **Verified** | Most-overdue-first scheduler; ECM + TCM functional/physical ISO-TP |
| Autonomous Signal Learner & ECU Cross-Verifier | Master | **Verified** | Discovers passive CAN scalings against ECU truth + periodic recheck |
| Interactive "Teach by Doing" Wizard | Master | **Verified** | Learns switches, flashing turn/hazard bits, gear lever patterns & G-sensors |
| Electrical & Protocol Bus Safety Suite | Master | **Verified** | Error-passive TX (`TEC >= 128`), listen-only erratum pin, TX recessive hold, storm breaker |
| Deep Sleep & Instant CAN Activity Wake | Master | **Verified** | Sleeps after 90 s of bus silence; wakes on first CAN RX edge |
| On-Board High-Rate Drive Data Logger (`.tlg` → CSV) | Master | **Verified** | Dedicated 8 MB `logs` LittleFS partition; up to 20 Hz CSV export |
| Raw Wire-Level CAN Bus Recorder (`RawRec` + `canrec.py`) | Master | **Verified** | Delta-compressed full-bus capture + error frames + `candump` export |
| Trouble Code (DTC) Reader, Descriptions & Clearer | Master + Screens | **Verified** | Stored/pending/permanent DTCs on portal + display check-engine cards; stationary clear |
| Vehicle Identity (VIN, Calibration ID, CVN) & Service Countdown | Master + Screens | **Verified** | RomRaider ROM CAL-ID readout + live SSM2 odometer oil-change countdown |
| Dual-Slot Wi-Fi OTA Firmware Update with Auto-Rollback | Master | **Verified** | 30 s live portal trial window; automatic bootloader rollback on fault |
| Multi-Frame ESP-NOW Broadcast Firehose | Master + Screens | **Verified** | Unlimited metrics in <=250 B bursts; change-driven + state-change repeats |
| 1.28" Round GT Display (`ESP32-C3` + `GC9A01`) | Screen 1 | **Verified** | 240×240 IPS capacitive touch + glove-friendly side button + 3D-printable dash pod |
| 4.3" Widescreen Dash Cluster (`ESP32-S3` + `NV3041A` QSPI) | Screen 2 | **Verified** | 480×272 IPS capacitive touch; hero cluster, stacked bar gauges, 8-cell grids |
| Embedded Gauge Studio Web App | Screens | **Verified** | Zero-cloud browser editor compiled into firmware; streamed ~1.5 KB RAM saves |
| Driving Views: G-Meter, Perf Timers, Parking & Car Overview | Screens | **Verified** | Friction circle, 0–100 / 80–120 / 1/4-mi timers, live steering arc & single-track path |
| Rule-Driven Automatic Screen Switching (`AutoScreen`) | Screens | **Verified** | Conditional pop-up screens (reverse, park/doors, shift/overheat, launch, braking) |
| Global Safety Watchdog & Telltale Warning Strip | Screens | **Verified** | Raw-value policing across all screens with hysteresis, mute-on-tap & escalation |
| Live Day / Night Backlight Dimming | Master + Screens | **Verified** | Automatic vehicle light-switch sensing + live Studio brightness sliders |
| Smart Bluetooth LE ELM327 Bridge (`Elm327.*`) | Master | **Experimental**, off by default | Dual-profile BLE (`FFF0` + `FFE0`), zero-CAN-TX telemetry synthesis, coalesced ISO-TP passthrough behind a service gate |
| Generic Multi-ECU Discovery & Block Scanner (`Computers.*`) | Master | **Experimental** | Sweeps `0x700–0x7F7` & 29-bit ISO-TP, probes KWP2000 `21 <lid>` & UDS `22`, feeds learner |
| 5th-Gen Subaru BIU (`0x750`) Gateway, Customizer & Actuator Tests | Master | **Experimental** | Decodes BIU switch/voltage/CVT blocks (`0x30–0x61`), KOEO `3B` writes & bounded `30` output tests |
| Interactive ISO-TP Diagnostic Command Console | Master | **Experimental** | Raw hex request/response terminal in portal with stationary/KOEO safety interlocks |
| Non-BM Subaru Passive CAN Profiles (Impreza / Forester / SGP) | Master | **Experimental** | Tested against real 2012 Impreza & 2017 Forester candump logs in QEMU; hardware sign-off next |
| `car` Overview Screen on 4.3" Cluster (`screen2-cluster`) | Screen 2 | **Experimental** | Available in Gauge Studio; omitted from default cluster migration due to tight LVGL heap margin |

---

## 1. Master Node — Acquisition, Protocols & Learning

### Verified Capabilities

- **Listen-First Hybrid Telemetry Engine (`DIAG_MODE_AUTO`)**
  - Reads broadcast CAN frames passively at full native bus rate (50–100 Hz) with zero diagnostic traffic overhead.
  - Polls OBD-II Service `01` only for metrics not yet available passively, and queries Subaru SSM2 only for manufacturer-specific parameters that OBD-II does not expose.
- **Subaru Select Monitor 2 (SSM2) over ISO-TP CAN (`0x7E0` / `0x7E8`)**
  - Sends `0xAA` ECU initialization once, parses the ECU's SYS ID, ROM Calibration ID (matching RomRaider / FreeSSM definitions), and capability bitmap, and automatically prunes unsupported parameters.
  - Adaptive multi-address `0xA8` batch sizing: backs off automatically if an ECU rejects large multi-frame requests and recovers smoothly.
  - Unlocks knock correction, fine knock learn, A/F learning & correction #1, injector duty cycle, target boost, wastegate duty, VVT angles, OCV duty, alternator duty, battery current/temperature, and ECU hardware switch states.
- **Priority-Scheduled Packed Multi-PID OBD-II Poller & Single-Flight Bus Arbiter**
  - Most-overdue-first scheduler (`obdPickNext`) prioritizes fast gauge needles (RPM, speed, boost, throttle) while guaranteeing slow channels never age out of broadcast TTL, using a lock-free generation-cached `masterRecheckWanted` bitmap.
  - **Packed Multi-PID Mode `01` (`obd_multi`, enabled by default):** Packs up to 6 due Mode `01` PIDs into a single physical `0x7E0` request and reassembles multi-frame `0x7E8` ISO-TP replies (3–5× higher OBD-II refresh rate while feeding the ELM327 sniff cache), automatically falling back to single-PID requests if an ECU refuses multi-PID Mode `01`.
  - Strict single-request bus lock (`diagBusLock`) shared across OBD-II, SSM2, DTC scanning, and module probing — waits for all multi-ECU responders (`0x7DF` functional fan-out with per-ECU ISO-TP Flow Control) and respects `P2CAN` / NRC `0x78` ("response pending").
- **Autonomous Passive CAN Learner & Continuous ECU Recheck**
  - Evaluates candidate 8-bit and 16-bit big/little-endian bitfields across active CAN identifiers in real time using slot-major contiguous PSRAM accumulators (`[slot * maxC + i]`) for sequential ESP32-S3 DCache sweeps, fitting linear scale and offset against ECU OBD-II/SSM2 reference values.
  - Rejects coarse step quantized fields, dithering idle values, and accidental correlations; promotes candidates to `Verified` only after sustained agreement across sufficient dynamic range.
  - Periodically re-queries the ECU (`learn_recheck_s`, default 30 s) even after promotion and automatically demotes any learned signal that drifts from ECU truth.
- **Interactive "Teach by Doing" Signal Discovery**
  - Guided browser wizard in the Master Web Portal (`Signals` tab) with latency-compensated time-slot sampling:
    - **On / Off & Flashing Lamps:** Counts bit edges frame-by-frame to distinguish steady switches, left/right/hazard turn flashers, gated single-flasher buses, rolling counters, and load-modulated analog bytes.
    - **Multi-Position Controls:** Learns gear levers (`P R N D M`) and mode selectors from contiguous bitfields or multi-bit combinations with automatic truth-table generation.
    - **Motion & Analog Sweeps:** Fits lateral G, longitudinal G, yaw rate, and steering angle against vehicle speed slope and turn kinematics.

### Experimental Capabilities

- **Smart Bluetooth LE ELM327 Bridge (`master/src/Elm327.*`, [`master/ELM327_SMART_BRIDGE.md`](../master/ELM327_SMART_BRIDGE.md))** *(Experimental)*
  - Advertises dual BLE GATT profiles (`0xFFF0` Veepeak/Vgate iCar Pro + `0xFFE0` HM-10/Car Scanner/Torque) as `"OBDII"` concurrently with Channel-1 ESP-NOW broadcasts (`WIFI_PS_MIN_MODEM` radio coexistence).
  - **Zero-Spam OBD-II & Subaru SSM2 Synthesis:** Encodes live `MasterTelemetry` metrics into SAE J1979 single/multi-PID (`01 0C 0D 05 11`, including ELM327 v1.3+ trailing frame-count digits `010C1`) AND Subaru SSM2 `0xAA` ECU init + `0xA8` batch memory/switch reads with `0` CAN TX, unioning passive channels into `0100`..`01E0` capability bitmaps even in `SILENT` listen-only mode.
  - **Coalesced Safe Passthrough:** Caches Mode `09` VIN/Cal-ID/CVN, Mode `03`/`07`/`0A` DTCs, and 16 raw ISO-TP exchanges (`elm_fast_ms` = 100 ms, `elm_slow_ms` = 1000 ms) across custom headers (`ATSH 7E0`/`7E1`/`750`), suppresses repeated unsupported-PID probes (`2000 ms`), blocks `ATSH` onto active broadcast IDs (`CAN ERROR`), refuses what changes a computer (clear, reset, security access, writes, outputs, routines, communication control) unless the speed was heard within 3 s at `<= 2 km/h`, never passes reprogramming (`34`-`38`, `3D`, `10 02`/`10 85`), and waits at least `obd_p2can` for every answer.
  - **Off by default** (`elm_on`): off, no task, no memory, and Bluetooth's reserved memory goes back to the heap at boot.
- **Generic Multi-ECU Discovery, Block Search & Learner Integration (`master/src/Computers.*`)** *(Experimental)*
  - Scans `0x700–0x7F7` (automatically skipping any broadcast ID already heard on the wire to prevent arbitration collisions) plus 29-bit `0x18DB33F1`, identifying modules via OBD-II (`01 00`), SSM (`AA`), KWP2000 (`1A 80`), and UDS (`22 F1 97` / `F1 87`).
  - Sweeps KWP2000 `ReadDataByLocalIdentifier` (`21 01`..`21 FE`) and read-only `InputOutputControlByLocalIdentifier` (`30 <id> 01` `reportCurrentState`).
  - Polled blocks are injected as pseudo-frames (`0x1E000000 | ...`) so both the autonomous Learner and Teach-by-Doing can map body/chassis values identically to broadcast CAN frames.
- **5th-Gen Subaru BIU (`0x750` → `0x758`) & CVT Gateway Suite (`master/src/Biu.*`)** *(Experimental)*
  - Dedicated decoder for BM/BR Legacy/Outback Body Integrated Unit local blocks (`21 40` voltages/ambient/fuel, `21 41` HS/LS-CAN gateway data, `21 50`/`51` door/lighting/cockpit switches, `21 52–54` comfort options) and UDS `22 10 17` Lineartronic CVTF temperature.
  - Stationary KOEO (`Key On, Engine Off`) customization writer (`3B 8A` room-lamp delay / auto-lock / ambient temp offset, `3B 8C` option bits) and bounded momentary actuator tests (`30 <id> 07 <state>`) that automatically release (`30 <id> 00`) on timeout or if engine RPM / wheel speed becomes non-zero.
- **Interactive ISO-TP Send & Receive Console** *(Experimental)*
  - Portal hex console for single-shot ISO 15765-2 exchanges with live byte-diff highlighting, human-readable KWP2000/UDS NRC decoding, KOEO safety gates on write/control SIDs, and hard blocks on flash/reset services.
- **Cross-Generation Subaru Passive CAN Presets** *(Experimental)*
  - Validated in QEMU replay against real 2012 Impreza (CANdid) and 2017 Forestercandump logs; includes open work items on 12-bit vs. 14-bit RPM width disambiguation under low-RPM driving (`Phase 1` of the [Roadmap](ROADMAP.md)).

---

## 2. Bus Safety, Power Management & Diagnostics

### Verified Capabilities

- **Zero-Error-Frame "Passive Transmit" Confinement (`tx_passive`)**
  - Holds the ESP32-S3 TWAI controller in error-passive state (`TEC >= 128`, initialized to `184` before attaching the TX GPIO and topped up above `152` under register lock) so the node can never emit a dominant active error flag that destroys another ECU's frame.
- **Hardware Erratum & Reset Recessive Protection**
  - Works around the Espressif TWAI listen-only active-error-flag erratum by detaching the TX matrix pad and pinning `TEC = 200 / REC = 128` directly via peripheral registers (`twaiCounters()`).
  - Wraps `__wrap_esp_restart_noos` in IRAM so panics, watchdog resets, OTA reboots, and deep sleep all latch the CAN TX pad high (recessive) via RTC hold before CPU reset.
- **Quiet-Bus Abort, Power-On Settle & Storm Breaker**
  - Refuses transmission after 250 ms of bus silence, aborts unacknowledged frames immediately, waits `start_delay_s` (10 s default) in listen-only while vehicle modules wake up, and trips a listen-only circuit breaker on repeated bus-offs when guards are enabled.
  - **Safe Bus Defaults** action in the portal resets bus-safety parameters in one click without erasing Wi-Fi, display settings, or learned CAN signals.
- **Deep Sleep & Instant Bus Wake**
  - Enters microamp ESP32-S3 deep sleep after 90 s of CAN inactivity (with portal client timeout protection so a parked phone in range cannot flatten the car battery) and wakes on the first CAN RX pulse on RTC `GPIO 4`.
- **Trouble Codes (DTC), Clear & Oil Service Tracking**
  - Reads stored, pending, and permanent trouble codes from ECM (`0x7E0`) and TCM (`0x7E1` / `0x7DF`), translates codes via the shared `DtcText.h` dictionary, displays them on both screens and in the portal, and supports stationary DTC clearing.
  - Tracks distance to next oil service directly from the ECU's SSM2 odometer (`0x10E`), lighting an amber spanner warning on the screens within 500 km of service.
- **8 MB Drive Logger & Wire-Level Raw CAN Recorder**
  - **Drive Logger (`DriveLog`):** Records user-selected channels at up to 20 Hz to `/log/NNNNN.tlg` on a dedicated 8 MB LittleFS partition with automatic oldest-file rotation and in-browser CSV conversion.
  - **Raw Bus Recorder (`RawRec` v2):** Captures every 11-bit, 29-bit, remote, and anomalous-DLC frame plus TWAI error-code-capture (`ECC`) events and flash/reset blind windows at ~1,250+ fps; `master/tools/canrec.py` converts captures to standard `candump` logs.
- **Dual-Slot Wi-Fi OTA Updates with Automatic Bootloader Rollback**
  - Uploads signed/marked (`FW_MARK`) master firmware over Wi-Fi while stationary into the inactive OTA slot (`app0`/`app1`). New firmware runs on trial for 30 s with the portal live before confirming; any crash or reset rolls back automatically to the previous working slot, preserving all settings and learned signals.

---

## 3. Wireless Display Nodes & Gauge Studio

### Verified Capabilities

- **Two Hardware Form Factors, One Shared UI & Wire Contract**
  - **Screen 1 — 1.28" Round GT Pod (`screens/screen1-round`):** ESP32-C3 + 240×240 GC9A01 IPS (80 MHz SPI DMA) + CST816S capacitive touch + runtime-discoverable glove-friendly side button + parametric 3D-printable magnetic dash-stalk housing (`enclosure/`).
  - **Screen 2 — 4.3" Widescreen Dash Cluster (`screens/screen2-cluster`):** Guition JC4827W543 (`ESP32-S3-WROOM-1-N4R8`, 8 MB PSRAM) + 480×272 NV3041A Quad-SPI IPS + GT911 touch with axis-independent gesture calibration.
- **Rich Instrument & Driving Screen Types (50 fps LVGL 8)**
  - **GT Gauges & Splits:** `dash` / `cluster` (hero needle dial + digital readout + stacked sidebars), `arc_gauge`, `meter_gauge` (classic motorsport needle tach/boost), `bars` (6-channel horizontal comparison bars on cluster), `quad` (2–4 cells on round, up to 8 auto-grid cells on cluster), `text_list`, `chart` (live rolling trend), and `diag` (FPS, packet health, PSRAM/LVGL heap, live GPIO scanner).
  - **G-Meter (`gmeter`):** Live lateral & longitudinal G friction circle (taught from stability control CAN frames or derived automatically from speed slope and yaw/steering).
  - **Performance Timers (`perf`):** Self-arming `0–100 km/h`, rolling `80–120 km/h`, and standing `1/4 mile` timers computed on the Master's monotonic packet timestamps.
  - **Parking & Trajectory Views (`park` & `car`):** Live steering-wheel lock angle indicator (`STRAIGHT` center band) and top-down vehicle silhouette showing individual open doors (`FL`/`FR`/`RL`/`RR`), trunk, hood, corner turn lamps, headlights, front wheel angle, and single-track kinematic corner paths forward or in reverse.
- **Rule-Driven Automatic Screen Switching (`AutoScreen`)**
  - Any screen can define `show_when` and `back_now_when` conditions on gear (`P`, `R`, `N`, `D`) or any telemetry metric (`>`, `<`, `>=`, `<=`, `==`, `!=`) with hold debounce, max duration, return delay, and swipe-only exclusion (`"swipe": false`).
  - Ships with ready-to-upload `daily.json` (auto-reverse trajectory + door/park car overview) and `race.json` (shift/over-rev/over-temp auto-focus, standing-launch timer trigger, hard-braking G-meter trigger).
- **Dual-Path Safety Alarms: Global Watchdog vs. Per-Gauge Thresholds**
  - **Global Watchdog:** Continuously evaluates raw unsmoothed sensor values in the background across every metric in `watchdog.items` even when that metric is not on the active screen. Raises a pulsing critical or steady warning overlay card; tap to mute for 30 s while any new fault or critical escalation re-arms immediately.
  - **Telltale Warning Strip & Check-Engine Cards:** Vector-rendered warning icons (`Palette.h` reference cyan/amber/red scheme), loss-resilient turn/hazard indicators, oil-service spanner, and cycling plain-English DTC cards.
- **Compiled-In Gauge Studio Web Portal**
  - Hold touch 5 s (or side button 2.5 s) to launch `Telemetry-Gauge-Config` (`http://192.168.4.1`).
  - Live circular or widescreen canvas preview, drag-free screen builder, watchdog/lamp editors, live Day/Night backlight sliders, custom LVGL `.bin` background uploader, and **streamed-to-flash layout saving** (~1.5 KB peak RAM overhead, preserving local touch calibration and Wi-Fi channel across shared layout uploads).

### Experimental Display Capabilities

- **Top-Down `car` Screen on 4.3" Cluster (`screen2-cluster`)** *(Experimental)*
  - Selectable in Gauge Studio and tested in the host simulator, but excluded from automatic layout v6 migration on the 4.3" board because its `lv_line` allocations consume ~6 KB of internal LVGL heap.
