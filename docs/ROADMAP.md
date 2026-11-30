# Multi-Vehicle & Protocol Expansion Roadmap

Automotive Telemetry began on a **2010 Subaru Legacy B4 (5th-Gen BM, EJ204 + Lineartronic CVT, 500 kbps HS-CAN)** and proved its core architecture in daily driving: a bus-safe Master Node that combines passive CAN listening, diagnostic polling, autonomous signal learning, and an ESP-NOW broadcast firehose to completely vehicle-agnostic displays.

Because `MasterPacket.h` decouples vehicle acquisition from every display node, **expanding to new vehicles and protocols requires zero changes to the display firmware or Gauge Studio.** Every new bus protocol, ECU family, and physical layer lands purely in the Master Node and immediately feeds existing gauges, alerts, timers, and loggers.

```mermaid
flowchart LR
    P0["Baseline (Verified)<br/>2010 Legacy B4 (BM)<br/>HS-CAN + SSM2-CAN + OBD-II"] --> P1["Phase 1<br/>Subaru CAN Fleet<br/>2005–2024+ Chassis Packs"]
    P1 --> P2["Phase 2<br/>Full SSM Protocol Suite<br/>SSM2 TCM/DIT + SSM-III UDS + SSM1"]
    P2 --> P3["Phase 3<br/>K-Line Hardware & Stack<br/>1999–2008 SSM2 K-Line + ISO 9141 / KWP"]
    P3 --> P4["Phase 4<br/>Universal Generic OBD-II<br/>Any 1996+/2001+ Vehicle + OpenDBC"]
```

---

## Phase 1 — Broader Subaru CAN Fleet (2005–2024+)

**Goal:** Turn single-car Subaru CAN support into out-of-the-box multi-generation Subaru coverage across EJ, EZ, FA, FB, and EE-diesel platforms, while hardening the passive learner for every Subaru CAN layout.

### 1.1 Subaru CAN Generation Profiles (`master/configs/`)
Subaru's 500 kbps high-speed CAN bus falls into four main broadcast families:

| Family | Chassis / Models | Broadcast ID Set | Key Work Items |
|---|---|---|---|
| **Gen 1 CAN (Early HS-CAN)** | 2005–2009 Legacy/Outback (`BL`/`BP`), 2008–2014 WRX/STI (`GR`/`GV`), 2009–2013 Forester (`SH`), Tribeca | `0x410`, `0x412`, `0x512`, `0x600` early Denso/Hitachi CAN | Seed preset from `open-can-db` + SSM2 cross-verification |
| **Gen 2 CAN (BM/BR Reference)** | 2009–2014 Legacy/Outback (`BM`/`BR`), Exiga (`YA`) | `0x002`, `0x231–0x253`, `0x331–0x351`, `0x431–0x4B1`, `0x705–0x706` | **Verified baseline** (`subaru_2009_legacy_b4_ej204.json`); finish hardware sign-off of `0x750` BIU blocks |
| **Gen 3 CAN (Pre-SGP)** | 2012–2016 Impreza/XV (`GP`/`GJ`), 2014–2018 Forester (`SJ`), 2015–2021 WRX/STI (`VA`), 2013–2020 BRZ (`ZC6`) | `0x002`, `0x0D0–0x0D4`, `0x140–0x15A`, `0x280–0x282`, `0x360–0x378` | Convert QEMU-tested Impreza & Forester maps into shipping JSON presets |
| **Gen 4 CAN (SGP / Global Platform)** | 2017+ Impreza/Crosstrek (`GK`/`GT`/`GU`), 2019+ Forester (`SK`), 2020+ Legacy/Outback (`BW`/`BT`), 2022+ WRX (`VB`), 2022+ BRZ (`ZD8`) | Gatewayed OBD-II port + UDS diagnostic modules (`0x740–0x7E7`) | Handle Central Gateway (`CGW`) filtering at the DLC; auto-pivot to fast diagnostic polling when raw broadcast frames are gated |

### 1.2 Learner & Chassis Auto-Detection Upgrades
- **Bit-Width Disambiguation (`12-bit` vs `14-bit` / `16-bit`):** Fix the QEMU-identified Forester edge case where a drive staying below 4,095 rpm learns a 12-bit slice of a 14-bit RPM field (`0x140`), preferring byte-aligned / standard Subaru bit widths when $R^2$ ties.
- **Vehicle Speed vs. Single-Wheel Speed Selection:** Prefer composite vehicle speed (`0x0D1` / `0x333`) over individual wheel speed (`0x0D4` / `0x334`) when multiple candidates match whole-km/h OBD-II speed, eliminating slight turn-radius error.
- **Zero-Offset Anchoring at Stop/Engine-Off:** Anchor linear regression intercept at `0` for unsigned physical quantities (`RPM = 0`, `Speed = 0`) so integer-quantized OBD references never leave a `-0.8 km/h` or `+8 rpm` standing offset.
- **Automatic Preset Recommendation:** Match `(VIN WMI/line, SSM SYS_ID/ROM_ID, active CAN ID fingerprint)` on first plug-in and offer the matching Subaru chassis preset in the Master Web Portal.

---

## Phase 2 — Multi-Version Subaru Select Monitor (SSM) Protocols

**Goal:** Decouple the SSM application layer from ISO-TP CAN and expand coverage across older, turbo/DIT, transmission, and newer UDS-based Subaru ECUs.

### 2.1 Transport-Independent SSM2 Codec (`Ssm2Codec`)
- Refactor [`master/src/Ssm2.cpp`](../master/src/Ssm2.cpp) into:
  1. **`Ssm2Codec` (Application Layer):** Builds and parses `0xAA` (ECU Init), `0xA8` (Read Addresses, single `0x00` and continuous push `0x01`), `0xA0` (Read Block), and `0xB8`/`0xB0` (Write, gated for safe diagnostics only), plus capability-bit filtering and scaling formulas.
  2. **`SsmTransport` Interface:** Implemented first by `IsoTpCanTransport` (`0x7E0`/`0x7E8`, `0x7E1`/`0x7E9`) and ready for `KLineSsmTransport` (`0x80 <dst> <src> <len> ... <sum>`) in Phase 3.

### 2.2 Expanded SSM2-over-CAN & Multi-Controller Polling
- **TCM / CVT SSM2 Polling (`0x7E1` → `0x7E9`):** Poll Subaru 4AT / 5AT (`5EAT`) and Lineartronic CVT (`TR580` / `TR690`) extended parameters via SSM2 `0xA8` (ATF/CVTF temperature, turbine/primary/secondary pulley speeds, line pressure, lock-up duty, slip RPM) alongside ECM `0x7E0`.
- **Direct-Injection & Turbo Parameter Pack (FA20DIT / FA24DIT / FB / EE20):** Expand the seeded capability table beyond classic EJ byte offsets to include DAM (Dynamic Advance Multiplier) / IAM (16-bit float/roughness scalings), intake & exhaust AVCS left/right, TGV position, high-pressure fuel rail pressure, oil temperature (`0x0113` / extended), and DPF soot/regen state.
- **Continuous Response Mode (`0xA8 0x01`, Opt-In):** On ECUs that support streaming responses, request one multi-address watch list and receive back-to-back ECU pushes at maximum bus cadence without repeating request frames.

### 2.3 SSM-III / SSM4 over UDS (`ISO 14229` Services `0x22` & `0x2A`)
- Newer Denso/Hitachi ECUs (late-VA/SGP FA24, FB25D, hybrid e-Boxer) expose manufacturer telemetry via **UDS `ReadDataByIdentifier` (`0x22 <DID_H> <DID_L>`)** rather than legacy `0xA8` 24-bit memory reads.
- Add a first-class UDS DID poll table (`RtUdsDid`) sharing `isoExchange()` and publishing into the exact same `METRIC_ID_*` slots (`0x01xx`, `0x10xx`, `0x20xx`).
- Graduate the experimental **BIU (`0x750`) & Multi-ECU Scanner (`Computers.*`)** to production after in-car verification across BM/BR, SJ/VA, and SGP vehicles.

### 2.4 SSM1 Legacy Protocol Investigation (Pre-1999 Subarus)
- Scoped optional module for 1990–1998 OBDI / early OBD-II Subarus (`GC8` WRX/STI, `BD`/`BG` Legacy, `SF` Forester): `1953.125 bps` (`8E1`) serial command `0x78 <addr_hi> <addr_lo> 0x00` read loop, mapped into standard `MasterPacket.h` metrics (requires level-shifted TTL / Select Monitor port adapter).

---

## Phase 3 — K-Line Hardware & Protocol Stack (ISO 9141-2 & KWP2000)

**Goal:** Unlock every pre-CAN Subaru (1999–2007/2008 WRX, STI, Forester, Legacy, Outback, Baja) and lay the physical/transport foundation for pre-2008 OBD-II vehicles — **on the same ESP32-S3 Master Node**.

### 3.1 Unified CAN + K-Line Master Hardware (Master Rev 2)
Keep one unified ESP32-S3 Master hardware design supporting both physical buses simultaneously:

| Sub-circuit | IC / Interface | ESP32-S3 Pins | OBD-II Connector Pins |
|---|---|---|---|
| **High-Speed CAN** (existing) | `SN65HVD230` or `TJA1051T/3` (3.3 V IO) | `GPIO 5` (TX), `GPIO 4` (RX / RTC Wake) | Pin `6` (CANH), Pin `14` (CANL) |
| **K-Line (ISO 9141 / KWP / SSM2)** | `L9637D` or `MC33660` (3.3 V logic `RX`/`TX`, automotive ISO 9141 transceiver) | `GPIO 17` (`UART1 TX`), `GPIO 18` (`UART1 RX`) | Pin `7` (K-Line) + `510 Ω` pull-up to switched/fused `+12 V` (`VBAT`), TVS transient clamp |
| **Battery / Ignition Sense** | Precision resistor divider + clamp (`100 kΩ / 22 kΩ`) | `GPIO 7` (`ADC1`) | Pin `16` (`+12 V` permanent) — enables safe cranking/alternator voltage wake & sleep on K-Line-only cars! |

> **Why `ADC` voltage sense matters on K-Line:** Unlike CAN, a K-Line bus sits silently at `+12 V` recessive when the ignition turns on until a diagnostic tool initiates communication. Monitoring battery rail rise (`> 13.2 V` charging or dV/dt wake) lets a K-Line car wake from deep sleep and shut down cleanly without draining Pin 16 when parked.

### 3.2 SSM2-over-K-Line (`4800 bps`, `8N1`)
- **No slow init required:** Subaru's native SSM2 K-Line protocol runs immediately at `4800 baud 8N1` using framed packets:
  `0x80 | <dst: 0x10 ECM / 0x18 TCM> | <src: 0xF0> | <len> | <payload...> | <sum8>`
- Plug straight into Phase 2's `Ssm2Codec`: `0xBF` / `0xAA` ECU init, capability bitmap discovery, and multi-address `0xA8` reads (up to ~12–18 fast parameters at ~5–10 Hz within 4800-baud byte budget).
- Handles automatic TX local-echo stripping (inherent to single-wire K-Line transceivers like `L9637D`), byte-timeout recovery, and ECM (`0x10`) + TCM (`0x18`) interleaving.

### 3.3 ISO 14230-4 (KWP2000) & ISO 9141-2 Transport State Machine
- **Fast Init (`ISO 14230-4`):** Reconfigure `UART1 TX` as GPIO, drive `TiniL = 25 ms` dominant low + `TiniH = 25 ms` recessive high with microsecond hardware timer precision, re-attach `UART1` at `10400 bps`, and exchange `StartCommunication` (`C1 33 F1 81 66`).
- **5-Baud Slow Init (`ISO 9141-2` & `ISO 14230-4`):** Bit-bang target address `0x33` at `5 bps` (`200 ms`/bit), switch to `10400 bps`, validate sync byte `0x55`, read `KB1`/`KB2` (`0x08 0x08` / `0x94 0x94` / `0x8F 0xEA`), transmit `~KB2`, and receive `~0x33` (`0xCC`).
- **Timing & Session Guard:** Enforce `P1..P4` inter-byte and inter-request intervals (`P3min = 55 ms` default, tighter when KWP timing negotiation allows) and automatic `TesterPresent` / PID `0x00` keep-alive before `P3max = 5000 ms` session drop.

---

## Phase 4 — Universal Generic OBD-II & Multi-Make Platform

**Goal:** Plug the Master Node into **any** 1996+ (US) / 2001+ (EU/JDM petrol) / 2004+ (diesel) vehicle and automatically deliver responsive gauges, trouble-code diagnostics, performance timers, and drive logging with zero per-car coding.

### 4.1 Automatic Multi-Protocol Vehicle Discovery (`AutoProtocolArbiter`)
When plugged into an unknown vehicle in `AUTO` mode, execute a non-intrusive discovery ladder:
1. **Passive CAN Listen (`500 kbps` → `250 kbps`):** Listen-only first (zero bus disturbance). Lock bitrate if valid frames appear.
2. **ISO 15765-4 CAN OBD-II Probe:**
   - 11-bit functional `0x7DF` (`0x7E8..0x7EF` replies) at locked bitrate (or `500 kbps` then `250 kbps`).
   - 29-bit extended functional `0x18DB33F1` (`0x18DAF100..0x18DAF1FF` replies — Honda, Fiat/Alfa, heavy-duty/commercial).
3. **Manufacturer Extensions (if matched):** Try Subaru SSM2 (`0xAA`) / UDS identification (`0x22 F1 90`) when VIN/ECU fingerprint matches.
4. **K-Line Fallback (if no CAN activity):** Try Subaru SSM2 `4800 bps` (`0x80 0x10 0xF0 0x01 0xBF 0x40`), then `ISO 14230-4` Fast Init (`10400 bps`), then `ISO 9141-2` / `KWP` 5-Baud Init (`0x33`).
5. Persist the winning protocol in `/config.json` for instant subsequent boots, with automatic re-probe if moved to a different vehicle.

### 4.2 Full SAE J1979 / ISO 15031-5 Generic OBD-II Polish
- **Complete PID Support Chain (`0x00` → `0x20` → `0x40` → `0x60` → `0x80` → `0xA0` → `0xC0`):** Automatically enable supported standard PIDs (boost calculated from `MAP - BARO` when `BARO` `0x33` is present, lambda/AFR from `0x24..0x2B` / `0x34..0x3B` wideband O2 sensors, oil temp `0x5C`, fuel rate `0x5E`, hybrid battery SOC `0x5B`, transmission temp where standardized).
- **Multi-PID Single-Frame Packing (`ISO 15765-4`):** Request up to 6 supported PIDs in a single CAN Mode `01` frame (`01 0C 0D 05 11 0B 0F`) on ECUs that support packed Mode `01` queries — multiplying effective OBD-II update rate by **3× to 5×** on cars without passive CAN maps!
- **Universal Passive CAN Learning on Any Make:** On any CAN-bus car (Toyota, Mazda, Honda, VW/Audi, BMW, Ford, Hyundai/Kia), the existing **Signal Learner** and **Teach by Doing** work out of the box — automatically migrating RPM, speed, throttle, coolant, steering, gear lever, doors, and turn signals off diagnostic polling and onto 50–100 Hz broadcast frames.

### 4.3 Open Wireless Slave Ecosystem & Community Tooling
- **Home / Garage Base Station (`nodes/home-station/`):** Reference ESP32 receiver firmware that listens on the Master's ESP-NOW channel from inside a garage/house (~100 m range) and bridges incoming packets to **Home Assistant (MQTT Auto-Discovery)** — triggering arrival automations and pushing alerts for stored/pending DTCs, oil-service reminders (`SERVICE_KM`), low battery voltage, and fuel level the moment the car pulls into the driveway.
- **Wireless Car Relay / Actuator Node (`nodes/relay-controller/`):** Configurable ESP32 slave template that switches MOSFETs/relays or PWM outputs from any `MasterPacket.h` metric rule (e.g., intercooler water spray on `BOOST` + `IAT`, auxiliary ATF/radiator fan, active exhaust valve, or camera record trigger) with zero firewall wiring.
- **`opendbc` Importer (`master/tools/dbc_to_config.py`):** Convert comma.ai `opendbc` `.dbc` vehicle files directly into uploadable Master signal presets (`master/configs/`).
- **Community Preset Library & Browser Web-Flasher:** Host community-contributed vehicle JSON configs and one-click `ESP Web Tools` USB flashing directly on GitHub Pages.

---

## Suggested Starting Entry Points

When you are ready to pick the first milestone, each track below is self-contained and testable in the host simulator before touching the car:

1. **Track 1A — Learner & Subaru CAN Preset Pack (Phase 1):** Fix the 12-vs-14-bit RPM width, wheel-vs-vehicle speed tie-breaker, and zero-stop intercept in `Learner.cpp`, and ship ready-to-upload presets for Gen 1 (`BL`/`BP`/`GR`) and Gen 3 (`GP`/`GJ`/`SJ`/`VA`) Subarus + auto-detection by ECU ID / CAN census.
2. **Track 1B — Hardware Sign-Off of BIU & Multi-ECU Scanner (Phase 0 → Verified):** Validate `0x750` BIU blocks, CVT fluid temp (`0x7E1` `22 10 17`), and multi-ECU DTC reads on your Legacy B4 so they graduate from *Experimental* to *Verified*.
3. **Track 2A — Transport-Agnostic `Ssm2Codec` + TCM SSM2 Polling (Phase 2):** Split `Ssm2.cpp` into `Ssm2Codec` + `IsoTpCanTransport` (prepping K-Line for free!) and add `0x7E1` TCU SSM2 polling + FA/FB extended parameter support.
4. **Track 3A — K-Line Transceiver Bring-Up & SSM2-over-K-Line (Phase 3):** Add `UART1` K-Line driver (`L9637D`/`MC33660` pinout + simulator mock) and run `Ssm2Codec` at `4800 bps` against simulated 2002–2007 WRX/Forester/Legacy ECUs.
5. **Track 4A — Multi-PID Packed CAN OBD-II & 250k/29-bit Auto-Detect (Phase 4):** Add multi-PID Mode `01` batching (3–5× faster generic OBD-II gauges) and `500k/250k` + `11-bit/29-bit` auto-discovery.
6. **Track 4B — Home / Garage MQTT Base Station & Wireless Relay Node (Platform Ecosystem):** Build a plug-and-play `nodes/home-station/` ESP32 receiver with Home Assistant MQTT auto-discovery (~100 m driveway catch + DTC/service alerts) and a rule-driven wireless relay slave.
