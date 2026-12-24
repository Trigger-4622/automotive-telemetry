# Expansion roadmap

The project started on a **2010 Subaru Legacy B4 (BM, EJ204, TR690 CVT, 500 kbps HS-CAN)**. Because [`MasterPacket.h`](../master/include/MasterPacket.h) keeps vehicle protocols inside the master node, adding more cars, SSM versions, K-Line, or generic OBD-II does not require changes to the displays or other ESP-NOW listeners.

```mermaid
flowchart LR
    P0["Now<br/>2010 Legacy B4 (BM)<br/>CAN + SSM2 + OBD-II"] --> P1["Phase 1<br/>More Subaru CAN<br/>2005-2024+ presets"]
    P1 --> P2["Phase 2<br/>SSM versions<br/>Codec, TCM, UDS, SSM1"]
    P2 --> P3["Phase 3<br/>K-Line<br/>L9637D + SSM2/ISO/KWP"]
    P3 --> P4["Phase 4<br/>Generic OBD-II &amp; nodes<br/>Auto-detect + MQTT/relay"]
```

---

## Phase 1: More Subaru CAN models (2005-2024+)

### Chassis presets (`master/configs/`)

| Family | Models | Broadcast IDs | Work left |
|---|---|---|---|
| Gen 1 CAN | 2005-2009 Legacy/Outback (`BL`/`BP`), 2008-2014 WRX/STI (`GR`/`GV`), 2009-2013 Forester (`SH`), Tribeca | `0x410`, `0x412`, `0x512`, `0x600` | Seed preset from `open-can-db` and verify against SSM2 |
| Gen 2 CAN | 2009-2014 Legacy/Outback (`BM`/`BR`), Exiga (`YA`) | `0x002`, `0x231`-`0x253`, `0x331`-`0x351`, `0x431`-`0x4B1`, `0x705`-`0x706` | Working baseline (`subaru_2009_legacy_b4_ej204.json`); finish car checks on `Computers`/`Biu` and `horizon` |
| Gen 3 CAN | 2012-2016 Impreza/XV (`GP`/`GJ`), 2014-2018 Forester (`SJ`), 2015-2021 WRX/STI (`VA`), 2013-2020 BRZ (`ZC6`) | `0x002`, `0x0D0`-`0x0D4`, `0x140`-`0x15A`, `0x280`-`0x282`, `0x360`-`0x378` | Turn QEMU-replayed Impreza and Forester maps into presets |
| Gen 4 CAN (SGP) | 2017+ Impreza/Crosstrek (`GK`/`GT`/`GU`), 2019+ Forester (`SK`), 2020+ Legacy/Outback (`BW`/`BT`), 2022+ WRX (`VB`), 2022+ BRZ (`ZD8`) | Gatewayed OBD-II port + UDS (`0x740`-`0x7E7`) | Handle central gateway filtering and fall back cleanly to fast diagnostic polling |

### Learner and detection fixes

- **12-bit vs. 14-bit RPM width (done, simulator-tested):** A match whose top cannot reach the value's ceiling takes the never-moving bits above it, so staying below 4,095 rpm no longer leaves a 12-bit slice of a 14-bit RPM field (`0x140`) learned (`learn_full_width`).
- **Vehicle speed over one wheel (done, simulator-tested):** A frame with three fields that fit speed is a set of wheels; a field that fits as well alone in its frame - the car's own speed (`0x0D1`) - is taken instead (`learn_car_speed`).
- **Zero-stop anchoring (done, simulator-tested):** Speed and RPM read 0 when their field does; an integer OBD-II reference no longer leaves `-0.8 km/h` or `+8 rpm`.
- These three are the generic and the Subaru fork's (`learnRefined`); the 2010 Legacy's learner is unchanged.
- **Preset suggestions:** Match VIN WMI, SSM ROM ID, and active CAN IDs on first plug-in to suggest a matching JSON preset in the portal.

---

## Phase 2: More SSM protocol versions

### 2.1 Split SSM2 from ISO-TP CAN
Split [`master/src/Ssm2.cpp`](../master/src/Ssm2.cpp) into:
1. `Ssm2Codec`: builds and parses `0xAA` (init), `0xA8` (single `0x00` and continuous `0x01` reads), `0xA0` (block read), capability flags, and scalings.
2. `SsmTransport`: implemented by `IsoTpCanTransport` (`0x7E0`/`0x7E8`, `0x7E1`/`0x7E9`) first, then `KLineSsmTransport` in Phase 3.

### 2.2 TCM, DIT, and UDS
- **TCM / CVT SSM2 (`0x7E1` -> `0x7E9`):** Poll 4EAT, 5EAT, and TR580/TR690 controllers for fluid temp, turbine/pulley speeds, line pressure, and lock-up duty.
- **FA/FB/EE20 parameter set:** Add DAM/IAM, intake and exhaust AVCS, TGV position, high-pressure fuel rail, oil temperature, and DPF regeneration state.
- **SSM-III / SSM4 over UDS (`0x22` / `0x2A`):** First-class `ReadDataByIdentifier` poll table for newer Subarus that no longer expose `0xA8` memory reads.
- **SSM1 (pre-1999, optional):** `1953.125 bps` (`8E1`) `0x78` read loop for classic GC8/BD/BG/SF cars using a TTL Select Monitor port adapter.

---

## Phase 3: K-Line hardware and protocol stack (1999-2008)

Add K-Line beside CAN on the same ESP32-S3 master board so one unit covers pre-CAN Subarus and older ISO 9141-2 / KWP2000 cars.

### 3.1 Master Rev 2 wiring

| Circuit | Part | ESP32-S3 pin | OBD-II pin |
|---|---|---|---|
| High-speed CAN | `SN65HVD230` or `TJA1051T/3` (3.3 V) | `GPIO 5` TX, `GPIO 4` RX/wake | Pin `6` (CANH), pin `14` (CANL) |
| K-Line | `L9637D` or `MC33660` (3.3 V logic) | `GPIO 17` (`UART1 TX`), `GPIO 18` (`UART1 RX`) | Pin `7` + 510 ohm pull-up to fused +12 V, TVS clamp |
| Battery / ignition sense | Resistor divider (`100 kOhm / 22 kOhm`) | `GPIO 7` (`ADC1`) | Pin `16` (+12 V) |

Unlike CAN, a K-Line sits idle at +12 V until a tool talks, so reading battery voltage lets the master wake when the alternator charges and sleep when parked.

### 3.2 Protocols
- **SSM2 over K-Line (`4800 bps`, `8N1`):** Plug `Ssm2Codec` into `0x80 <dst> <src> <len> <payload> <sum8>` framing for ECM (`0x10`) and TCM (`0x18`) with single-wire TX echo stripping.
- **ISO 14230-4 (KWP2000) fast init (`10400 bps`):** Drive `UART1 TX` low for 25 ms and high for 25 ms before `StartCommunication` (`C1 33 F1 81 66`).
- **ISO 9141-2 / KWP2000 slow init (`5 bps`):** Bit-bang `0x33` at 5 bps, check `0x55`, read `KB1`/`KB2`, reply `~KB2`, check `~0x33` (`0xCC`), and keep `P3` alive under 5 s.
- **Simulator support:** Add a K-Line mock (echo, `P1`-`P4` timing, EJ205/EJ257 responses) to `master/test_host`.

---

## Phase 4: Generic OBD-II and extra listener nodes

- **Auto protocol detection, CAN (done, simulator-tested):** `bitrate_kbps` 0 listens at `500k`, `250k`, `125k` and `1000k` with the transmitter off until frames come in clean and remembers the rate in NVS; `obd_id_bits` 0 probes 11-bit `0x7E0`/`0x7DF`, then 29-bit `0x18DB33F1`; the make comes from the VIN and SSM2 is asked only of Subarus. See [FEATURES.md](FEATURES.md).
- **Gateway cars and K-line/J1850 cars (done, simulator-tested):** `obd_wake` asks a silent OBD port while the supply on an ADC pin says the engine runs, or on a switched supply; an ELM327-type chip on UART2 (`chip_on`) reads K-line and J1850 cars.
- **Native K-line (done, simulator-tested):** an `L9637D`-type transceiver on UART2 (`chip_kind` 1), the master doing ISO 9141-2 and KWP2000 itself - fast init and 5-baud init, echo checked, P2/P3/P4 kept.
- **Still to do:** SSM2 over the K-line (`4800 bps`, 1999-2008 Subarus) - after the SSM2 code is split from its CAN transport (Phase 2), which the owner's car runs on.
- **Full J1979 PIDs (done):** Every `0x00`-`0xC0` support bitmap is read and only supported PIDs are asked; boost from `MAP - BARO` (`0x33`); wideband lambda (`0x24`-`0x3B`), oil temp (`0x5C`), fuel rate (`0x5E`), and hybrid SOC (`0x5B`) decoded.
- **`opendbc` converter (done, `master/tools/dbc_to_config.py`):** A car's `.dbc` into the master's signals, by name, with units converted and lever tables; merged into the master's own settings with `--base`.
- **Home Assistant node (done, PC-tested, `nodes/home-assistant/`):** An ESP32 at home, by a window: every value of the car as an entity over MQTT discovery while it is in reach, and the drives the master recorded fetched over ESP-NOW once it is parked - distance, fuel, times, the route as a picture, the tank, misfires and codes as events. Tested against a real Home Assistant and against the master's own code in the simulator.
- **Chassis relay node (done, PC-tested, `nodes/relay-controller/`):** Relays and PWM outputs from `MasterPacket.h` values with hysteresis, minimum on times, pulses and fan ramps (intercooler sprayer, auxiliary fan, exhaust valve, camera trigger), in a safe state whenever a value is not heard.

---

## Starting points

Pick whichever track you want to work on first; each can be built and checked in `master/test_host` before flashing:

1. **Track 1A (Phase 1):** Gen 1 and Gen 3 Subaru CAN presets (the learner's RPM width, speed and zero-stop fixes are done).
2. **Track 1B (on-car checks):** Finish validating `Computers`/`Biu`, `horizon`, `Elm327`, PSRAM black box, and CAN Pal on the Legacy B4.
3. **Track 2A (Phase 2):** Refactor `Ssm2.cpp` into `Ssm2Codec` + `IsoTpCanTransport`, then add `0x7E1` TCM polling and UDS `0x22` support.
4. **Track 3A (Phase 3):** Add the `UART1` K-Line driver, simulator mock, and 4800-baud SSM2-over-K-Line.
5. **Track 4A (Phase 4):** SSM2 over the K-line (CAN bitrate and 11/29-bit detection, gateway cars, the ELM327-type chip, the native K-line for OBD-II and `dbc_to_config.py` are done).
6. **Track 4B (listeners):** `nodes/home-assistant/` and `nodes/relay-controller/` are built and PC-tested; next is trying them on boards.
