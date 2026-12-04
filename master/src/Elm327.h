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
 *  3. **Stationary Safety Gate:**
 *     Mode `04` / `14` trouble-code clears are refused (`7F xx 22`) whenever
 *     vehicle road speed exceeds 2 km/h.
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
};

/** @brief Start the smart ELM327 task (and BLE GATT server when `Cfg.elmOn`).
 *         Call before `learnerBegin()` so internal heap reserve stays exact. */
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
/** @} */
#endif
