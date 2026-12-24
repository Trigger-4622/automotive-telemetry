# Smart Bluetooth LE ELM327 Bridge (`master/src/Elm327.*`)

> **Status:** Complete (Simulator & ESP32-S3 Firmware Verified;Experimental until live-car sign-off, per repository grading in [`docs/FEATURES.md`](../docs/FEATURES.md)).

The Master Node (`ESP32-S3`) includes a built-in, bus-safe **Bluetooth Low Energy (BLE) ELM327 v1.5 server** that lets standard smartphone and tablet OBD apps (**Car Scanner ELM OBD2**, **Torque Pro**, **OBD Fusion**, **Infocar**, **RealDash**, etc.) connect directly to the Master Node **at the same time** as wireless ESP-NOW displays — **without** wiring a Y-splitter or adding a second ESP32 on the CAN bus.

Unlike a dumb \$10 ELM327 clone that blindly floods `0x7DF` / `0x7E0` with every request an app sends, the Master acts as a **zero-spam caching proxy**: if the car already broadcast the value passively on CAN, or if the Master's own `OBD-II` / `SSM2` / `Learner` engine read it moments ago, the Master synthesizes the exact SAE J1979 / ISO 15765-4 response in RAM with **zero CAN frames transmitted**.

---

## 1. Why Run on the Existing Master Instead of a Second ESP32?

Hooking a second standalone ELM327 adapter or a second ESP32 onto the same OBD-II port creates a classic **two-scantool collision hazard**:

1. **ISO-TP Interleaving Corruption:** Both nodes transmit physical/functional requests (`0x7DF` / `0x7E0` / `0x7E1`) and emit ISO-TP Flow Control (`0x30`) frames against `0x7E8` / `0x7E9`. Without a shared mutex, concurrent multi-frame reads (VIN `09 02`, SSM2 `0xA8` batches, or DTC scans) corrupt each other mid-transfer and can trigger ECU/TCM communication fault codes (such as Subaru CVT `P1718`).
2. **Unprotected Error Frames:** Off-the-shelf ELM327 dongles transmit in error-active mode and ignore bus-settle delays or error storms.
3. **Duplicate Polling:** Both devices poll the ECU for RPM, speed, coolant, manifold pressure, and battery voltage that the Master already decodes passively at 50–100 Hz.

Running the ELM327 server directly inside the Master solves all three:
- **Shared Single-Flight Bus Lock (`diagBusLock`):** Any cache-miss query waits its turn cleanly behind in-flight SSM2, OBD-II, or DTC exchanges.
- **Full Hardware & Protocol Bus Guards (`diagGuardOk` + `masterTransmit`):** Inherits error-passive transmit confinement (`tx_passive`, `TEC >= 128`), listen-only erratum protection, `start_delay_s` power-on settle wait, and 250 ms quiet-bus abort.
- **Direct Memory Access:** Reads `MasterTelemetry`, `Learner`, `DiagCodes`, and the passive CAN identifier census in microseconds with zero bus traffic.

---

## 2. Dual-Profile BLE GATT Transport & Radio Coexistence

Phone OBD apps on iOS and Android expect one of two de-facto BLE UART GATT layouts. `Elm327.cpp` exposes **both simultaneously** under a single advertised peripheral (default name **`OBDII`**):

| BLE Profile | Service UUID | Notify / RX Char | Write / TX Char | Compatible Apps & Adapter Profiles |
|---|---|---|---|---|
| **Profile 1** | `0xFFF0` | `0xFFF1` (`READ \| NOTIFY`) | `0xFFF2` (`WRITE \| WRITE_NR`) | **Veepeak BLE / BLE+**, **Vgate iCar Pro BLE 4.0**, **Viecar** |
| **Profile 2** | `0xFFE0` | `0xFFE1` (`READ \| NOTIFY \| WRITE \| WRITE_NR`) | `0xFFE1` (shared) | **HM-10**, **LELink**, **OBDLink CX/generic BLE**, **Car Scanner**, **Torque** |

### Coexistence & Power Details
- **2.4 GHz Wi-Fi / ESP-NOW / BLE Coexistence:** Enables `esp_wifi_set_ps(WIFI_PS_MIN_MODEM)` and releases unused Classic BT controller RAM (`esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT)`) before initializing Bluedroid BLE so Channel-1 ESP-NOW gauge bursts, the Wi-Fi configuration portal, and BLE notifications share the ESP32-S3 radio cleanly.
- **Adaptive MTU Chunking:** Negotiates ATT MTU up to `247` bytes (`244 B` payload per notification) and automatically falls back to `20 B` chunks (`2 ms` inter-chunk pacing) for `MTU = 23` clients.
- **Deep-Sleep Hold (`elmClientConnected()`):** While a phone app holds an active BLE connection, `sleepCheck()` keeps the Master awake during brief engine-off KOEO diagnostic sessions, then shuts BLE down cleanly (`elmStop()`) before entering deep sleep once disconnected and the bus goes quiet.

---

## 2b. A Regular (Bluetooth Classic) Adapter: the HC-05 Link

A shop-bought Bluetooth OBD-II adapter is **Bluetooth Classic** (SPP). It shows in the phone's own Bluetooth list and pairs with PIN `1234`. The ESP32-S3 has only Bluetooth LE, which no phone lists in its Bluetooth settings. With **Bluetooth adapter = HC-05 module** (`elm_link` 1), a ~$3 HC-05 module on the master's UART1 is the adapter, and the same ELM327 engine answers through it. This works with **Android only**: iPhones never use Classic OBD adapters.

Running on the HC-05 has two side effects:
- the ESP32's own Bluetooth stays off, and its memory goes back to the heap at boot;
- the radio is left to Wi-Fi and ESP-NOW alone.

### Wiring (ZS-040 style HC-05 board)

| HC-05 pin | Master (ESP32-S3 DevKit) | Setting |
|---|---|---|
| VCC | 5V pin (the board's regulator takes 3.6-6 V) | |
| GND | GND | |
| TXD | GPIO 18 | `elm_rx` |
| RXD | GPIO 17 | `elm_tx` |
| EN / KEY *(optional)* | GPIO 7, or any free one | `elm_key` (-1 = not wired) |
| STATE *(optional)* | GPIO 8, or any free one | `elm_state` (-1 = not wired) |

- **Choosing pins.** Only free GPIOs are taken: 1, 2, 7-18, 21, 38-42, 47, 48. The CAN pair (4, 5), BOOT (0), the light sensor (6), flash, octal PSRAM, USB and the strapping pins are refused.
- **Voltage.** The HC-05's signal pins are 3.3 V, so they connect to the ESP32 directly.

### Setup, once

1. In the portal, open **Settings**:
   - tick *Act as a Bluetooth ELM327 adapter*;
   - set *Bluetooth adapter* to **HC-05 module**;
   - press **Save & reboot**.
   The Home tab then says *waiting for an app*.
2. Go to **Settings → Device → Set up the HC-05**. The module is given:
   - the Bluetooth name (`elm_name`, **OBDII**);
   - PIN **1234**;
   - the slave role;
   - 38400 baud, which the master saves as `elm_baud`.

   **With the KEY/EN wire,** the master puts the module into AT mode itself:
   1. KEY high gives "mini" AT mode at the module's data rate.
   2. `AT+RESET` with KEY still high restarts it in full AT mode at 38400.
   3. KEY low and `AT+RESET` return it to passing data.

   **Without the wire,** hold the module's button while the master powers up (its LED then blinks slowly), let go, and press Set up.

   Firmware 3.0 modules take the PIN in quotes; both forms are tried. The page shows what the module answered.
3. On the phone, open **Settings → Bluetooth** and pair **OBDII** (PIN `1234`). In the OBD app, choose a **Bluetooth** (not "Bluetooth LE") adapter and pick **OBDII**.

Without step 2, the module works as it comes: it is named "HC-05", its PIN is 1234, and it runs at 9600 baud (`elm_baud`'s default).

**How the master knows a phone is connected:** with the **STATE** pin wired (`elm_state`), the module says so. STATE (its PIO9) is high while a phone is connected:

- **A phone connects:** STATE has to stay high for a whole second before it counts, because some clones put their blinking LED on that pin instead.
- **The phone leaves:** the master knows the moment STATE goes low, and drops any half-typed command with it.
- **While a phone is connected:** **Set up the HC-05** is refused. KEY high would drop the phone, and the module takes no AT commands with a link up.

Without STATE wired, an app counts as connected while it has sent something in the last 30 s. Either way, a connection holds the master's sleep off.

## 3. Three-Tier Smart Cache & Anti-Spam Engine

```mermaid
flowchart TD
    APP["Phone OBD App over BLE<br/>(FFF0 / FFE0)"] --> PARSER["ELM327 AT + Hex Parser<br/>(elm327 FreeRTOS task)"]
    PARSER -->|AT Command| AT["AT State Machine<br/>ATZ / ATE0 / ATS0 / ATH1 / ATRV / ATSH / ATMA"]
    PARSER -->|Mode 01 Single or Multi-PID| T1{"Tier 1: Fresh in<br/>MasterTelemetry?"}
    T1 -->|Yes: age <= elm_fast_ms / elm_slow_ms| SYN["Synthesize SAE J1979 Bytes<br/>(0 CAN TX · cacheHits++)"]
    T1 -->|No| T2{"Tier 2: Fresh in<br/>Passive 7E8..7EF Sniffer?"}
    T2 -->|Yes| SYN
    T2 -->|No| COAL{"Recently Missed /<br/>Unsupported (< 2000 ms)?"}
    COAL -->|Yes| NODATA["Return NO DATA Immediately<br/>(0 CAN TX · coalesced++)"]
    COAL -->|No + diagGuardOk()| BUS["Single-Flight Bus Query<br/>diagBusLock() + masterTransmit()<br/>(busQueries++)"]
    PARSER -->|Mode 03/07/09/0A or Custom Header| RAW["DiagCodes Snapshot +<br/>16-Slot ISO-TP Raw Cache"]
    RAW -->|Cache Hit| SYN
    RAW -->|Cache Miss| BUS
```

### Tier 1 — Live `MasterTelemetry` & Subaru SSM2 Synthesis (`0` CAN TX)
- Inverse-encodes any metric in [`OBD_POLL_TABLE`](include/CanDecoderConfig.h) from floating-point engineering units back into exact SAE J1979 byte formulas (`A`, `A-40`, `(256A+B)/4`, signed trims, bit-packed flags, etc.).
- Supports **packed multi-PID Mode `01` requests** (up to 6 PIDs per frame, e.g., `01 0C 0D 05 11` for RPM + Speed + Coolant + Throttle), assembling a single ISO-TP response (`41 0C ... 0D ... 05 ... 11 ...`) directly from RAM.
- Supports **ELM327 v1.3+ trailing expected-frame-count digits** (`010C1`, `01 0C 0D 2`, `09025`, `2210171` — odd hex digit count) used by **Torque Pro ("Faster communication")**, **Car Scanner**, **OBD Fusion**, and **RaceChrono**.
- **Native Subaru SSM2 `0xAA` & `0xA8` Zero-Spam Synthesis (`handleSsmCached`):**
  - **`AA` (SSM2 ECU Init):** Reconstructs the full multi-frame `EA <sysId[3]> <romId[5]> <flags[...]>` capability response directly from `MasterConfig` (`ecuSysId`, `ecuId`, `ecuFlags`) with `0` CAN TX.
  - **`A8 00 <addr_0> ...` (SSM2 Single/Batch Memory & Switch Read):** Synthesizes `E8 <b0> <b1> ...` across 1-byte parameters, 2-byte MSB/LSB parameters (`0x00000E`+`0x00000F` RPM, etc.), signed trims/knock, and ECU switch bytes (`0x000062`..`0x000065`, `0x000068`, `0x000121`) directly from `MasterTelemetry` whenever all requested addresses are fresh (`0` CAN TX).
- Bridges Subaru SSM2 / electrical equivalents automatically when standard OBD-II is not polled:
  - `01 42` (Control Module Voltage) ← `METRIC_ID_BATT_VOLTAGE`, `METRIC_ID_ALT_VOLTAGE`, or `METRIC_ID_RAIL_12V`
  - `01 33` (Barometric Pressure) ← `METRIC_ID_BARO` or `METRIC_ID_SSM_ATMOS`
  - `01 A6` (Odometer) ← `METRIC_ID_ODOMETER` or `METRIC_ID_SSM_ODOMETER`
- **Synthetic Capability Bitmaps (`01 00`, `01 20`, `01 40`, ...):** Unions the ECU's real OBD bitmap with every PID currently live in `MasterTelemetry`. Even when `diag_mode` is set to **`SILENT` (Listen-Only)** (`0` CAN TX ever), phone apps still discover and stream passively decoded gauges!

### Tier 2 — Passive OBD Frame Tap & Diagnostics Snapshot (`0` CAN TX)
- `elmSniffObdFrame()` records single-frame `0x7E8..0x7EF` Mode `01` responses already passing through `handleObdResponse()` (preferring ECM `0x7E8` when both ECM and TCM answer).
- Serves **Mode `09`** (`09 00` bitmap, `09 02` 17-char VIN, `09 04` ROM Calibration ID, `09 06` CVN) and **Mode `03` / `07` / `0A` DTCs** directly from fresh `DiagCodes` / `MasterConfig` state without re-querying the bus.

### Tier 3 — Coalesced ISO-TP Passthrough (Custom Headers, UDS & KWP2000)
- When an app requests an uncached PID, UDS DID (`22 F1 90`), or KWP2000 block (`ATSH 750` → `1A 80` / `21 30`, `ATSH 7E1` TCM, `ATSH 7B0` ABS/VDC), `Elm327` runs a single-flight `isoExchange()` under `diagBusLock()`.
- Caches up to **16 raw ISO-TP exchanges** (`s_rawCache`, up to `64 B` request / `160 B` response) keyed by `(txId, rxId, requestBytes)` for `elm_fast_ms` / `elm_slow_ms`, formatting cached payloads dynamically according to the session's current `ATH0`/`ATH1` (headers), `ATS0`/`ATS1` (spaces), and `ATCAF0`/`ATCAF1` settings.
- **Negative / Unsupported Poll Coalescing (`MISS_HOLD_MS = 2000 ms`):** When an app hammers an unsupported PID or offline ECU address in a tight loop, only **1** probe hits the bus every 2 seconds; rapid repeats immediately return `NO DATA` (`coalesced++`).

---

## 4. Built-In CAN Bus Safety Interlocks

| Interlock | Behavior |
|---|---|
| **Broadcast ID Collision Block (`idHeardOnBus`)** | If a client sets `ATSH <id>` to any 11-bit CAN ID that another module on the car periodically broadcasts on (e.g., `0x231`, `0x0D1`, `0x002`), transmission is refused immediately with `CAN ERROR` (`0` frames sent). |
| **Zero-TX Passive Bus Monitor (`ATCRA` + `ATMA`)** | `ATMA`, `ATMR`, and `ATMT` read recent broadcast frames directly from the Master's in-RAM CAN census (`masterCensusRow`) with `0` CAN TX and without blocking the BLE task. |
| **Service gate (`elmGate`)** | Reads pass at any speed. What changes a computer - `04` / `14` clear codes, `08`, `11` reset, `27` security access, `28` communication control, `2C` / `2E` / `3B` writes, `2F` and `30` (other than `30 xx 01`, which only reads an output) outputs, `31` / `32` routines, `83`-`87`, SSM2 `B0` / `B8` memory writes - is refused with `7F <sid> 22` (`conditionsNotCorrect`) unless the road speed was heard within 3 s and is `<= 2 km/h` (an unknown speed is not standing). What reprograms one - `34`-`38`, `3D`, sessions `10 02` / `10 85` - is never passed on (`7F <sid> 11`). Nothing refused reaches the bus; each refusal is counted (`/api/live` `elm.ref`). The bridge has no pairing, as an ELM327 has none: anyone in Bluetooth range can connect while it is on. |
| **Fair share of the channel** | After a question the car left unanswered, the next one waits as long as that one held the bus, so an app that keeps asking for what the car has not (with `ATSTFF`, a second each) leaves the master at least half of it (`elm_fair_share`) |
| **P2CAN wait floor** | Every ISO-TP exchange the bridge sends waits the longer of the app's `ATST` and the master's `obd_p2can`, so a computer's late answer never lands inside the next request's wait (the rule of "Asking the car" in CLAUDE.md). |
| **Listen-Only & Bus-Guard Respect** | Whenever `diag_mode == SILENT`, `start_delay_s` is still counting down, `diagGuardOk()` has paused TX, or the bus has been silent for `> 250 ms`, Tier 3 bus queries are suppressed automatically while Tier 1/2 cache reads keep working. |

---

## 5. Supported ELM327 `AT` Commands

| Command | Description |
|---|---|
| `ATZ`, `ATWS`, `ATD` | Full reset / warm start (`ELM327 v1.5` banner) / reset session defaults |
| `ATI`, `AT@1`, `AT@2` | Adapter identity (`ELM327 v1.5` / `SUBARU TELEMETRY SMART BRIDGE` / `ELM327`) |
| `ATIGN`, `ATRV`, `ATCS` | Ignition sense (`ON`/`OFF`), battery voltage heard within the last minute (`14.2V`, else `?`), and CAN error status (`T:00 R:00`) |
| `ATE0` / `ATE1` | Command echo off / on |
| `ATL0` / `ATL1` | Linefeeds (`\n` after `\r`) off / on |
| `ATS0` / `ATS1` | Hex byte spaces off / on |
| `ATH0` / `ATH1` | CAN headers + PCI bytes off (reassembled `0:`/`1:` view) / on (`7E8 10 ...`) |
| `ATD0` / `ATD1` | CAN DLC byte display off / on |
| `ATCAF0` / `ATCAF1` | ISO-TP CAN auto-formatting off / on |
| `ATSP0`, `ATSP6`..`9`, `ATSPA6`..`A9`, `ATTP*` | 11-bit & 29-bit ISO 15765-4 CAN protocol selection |
| `ATDP`, `ATDPN` | Describe active protocol (`AUTO, ISO 15765-4 (CAN 11/500)` / `A6` or `A7`) |
| `ATCP <hh>`, `ATSH <xyz>` | 29-bit CAN priority byte + custom 11-bit (`7E0`, `7E1`, `750`) or 29-bit transmit CAN ID |
| `ATCRA <xyz>` / `ATCRA` / `ATAR` | Set or reset receive CAN ID filter |
| `ATFCSH`, `ATFCSD`, `ATFCSM` | Configure ISO-TP Flow Control header/data/mode |
| `ATPP*`, `ATPPS` | Programmable Parameters acceptance & summary table (`00:FF N ...`) |
| `ATST <hh>` | Set response timeout (`hh × 4 ms`, clamped `40..1000 ms`; never less than `obd_p2can` on the bus) |
| `ATMA`, `ATMR <hh>`, `ATMT <hh>` | Non-intrusive snapshot of live CAN census frames matching filter |
| `<CR>` (empty line) | Repeat previous command |

---

## 6. Configuration & Portal Telemetry

Configured in the **Master Web Portal** (`http://192.168.4.1` → **Settings** tab) and persisted in `/config.json`:

| JSON Key | Default | Range | Effect |
|---|---|---|---|
| `elm_on` | `false` | `bool` | Enable Bluetooth LE ELM327 server at boot *(reboot key)*. Off, the bridge starts no task, takes no memory and gives Bluetooth's reserved memory back to the heap at boot. |
| `elm_name` | `"OBDII"` | `1..15` plain ASCII characters | Advertised BLE device name *(reboot key)*; a longer or non-ASCII name is not taken |
| `elm_link` | `0` | `0` / `1` | `0` built-in Bluetooth LE; `1` an HC-05 module on UART1 (Bluetooth Classic, pairs in the phone's Bluetooth list) *(reboot key)* |
| `elm_rx`, `elm_tx` | `18`, `17` | free GPIOs | The master's UART pins: `elm_rx` to the HC-05's TXD, `elm_tx` to its RXD *(reboot keys)* |
| `elm_key` | `-1` | `-1`, free GPIO | The HC-05's KEY/EN, so the master can set it up itself *(reboot key)* |
| `elm_state` | `-1` | `-1`, free GPIO | The HC-05's STATE: high while a phone is connected *(reboot key)* |
| `elm_baud` | `9600` | 9600-115200 | The HC-05's data rate; *Set up the HC-05* makes it 38400 *(reboot key)* |
| `elm_fast_ms` | `100` | `20..5000 ms` | Max cache age for fast PIDs (`RPM`, `Speed`, `MAP`, `Throttle`, `Timing`, `MAF`) before refreshing from bus |
| `elm_slow_ms` | `1000` | `100..30000 ms` | Max cache age for slow PIDs (`Coolant`, `IAT`, `Fuel`, `Trims`, `Voltage`, raw DIDs) |

The **Home** tab (`/api/live` → `elm`) shows the bridge whenever it is switched on: *advertising* (choose it in the app), *app connected* with the answers served from memory against those asked on CAN and the refusals, *switched on but did not start* with the reason (`elm.why`), or *switched on in the settings - starts after a reboot*.

### Quick Phone Setup
1. Switch it on first - it is off by default: `http://192.168.4.1` → **Settings** → *Act as a Bluetooth ELM327 adapter*, then **Save & reboot** (a plain Save keeps it off until the next boot). The Home tab then says *advertising*.
2. It will **not** appear in the phone's own Bluetooth settings (an iPhone never lists a Bluetooth LE adapter there; don't pair it there on Android either) — open **Car Scanner ELM OBD2** (or **OBD Fusion** / **Torque**) and search from the app.
3. Choose **Connection Type: Bluetooth LE (4.0+)** and select device **`OBDII`**.
   - If the app asks for an adapter profile, pick **Veepeak BLE** / **Vgate iCar Pro BLE 4.0** (`FFF0`) or **OBD-II BLE / HM-10** (`FFE0`).

---

## 7. Verification Suite

- Deterministic host simulator scenarios in [`master/test_host/tests/scenarios.cpp`](test_host/tests/scenarios.cpp):
  - `elm_zero_spam`: `SILENT` listen-only mode, `AT` handshake, `ATRV`, `0100` bitmap, 20× packed multi-PID `01 0C 0D 05 11` + `<CR>` repeat → **0 CAN frames transmitted**.
  - `elm_passthrough_coalesce`: multi-frame `0902` VIN (`ATH0` + `ATH1`), custom-header `ATSH 750` `1A80` cached across 8 rapid repeats, and unsupported `01FE` coalesced (`1` bus probe, `5` suppressed).
  - `elm_safety_gates`: `ATSH 231` broadcast-ID collision block (`CAN ERROR`), `ATCRA 231` + `ATMA` zero-TX census monitor, and stationary speed gate on Mode `04` Clear DTCs (`7F 04 22` at 45 km/h, `44` at 0 km/h).
  - `elm_off_by_default`: out of the box no task, no answer to incoming bytes, nothing kept by the sniffer; `elm_name` taken only as 1-15 plain characters.
  - `elm_service_gate`: at 45 km/h eleven changing services refused with `7F xx 22` and not one frame sent, reads (`30 xx 01`, `10 03`, `22`) passed; standing, programming and memory writes still refused (`7F xx 11`), reset, security access and the clear passed; with no speed heard for 3 s, refused again.
  - `elm_wait_floor`: a transmission computer answering in 120 ms with `ATST 0A` (40 ms) and `obd_p2can` 150 is answered and nothing else of the master's goes out meanwhile; with `obd_p2can` 0 the same request is `NO DATA`.
  - `elm_hc05_link`: on an HC-05 the ESP32's own Bluetooth is not started; a phone pairs with the module as it comes, its app's ATZ / 0100 are answered through it, it counts as connected while it talks, and only free, distinct pins are taken.
  - `elm_hc05_setup_key`: through the KEY pin, the module becomes OBDII / PIN 1234 at 38400; `elm_baud` follows and is saved; an app is answered at the new rate.
  - `elm_hc05_state`: with STATE wired, a phone counts as connected after STATE has been high for a second, before its app says anything. It holds sleep off, Set up is refused while it is on, and it is gone as soon as STATE drops. STATE cannot share a pin with KEY or a CAN pin.
  - `elm_hc05_setup_button`: without a KEY wire the page is told to hold the button; with it held at power-up, a firmware 3.0 module (quoted PIN) is set up; one that answers no AT is reported.
  - `elm_app_quirks_and_ssm`: ELM327 v1.3+ trailing frame-count digits (`010C1`, `01 0C 0D 2`), `ATIGN`/`AT@2`/`ATCS`/`ATPP`/`ATPPS`/29-bit `ATSP7`+`ATCP18`, and zero-CAN-TX Subaru SSM2 `AA` ECU init + `A8 00` multi-address & switch synthesis.
- Full ESP32-S3 firmware (`pio run -d master`) and QEMU (`pio run -d master/test_qemu`) builds verified.
