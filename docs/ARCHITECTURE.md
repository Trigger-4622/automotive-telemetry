# Architecture and hardware reference

## 1. Split between master and listeners

The master node knows about CAN IDs, OBD-II PIDs, and Subaru SSM2 addresses. Displays and other wireless listeners know none of that. They read packed float values from [`MasterPacket.h`](../master/include/MasterPacket.h).

```mermaid
flowchart LR
    subgraph Car["OBD-II port"]
        CAN["HS-CAN, 500 / 250 / 125 / 1000 kbps<br/>Broadcast + ISO-TP<br/>OBD-II 11/29-bit / SSM2 / UDS / KWP"]
        KLINE["K-line / J1850 (opt-in)<br/>ELM327-type chip or K-line transceiver · UART2"]
    end

    subgraph Master["Master node (ESP32-S3, 16 MB)"]
        RX["TWAI RX + bus guard<br/>error-passive / listen-only"]
        POLL["Single-flight arbiter<br/>SSM2 + OBD-II + DTCs"]
        LEARN["Learner + Teach-by-Doing"]
        STORE["Metric store"]
        LOG["8 MB logs + PSRAM black box"]
        PORTAL["Web portal (192.168.4.1)"]
        BT["BT ELM327 (opt-in)"]
    end

    subgraph Listeners["ESP-NOW listeners (~100 m, ch 1)"]
        S1["1.28&quot; round x2<br/>ESP32-C3, 240x240"]
        S2["4.3&quot; console<br/>ESP32-S3, 480x272 QSPI"]
        RELAY["Chassis relay nodes"]
        HOME["Home / garage MQTT"]
    end

    CAN <--> RX
    KLINE -.-> POLL
    RX --> LEARN --> STORE
    POLL <--> RX
    POLL --> STORE
    STORE --> LOG
    STORE --> BT
    STORE == "FF:FF:FF:FF:FF:FF<br/><= 205 B bursts" ==> S1 & S2 & RELAY & HOME
```

The only shared runtime headers across all three projects are [`MasterPacket.h`](../master/include/MasterPacket.h) and [`DtcText.h`](../master/include/DtcText.h). [`scripts/check_sync.py`](../scripts/check_sync.py) checks they stay byte-identical along with shared UI modules, palette colors, lamp icons, and generated web pages.

---

## 2. Wire format (`MasterPacket.h`)

Each ESP-NOW frame is a packed little-endian `MasterTelemetryPacket` kept inside the 250-byte ESP-NOW v1 limit (enforced with `static_assert`):

```text
+--------------+--------------+--------------+---------------------------------+
| sequence_id  | timestamp_ms | metric_count | metrics[0 .. metric_count - 1]  |
| uint32 (4 B) | uint32 (4 B) | uint8  (1 B) | N x 7 B (max 28 entries = 205 B)|
+--------------+--------------+--------------+---------------------------------+
MetricEntry (7 B): uint16 metric_id · float value · uint8 flags
```

- Flags: `bit 0` VALID, `bit 1` WARNING, `bit 2` CRITICAL, `bit 3` NIGHT (set globally on each entry).
- More than 28 active metrics are split across consecutive frames in a burst; listeners merge by `metric_id`.
- Values are sent when changed, plus a 300 ms keep-alive (screens mark values stale after 1.5 s). Switches and gear positions (`0x12xx`, `0x21xx`, `GEAR_LEVER`) repeat across the next two bursts to handle unacknowledged radio loss.
- ID ranges (`270` named entries in `master/tools/known_catalogue.py`):
  - `0x01xx` / `0x03xx`: OBD-II Mode 01 PIDs
  - `0x04xx`: ECM/TCM trouble codes (`DTC_TOTAL`, `DTC_1..8`)
  - `0x10xx`: Powertrain, chassis, CVT ratio/temp/slip, road pitch/roll/grade, power (`POWER_KW`), economy
  - `0x11xx`: 12 V battery and charging
  - `0x12xx`: Doors, lamps, handbrake, seatbelt, reverse, torque-converter lock-up
  - `0x1Fxx`: System and service (`SERVICE_KM`, night sense)
  - `0x20xx` / `0x21xx`: Subaru SSM2 measurements and ECU switches
  - `0x30xx`: Custom channels (`CUSTOM_1..16`)

---

## 3. Hardware and pinouts

### Master node (`master/`)
- **Board:** ESP32-S3 DevKitC-1 (16 MB flash; N16R8 with 8 MB octal PSRAM recommended for the black box and larger learner tables).
- **Partitions (`partitions_16mb.csv`):** Dual OTA slots (`app0`/`app1`), `spiffs` settings LittleFS (`0x670000`, 1.5 MB, preserved on update), and `logs` LittleFS (upper 8 MB).
- **Transceiver:** 3.3 V part only: `SN65HVD230` (`RS -> GND`, default `can_xcvr = 0`) or Adafruit CAN Pal (`TJA1051T/3`, `can_xcvr = 1` with `SLNT` pin). Remove or disable any 120 ohm terminator.

| ESP32-S3 pin | Signal | Notes |
|---|---|---|
| `GPIO 5` | `CAN_TX` (default) | Transceiver TXD; configurable via `can_tx`. Fit a 10 kOhm pull-up to `3V3`. |
| `GPIO 4` | `CAN_RX` / wake | Transceiver RXD; RTC wake from deep sleep; configurable via `can_rx`. |
| `GPIO 0` | `BOOT` button | Hold 3 s while running to turn `portal_on` back on. |
| `GPIO 6` | `NIGHT_LDR` (opt.) | ADC1 divider if not using the car's light switch over CAN/SSM2. |
| `GPIO 17 / 18` | `UART1 TX / RX` | Optional HC-05 Classic BT module (or planned Phase 3 K-Line transceiver). |
| `GPIO 7 / 8` | `HC-05 KEY / STATE` | Optional AT setup and phone-connection detection. |
| `GPIO 16 / 15` | `UART2 RX / TX` | Optional ELM327-type chip for K-line and J1850 cars, or a K-line transceiver (L9637D) the master drives itself (`chip_on`, `chip_kind`, `chip_rx`, `chip_tx`). |
| ADC1 GPIO (opt.) | Supply sense | OBD pin 16 through a divider (`vbat_pin`, `vbat_div`) for cars whose OBD port is silent until asked (`obd_wake`). |
| `OBD 6 / 14` | `CANH / CANL` | Twisted stub under ~30 cm. |
| `OBD 16 / 4, 5` | `+12 V / GND` | Permanently live pin 16 into a fused automotive 12 V to 5 V buck. |

### Display nodes (`screens/`)

| Item | Screen 1 (`screen1-round/`) | Screen 2 (`screen2-cluster/`) |
|---|---|---|
| Board | ESP32-2424S012 (ESP32-C3, 4 MB flash) | Guition JC4827W543C (ESP32-S3 N4R8, 4 MB flash, 8 MB OPI PSRAM) |
| Panel | 1.28" GC9A01 IPS, 240x240, SPI 80 MHz (`LovyanGFX`) | 4.3" NV3041A IPS, 480x272, QSPI 26.67 MHz (`Arduino_GFX`) |
| Panel pins | `SCLK 6`, `MOSI 7`, `CS 10`, `DC 2`, `BL 3` | `SCLK 47`, `D0 21`, `D1 48`, `D2 40`, `D3 39`, `CS 45`, `BL 1` |
| Touch | CST816S I2C (`SDA 4`, `SCL 5`, `INT 0`, `RST 1`) | GT911 I2C (`SDA 8`, `SCL 4`, `INT 3`, `RST 38`, measured-axis `TouchCal`) |
| Button | `GPIO 9` (overridable via `DIAG` scan) | Optional external active-low GPIO in Studio |
| LVGL pool | 56 KB internal | 2 MB in PSRAM (`psramLvglPoolAlloc`) |
| Build note | `before_reset = usb_reset` | Keep `qio_opi` and `flash_size = 4MB` |

Never run `pio run -t uploadfs` on either display: it replaces the settings partition (layout and touch calibration).

---

## 4. Verification stack

1. **`scripts/check_sync.py`:** Enforces byte-identical shared files, `Palette.h` colors in Gauge Studio, lamp icon tables, and up-to-date generated files (`WebPortal.cpp`, `StudioPage.h`, metric catalogue).
2. **Host simulators (`python3 scripts/test_all.py`):**
   - `master`, `master-psram` and `master-asan` (the same with AddressSanitizer): unmodified master firmware against a deterministic FreeRTOS mock (`sim_rtos`) and simulated car (`sim_bus`: TWAI error counters, listen-only erratum, ECM, TCM P1718 watchdog, other computers, VDC slope/bank, ELM327 app quirks, radio loss, flash faults), the portal over HTTP with phones that vanish (`sim_http`), random input (`fuzz_*`), plus Node.js `portal_teach` tests.
   - `screen1` and `screen2`: unmodified UI, `TelemetryStore`, and `ConfigManager` rendered with real LVGL 8.4 into PNGs (`test_host/shots/`), with 32-bit ESP32 TLSF heap estimates (`-m32`) and Node.js `studio_tests.js`.
3. **The owner's car (`scripts/owner_car_unchanged.py`):** Builds the master simulator from the checkout and from `main`, runs every scenario `main` has on both, and compares every CAN frame and ESP-NOW packet the 2010 Legacy's master sends, at the same moment (CI, on pull requests from `general`).
4. **QEMU (`master/test_qemu/`):** Real Xtensa ESP32-S3 binary running across both cores with real stacks, heap pressure tests (`--upload`), bootloader OTA rollback (`--ota`), PSRAM black box (`--psram --blackbox`), and candump drive replays (`--replay`).

---

## 5. Car types (forks)

One master firmware, compiled as one fork of a tree ([`vehicles/README.md`](../vehicles/README.md)): `generic` (any car with CAN OBD-II: the bitrate found by listening, 11- or 29-bit OBD-II identifiers, the make from the VIN), `subaru` (adds SSM2, pins 500 kbps and 11-bit identifiers) and `subaru/legacy-bm-2010` (adds the BM Legacy's body and chassis computers: the owner's car and the default build). A fork is a row of `PROFILES` in [`master/src/Vehicle.cpp`](../master/src/Vehicle.cpp), an environment in [`master/platformio.ini`](../master/platformio.ini) (`-D VEHICLE_PROFILE=...`) and a directory under `vehicles/` for its layouts, presets and notes; `check_sync.py` keeps the three together. The displays run the same firmware on every car: a fork's screens are its layouts.
