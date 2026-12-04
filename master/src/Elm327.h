/**
 * @file Elm327.h
 * @brief Smart Bluetooth LE ELM327 emulator for the Master node.
 *
 * Exposes standard BLE ELM327 GATT UART profiles (0xFFF0 Veepeak/Vgate iCar Pro
 * and 0xFFE0 HM-10/LELink/Torque) so phone and tablet OBD apps (Car Scanner,
 * Torque Pro, OBD Fusion, RealDash, RaceChrono) connect directly to the Master
 * without a second adapter on the OBD port.
 *
 * ## Zero-Spam Smart Cache Architecture
 *
 *  1. **Passive CAN & Recent Store First (0 CAN TX):**
 *     Every Mode-01 PID, `ATRV` voltage, VIN/CalID (`09 02`/`09 04`), and
 *     recent trouble-code scan (`03`/`07`/`0A`) is checked against the Master's
 *     live `MasterTelemetry` store (`SRC_RAW` broadcast frames, `Learner`
 *     signals, `SRC_OBD`, `SRC_SSM`), passive `0x7E8..0x7EF` sniff cache, and
 *     `DiagCodes` snapshot first. Fresh values (`elm_fast_ms` for dynamic
 *     channels, `elm_slow_ms` for thermal/trim/status channels) are synthesized
 *     in under 1 ms without transmitting a single CAN frame.
 *  2. **Coalesced Safe Passthrough:**
 *     Cache misses and custom ECU queries (`ATSH 7E1` CVT TCM, `ATSH 750` BIU,
 *     `ATSH 7B0` ABS/VDC, Mode `21`/`22`/`A8`) go through `obdAsk()` or
 *     `isoExchange()` under `diagBusLock()` and `diagGuardOk()` - never during
 *     listen-only mode, startup settle, bus-off backoff, or on a quiet bus, and
 *     never onto a CAN ID another module broadcasts on. Read replies and
 *     refusals are cached/coalesced so high-rate app polling cannot spam ECUs.
 *  3. **Service gate** (`elmGate` in Elm327.cpp):
 *     reads always pass; what changes a computer (clear codes, reset, security
 *     access, writes, outputs, routines, communication control) is refused
 *     (`7F xx 22`) unless the road speed was heard within 3 s at 2 km/h or less;
 *     what reprograms one (34-38, 3D, sessions 10 02 / 10 85) is never passed
 *     on (`7F xx 11`).
 *
 * Off (`elm_on` false, the default) the bridge takes no memory, starts no task
 * and gives Bluetooth's reserved memory back to the heap at boot.
 */
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Snapshot of the smart ELM327 server for the portal and tests. */
struct ElmStatus {
    bool     enabled   = false;  /**< `Cfg.elmOn` at boot.                      */
    bool     running   = false;  /**< BLE GATT server initialized & advertising.*/
    bool     connected = false;  /**< A Bluetooth client is connected now.      */
    char     name[16]  = "";     /**< Advertised BLE device name.               */
    uint32_t cmds      = 0;      /**< Total non-empty commands handled.         */
    uint32_t cacheHits = 0;      /**< Answered from RAM/passive CAN (0 CAN TX). */
    uint32_t coalesced = 0;      /**< Suppressed repeat misses/NRCs (0 CAN TX). */
    uint32_t busQueries = 0;     /**< Cache-miss exchanges sent on CAN.         */
    uint32_t refused   = 0;      /**< Refused by the service gate (elmGate).    */
    char     why[48]   = "";     /**< Switched on but not running: why.        */
};

/** @brief With `Cfg.elmOn`: its memory, the BLE GATT server and its task;
 *         without, Bluetooth's memory back to the heap and nothing else.
 *         Call before `learnerBegin()`, which sizes its tables to the heap. */
void elmBegin();

/** @brief Stop BLE advertising/connections cleanly before restart or sleep. */
void elmStop();

/** @brief True while a Bluetooth ELM327 client is connected. */
bool elmClientConnected();

/** @brief Passively record a single-frame Mode-01 reply heard on 0x7E8-0x7EF. */
void elmSniffObdFrame(uint32_t rxId, const uint8_t *data, uint8_t dlc);

/** @brief Copy current ELM327 counters and connection state. */
void elmGetStatus(ElmStatus &out);

/** @brief Feed incoming client bytes (used by BLE write callback and tests). */
void elmFeedBytes(const char *data, size_t len);

#ifndef ESP_PLATFORM
/** @name Host simulator test hooks
 *  @{ */
void   elmSimConnect(bool connected);
size_t elmSimReadTx(char *out, size_t cap);
void   elmSimClearTx();
/** The next elmBleStart() fails with @p why (nullptr: starts again). */
void   elmSimStartFails(const char *why);
/** @} */
#endif
