/**
 * @file Biu.h
 * @brief Talking to one computer the master found (Computers.h) or was told:
 *        its data blocks read and their changes shown, a bounded output
 *        test, and a command console. Nothing here knows an address, a block,
 *        an output or a layout in advance.
 *
 * "Read its blocks": "3E 00" (or the scan tool's own hello "22 F1 00" for a
 * computer that ignores it), then who it is ("1A 80", "1A A0", "22 F1 87"),
 * then "21 01" to "21 FE": every block that answers is kept, up to
 * BIU_MAX_BLOCKS, and Refresh reads those again, the changed bytes marked.
 * Output test: "30 <id> 07 <value>" to an output the computer listed itself
 * ("Find its outputs", 30 id 01) or one typed in, only with the engine off and
 * the car standing (KOEO), released ("30 <id> 00") when its time is up, when
 * the engine starts or the car moves. Every frame goes through isoExchange()
 * (the bus lock, the guard, never listen-only or a quiet bus, never on an ID
 * another module sends on). Reset, security access, routines, downloads and
 * memory writes are refused outright.
 */
#pragma once
#include <Arduino.h>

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

/** @brief Result of the interactive ISO-TP Send & Receive command console. */
struct BiuCmdView {
    bool     busy = false;
    bool     done = false;
    bool     ok = false;                /**< Positive reply received.             */
    uint8_t  nrc = 0;                   /**< Negative response code (0 if none).  */
    uint32_t tx = 0;
    uint32_t rx = 0;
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
    uint32_t   tx = 0, rx = 0;    /**< The computer this card talks to (0: none yet). */
    uint32_t   ageMs = UINT32_MAX;
    char       partId[28] = "";
    char       note[96] = "";
    char       writeNote[96] = "";
    bool       actActive = false;
    uint8_t    actId = 0, actVal = 0;
    uint32_t   actLeftMs = 0;
    uint8_t    nBlocks = 0;
    BiuBlock   blocks[BIU_MAX_BLOCKS];
    BiuCmdView cmd;
};

/** @brief Called from codesTask every 100 ms alongside compStep(). */
void biuStep();

/** @brief Talk to the computer at @p tx (answering on @p rx): who it is and
 *  every data block it has (21 01-FE). */
bool biuRequestProbe(uint32_t tx, uint32_t rx, char *why, size_t cap);

/** @brief Read again the blocks the last probe found. */
bool biuRequestRefresh(char *why, size_t cap);

/**
 * @brief Momentarily set output @p outId of the computer the last probe talked
 *        to: KWP2000 30 <outId> 07 <state> (KOEO stationary required; 30
 *        <outId> 00 after durationMs, or at once if the car starts or moves).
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
