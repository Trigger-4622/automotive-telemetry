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
    uint8_t  link      = 0;      /**< ELM_LINK_BLE or ELM_LINK_HC05 (at boot).  */
    uint32_t heardAgoMs = UINT32_MAX; /**< HC-05: since the app's last byte.     */
    int8_t   phone     = -1;     /**< HC-05 STATE: 1 a phone on it, 0 none, -1 not wired. */
    char     hc05[120] = "";     /**< "Set up the HC-05": what it did.          */
    bool     hc05Busy  = false;  /**< ...still at it.                           */
};

/** @brief With `Cfg.elmOn`: its memory, the BLE GATT server and its task;
 *         without, Bluetooth's memory back to the heap and nothing else.
 *         Call before `learnerBegin()`, which sizes its tables to the heap. */
void elmBegin();

/** @brief Stop BLE advertising/connections cleanly before restart or sleep. */
void elmStop();

/** @brief True while a Bluetooth ELM327 client is connected. */
bool elmClientConnected();

/** @brief Ask the elm task to give the HC-05 its adapter identity (name,
 *         PIN 1234, 38400 baud) in AT mode; progress in ElmStatus::hc05.
 *  @return false, with the reason, when the bridge does not run on an HC-05
 *          or is at it already. */
bool elmHc05Setup(char *why, size_t whyCap);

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
/** The ESP32's own Bluetooth LE was started (elmBleStart). */
bool   elmSimBleUp();
/** The next elmBleStart() fails with @p why (nullptr: starts again). */
void   elmSimStartFails(const char *why);
/** The simulated HC-05: fresh, passing data at @p dataBaud; @p quotedPin for
 *  firmware 3.0 (AT+PSWD="1234"); @p deaf for one that answers no AT. */
void   elmSimHc05Reset(uint32_t dataBaud, bool quotedPin = false, bool deaf = false);
/** Its button held (full AT mode at 38400, as at power-up) or let go. */
void   elmSimHc05Button(bool held);
/** A phone pairing with @p name / @p pin: true when it connects. */
bool   elmSimHc05Pair(const char *name, const char *pin);
/** The phone leaves (STATE low). */
void   elmSimHc05Unpair();
/** What the paired phone's app sends. Its answers land in elmSimReadTx(). */
void   elmSimHc05App(const char *text);
/** The module's name, PIN, data rate and mode (0 data, 1 mini AT, 2 full AT). */
void   elmSimHc05Get(char *name, size_t nameCap, char *pin, size_t pinCap, uint32_t &baud, int &mode);
/** @} */
#endif
