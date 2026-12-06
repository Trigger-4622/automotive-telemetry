# System Architecture & Hardware Reference

## 1. Architectural Doctrine — "Data Firehose" + "Intelligent Canvas"

Automotive Telemetry strictly separates **vehicle protocol acquisition** from **human-machine interface rendering**:

```mermaid
flowchart LR
    subgraph Car["Vehicle OBD-II Port"]
        CAN["500 kbps HS-CAN<br/>Broadcast + ISO-TP<br/>OBD-II / SSM2 / UDS / KWP"]
        KLINE["K-Line (Phase 3)<br/>OBD Pin 7 · UART1"]
    end

    subgraph Master["Master Node (ESP32-S3 · 16 MB Flash)"]
        RX["TWAI RX + Bus Guard<br/>Error-Passive / Listen-Only"]
        POLL["Single-Flight Arbiter<br/>SSM2 + OBD-II + DTCs"]
        LEARN["Signal Learner & Verifier<br/>+ Teach-by-Doing"]
        STORE["Metric Store<br/>Engineering Units"]
        LOG["8 MB Logs Partition<br/>DriveLog (.tlg) + RawRec"]
        PORTAL["Master Web Portal<br/>Wi-Fi AP + OTA Rollback"]
        ELM["Smart BLE ELM327 Bridge<br/>Zero-Spam Cache + Coalescer"]
    end

    subgraph Listeners["Wireless Listener Platform (~100 m ESP-NOW + BLE)"]
        S1["Screen 1 · 1.28&quot; Round Pod<br/>ESP32-C3 · GC9A01 240×240<br/>LVGL 8 + Gauge Studio"]
        S2["Screen 2 · 4.3&quot; Dash Cluster<br/>ESP32-S3 · NV3041A 480×272 QSPI<br/>LVGL 8 + Gauge Studio"]
        RELAY["Chassis Relay / Sprayer / Fan Nodes<br/>Zero Firewall Wiring"]
        HOME["Home / Garage Base Station (~100 m)<br/>ESP32 -> Home Assistant / MQTT<br/>Arrival + DTC / Oil / Battery Alerts"]
        PHONE["Phone OBD Apps (Car Scanner / Torque)<br/>BLE GATT FFF0 + FFE0 (&quot;OBDII&quot;)"]
    end

    CAN <--> RX
    KLINE -.-> POLL
    RX --> LEARN --> STORE
    POLL <--> RX
    POLL --> STORE
    STORE --> LOG
    STORE --> ELM
    ELM <--> POLL
    ELM == "BLE GATT" ==> PHONE
    STORE == "ESP-NOW Broadcast (Ch 1)<br/>Multi-Frame Bursts <= 250 B" ==> S1 & S2 & RELAY & HOME
```

| Responsibility | Master Node (`master/`) | Display Nodes (`screens/*`) |
|---|---|---|
| **Knows the vehicle** | **Yes** — CAN bitrates, OBD-II PIDs, SSM2 addresses, bit scaling, DTC polling | **Never** — zero vehicle-specific code |
| **Knows the UI** | **Never** — publishes standardized floats & flags | **Yes** — `layout.json`, LVGL widgets, themes, watchdog, auto-screen rules |
| **Radio behavior** | Connectionless broadcast transmitter (`FF:FF:FF:FF:FF:FF`) | Pure passive listener (zero airtime cost per added screen) |
| **Configuration UI** | Embedded 5-tab **Master Web Portal** (`192.168.4.1`) | Embedded 5-tab **Gauge Studio** (`192.168.4.1`) |
| **Persistence** | `/config.json` (1.5 MB `spiffs` LittleFS) + 8 MB `logs` partition | `/layout.json` + touch calibration on LittleFS (never `uploadfs`!) |

The **only** shared runtime coupling across all three firmwares is [`MasterPacket.h`](../master/include/MasterPacket.h) (wire format + metric IDs) and [`DtcText.h`](../master/include/DtcText.h) (trouble-code dictionary), verified byte-identical on every commit by [`scripts/check_sync.py`](../scripts/check_sync.py).

---

## 2. Wire Contract (`MasterPacket.h`)

Each ESP-NOW frame is a packed little-endian `MasterTelemetryPacket` capped below the 250-byte ESP-NOW v1 hard limit (enforced at compile time so v1/v2 peers never fragment or drop silently):

```text
┌──────────────┬──────────────┬──────────────┬──────────────────────────────────┐
│ sequence_id  │ timestamp_ms │ metric_count │ metrics[0 .. metric_count - 1]   │
│ uint32 (4 B) │ uint32 (4 B) │ uint8  (1 B) │ N × 7 B (max 28 entries = 205 B) │
└──────────────┴──────────────┴──────────────┴──────────────────────────────────┘
Each MetricEntry (7 B): uint16 metric_id · float value · uint8 flags
```

- **Unlimited channel count via multi-frame bursts:** When more than 28 metrics are active, the Master splits them across consecutive valid packets in a burst; displays merge incoming entries into `TelemetryStore` by `metric_id`.
- **Change-driven + sub-5 ms event-driven state wakeups + discrete state repeats:** Only changed channels (plus a 300 ms keep-alive well inside the displays' 1,500 ms stale timeout) are transmitted. Discrete switches and gear positions (`0x12xx`, `0x21xx`, `GEAR_LEVER`) wake `broadcastTask` immediately (`< 5 ms`, coalescing simultaneous switch bits) and ride in the next three scheduled bursts (`STATE_REPEATS = 3`) so unacknowledged packet loss never misses a turn-signal flash. ESP-NOW defaults to `6 Mbps` OFDM (`espnow_rate = 6`, ~0.42 ms airtime — 4× shorter 2.4 GHz RF and 3.3 V rail load for cabin displays + BLE coexistence), with `1 Mbps` long-range (`espnow_rate = 1`, ~100 m) selectable in Portal Advanced Settings.
- **Metric ID namespaces:**
  - `0x01xx` / `0x03xx` — Standard SAE J1979 OBD-II Mode 01 PIDs
  - `0x04xx` — Packed multi-ECU diagnostic trouble codes (`DTC_TOTAL`, `DTC_1..8`)
  - `0x10xx` — Powertrain & chassis engineering channels (boost, AFR, wheel speeds, steering, lateral/longitudinal G, gear lever, ATF temp, turbine RPM)
  - `0x11xx` — 12 V electrical & charging system (battery current, SOC, SOH, alternator load)
  - `0x12xx` — Body & cockpit state switches (turn lamps, doors, trunk, hood, handbrake, seatbelt, reverse, torque-converter lockup)
  - `0x1Fxx` — System & service channels (oil-change `SERVICE_KM`, night-sense)
  - `0x20xx` / `0x21xx` — Subaru SSM2 extended engine parameters & ECU switches
  - `0x30xx` — 16 user-named custom channels (`CUSTOM_1..16`)

---

## 3. Hardware Specifications & Pinouts

### 3.1 Master Node (`master/`)
- **MCU:** ESP32-S3 DevKitC-1 (16 MB Quad-SPI Flash, native USB / CH343 bridge)
- **Partition Layout (`partitions_16mb.csv`):** Dual OTA slots (`app0` / `app1`), `spiffs` settings LittleFS (`0x670000`, 1.5 MB — preserved across every update), and `logs` LittleFS (upper 8 MB for `.tlg` drive logs and `RawRec` captures).
- **CAN Transceiver:** 3.3 V automotive transceiver (`SN65HVD230` with `RS -> GND`, or `TJA1051T/3`). **Never** use a 5 V-only `TJA1050`/`MCP2551` directly on 3.3 V ESP32-S3 pins, and **remove/open** any on-board 120 Ω termination resistor.

| ESP32-S3 Pin | Signal | Connection & Notes |
|---|---|---|
| `GPIO 5` (`CAN_TX_GPIO`) | TWAI TX | Transceiver `CTX` / `TXD` — **fit an external 10 kΩ pull-up to `3V3`** to keep the bus recessive during hardware brownout resets |
| `GPIO 4` (`CAN_RX_GPIO`) | TWAI RX + Wake | Transceiver `CRX` / `RXD` (RTC-capable wake pin from deep sleep) |
| `GPIO 0` (`BOOT_BUTTON_GPIO`) | Rescue Button | Hold 3 s while running to re-enable Wi-Fi AP if `portal_on` was turned off |
| `GPIO 6` (`NIGHT_LDR_GPIO`) | Ambient LDR | Optional ADC1 divider (default night mode uses the vehicle's own light switch over CAN/SSM2) |
| *Reserved (Phase 3)* | `UART1` K-Line | Planned `L9637D` / `MC33660` transceiver to OBD-II Pin 7 + `ADC1` battery voltage sense |
| `3V3` / `GND` / `5V VIN` | Power | Automotive-rated 12 V → 5 V buck converter (load-dump protected, 500 mA fused) from OBD-II Pin 16 (`+12 V`) & Pins 4/5 (`GND`); CANH → Pin 6, CANL → Pin 14 |

### 3.2 Display Nodes (`screens/`)

| Specification | Screen 1 — Round Pod (`screen1-round/`) | Screen 2 — Dash Cluster (`screen2-cluster/`) |
|---|---|---|
| **Board** | ESP32-2424S012 (`ESP32-C3` single-core RISC-V, 4 MB flash) | Guition `JC4827W543C` (`ESP32-S3-WROOM-1-N4R8`, dual-core, 4 MB flash, 8 MB OPI PSRAM) |
| **Display Panel** | 1.28" Circular `GC9A01` IPS, `240×240`, 4-wire SPI @ 80 MHz (`LovyanGFX`) | 4.3" Landscape `NV3041A` IPS, `480×272`, Quad-SPI @ 26.67 MHz (`Arduino_GFX`) |
| **Panel Pins** | `SCLK 6`, `MOSI 7`, `CS 10`, `DC 2`, `BL 3` | `SCLK 47`, `D0 21`, `D1 48`, `D2 40`, `D3 39`, `CS 45`, `BL 1` |
| **Touch Controller** | `CST816S` I2C (`SDA 4`, `SCL 5`, `INT 0`, `RST 1`) | `GT911` I2C (`SDA 8`, `SCL 4`, `INT 3`, `RST 38`, measured-axis `TouchCal`) |
| **Physical Button** | `GPIO 9` side button (runtime discoverable via `DIAG` screen) | Optional external GPIO button (configured in Gauge Studio) |
| **Enclosure** | Parametric OpenSCAD magnetic stalk/wedge pod (`enclosure/`) | Integrated bezel / dash mount |

---

## 4. Three-Tier Verification & Simulation Stack

Every firmware change is validated before ever touching a vehicle:

1. **Sync & Contract Gate (`scripts/check_sync.py`):** Verifies byte-identical `MasterPacket.h`, `DtcText.h`, shared UI modules, `Palette.h` colors, telltale icons, and generated portal/studio assets across all three projects.
2. **Deterministic Host Simulators (`python scripts/test_all.py`):**
   - **`master/test_host`:** Compiles the unmodified Master C++ firmware against a deterministic FreeRTOS scheduler (`sim_rtos`) and virtual vehicle (`sim_bus`) modeling TWAI error counters, Espressif's listen-only erratum, ECM (`0x7E0`) + TCM (`0x7E1` P1718 watchdog) + body/meter/29-bit computers, LittleFS flash faults, radio packet loss, and real-car config fixtures + Node.js `portal_teach` tests.
   - **`screens/*/test_host`:** Compiles the unmodified Display UI + `TelemetryStore` + `ConfigManager` against real **LVGL 8.4**, rendering PNG screenshots of every screen, layout (`daily`, `race`), telltale, and alert into `test_host/shots/`, computing 32-bit ESP32 TLSF heap budgets (`-m32`), and testing Gauge Studio in Node.js (`studio_tests.js`).
3. **Dual-Core ESP32-S3 QEMU Emulation (`master/test_qemu`):** Runs the real Xtensa ESP32-S3 ELF binary across both emulated cores with real FreeRTOS stacks, heap pressure tests (`--upload`), bootloader OTA rollback trials (`--ota`), and full candump drive-log replays (`--replay`).
