/**
 * @file Biu.h
 * @brief 5th-Gen Subaru Legacy (BM/BR, Lineartronic CVT) Body Integrated Unit
 *        (BIU, 0x750 -> 0x758) communication, gateway readout, customization,
 *        bounded KOEO output control, and interactive ISO-TP command console.
 *
 * On 5th-generation BM/BR Legacy/Outback (2009-2014), the BIU sits on the
 * 500 kbit/s high-speed CAN bus as an ISO 15765-2 node (request 0x750, reply
 * 0x758) and gateways the 125 kbit/s low-speed comfort bus (combination meter,
 * auto A/C). It speaks KWP2000-over-CAN (ISO 14230-3 services 10, 18, 14, 1A,
 * 21, 30, 3B, 3E) alongside model-specific local blocks (0x30..0x35) and
 * Subaru's standard SSM-III BIU local identifiers (0x40, 0x41, 0x50..0x54,
 * 0x60, 0x61).
 *
 * Every CAN frame goes through isoExchange(): bus lock, bus-error guard,
 * listen-only check, settle delay, and broadcast-ID collision avoidance.
 * Nothing is ever sent on boot by itself; probing and commands run only when
 * requested from the portal. All customization writes (3B) and momentary
 * output tests (30) require the car stationary with engine off, ignition on
 * (KOEO), and output tests automatically return control (30 <id> 00) when
 * their timer expires or if the engine starts or the car moves.
 */
#pragma once
#include <Arduino.h>

static constexpr uint32_t BIU_DEFAULT_TX = 0x750;
static constexpr uint32_t BIU_DEFAULT_RX = 0x758;
static constexpr size_t   BIU_MAX_BLOCKS = 16;
static constexpr size_t   BIU_BLOCK_CAP  = 32;
static constexpr size_t   BIU_CMD_CAP    = 64;

/** @brief One BIU ReadDataByLocalIdentifier ("21 <lid>") block snapshot. */
struct BiuBlock {
    uint8_t  lid = 0;
    uint8_t  len = 0;
    uint8_t  prevLen = 0;
    uint8_t  data[BIU_BLOCK_CAP] = {};
    uint8_t  prev[BIU_BLOCK_CAP] = {};
    uint32_t reads = 0;
};

/** @brief Decoded engineering values from standard Subaru BIU blocks & CVT. */
struct BiuDecoded {
    bool     have40 = false;            /**< 21 40: BIU analog inputs & voltages. */
    float    ctrlBattV = 0, backupBattV = 0, ignV = 0, accV = 0;
    float    illumPct = 0, ambientC = 0, fuelOhm = 0;
    uint8_t  regKeys = 0;

    bool     have41 = false;            /**< 21 41: BIU HS/LS-CAN gateway data.   */
    float    wheelKmh = 0, fuelCcPerS = 0;
    int16_t  coolantC = 0;
    uint16_t vdcFcode = 0;
    uint8_t  blowerStep = 0, cvtStage = 0, shiftPos = 0;

    bool     have50 = false;            /**< 21 50: BIU input/output switches.    */
    bool     have51 = false;            /**< 21 51: BIU lighting switches.        */
    /** Packed switch bits for the portal:
     *  swBits bit 0..31:
     *   0 doorFL, 1 doorFR, 2 doorRR, 3 doorRL, 4 boot, 5 handbrake,
     *   6 beltDriver, 7 beltPass, 8 stopSw, 9 pSwitch, 10 shiftLockSol,
     *   11 defogSw, 12 defogOut, 13 deicerSw, 14 wiperSw, 15 washerSw,
     *   16 hazardOut, 17 roomLamp, 18 lightsSw, 19 highBeam, 20 fogFront,
     *   21 fogRear, 22 cvtUpSw, 23 cvtDownSw, 24 sportLamp, 25 cvtfTempLamp,
     *   26 ecoLamp, 27 vdcOffSw. */
    uint32_t swBits = 0;

    bool     have52 = false;            /**< 21 52: Time & temperature offsets.   */
    uint8_t  roomLampDelay = 0;         /**< 0=Normal, 1=OFF, 2=Short, 3=Long.    */
    uint8_t  autoLockSec = 0;           /**< 0..60 s (10 s steps).                */
    int8_t   tempOffsetHalfC = 0;       /**< -4..+3 => -2.0..+1.5 C.              */

    bool     have53 = false;            /**< 21 53: Car options & equipment.      */
    uint8_t  optLen = 0;
    uint8_t  optBytes[5] = {};

    bool     have54 = false;            /**< 21 54: Factory / Market mode.        */
    bool     factoryMode = false;

    bool     cvtTempOk = false;         /**< 0x7E1 UDS 22 10 17 CVTF temp.        */
    int16_t  cvtTempC = 0;
    char     cvtPart[20] = "";
};

/** @brief Result of the interactive ISO-TP Send & Receive command console. */
struct BiuCmdView {
    bool     busy = false;
    bool     done = false;
    bool     ok = false;                /**< Positive reply received.             */
    uint8_t  nrc = 0;                   /**< Negative response code (0 if none).  */
    uint32_t tx = BIU_DEFAULT_TX;
    uint32_t rx = BIU_DEFAULT_RX;
    uint8_t  reqLen = 0;
    uint8_t  req[16] = {};
    uint8_t  rspLen = 0;
    uint8_t  rsp[BIU_CMD_CAP] = {};
    uint8_t  prevLen = 0;
    uint8_t  prev[BIU_CMD_CAP] = {};
    uint16_t latMs = 0;
    uint32_t count = 0;
    char     note[80] = "";
};

/** @brief Complete BIU status snapshot for the portal. */
struct BiuStatus {
    bool       connected = false;
    bool       busy = false;
    uint8_t    pct = 0;
    uint32_t   tx = BIU_DEFAULT_TX, rx = BIU_DEFAULT_RX;
    uint32_t   ageMs = UINT32_MAX;
    char       partId[28] = "";
    char       note[96] = "";
    char       writeNote[96] = "";
    bool       actActive = false;
    uint8_t    actId = 0, actVal = 0;
    uint32_t   actLeftMs = 0;
    uint8_t    nBlocks = 0;
    BiuBlock   blocks[BIU_MAX_BLOCKS];
    BiuDecoded dec;
    BiuCmdView cmd;
};

/** @brief Customization write selector. */
enum BiuCustomKind : uint8_t {
    BIU_CFG_TIME_TEMP  = 1,   /**< 3B 8A: roomLampDelay (0..3), autoLockIdx (0..6), tempOffHalf (-4..3). */
    BIU_CFG_OPTION_BIT = 2,   /**< 3B 8C: comfort byte (0..1), bit (0..7), on (0/1).                    */
};

/** @brief Called from codesTask every 100 ms alongside compStep(). */
void biuStep();

/** @brief Probe BIU identity, supported 21 <lid> blocks, and CVT gateway info. */
bool biuRequestProbe(char *why, size_t cap);

/** @brief Refresh all supported BIU blocks discovered during the last probe. */
bool biuRequestRefresh(char *why, size_t cap);

/**
 * @brief Write a BIU customization setting (KOEO stationary required).
 * @param kind BIU_CFG_TIME_TEMP (a=delay 0..3, b=autoLock 0..6, c=tempHalf -4..3)
 *             or BIU_CFG_OPTION_BIT (a=byte 0..1, b=bit 0..7, c=0 or 1).
 */
bool biuRequestCustomWrite(BiuCustomKind kind, int a, int b, int c, char *why, size_t cap);

/**
 * @brief Momentarily actuate a BIU output via KWP2000 30 <outId> 07 <state>
 *        (KOEO stationary required; automatically sends 30 <outId> 00 after
 *        durationMs or if the car starts/moves).
 */
bool biuRequestActuate(uint8_t outId, uint8_t state, uint16_t durationMs, char *why, size_t cap);

/** @brief Immediately release any active BIU output test (30 <outId> 00). */
void biuRequestStopActuate();

/**
 * @brief Send one raw diagnostic command over ISO-TP and capture the reply.
 *        Read-only SIDs require car stationary; write/control SIDs require
 *        KOEO stationary; destructive flash/reset SIDs are always blocked.
 */
bool biuRequestSend(uint32_t tx, uint32_t rx, const uint8_t *req, size_t len, char *why, size_t cap);

/** @brief Copy BIU snapshot for the portal or test harness. */
void biuGetStatus(BiuStatus &out);

/** @brief Human-readable KWP2000 / UDS negative response code description. */
const char *biuNrcText(uint8_t nrc);
