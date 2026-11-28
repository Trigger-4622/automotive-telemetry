/**
 * @file Biu.cpp
 * @brief 5th-Gen Subaru Legacy (BM/BR, CVT) Body Integrated Unit communication,
 *        live gateway/switch decoding, KOEO customization, bounded output
 *        actuation, and interactive ISO-TP command console - see Biu.h.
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

/** Subaru BM/BR + SSM-III BIU local identifiers probed by "Connect & read". */
static const uint8_t BIU_PROBE_LIDS[] = {
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35,             // BM/BR generation body/gateway blocks
    0x40, 0x41,                                     // BIU analog voltages & HS/LS-CAN gateway
    0x50, 0x51, 0x52, 0x53, 0x54,                   // Switches, lighting, time/temp, options, mode
    0x60, 0x61                                      // VDC/ABS condition & destination/touch status
};
static constexpr size_t BIU_PROBE_N = sizeof(BIU_PROBE_LIDS) / sizeof(BIU_PROBE_LIDS[0]);
static constexpr uint32_t BIU_REPLY_MS = 180;
static constexpr uint8_t  BIU_STEP_MAX = 3;

enum BiuJob : uint8_t {
    JOB_NONE = 0,
    JOB_PROBE,
    JOB_REFRESH,
    JOB_CUSTOM,
    JOB_ACTUATE,
    JOB_SEND,
};

struct BiuRuntime {
    BiuStatus st;
    uint32_t  lastOkMs = 0;
    uint8_t   job = JOB_NONE;
    uint8_t   step = 0;

    /* Pending customization write */
    BiuCustomKind cfgKind = BIU_CFG_TIME_TEMP;
    int       cfgA = 0, cfgB = 0, cfgC = 0;

    /* Pending / active output actuation */
    uint8_t   reqOutId = 0, reqOutVal = 0;
    uint16_t  reqOutMs = 2000;
    uint32_t  actEndMs = 0, lastTpMs = 0;
    bool      extSession = false;

    /* Pending raw command */
    uint32_t  cmdTx = BIU_DEFAULT_TX, cmdRx = BIU_DEFAULT_RX;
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

static bool isWriteOrControlSid(const uint8_t *req, size_t len) {
    if (!len) return false;
    const uint8_t sid = req[0];
    if (sid == 0x30) return !(len >= 3 && req[2] == 0x01);  // 30 <id> 01 only reads state
    return sid == 0x04 || sid == 0x14 || sid == 0x2E || sid == 0x2F || sid == 0x3B;
}

static bool isBlockedDangerousSid(uint8_t sid) {
    switch (sid) {
        case 0x11: // ECUReset
        case 0x27: // SecurityAccess
        case 0x28: // CommunicationControl
        case 0x31: // RoutineControl / erase
        case 0x34: // RequestDownload
        case 0x35: // RequestUpload
        case 0x36: // TransferData
        case 0x37: // RequestTransferExit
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

/** Update stored BIU block and recompute decoded engineering telemetry. */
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

    BiuDecoded &d = rt.st.dec;
    if (lid == 0x40 && len >= 8) {
        d.have40      = true;
        d.ctrlBattV   = payload[0] * 0.0843f;
        d.backupBattV = payload[1] * 0.0843f;
        d.ignV        = payload[2] * 0.0843f;
        d.accV        = payload[3] * 0.0843f;
        d.illumPct    = payload[5] * 0.4f;
        d.ambientC    = payload[7] * 0.5f - 40.0f;
        if (len >= 10) d.fuelOhm = payload[9] * 0.4f;
        if (len >= 12) d.regKeys = payload[11];
    } else if (lid == 0x41 && len >= 10) {
        d.have41     = true;
        d.wheelKmh   = (float)((uint16_t)payload[0] | ((uint16_t)payload[1] << 8)) * 0.05625f;
        d.vdcFcode   = (uint16_t)payload[2] | ((uint16_t)payload[3] << 8);
        d.blowerStep = payload[4];
        d.fuelCcPerS = (float)((uint16_t)payload[7] | ((uint16_t)payload[8] << 8)) * 0.001f;
        d.coolantC   = (int16_t)payload[9] - 40;
        if (len >= 12) d.cvtStage = payload[11];
        if (len >= 13) d.shiftPos = payload[12];
    } else if (lid == 0x50 && len >= 5) {
        d.have50 = true;
        uint32_t sw = d.swBits & ((1u << 18) | (1u << 19) | (1u << 20) | (1u << 21)); // keep 0x51 lamp bits if set
        auto setSw = [&](uint8_t bit, bool on) {
            if (on) sw |= (1u << bit); else sw &= ~(1u << bit);
        };
        setSw(8,  (payload[0] & 0x01) != 0); // stop light sw
        setSw(20, (payload[0] & 0x04) != 0); // front fog sw
        setSw(21, (payload[0] & 0x08) != 0); // rear fog sw
        setSw(18, (payload[0] & 0x10) != 0); // light sw
        setSw(0,  (payload[1] & 0x01) != 0); // door FL (driver)
        setSw(1,  (payload[1] & 0x02) != 0); // door FR (passenger)
        setSw(2,  (payload[1] & 0x04) != 0); // door RR
        setSw(3,  (payload[1] & 0x08) != 0); // door RL
        setSw(4,  (payload[1] & 0x10) != 0); // boot / rear gate
        setSw(22, (payload[1] & 0x20) != 0); // CVT paddle / manual up
        setSw(23, (payload[1] & 0x40) != 0); // CVT paddle / manual down
        setSw(9,  (payload[1] & 0x80) != 0); // P position switch
        setSw(14, (payload[2] & 0x01) != 0); // wiper sw
        setSw(15, (payload[2] & 0x04) != 0); // washer sw
        setSw(13, (payload[2] & 0x10) != 0); // wiper deicer sw
        setSw(11, (payload[2] & 0x20) != 0); // rear defogger sw
        setSw(6,  (payload[3] & 0x10) != 0); // driver seatbelt unfastened
        setSw(7,  (payload[3] & 0x20) != 0); // passenger seatbelt unfastened
        setSw(5,  (payload[4] & 0x01) != 0); // parking brake
        if (len >= 6) {
            setSw(12, (payload[5] & 0x01) != 0); // rear defogger relay out
            setSw(10, (payload[5] & 0x20) != 0); // shift-lock solenoid
            setSw(16, (payload[5] & 0x80) != 0); // hazard output
        }
        if (len >= 7) {
            setSw(17, (payload[6] & 0x10) != 0); // room lamp output
        }
        if (len >= 8) {
            setSw(24, (payload[7] & 0x04) != 0); // SPORT lamp
            setSw(25, (payload[7] & 0x10) != 0); // CVTF / ATF temp lamp
            setSw(26, (payload[7] & 0x40) != 0); // ECO lamp
            setSw(27, (payload[7] & 0x80) != 0); // VDC OFF switch/lamp
        }
        d.swBits = sw;
    } else if (lid == 0x51 && len >= 2) {
        d.have51 = true;
        if (payload[0] & 0x03) d.swBits |= (1u << 18);  // tail / headlamp
        if (payload[0] & 0x0C) d.swBits |= (1u << 19);  // high beam / pass
        else                   d.swBits &= ~(1u << 19);
        if (payload[1] & 0x04) d.swBits |= (1u << 20);  // front fog out
    } else if (lid == 0x52 && len >= 2) {
        d.have52        = true;
        d.roomLampDelay = payload[0] & 0x03;
        d.autoLockSec   = (uint8_t)((payload[1] & 0x07) * 10);
        if (len >= 3) {
            const int rawOff = payload[2] & 0x07;
            d.tempOffsetHalfC = (int8_t)((rawOff & 4) ? (rawOff - 8) : rawOff);
        }
    } else if (lid == 0x53 && len >= 2) {
        d.have53 = true;
        d.optLen = (uint8_t)(len > 5 ? 5 : len);
        memcpy(d.optBytes, payload, d.optLen);
    } else if (lid == 0x54 && len >= 1) {
        d.have54      = true;
        d.factoryMode = (payload[0] & 0x01) != 0;
    }
    rt.lastOkMs = millis() ? millis() : 1;
    rt.st.connected = true;
    portEXIT_CRITICAL(&s_mux);

    // Publish ambient temperature when BIU 21 40 reports a plausible value (-40..+80 C)
    // using SRC_SSM so broadcast CAN or OBD-II 0x46 still takes precedence when present.
    if (lid == 0x40 && len >= 8) {
        const float amb = payload[7] * 0.5f - 40.0f;
        if (amb >= -39.5f && amb <= 80.0f) publishMetric(METRIC_ID_AMBIENT_TEMP, amb, SRC_SSM);
    }
}

/** Negotiate an extended diagnostic session on @p tx/@p rx (UDS 10 03 -> KWP 10 C0 -> 10 85). */
static bool enterExtendedSession(BiuRuntime &rt) {
    static const uint8_t MODES[] = { 0x03, 0xC0, 0x85 };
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
    snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output 0x%02X returned to BIU (%s)", id, reason);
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
    // Match verified reply address from Computers if the user scanned earlier.
    if (rt.step == 0) {
        CompFound f;
        for (size_t i = 0; compFoundAt(i, f); i++)
            if (f.tx == BIU_DEFAULT_TX) { rt.st.tx = f.tx; rt.st.rx = f.rx; break; }
        if (idHeardOnBus(rt.st.tx)) {
            finishJob(rt, "0x750 is broadcast on this bus - refusing to transmit");
            return;
        }
    }

    uint8_t rsp[64];
    size_t got = 0;
    char why[48] = "";

    for (uint8_t k = 0; k < BIU_STEP_MAX; k++) {
        // Step 0: TesterPresent + KWP/UDS Identification
        if (rt.step == 0) {
            const uint8_t tp[2] = { 0x3E, 0x00 };
            IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, tp, 2, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
            if (r == ISO_BUSY) return;
            if (r == ISO_NO_REPLY) {
                portENTER_CRITICAL(&s_mux);
                rt.st.connected = false;
                portEXIT_CRITICAL(&s_mux);
                char msg[96];
                snprintf(msg, sizeof msg, "No reply from BIU on 0x%03X -> 0x%03X (%s)",
                         (unsigned)rt.st.tx, (unsigned)rt.st.rx, *why ? why : "check ignition");
                finishJob(rt, msg);
                return;
            }
            const uint8_t idKwp[2] = { 0x1A, 0x80 };
            r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, idKwp, 2, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
            if (r == ISO_BUSY) return;
            char part[28] = "";
            if (r == ISO_OK && got > 2 && rsp[0] == 0x5A) {
                extractAscii(rsp + 2, got - 2, part, sizeof part);
            } else {
                const uint8_t idUds[3] = { 0x22, 0xF1, 0x87 };
                r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, idUds, 3, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
                if (r == ISO_OK && got > 3 && rsp[0] == 0x62) extractAscii(rsp + 3, got - 3, part, sizeof part);
            }
            portENTER_CRITICAL(&s_mux);
            rt.st.connected = true;
            rt.lastOkMs = millis() ? millis() : 1;
            if (part[0]) strlcpy(rt.st.partId, part, sizeof rt.st.partId);
            rt.st.nBlocks = 0;
            rt.st.pct = 12;
            portEXIT_CRITICAL(&s_mux);
            rt.step = 1;
            continue;
        }

        // Steps 1 .. BIU_PROBE_N: probe BIU 21 <lid> blocks
        if (rt.step <= BIU_PROBE_N) {
            const uint8_t lid = BIU_PROBE_LIDS[rt.step - 1];
            const uint8_t req[2] = { 0x21, lid };
            const IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, req, 2,
                                            rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
            if (r == ISO_BUSY) return;
            if (r == ISO_OK && got >= 2 && rsp[0] == 0x61 && rsp[1] == lid)
                storeBlock(rt, lid, rsp + 2, got - 2);
            rt.step++;
            portENTER_CRITICAL(&s_mux);
            rt.st.pct = (uint8_t)(12 + (rt.step - 1) * 78 / BIU_PROBE_N);
            portEXIT_CRITICAL(&s_mux);
            continue;
        }

        // Final step: query Lineartronic CVT TCM (0x7E1 -> 0x7E9) UDS 22 10 17 CVTF temp
        if (!idHeardOnBus(0x7E1)) {
            const uint8_t cvtReq[3] = { 0x22, 0x10, 0x17 };
            const IsoResult r = isoExchange(0x7E1, 0x7E9, 0x7E1, cvtReq, 3,
                                            rsp, sizeof rsp, got, 120, why, sizeof why);
            if (r == ISO_BUSY) return;
            if (r == ISO_OK && got >= 4 && rsp[0] == 0x62 && rsp[1] == 0x10 && rsp[2] == 0x17) {
                const int16_t tf = (int16_t)rsp[3] - 50;
                portENTER_CRITICAL(&s_mux);
                rt.st.dec.cvtTempOk = true;
                rt.st.dec.cvtTempC  = tf;
                portEXIT_CRITICAL(&s_mux);
                if (tf >= -40 && tf <= 180) publishMetric(METRIC_ID_ATF_TEMP, (float)tf, SRC_SSM);
                const uint8_t tcmPart[3] = { 0x22, 0xF1, 0x87 };
                if (isoExchange(0x7E1, 0x7E9, 0x7E1, tcmPart, 3, rsp, sizeof rsp, got, 120, why, sizeof why) == ISO_OK &&
                    got > 3 && rsp[0] == 0x62) {
                    char tp[20] = "";
                    extractAscii(rsp + 3, got - 3, tp, sizeof tp);
                    portENTER_CRITICAL(&s_mux);
                    if (tp[0]) strlcpy(rt.st.dec.cvtPart, tp, sizeof rt.st.dec.cvtPart);
                    portEXIT_CRITICAL(&s_mux);
                }
            }
        }

        char doneMsg[96];
        snprintf(doneMsg, sizeof doneMsg, "BIU connected (%u block%s%s)",
                 (unsigned)rt.st.nBlocks, rt.st.nBlocks == 1 ? "" : "s",
                 rt.st.dec.cvtTempOk ? ", Lineartronic CVT live" : "");
        finishJob(rt, doneMsg);
        log_i("biu: %s [%s]", doneMsg, rt.st.partId[0] ? rt.st.partId : "no ID");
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
        if (rt.st.dec.cvtTempOk && !idHeardOnBus(0x7E1)) {
            const uint8_t cvtReq[3] = { 0x22, 0x10, 0x17 };
            if (isoExchange(0x7E1, 0x7E9, 0x7E1, cvtReq, 3, rsp, sizeof rsp, got, 120, why, sizeof why) == ISO_OK &&
                got >= 4 && rsp[0] == 0x62) {
                const int16_t tf = (int16_t)rsp[3] - 50;
                portENTER_CRITICAL(&s_mux);
                rt.st.dec.cvtTempC = tf;
                portEXIT_CRITICAL(&s_mux);
                if (tf >= -40 && tf <= 180) publishMetric(METRIC_ID_ATF_TEMP, (float)tf, SRC_SSM);
            }
        }
        char msg[96];
        snprintf(msg, sizeof msg, "Refreshed %u BIU block%s", (unsigned)rt.st.nBlocks, rt.st.nBlocks == 1 ? "" : "s");
        finishJob(rt, msg);
    }
}

static void customWriteStep(BiuRuntime &rt) {
    const char *blk = koeoBlocked();
    if (*blk) {
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Refused: %s", blk);
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }

    const uint8_t readLid  = rt.cfgKind == BIU_CFG_TIME_TEMP ? 0x52 : 0x53;
    const uint8_t writeLid = rt.cfgKind == BIU_CFG_TIME_TEMP ? 0x8A : 0x8C;
    uint8_t rsp[32];
    size_t got = 0;
    char why[48] = "";

    // 1. Fresh read of current BIU customization bytes (read-modify-write).
    const uint8_t rreq[2] = { 0x21, readLid };
    IsoResult r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, rreq, 2, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
    if (r == ISO_BUSY) return;
    if (r != ISO_OK || got < 4 || rsp[0] != 0x61 || rsp[1] != readLid) {
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Cannot read current 21 %02X before writing (%s)",
                 readLid, r == ISO_NRC && got >= 3 ? biuNrcText(rsp[2]) : (*why ? why : "no reply"));
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }
    const size_t dlen = got - 2;
    if (dlen > 8) {
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Unexpected 21 %02X length (%u B)", readLid, (unsigned)dlen);
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }

    uint8_t wreq[10] = { 0x3B, writeLid };
    memcpy(wreq + 2, rsp + 2, dlen);
    if (rt.cfgKind == BIU_CFG_TIME_TEMP) {
        wreq[2] = (uint8_t)((wreq[2] & ~0x03u) | (rt.cfgA & 0x03));
        wreq[3] = (uint8_t)((wreq[3] & ~0x07u) | (rt.cfgB & 0x07));
        if (dlen >= 3) {
            const uint8_t rawOff = (uint8_t)(rt.cfgC < 0 ? (rt.cfgC + 8) & 0x07 : rt.cfgC & 0x03);
            wreq[4] = (uint8_t)((wreq[4] & ~0x07u) | rawOff);
        }
    } else {
        const int byteIdx = rt.cfgA, bitIdx = rt.cfgB;
        if (byteIdx < 0 || byteIdx > 1 || (size_t)byteIdx >= dlen || bitIdx < 0 || bitIdx > 7) {
            portENTER_CRITICAL(&s_mux);
            strlcpy(rt.st.writeNote, "Refused: only comfort option bytes 0-1 may be edited", sizeof rt.st.writeNote);
            portEXIT_CRITICAL(&s_mux);
            finishJob(rt, nullptr);
            return;
        }
        if (rt.cfgC) wreq[2 + byteIdx] |= (uint8_t)(1u << bitIdx);
        else         wreq[2 + byteIdx] &= (uint8_t)~(1u << bitIdx);
    }

    // 2. Write via 3B <writeLid>; negotiate extended diagnostic session if required.
    r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, wreq, 2 + dlen, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
    if (r == ISO_NRC && got >= 3 && (rsp[2] == 0x7F || rsp[2] == 0x80 || rsp[2] == 0x22)) {
        if (enterExtendedSession(rt))
            r = isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, wreq, 2 + dlen, rsp, sizeof rsp, got, BIU_REPLY_MS, why, sizeof why);
    }
    if (r != ISO_OK || got < 2 || rsp[0] != 0x7B || rsp[1] != writeLid) {
        const uint8_t nrc = (r == ISO_NRC && got >= 3) ? rsp[2] : 0;
        leaveExtendedSession(rt);
        portENTER_CRITICAL(&s_mux);
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Write 3B %02X failed: %s",
                 writeLid, nrc ? biuNrcText(nrc) : (*why ? why : "no reply"));
        portEXIT_CRITICAL(&s_mux);
        finishJob(rt, nullptr);
        return;
    }

    // 3. Re-read 21 <readLid> to confirm & update UI state, then close session.
    uint8_t vrsp[32];
    size_t vgot = 0;
    bool verified = false;
    if (isoExchange(rt.st.tx, rt.st.rx, rt.st.tx, rreq, 2, vrsp, sizeof vrsp, vgot, BIU_REPLY_MS, why, sizeof why) == ISO_OK &&
        vgot == 2 + dlen && vrsp[0] == 0x61) {
        storeBlock(rt, readLid, vrsp + 2, dlen);
        verified = memcmp(vrsp + 2, wreq + 2, dlen) == 0;
    }
    leaveExtendedSession(rt);

    portENTER_CRITICAL(&s_mux);
    snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Saved 3B %02X (%s)",
             writeLid, verified ? "verified by re-read" : "accepted by BIU");
    portEXIT_CRITICAL(&s_mux);
    log_i("biu: wrote 3B %02X (%s)", writeLid, verified ? "verified" : "ok");
    finishJob(rt, nullptr);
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
        snprintf(rt.st.writeNote, sizeof rt.st.writeNote, "Output 0x%02X active (0x%02X) for %.1f s…",
                 rt.reqOutId, rt.reqOutVal, rt.reqOutMs / 1000.0f);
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

    // Also feed standard BIU block reads into the decoded BIU snapshot automatically!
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
    if (*b && rt.job != JOB_CUSTOM && rt.job != JOB_ACTUATE && rt.job != JOB_SEND) {
        finishJob(rt, b);
        return;
    }
    switch (rt.job) {
        case JOB_PROBE:   probeStep(rt);       break;
        case JOB_REFRESH: refreshStep(rt);     break;
        case JOB_CUSTOM:  customWriteStep(rt); break;
        case JOB_ACTUATE: actuateStep(rt);     break;
        case JOB_SEND:    sendCmdStep(rt);     break;
        default:          finishJob(rt, nullptr); break;
    }
}

bool biuRequestProbe(char *why, size_t cap) {
    const char *b = readBlocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "BIU is busy"); return false; }
    rt->job = JOB_PROBE;
    rt->step = 0;
    rt->st.busy = true;
    rt->st.pct = 0;
    strlcpy(rt->st.note, "Connecting to BIU (0x750)…", sizeof rt->st.note);
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool biuRequestRefresh(char *why, size_t cap) {
    const char *b = readBlocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "BIU is busy"); return false; }
    rt->job = rt->st.nBlocks ? JOB_REFRESH : JOB_PROBE;
    rt->step = 0;
    rt->st.busy = true;
    rt->st.pct = 0;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool biuRequestCustomWrite(BiuCustomKind kind, int a, int b, int c, char *why, size_t cap) {
    const char *blk = koeoBlocked();
    if (*blk) { snprintf(why, cap, "%s", blk); return false; }
    if (kind == BIU_CFG_TIME_TEMP) {
        if (a < 0 || a > 3 || b < 0 || b > 6 || c < -4 || c > 3) {
            snprintf(why, cap, "value out of range");
            return false;
        }
    } else if (kind == BIU_CFG_OPTION_BIT) {
        if (a < 0 || a > 1 || b < 0 || b > 7 || (c != 0 && c != 1)) {
            snprintf(why, cap, "only comfort option bytes 0-1 bits 0-7 may be toggled");
            return false;
        }
    } else {
        snprintf(why, cap, "unknown customization target");
        return false;
    }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "BIU is busy"); return false; }
    rt->cfgKind = kind;
    rt->cfgA = a; rt->cfgB = b; rt->cfgC = c;
    rt->job = JOB_CUSTOM;
    rt->step = 0;
    rt->st.busy = true;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

bool biuRequestActuate(uint8_t outId, uint8_t state, uint16_t durationMs, char *why, size_t cap) {
    const char *blk = koeoBlocked();
    if (*blk) { snprintf(why, cap, "%s", blk); return false; }
    if (outId == 0 || outId == 0xFF) { snprintf(why, cap, "invalid output ID"); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    const uint16_t clampedMs = durationMs < 500 ? 500 : (durationMs > 5000 ? 5000 : durationMs);
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "BIU is busy"); return false; }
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
    if (isBlockedDangerousSid(req[0])) {
        snprintf(why, cap, "service 0x%02X (reset/security/flash/routine) is blocked for vehicle safety", req[0]);
        return false;
    }
    if (!validDiagPair(tx, rx, why, cap)) return false;
    const char *blk = isWriteOrControlSid(req, len) ? koeoBlocked() : readBlocked();
    if (*blk) { snprintf(why, cap, "%s", blk); return false; }
    BiuRuntime *rt = ensureRt();
    if (!rt) { snprintf(why, cap, "out of memory"); return false; }
    portENTER_CRITICAL(&s_mux);
    if (rt->job != JOB_NONE) { portEXIT_CRITICAL(&s_mux); snprintf(why, cap, "BIU is busy"); return false; }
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
