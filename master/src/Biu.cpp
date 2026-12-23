/**
 * @file Biu.cpp
 * @brief Talking to one computer: its blocks, a bounded output test and a
 *        command console - see Biu.h. No address, block or output is built in.
 */
#include "Biu.h"
#include "Computers.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Ssm2.h"

#include <freertos/FreeRTOS.h>
#include <new>
#include <string.h>

static constexpr uint32_t BIU_REPLY_MS = 180;
static constexpr uint8_t  BIU_STEP_MAX = 3;

enum BiuJob : uint8_t {
    JOB_NONE = 0,
    JOB_PROBE,
    JOB_REFRESH,
    JOB_ACTUATE,
    JOB_SEND,
};

struct BiuRuntime {
    BiuStatus st;
    uint32_t  lastOkMs = 0;
    uint8_t   job = JOB_NONE;
    uint8_t   step = 0;

    /* Pending / active output actuation */
    uint8_t   reqOutId = 0, reqOutVal = 0;
    uint16_t  reqOutMs = 2000;
    uint32_t  actEndMs = 0, lastTpMs = 0;
    bool      extSession = false;

    /* Pending raw command */
    uint32_t  cmdTx = 0, cmdRx = 0;
    uint8_t   silent = 0;               /**< Blocks unanswered in a row from the first. */
    uint8_t   cmdReq[16] = {};
    uint8_t   cmdReqLen = 0;
    uint32_t  lastKey = 0;              /**< tx<<16 | sid<<8 | sub of last reply, for byte diff. */
};

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static BiuRuntime  *s_rt  = nullptr;
static volatile bool s_stopActWanted = false;

static BiuRuntime *ensureRt() {
    if (s_rt) return s_rt;
    BiuRuntime *p = new (std::nothrow) BiuRuntime();
    if (!p) return nullptr;
    portENTER_CRITICAL(&s_mux);
    if (!s_rt) s_rt = p;
    else { portEXIT_CRITICAL(&s_mux); delete p; return s_rt; }
    portEXIT_CRITICAL(&s_mux);
    return s_rt;
}

const char *biuNrcText(uint8_t nrc) {
    switch (nrc) {
        case 0x10: return "general reject";
        case 0x11: return "service not supported";
        case 0x12: return "sub-function not supported";
        case 0x13: return "wrong message length or format";
        case 0x21: return "busy - repeat request";
        case 0x22: return "conditions not right (KOEO / stationary required)";
        case 0x24: return "request sequence error";
        case 0x31: return "request out of range (unsupported ID)";
        case 0x33: return "security access denied";
        case 0x35: return "invalid key";
        case 0x72: return "programming failure";
        case 0x78: return "response pending";
        case 0x7E: return "sub-function not supported in active session";
        case 0x7F:
        case 0x80: return "service not supported in active diagnostic session";
        default:   return "refused by computer";
    }
}

/** True if another module on the bus broadcasts on 11-bit @p id. */
static bool idHeardOnBus(uint32_t id) {
    if (id > 0x7FF) return false;
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    for (size_t i = 0; i < n; i++) {
        CensusView c;
        if (masterCensusRow(order[i], c, nullptr) && !c.extd && c.id == id) return true;
    }
    return false;
}

static bool validDiagPair(uint32_t tx, uint32_t rx, char *why, size_t cap) {
    if (tx == rx) { snprintf(why, cap, "TX and RX IDs must differ"); return false; }
    if (tx <= 0x7FF) {
        if (tx < 0x700 || tx > 0x7F7 || tx == 0x7DF || (tx >= 0x7E8 && tx <= 0x7EF)) {
            snprintf(why, cap, "11-bit TX must be a physical diagnostic ID (0x700-0x7F7, not 0x7DF/0x7E8-0x7EF)");
            return false;
        }
        if (rx < 0x700 || rx > 0x7FF) {
            snprintf(why, cap, "11-bit RX must be in 0x700-0x7FF");
            return false;
        }
        if (idHeardOnBus(tx)) {
            snprintf(why, cap, "another module broadcasts on 0x%03X - refusing to transmit there", (unsigned)tx);
            return false;
        }
        return true;
    }
    if ((tx & 0xFFFF00FFu) != 0x18DA00F1u || (rx & 0xFFFFFF00u) != 0x18DAF100u) {
        snprintf(why, cap, "29-bit IDs must use physical ISO 15765-4 addressing (0x18DAxxF1)");
        return false;
    }
    return true;
}

/** What changes a computer - SSM2's two writes (B0, B8) as well: with the
 *  engine off and the key on only. The app bridge's list (elmGate). */
static bool isWriteOrControlSid(const uint8_t *req, size_t len) {
    if (!len) return false;
    switch (req[0]) {
        case 0x30:
            return !(len >= 3 && req[2] == 0x01);           // 30 <id> 01 only reads state
        case 0x04: case 0x08: case 0x14: case 0x2C: case 0x2E: case 0x2F: case 0x32: case 0x3B:
        case 0x83: case 0x84: case 0x86: case 0x87: case 0xB0: case 0xB8:
            return true;
        default:
            return false;
    }
}

static bool isBlockedDangerous(const uint8_t *req, size_t len) {
    switch (req[0]) {
        case 0x10: // DiagnosticSessionControl: a programming session (10 02, 10 85)
            return len > 1 && ((req[1] & 0x7F) == 0x02 || (req[1] & 0x7F) == 0x05);
        case 0x11: // ECUReset
        case 0x27: // SecurityAccess
        case 0x28: // CommunicationControl
        case 0x31: // RoutineControl / erase
        case 0x34: // RequestDownload
        case 0x35: // RequestUpload
        case 0x36: // TransferData
        case 0x37: // RequestTransferExit
        case 0x38: // RequestFileTransfer
        case 0x3D: // WriteMemoryByAddress
        case 0x85: // ControlDTCSetting
            return true;
        default:
            return false;
    }
}

/** Basic bus & stationary check for read-only diagnostic commands. */
static const char *readBlocked() {
    float v = 0; uint32_t age = 0; uint8_t src = 0;
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 2.0f) return "not while moving";
    if (!diagBusAlive())    return "the bus is quiet - switch the ignition on";
    if (masterListenOnly()) return "the master is listening only";
    if (diagSettleLeftMs()) return "the bus is still settling";
    if (!diagGuardOk())     return "the bus guard has paused requests";
    return "";
}

/** Strict stationary + Engine OFF, Ignition ON (KOEO) check for writes & outputs. */
static const char *koeoBlocked() {
    const char *b = readBlocked();
    if (*b) return b;
    float v = 0; uint32_t age = 0; uint8_t src = 0;
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 0.5f)
        return "stop the car completely first";
    if (metricLookup(METRIC_ID_RPM, v, age, src) && age < 3000 && v > 50.0f)
        return "switch the engine off (leave ignition ON) first";
    return "";
}

static bool engineOrMoving() {
    float v = 0; uint32_t age = 0; uint8_t src = 0;
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 0.5f) return true;
    if (metricLookup(METRIC_ID_RPM, v, age, src) && age < 3000 && v > 50.0f) return true;
    return false;
}

static void extractAscii(const uint8_t *p, size_t n, char *out, size_t cap) {
    size_t w = 0;
    for (size_t i = 0; i < n && w + 1 < cap; i++) {
        if (p[i] >= 0x20 && p[i] < 0x7F) {
            if (p[i] == ' ' && (w == 0 || out[w - 1] == ' ')) continue;
            out[w++] = (char)p[i];
        }
    }
    while (w > 0 && out[w - 1] == ' ') w--;
    out[w] = '\0';
}

/** Keep a block as it came, and what it was before (for the changed bytes). */
static void storeBlock(BiuRuntime &rt, uint8_t lid, const uint8_t *payload, size_t len) {
    const uint8_t clipped = (uint8_t)(len > BIU_BLOCK_CAP ? BIU_BLOCK_CAP : len);
    portENTER_CRITICAL(&s_mux);
    int idx = -1;
    for (uint8_t i = 0; i < rt.st.nBlocks; i++)
        if (rt.st.blocks[i].lid == lid) { idx = (int)i; break; }
    if (idx < 0 && rt.st.nBlocks < BIU_MAX_BLOCKS) {
        idx = (int)rt.st.nBlocks++;
        rt.st.blocks[idx] = BiuBlock();
        rt.st.blocks[idx].lid = lid;
    }
    if (idx >= 0) {
        BiuBlock &blk = rt.st.blocks[idx];
        if (blk.reads > 0) {
            blk.prevLen = blk.len;
            memcpy(blk.prev, blk.data, BIU_BLOCK_CAP);
        }
        blk.len = clipped;
        memset(blk.data, 0, BIU_BLOCK_CAP);
        memcpy(blk.data, payload, clipped);
        blk.reads++;
    }

    rt.lastOkMs = millis() ? millis() : 1;
    rt.st.connected = true;
    portEXIT_CRITICAL(&s_mux);

}

/** Negotiate an extended diagnostic session (UDS 10 03, then KWP2000 10 C0).
 *  Never 10 02 / 10 85: those are the programming sessions. */
static bool enterExtendedSession(BiuRuntime &rt) {
    static const uint8_t MODES[] = { 0x03, 0xC0 };
    uint8_t rsp[16];
    size_t got = 0;
    char why[40];
    for (uint8_t mode : MODES) {
        const uint8_t req[2] = { 0x10, mode };
        const IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 2,
                                        rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
        if (r == ISO_OK && got >= 2 && rsp[0] == 0x50) {
            rt.extSession = true;
            rt.lastTpMs = millis();
            return true;
        }
    }
    return false;
}

static void leaveExtendedSession(BiuRuntime &rt) {
    if (!rt.extSession) return;
    uint8_t rsp[16];
    size_t got = 0;
    char why[40];
    const uint8_t req[2] = { 0x10, 0x01 };
    if (isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 2, rsp, sizeof rsp, got, 100, why, sizeof why) == ISO_NRC) {
        const uint8_t kwp[2] = { 0x10, 0x81 };
        isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, kwp, 2, rsp, sizeof rsp, got, 100, why, sizeof why);
    }
    rt.extSession = false;
}

static void releaseOutputNow(BiuRuntime &rt, const char *reason) {
    uint8_t rsp[16];
    size_t got = 0;
    char why[40];
    const uint8_t id = rt.st.actId;
    if (diagBusAlive() && !masterListenOnly()) {
        const uint8_t req[3] = { 0x30, id, 0x00 };
        isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 3, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
        leaveExtendedSession(rt);
    } else {
        rt.extSession = false;
    }
    portENTER_CRITICAL(&s_mux);
    rt.st.actActive = false;
    rt.st.actLeftMs = 0;
    snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output 0x%02X given back (%s)", id, reason);
    portEXIT_CRITICAL(&s_mux);
    log_i("biu: output 0x%02X released (%s)", id, reason);
}

/* ─────────────────────────────── step handlers ──────────────────────────── */

static void finishJob(BiuRuntime &rt, const char *note) {
    portENTER_CRITICAL(&s_mux);
    rt.job = JOB_NONE;
    rt.step = 0;
    rt.st.busy = false;
    rt.st.pct = 100;
    if (note) strlcpy(rt.st.note, note, sizeof rt.st.note);
    portEXIT_CRITICAL(&s_mux);
}

static void probeStep(BiuRuntime &rt) {
    if (rt.step == 0 && idHeardOnBus(rt.st.tx)) {
        finishJob(rt, "another module sends on that ID - refusing to transmit there");
        return;
    }
    uint8_t rsp[64];
    size_t got = 0;
    char why[48] = "";

    for (uint8_t k = 0; k < BIU_STEP_MAX; k++) {
        // Step 0: is it there ("3E 00", or the scan tool's "22 F1 00"), and who is it.
        if (rt.step == 0) {
            const uint8_t tp[2] = { 0x3E, 0x00 };
            IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, tp, 2, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
            if (r == ISO_BUSY) return;
            if (r == ISO_NO_REPLY) {
                const uint8_t hello[3] = { 0x22, 0xF1, 0x00 };
                r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, hello, 3, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
                if (r == ISO_BUSY) return;
            }
            if (r == ISO_NO_REPLY) {
                portENTER_CRITICAL(&s_mux);
                rt.st.connected = false;
                portEXIT_CRITICAL(&s_mux);
                char msg[96];
                snprintf(msg, sizeof msg, "No reply from 0x%03X -> 0x%03X (%s)",
                         (unsigned)rt.st.tx, (unsigned)rt.st.rx, *why ? why : "check ignition");
                finishJob(rt, msg);
                return;
            }
            char part[28] = "";
            static const uint8_t WHO[3][3] = { { 0x1A, 0x80, 0 }, { 0x1A, 0xA0, 0 }, { 0x22, 0xF1, 0x87 } };
            static const uint8_t WHO_LEN[3] = { 2, 2, 3 };
            for (uint8_t q = 0; q < 3 && !part[0]; q++) {
                r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, WHO[q], WHO_LEN[q], rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
                if (r == ISO_BUSY) return;
                const size_t head = WHO_LEN[q];
                if (r == ISO_OK && got > head && rsp[0] == (uint8_t)(WHO[q][0] + 0x40)) extractAscii(rsp + head, got - head, part, sizeof part);
            }
            portENTER_CRITICAL(&s_mux);
            rt.st.connected = true;
            rt.lastOkMs = millis() ? millis() : 1;
            strlcpy(rt.st.partId, part, sizeof rt.st.partId);
            rt.st.nBlocks = 0;
            rt.st.pct = 2;
            portEXIT_CRITICAL(&s_mux);
            rt.silent = 0;
            rt.step = 1;
            continue;
        }

        // Steps 1-254: "21 <step>", every block that answers kept.
        if (rt.step <= 0xFE) {
            const uint8_t lid = rt.step;
            const uint8_t req[2] = { 0x21, lid };
            const IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 2,
                                            rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
            if (r == ISO_BUSY) return;
            const bool none = (r == ISO_NRC && got >= 3 && rsp[2] == 0x11) ||
                              (r == ISO_NO_REPLY && ++rt.silent >= 3 && lid <= 3 && rt.st.nBlocks == 0);
            if (r == ISO_OK && got >= 2 && rsp[0] == 0x61 && rsp[1] == lid)
                storeBlock(rt, lid, rsp + 2, got - 2);
            rt.step = none ? 0xFF : (uint8_t)(rt.step + 1);
            portENTER_CRITICAL(&s_mux);
            rt.st.pct = (uint8_t)(2 + lid * 97 / 0xFE);
            portEXIT_CRITICAL(&s_mux);
            if (!none) continue;
        }

        char doneMsg[96];
        snprintf(doneMsg, sizeof doneMsg, "Connected: %u data block%s (21 01-FE)", (unsigned)rt.st.nBlocks,
                 rt.st.nBlocks == 1 ? "" : "s");
        finishJob(rt, doneMsg);
        log_i("biu: 0x%X %s [%s]", (unsigned)rt.st.tx, doneMsg, rt.st.partId[0] ? rt.st.partId : "no ID");
        return;
    }
}

static void refreshStep(BiuRuntime &rt) {
    if (rt.st.nBlocks == 0) { probeStep(rt); return; }
    uint8_t rsp[64];
    size_t got = 0;
    char why[48] = "";
    for (uint8_t k = 0; k < BIU_STEP_MAX && rt.step < rt.st.nBlocks; k++) {
        const uint8_t lid = rt.st.blocks[rt.step].lid;
        const uint8_t req[2] = { 0x21, lid };
        const IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 2,
                                        rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
        if (r == ISO_BUSY) return;
        if (r == ISO_OK && got >= 2 && rsp[0] == 0x61 && rsp[1] == lid)
            storeBlock(rt, lid, rsp + 2, got - 2);
        rt.step++;
        portENTER_CRITICAL(&s_mux);
        rt.st.pct = (uint8_t)(rt.step * 90 / (rt.st.nBlocks ? rt.st.nBlocks : 1));
        portEXIT_CRITICAL(&s_mux);
    }
    if (rt.step >= rt.st.nBlocks) {
        char msg[96];
        snprintf(msg, sizeof msg, "Refreshed %u block%s", (unsigned)rt.st.nBlocks, rt.st.nBlocks == 1 ? "" : "s");
        finishJob(rt, msg);
    }
}

static void actuateStep(BiuRuntime &rt) {
    const char *blk = koeoBlocked();
    if (*blk) {
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output test refused: %s", blk);
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }
    uint8_t rsp[16];
    size_t got = 0;
    char why[48] = "";
    const uint8_t req[4] = { 0x30, rt.reqOutId, 0x07, rt.reqOutVal };
    IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 4, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
    if (r == ISO_BUSY) return;
    if (r == ISO_NRC && got >= 3 && (rsp[2] == 0x7F || rsp[2] == 0x80 || rsp[2] == 0x22)) {
        if (enterExtendedSession(rt))
            r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 4, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
    }
    if (r == ISO_OK && got >= 2 && rsp[0] == 0x70 && rsp[1] == rt.reqOutId) {
        const uint32_t now = millis();
        rt.actEndMs = now + rt.reqOutMs;
        rt.lastTpMs = now;
        portENTER_CRITICAL(&s_mux);
        rt.st.actActive = true;
        rt.st.actId     = rt.reqOutId;
        rt.st.actVal    = rt.reqOutVal;
        rt.st.actLeftMs = rt.reqOutMs;
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output 0x%02X active (0x%02X) for %u.%u s…",
                 rt.reqOutId, rt.reqOutVal, rt.reqOutMs / 1000u, rt.reqOutMs % 1000u / 100u);   // no float under a lock
        portEXIT_CRITICAL(&s_mux);
        log_i("biu: actuated output 0x%02X = 0x%02X for %u ms", rt.reqOutId, rt.reqOutVal, (unsigned)rt.reqOutMs);
    } else {
        const uint8_t nrc = (r == ISO_NRC && got >= 3) ? rsp[2] : 0;
        leaveExtendedSession(rt);
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output 0x%02X refused: %s",
                 rt.reqOutId, nrc ? biuNrcText(nrc) : (*why ? why : "no reply"));
        portEXIT_CRITICAL(&s_mux);
    }
    finishJob(rt, nullptr);
}

static void sendCmdStep(BiuRuntime &rt) {
    const bool needKoeo = isWriteOrControlSid(rt.cmdReq, rt.cmdReqLen);
    const char *blk = needKoeo ? koeoBlocked() : readBlocked();
    if (*blk) {
        portENTER_CRITICAL(&s_mux);
        rt.st.cmd.busy = false;
        rt.st.cmd.done = true;
        rt.st.cmd.ok   = false;
        snprintf(rt.st.cmd.note, sizeof rt.st.cmd.note, "Refused: %s", blk);
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }

    uint8_t rsp[BIU_CMD_CAP];
    size_t got = 0;
    char why[48] = "";
    const uint32_t t0 = millis();
    const IsoResult r = isoExchange(rt.cmdTx, rt.cmdRx, rt.cmdTx, rt.cmdReq, rt.cmdReqLen,
                                    rsp, sizeof rsp, got, 300, why, sizeof why);
    if (r == ISO_BUSY) return;
    const uint16_t lat = (uint16_t)(millis() - t0);
    const uint32_t key = (rt.cmdTx << 16) | ((uint32_t)rt.cmdReq[0] << 8) | (rt.cmdReqLen > 1 ? rt.cmdReq[1] : 0);

    // A block of the computer this card reads: shown with its blocks.
    if (r == ISO_OK && rt.cmdTx == rt.st.tx && rt.cmdReqLen == 2 && rt.cmdReq[0] == 0x21 &&
        got >= 2 && rsp[0] == 0x61 && rsp[1] == rt.cmdReq[1]) {
        storeBlock(rt, rt.cmdReq[1], rsp + 2, got - 2);
    }

    portENTER_CRITICAL(&s_mux);
    BiuCmdView &cv = rt.st.cmd;
    if (r == ISO_OK && rt.lastKey == key && cv.ok && cv.rspLen > 0) {
        cv.prevLen = cv.rspLen;
        memcpy(cv.prev, cv.rsp, BIU_CMD_CAP);
    } else if (rt.lastKey != key) {
        cv.prevLen = 0;
    }
    if (r == ISO_OK) rt.lastKey = key;

    cv.busy   = false;
    cv.done   = true;
    cv.ok     = (r == ISO_OK);
    cv.nrc    = (r == ISO_NRC && got >= 3) ? rsp[2] : 0;
    cv.tx     = rt.cmdTx;
    cv.rx     = rt.cmdRx;
    cv.reqLen = rt.cmdReqLen;
    memcpy(cv.req, rt.cmdReq, rt.cmdReqLen);
    cv.rspLen = (uint8_t)(got > BIU_CMD_CAP ? BIU_CMD_CAP : got);
    if (cv.rspLen) memcpy(cv.rsp, rsp, cv.rspLen);
    cv.latMs  = lat;
    cv.count++;
    if (r == ISO_OK) {
        snprintf(cv.note, sizeof cv.note, "Positive reply (%u B in %u ms)", (unsigned)got, (unsigned)lat);
    } else if (r == ISO_NRC) {
        snprintf(cv.note, sizeof cv.note, "Refused (7F %02X %02X): %s",
                 rt.cmdReq[0], cv.nrc, biuNrcText(cv.nrc));
    } else {
        snprintf(cv.note, sizeof cv.note, "No reply (%s)", *why ? why : "timeout");
    }
    portEXIT_CRITICAL(&s_mux);
    finishJob(rt, nullptr);
}

/* ─────────────────────────────── public API ──────────────────────────────── */

void biuStep() {
    if (!s_rt) return;
    BiuRuntime &rt = *s_rt;

    // 1. Bounded output actuation watchdog always runs first!
    if (rt.st.actActive) {
        const uint32_t now = millis();
        if (s_stopActWanted) {
            s_stopActWanted = false;
            releaseOutputNow(rt, "stopped by user");
        } else if (!diagBusAlive() || engineOrMoving()) {
            releaseOutputNow(rt, "safety abort: engine/motion");
        } else if ((int32_t)(now - rt.actEndMs) >= 0) {
            releaseOutputNow(rt, "timer finished");
        } else {
            portENTER_CRITICAL(&s_mux);
            rt.st.actLeftMs = rt.actEndMs - now;
            portEXIT_CRITICAL(&s_mux);
            if (now - rt.lastTpMs >= 1500) {
                uint8_t rsp[8]; size_t got = 0; char why[24];
                const uint8_t tp[2] = { 0x3E, 0x00 };
                isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, tp, 2, rsp, sizeof rsp, got, 80, why, sizeof why);
                rt.lastTpMs = millis();
            }
        }
    } else {
        s_stopActWanted = false;
    }

    if (rt.job == JOB_NONE) return;
    const char *b = readBlocked();
    if (*b && rt.job != JOB_ACTUATE && rt.job != JOB_SEND) {
        finishJob(rt, b);
        return;
    }
    switch (rt.job) {
        case JOB_PROBE:   probeStep(rt);       break;
        case JOB_REFRESH: refreshStep(rt);     break;
        case JOB_ACTUATE: actuateStep(rt);     break;
        case JOB_SEND:    sendCmdStep(rt);     break;
        default:          finishJob(rt, nullptr); break;
    }
}

bool biuRequestProbe(uint32_t tx, uint32_t rx, char *why, size_t cap) {
    const char *b = readBlocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (!validDiagPair(tx, rx, why, cap)) return false;
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE || rt->st.actActive) {
        portEXIT_CRITICAL(&s_mux);
        snprintf(why, cap, rt->st.actActive ? "an output test is running" : "busy");
        return false;
    }
    rt->job = JOB_PROBE;
    rt->step = 0;
    rt->st.tx = tx;
    rt->st.rx = rx;
    rt->st.nBlocks = 0;
    rt->st.busy = true;
    rt->st.pct = 0;
    snprintf(rt->st.note, sizeof rt->st.note, "Asking 0x%X…", (unsigned)tx);
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool biuRequestRefresh(char *why, size_t cap) {
    const char *b = readBlocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "busy"); return false; }
    rt->job = rt->st.nBlocks ? JOB_REFRESH : JOB_PROBE;
    rt->step = 0;
    rt->st.busy = true;
    rt->st.pct = 0;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool biuRequestActuate(uint8_t outId, uint8_t state, uint16_t durationMs, char *why, size_t cap) {
    const char *blk = koeoBlocked();
    if (*blk) { snprintf(why, cap, "%s", blk); return false; }
    if (outId == 0 || outId == 0xFF) { snprintf(why, cap, "invalid output ID"); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    if (!rt->st.connected || !rt->st.tx) { snprintf(why, cap, "read a computer's blocks first: it is the one tested"); return false; }
    const uint16_t clampedMs = durationMs < 500 ? 500 : (durationMs > 5000 ? 5000 : durationMs);
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "busy"); return false; }
    rt->reqOutId  = outId;
    rt->reqOutVal = state;
    rt->reqOutMs  = clampedMs;
    rt->job       = JOB_ACTUATE;
    rt->step      = 0;
    rt->st.busy   = true;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

void biuRequestStopActuate() {
    s_stopActWanted = true;
}

bool biuRequestSend(uint32_t tx, uint32_t rx, const uint8_t *req, size_t len, char *why, size_t cap) {
    if (!req || len < 1 || len > 16) {
        snprintf(why, cap, "command must be 1 to 16 bytes");
        return false;
    }
    if (isBlockedDangerous(req, len)) {
        snprintf(why, cap, "service 0x%02X (reset/security/flash/routine) is blocked for vehicle safety", req[0]);
        return false;
    }
    if (!validDiagPair(tx, rx, why, cap)) return false;
    const char *blk = isWriteOrControlSid(req, len) ? koeoBlocked() : readBlocked();
    if (*blk) { snprintf(why, cap, "%s", blk); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "busy"); return false; }
    rt->cmdTx = tx;
    rt->cmdRx = rx;
    rt->cmdReqLen = (uint8_t)len;
    memcpy(rt->cmdReq, req, len);
    rt->st.cmd.busy = true;
    rt->job = JOB_SEND;
    rt->step = 0;
    rt->st.busy = true;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

void biuGetStatus(BiuStatus &out) {
    if (!s_rt) {
        out = BiuStatus();
        return;
    }
    portENTER_CRITICAL(&s_mux);
    out = s_rt->st;
    out.ageMs = s_rt->lastOkMs ? millis() - s_rt->lastOkMs : UINT32_MAX;
    portEXIT_CRITICAL(&s_mux);
}
