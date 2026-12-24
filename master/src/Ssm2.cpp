/**
 * @file Ssm2.cpp
 * @brief Subaru SSM2 over CAN — rewritten after FreeSSM and RomRaider.
 *
 * ## What the reference implementations do, and this now does too
 *
 * - Requests go to 0x7E0 and replies come from request + 8 = 0x7E8
 *   (FreeSSM SSMprotocol2: CU address 0x7E0; receiveReplyISO15765 checks
 *   msgaddr == ecuaddr + 8).
 * - Init: `AA` → `EA` + SYS ID (3) + ROM ID (5) + 32/48/96 capability bytes;
 *   FreeSSM accepts total lengths 41, 57 and 105 only.
 * - Read: `A8 00 <addr24>…` → `E8 <one byte per address>`, reply length
 *   exactly 1 + addresses (FreeSSM ReadMultipleDatabytes).
 * - At most 33 addresses per request: FreeSSM's max_bytes_per_multiread,
 *   with the note that control units have limits well below the protocol's.
 * - Frames padded to 8 bytes with 0x00, as J2534's ISO15765_FRAME_PAD does
 *   for both tools - and as this ECU pads its own replies.
 * - Our flow control asks for BS 0 / STmin 0 (the J2534 defaults); the
 *   ECU's STmin is honoured on the way out.
 * - A reply may take up to a second (ELM327 ATSTFA in FreeSSM); a failed
 *   exchange is retried a few times before the ECU is considered gone.
 * - Negative response `7F <svc> <code>`: 0x78 means "still working, wait".
 *
 * ## What it adds for sharing a live vehicle bus
 *
 * The desktop tools own the bus while they log. This does not, so:
 * - Paced: a minimum gap between exchanges (default 100 ms, 10/s). SSM2 now
 *   only carries what OBD-II and the broadcast frames cannot, so that is
 *   plenty, and it leaves the ECU's own CAN traffic undisturbed.
 * - Our consecutive frames are spaced at least 1 ms apart even when the ECU
 *   would accept them back to back, so a request is never a solid burst.
 * - Stray frames - a late OBD-II reply, anything for another service - are
 *   ignored instead of failing the exchange.
 * - An address the ECU refuses is found by bisecting the refused request and
 *   then dropped, instead of failing every request that contains it.
 * - Nothing is transmitted while the bus guard (main.cpp) has requests
 *   paused after seeing bus errors during our transmissions.
 */
#include "Ssm2.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <vector>

#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"

/* ─────────────────────────────── protocol ────────────────────────────────── */

static constexpr uint8_t PCI_SF = 0x00;  /**< Single frame.      */
static constexpr uint8_t PCI_FF = 0x10;  /**< First frame.       */
static constexpr uint8_t PCI_CF = 0x20;  /**< Consecutive frame. */
static constexpr uint8_t PCI_FC = 0x30;  /**< Flow control.      */

static constexpr uint8_t SSM_CMD_INIT = 0xAA;
static constexpr uint8_t SSM_RSP_INIT = 0xEA;
static constexpr uint8_t SSM_CMD_READ = 0xA8;
static constexpr uint8_t SSM_RSP_READ = 0xE8;
static constexpr uint8_t SSM_CMD_BLOCK = 0xA0;   /**< n bytes from an address on. */
static constexpr uint8_t SSM_RSP_BLOCK = 0xE0;
static constexpr uint8_t SSM_NEGATIVE = 0x7F;
static constexpr uint8_t NRC_PENDING  = 0x78;

/** FreeSSM's per-request ceiling; the adaptive size never exceeds it. */
static constexpr size_t  MAX_ADDR   = 33;
/** ...and the floor: 1 for ECUs that reject multi-address 0xA8 with NRC 0x12
 *  (two-byte parameters are split into two sequential single-address reads). */
static constexpr size_t  MIN_ADDR   = 1;
/** Reply wait is Cfg.ssmTimeoutMs (FreeSSM/ELM: 1000 ms); after a "pending"
 *  negative response the ECU gets this long. */
static constexpr uint32_t T_PENDING_MS = 3000;
/** ISO 15765-2 N_Bs (wait for flow control) and N_Cr (between our CFs'
 *  replies), kept below the standard 1000 ms so a dead ECU is noticed fast. */
static constexpr uint32_t T_FC_MS = 500;
static constexpr uint32_t T_CF_MS = 250;
/** Consecutive failures before the ECU is considered gone and re-probed. */
static constexpr uint8_t  FAILS_REINIT = 6;

/* ─────────────────────────── switch definitions ──────────────────────────
 *
 * The ECU's switch inputs and relay outputs, one bit each in the bytes at
 * 0x61-0x69 and 0x120-0x121. The capability byte for a switch byte is fixed
 * (0x62 ↔ byte 13, 0x63 ↔ 14, …, 0x121 ↔ 38) and the bit position in the
 * data byte is the same as the bit position of its support flag - which is
 * how RomRaider and FreeSSM both describe them.
 */
struct SwDef { uint32_t addr; uint8_t capByte; uint8_t bit; uint16_t metric; };

static const SwDef SW_TABLE[] = {
    { 0x000062, 13, 2, METRIC_ID_SW_AC        },
    { 0x000062, 13, 3, METRIC_ID_SW_PWR_STEER },
    { 0x000062, 13, 4, METRIC_ID_SW_IGNITION  },
    { 0x000062, 13, 7, METRIC_ID_SW_IDLE      },
    { 0x000062, 13, 8, METRIC_ID_SW_NEUTRAL   },
    { 0x000063, 14, 1, METRIC_ID_SW_ELEC_LOAD },
    { 0x000063, 14, 2, METRIC_ID_SW_KNOCK2    },
    { 0x000063, 14, 3, METRIC_ID_SW_KNOCK     },
    { 0x000063, 14, 7, METRIC_ID_SW_STARTER   },
    { 0x000064, 15, 3, METRIC_ID_SW_WIPER     },
    { 0x000064, 15, 4, METRIC_ID_SW_LIGHTS    },
    { 0x000064, 15, 5, METRIC_ID_SW_BLOWER    },
    { 0x000064, 15, 6, METRIC_ID_SW_DEFOGGER  },
    { 0x000065, 16, 4, METRIC_ID_SW_FUEL_PUMP },
    { 0x000065, 16, 5, METRIC_ID_SW_RAD_FAN2  },
    { 0x000065, 16, 6, METRIC_ID_SW_RAD_FAN1  },
    { 0x000065, 16, 8, METRIC_ID_SW_AC_COMP   },
    { 0x000068, 19, 7, METRIC_ID_SW_OIL_PRESS },
    { 0x000121, 38, 4, METRIC_ID_SW_BRAKE     },
    { 0x000121, 38, 7, METRIC_ID_SW_STOP_LIGHT},
    { 0x000121, 38, 8, METRIC_ID_SW_CLUTCH    },
};
static constexpr size_t SW_COUNT = sizeof(SW_TABLE) / sizeof(SW_TABLE[0]);
static constexpr uint16_t SW_PERIOD_MS = 200;
static constexpr int32_t  SW_YIELD_MS  = 1000;   /**< Single-address reads: how long a switch byte lets engine values go first. */
static uint8_t s_swRefused = 0;           /**< Bit per distinct switch byte. */
static uint8_t s_swSeen = 0;              /**< ...those answered at least once. */

/* ───────────────────────────────── state ─────────────────────────────────── */

static QueueHandle_t s_rxQ = nullptr;     /**< Reply frames during an exchange. */
static volatile bool s_inExchange = false;
static volatile bool s_active     = false;
static volatile bool s_reinit     = false;

static volatile uint32_t s_responses = 0, s_errors = 0, s_nrcs = 0, s_stray = 0;
static volatile uint8_t  s_lastNrc   = 0;
static volatile uint32_t s_lastOkMs  = 0;
static volatile float    s_exchPerSec = 0;
static char              s_lastErr[40] = "";

static bool     s_initOk = false;
static uint32_t s_initAtMs = 0;
static uint8_t  s_initFails = 0;
static uint32_t s_lastInitTry = 0;
static uint8_t  s_sysId[3] = {0}, s_romId[5] = {0};
static uint8_t  s_flags[160] = {0};
static uint8_t  s_flagCount = 0;

static uint8_t  s_batch = MAX_ADDR;       /**< Addresses per request now.    */
/** Largest request the ECU has not objected to by size; growth stops there. */
static uint8_t  s_batchCeil = MAX_ADDR;
static uint8_t  s_okStreak = 0, s_failStreak = 0;
static bool     s_nrc12SingleOnly = false;
/** Block reads (see "block reads" below): not asked yet, not there, in use. */
enum BlockState : uint8_t { BLK_UNTRIED, BLK_NO, BLK_YES };
static constexpr uint8_t BLK_SPAN = 6;           /**< Bytes a block: "E0" and they fill a frame. */
static uint8_t  s_blk = BLK_UNTRIED;
static uint8_t  s_blkRom[5] = {0};               /**< The ECU that says so.               */
static uint8_t  s_blkTries = 0;
/** Blocks this ECU refused: what lies there is read one at a time. */
static struct { uint32_t from, to; } s_blkNo[8];
static uint8_t  s_blkNoN = 0;
static uint8_t  s_nrc12RomId[5]   = {0};
static volatile uint16_t s_statSup = 0, s_statTot = 0, s_statRef = 0;

/** Local copy of the parameter table plus scheduling state. */
static std::vector<RtSsm>    s_table;
static std::vector<uint32_t> s_lastPoll;
static std::vector<uint32_t> s_lastAnswer;  /**< Last answered: a covered value is
                                                 asked again after learn_recheck_s
                                                 (masterRecheckWanted). */
static std::vector<uint8_t>  s_refused;   /**< ECU rejected this address.    */
static uint32_t              s_tableGen = 0xFFFFFFFF;
static size_t                s_cursor = 0;
static uint32_t              s_swPoll[6] = {0};  /**< Per switch byte (SW_BYTES). */
/** Switch bytes the settings list in ssm_removed: never read (a bit per SW_BYTES). */
static uint8_t               s_swRemoved = 0;

/*
 * Tracking down an address the ECU refuses.
 *
 * A negative response refuses the whole request, not just the one address it
 * objects to. So the slots of a refused request become suspects and are
 * bisected: half of them are asked on their own; a refusal narrows the search
 * to that half, an answer clears it. A suspect refused on its own is the
 * culprit and is dropped until the next init. That takes a handful of
 * exchanges among 33, and every half that is answered still delivers its
 * values. Suspects are table indices, or ~index for a switch byte.
 */
static std::vector<int16_t>  s_suspects;
static uint8_t               s_suspectFrom = 0;  /**< Addresses in the refused request. */
static const uint32_t SW_BYTES[] = { 0x62, 0x63, 0x64, 0x65, 0x68, 0x121 };

uint32_t ssm2Responses() { return s_responses; }
uint32_t ssm2Errors()    { return s_errors; }
void     ssm2Reinit()    { s_reinit = true; }

static void setErr(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(s_lastErr, sizeof(s_lastErr), fmt, ap);
    va_end(ap);
}

/**
 * Who the exchange in progress talks to: request, reply and flow-control
 * IDs, how long a reply may take, and where its failure is written. SSM2
 * talks to the engine ECU (0x7E0 / 0x7E8) and writes to its own status;
 * isoExchange() lends the transport to the trouble-code reader for the
 * engine or the transmission computer. Only changed under diagBusLock().
 */
struct IsoLink {
    uint32_t txId, rxId, fcId;
    uint32_t timeoutMs;
    char    *err;
    size_t   errCap;
    bool     begun;                 /**< A long request's first frame has gone out. */
};
static IsoLink s_ssmLink = { SSM_REQUEST_ID, SSM_RESPONSE_ID, SSM_REQUEST_ID, 1000,
                             s_lastErr, sizeof(s_lastErr), false };
static IsoLink *volatile s_link = &s_ssmLink;
/** The reply ID ssm2FeedFrame() takes during an exchange (the RX task reads it). */
static volatile uint32_t s_rxId = SSM_RESPONSE_ID;
/** The exchange in progress asked every computer (0x7DF). */
static volatile bool     s_toAll = false;
/** A probe is listening (isoProbe): an answer to this service, from any ID,
 *  goes to the exchange's queue. -1: none. */
static volatile int      s_probeSvc = -1;
static volatile uint32_t s_probeTx  = 0;

/** @brief Why the exchange in progress failed, for whoever asked. */
static void linkErr(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(s_link->err, s_link->errCap, fmt, ap);
    va_end(ap);
}

static void hexStr(const uint8_t *b, size_t n, char *out, size_t cap) {
    size_t w = 0;
    for (size_t i = 0; i < n && w + 3 <= cap; i++)
        w += snprintf(out + w, cap - w, "%02X", b[i]);
    if (cap) out[w < cap ? w : cap - 1] = '\0';
}

int ssm2Supported(const RtSsm &e) {
    // No flag known (or a bit number no flag can have): ask and see.
    if (!s_initOk || e.capByte == 0 || e.capBit < 1 || e.capBit > 8) return -1;
    if (e.capByte > s_flagCount) return 0;
    return (s_flags[e.capByte - 1] >> (e.capBit - 1)) & 1;
}

static void updateStatCounts() {
    uint16_t sup = 0, tot = 0, ref = 0;
    for (size_t i = 0; i < s_table.size(); i++) {
        if (i < s_refused.size() && s_refused[i]) ref++;
        if (!s_table[i].capByte) continue;
        tot++;
        if (ssm2Supported(s_table[i]) == 1) sup++;
    }
    s_statSup = sup;
    s_statTot = tot;
    s_statRef = ref;
}

static int swByteIndex(uint32_t addr) {
    for (int i = 0; i < 6; i++) if (SW_BYTES[i] == addr) return i;
    return -1;
}

static bool swSupported(const SwDef &d) {
    if (!s_initOk || d.capByte > s_flagCount) return false;
    const int bi = swByteIndex(d.addr);
    if (bi >= 0 && (s_swRefused >> bi) & 1) return false;
    return (s_flags[d.capByte - 1] >> (d.bit - 1)) & 1;
}

void ssm2GetStatus(Ssm2Status &out) {
    out.initOk     = s_initOk;
    out.active     = s_active;
    out.initAtMs   = s_initAtMs;
    hexStr(s_sysId, 3, out.sysId, sizeof(out.sysId));
    hexStr(s_romId, 5, out.ecuId, sizeof(out.ecuId));
    out.flagCount  = s_flagCount;
    out.responses  = s_responses;
    out.errors     = s_errors;
    out.nrcs       = s_nrcs;
    out.lastNrc    = s_lastNrc;
    out.batch      = s_batch;
    out.block      = s_blk == BLK_YES ? BLK_SPAN : 0;
    out.exchPerSec = s_exchPerSec;
    out.lastOkMs   = s_lastOkMs;
    strlcpy(out.lastErr, s_lastErr, sizeof(out.lastErr));
    out.supported  = s_statSup;
    out.total      = s_statTot;
    out.refused    = s_statRef;
}

/* ─────────────────────────────── transport ───────────────────────────────── */

/** Does @p m look like an answer to service @p svc: a single frame "svc+0x40
 *  ..." or "7F svc code", or the first frame of a long "svc+0x40 ..."? */
static bool answers(const twai_message_t &m, uint8_t svc) {
    if (m.rtr || m.data_length_code < 3) return false;
    const uint8_t pci = m.data[0] & 0xF0, n = m.data[0] & 0x0F;
    if (pci == 0x00)
        return n >= 1 && n <= 7 && n < m.data_length_code &&
               (m.data[1] == (uint8_t)(svc + 0x40) || (n >= 3 && m.data[1] == 0x7F && m.data[2] == svc));
    return pci == 0x10 && m.data_length_code == 8 && m.data[2] == (uint8_t)(svc + 0x40);
}

bool ssm2FeedFrame(const twai_message_t &msg) {
    if (!s_inExchange || !s_rxQ) return false;
    if (s_probeSvc >= 0) {
        // A probe takes an answer from whoever gives it - but only an answer.
        if (msg.identifier == s_probeTx || !answers(msg, (uint8_t)s_probeSvc)) return false;
        xQueueSend(s_rxQ, &msg, 0);
        return true;
    }
    // Outside an exchange a 0x7E8 frame is an OBD-II reply, not ours.
    if ((bool)msg.extd != (s_rxId > 0x7FF)) return false;
    if (msg.identifier != s_rxId) {
        // A request to every computer (0x7DF): the others answer it as well.
        // The exchange gets their frames too - a long answer opens with a
        // first frame that waits for our flow control, and the bus is kept
        // until it has passed (otherAnswer, othersFinish).
        if (!s_toAll || msg.identifier < 0x7E8 || msg.identifier > 0x7EF) return false;
    }
    xQueueSend(s_rxQ, &msg, 0);   // never stall the receive task
    return true;
}

static void flushRx() {
    twai_message_t junk;
    while (s_rxQ && xQueueReceive(s_rxQ, &junk, 0) == pdTRUE) {}
}

static bool rxFrame(twai_message_t &m, uint32_t timeoutMs) {
    return s_rxQ && xQueueReceive(s_rxQ, &m, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
}

/** @brief Why diagGuardOk() said no, for the portal. */
static const char *guardWhy() {
    if (diagSettleLeftMs()) return "waiting for the bus to settle";
    if (!diagBusAlive())    return "the bus is quiet";
    return "paused by bus guard";
}

/** @brief One padded frame to @p id. Refuses while the bus guard is up. */
static bool tx8To(uint32_t id, const uint8_t data[8]) {
    if (!diagGuardOk()) { linkErr("%s", guardWhy()); return false; }
    twai_message_t m = {};
    m.identifier       = id;
    m.extd             = id > 0x7FF;    // above the 11-bit range: a 29-bit address
    m.data_length_code = 8;
    memcpy(m.data, data, 8);
    if (!masterTransmit(m, 50)) {
        linkErr("%s", diagGuardOk() ? "transmit refused" : guardWhy());
        return false;
    }
    return true;
}
/** @brief A frame of the request, to the computer being asked. */
static bool tx8(const uint8_t data[8])   { return tx8To(s_link->txId, data); }
/** @brief Our flow control for its reply, to its own (physical) address. */
static bool txFc(const uint8_t data[8])  { return tx8To(s_link->fcId, data); }

/**
 * @brief Wait for the ECU's flow control. WAIT frames extend the wait (at
 *        most 10 of them); OVERFLOW or anything else aborts.
 */
static bool waitFlowControl(uint8_t &bs, uint8_t &stmin) {
    twai_message_t fc;
    for (uint8_t waits = 0;;) {
        if (!rxFrame(fc, T_FC_MS)) { linkErr("no flow control from ECU"); return false; }
        if ((fc.data[0] & 0xF0) != PCI_FC) { s_stray++; continue; }
        const uint8_t fs = fc.data[0] & 0x0F;
        if (fs == 0) { bs = fc.data[1]; stmin = fc.data[2]; return true; }
        if (fs == 1 && ++waits <= 10) continue;
        linkErr("ECU flow control %s", fs == 2 ? "overflow" : "abort");
        return false;
    }
}

/**
 * @brief The ECU's STmin as microseconds: 0x00-0x7F are milliseconds,
 *        0xF1-0xF9 are 100-900 us, and anything else is reserved, which
 *        ISO 15765-2 says to read as the longest, 127 ms.
 */
static uint32_t stminUs(uint8_t st) {
    if (st <= 0x7F) return (uint32_t)st * 1000;
    if (st >= 0xF1 && st <= 0xF9) return (uint32_t)(st - 0xF0) * 100;
    return 127000;
}

/** @brief Send one ISO-TP message (single frame, or FF + CFs). */
static bool isoSend(const uint8_t *p, size_t len) {
    uint8_t f[8];
    if (len <= 7) {
        memset(f, 0x00, 8);
        f[0] = (uint8_t)len;
        memcpy(&f[1], p, len);
        return tx8(f);
    }
    memset(f, 0x00, 8);
    f[0] = (uint8_t)(PCI_FF | ((len >> 8) & 0x0F));
    f[1] = (uint8_t)(len & 0xFF);
    memcpy(&f[2], p, 6);
    if (!tx8(f)) return false;
    s_link->begun = true;

    uint8_t bs, stmin;
    if (!waitFlowControl(bs, stmin)) return false;

    size_t off = 6;
    uint8_t seq = 1, inBlock = 0;
    while (off < len) {
        // At least 1 ms between our frames whatever the ECU allows: a request
        // should never be a solid burst on a shared bus.
        const uint32_t gapUs = max((uint32_t)1000, stminUs(stmin));
        if (gapUs >= 2000) vTaskDelay(pdMS_TO_TICKS(gapUs / 1000) + 1);
        else               delayMicroseconds(gapUs);

        memset(f, 0x00, 8);
        f[0] = (uint8_t)(PCI_CF | (seq & 0x0F));
        const size_t n = min((size_t)7, len - off);
        memcpy(&f[1], p + off, n);
        if (!tx8(f)) return false;
        off += n; seq++;

        if (bs && ++inBlock >= bs && off < len) {
            inBlock = 0;
            if (!waitFlowControl(bs, stmin)) return false;
        }
    }
    return true;
}

/** Long answers of the other computers in progress, to a request sent to all
 *  of them: who, and how many consecutive frames are still to come. */
static struct { uint32_t id; uint16_t left; } s_others[3];
/** The longest the bus is kept for them after such a request. */
static constexpr uint32_t OTHERS_MAX_MS = 500;

/**
 * @brief Another computer's answer to a request sent to all of them (0x7DF).
 *        A long one opens with a first frame that waits for flow control: it
 *        gets it, to its own address, as every scan tool sends it - without
 *        one that computer waits a second for it (N_Bs) with its answer half
 *        sent. The answer itself is not ours to read.
 * @return true if @p m came from another computer (it is not part of our reply).
 */
static bool otherAnswer(const twai_message_t &m) {
    if (m.identifier == s_link->rxId) return false;
    const uint8_t pci = m.data[0] & 0xF0;
    if (pci == PCI_FF) {
        const size_t total = ((size_t)(m.data[0] & 0x0F) << 8) | m.data[1];
        const uint8_t fc[8] = { (uint8_t)(PCI_FC | 0x00), 0x00, 0x00, 0, 0, 0, 0, 0 };
        if (tx8To(m.identifier - 8, fc))
            for (auto &o : s_others)
                if (!o.left || o.id == m.identifier) {
                    o.id   = m.identifier;
                    o.left = total > 6 ? (uint16_t)((total - 6 + 6) / 7) : 0;
                    break;
                }
    } else if (pci == PCI_CF) {
        for (auto &o : s_others)
            if (o.left && o.id == m.identifier) { o.left--; break; }
    }
    return true;
}

/**
 * @brief After a request to every computer: the bus stays ours until the
 *        others have had P2CAN (obd_p2can) to start answering and every long
 *        answer has passed - the next request, whoever sends it, must not
 *        reach a computer in the middle of this one.
 */
static void othersFinish(uint32_t sentAtMs) {
    twai_message_t m;
    for (;;) {
        bool busy = false;
        for (const auto &o : s_others) busy |= o.left > 0;
        const uint32_t waited = millis() - sentAtMs;
        if (waited >= OTHERS_MAX_MS) return;
        const uint32_t p2   = Cfg.obdP2CanMs;
        const uint32_t wait = busy ? T_CF_MS : (waited < p2 ? p2 - waited : 0);
        if (!wait) return;
        if (!rxFrame(m, wait)) { if (busy) return; continue; }   // a long answer that stopped: left
        otherAnswer(m);
    }
}

/** isoRecv() gave up without a single frame of a reply (a reply that began and
 *  broke off is over: nothing of it can pass for another's). */
static bool s_silent = false;

/**
 * @brief Receive the reply to @p svc (or a negative response), ignoring
 *        anything else that turns up on 0x7E8 in the meantime.
 * @return Bytes in @p out, 0 on timeout (@ref s_silent) or a broken sequence.
 */
static size_t isoRecv(uint8_t svc, uint8_t *out, size_t max) {
    uint32_t deadline = millis() + s_link->timeoutMs;
    s_silent = false;
    twai_message_t m;
    for (;;) {
        const int32_t left = (int32_t)(deadline - millis());
        if (left <= 0 || !rxFrame(m, left)) { linkErr("no reply from ECU"); s_silent = true; return 0; }
        if (otherAnswer(m)) continue;
        const uint8_t pci = m.data[0] & 0xF0;

        if (pci == PCI_SF) {
            const uint8_t len = m.data[0] & 0x0F;
            if (len < 1 || len > 7) { s_stray++; continue; }
            const uint8_t first = m.data[1];
            if (first == SSM_NEGATIVE && len >= 3 && m.data[2] == (uint8_t)(svc - 0x40)) {
                if (m.data[3] == NRC_PENDING) { deadline = millis() + T_PENDING_MS; continue; }
            } else if (first != svc) {
                s_stray++;           // a late OBD-II reply or similar: not ours
                continue;
            }
            const size_t n = min((size_t)len, max);
            memcpy(out, &m.data[1], n);
            return n;
        }

        if (pci != PCI_FF) { s_stray++; continue; }
        const size_t total = ((size_t)(m.data[0] & 0x0F) << 8) | m.data[1];
        if (m.data[2] != svc || total < 7) { s_stray++; continue; }
        if (total > max) {
            // Ours, but longer than it can be. Say so (flow control
            // "overflow") rather than leave the ECU waiting for a go-ahead.
            const uint8_t ovf[8] = { (uint8_t)(PCI_FC | 0x02), 0, 0, 0, 0, 0, 0, 0 };
            txFc(ovf);
            linkErr("reply of %u bytes, at most %u expected", (unsigned)total, (unsigned)max);
            return 0;
        }
        memcpy(out, &m.data[2], 6);
        size_t got = 6;

        uint8_t fc[8] = { (uint8_t)(PCI_FC | 0x00), 0x00, 0x00, 0, 0, 0, 0, 0 };
        if (!txFc(fc)) return 0;

        uint8_t expect = 1;
        while (got < total) {
            if (!rxFrame(m, T_CF_MS)) { linkErr("reply cut short"); return 0; }
            if (otherAnswer(m)) continue;
            if ((m.data[0] & 0xF0) != PCI_CF) { s_stray++; continue; }
            if ((m.data[0] & 0x0F) != (expect & 0x0F)) { linkErr("reply frames out of order"); return 0; }
            expect++;
            const size_t n = min((size_t)7, total - got);
            memcpy(out + got, &m.data[1], n);
            got += n;
        }
        return got;
    }
}

/** @brief Result of one request/reply. */
enum ExResult : uint8_t { EX_OK, EX_NRC, EX_FAIL, EX_BUSY };

/**
 * @name Reads that go unanswered
 *
 * ssm_to, how long an answer is waited for, is a second, as the desktop tools
 * have it. The owner's ECU answers a read in 19 ms, 55 at the most of 14,000
 * recorded on the car; an answer that is lost - a bus error, the flash being
 * written - held the bus for the whole second, OBD-II's questions with it: 257
 * of the 892 s of the drive of 2026-12-04. So once twenty answers have shown
 * the ECU's pace, a read waits eight times their average, 150 ms at the least.
 *
 * That must not let an answer that comes after all be taken for the next
 * read's: "E8 <bytes>" does not say which address it is about. An ECU answers
 * one question at a time, so the next read waits until the engine computer has
 * answered an OBD-II request put to it since - then nothing is still to come
 * for the one before - or, where none is asked, for the rest of ssm_to.
 * (`ssm_lost_answers`, `ssm_slow_answer`)
 * @{
 */
static constexpr uint16_t PACE_ANSWERS = 20;
static constexpr uint32_t PACE_MIN_MS  = 150;
static uint32_t s_paceUs = 0;             /**< An answered read, averaged [us]. */
static uint16_t s_paceN  = 0;             /**< Reads in it, up to PACE_ANSWERS. */
static bool     s_open   = false;         /**< A read is unanswered...          */
static uint32_t s_openAtMs = 0;           /**< ...sent then...                  */
static uint32_t s_openMark = 0;           /**< ...masterEngineAnswers() then.   */

static uint32_t readWaitMs() {
    if (s_paceN < PACE_ANSWERS) return Cfg.ssmTimeoutMs;
    return min((uint32_t)Cfg.ssmTimeoutMs, max(PACE_MIN_MS, s_paceUs / 125));      // 8 x average
}
static void readAnswered(uint32_t us) {
    s_paceUs = s_paceUs ? s_paceUs - s_paceUs / 8 + us / 8 : us;
    if (s_paceN < PACE_ANSWERS) s_paceN++;
}
/** @return true while an answer to an earlier read could still come. */
static bool readOpen() {
    if (s_open && (masterEngineAnswers() != s_openMark || millis() - s_openAtMs >= Cfg.ssmTimeoutMs))
        s_open = false;
    return s_open;
}
/** @} */

/**
 * @brief One request/reply with the diagnostic channel to ourselves.
 * @param[out] got Reply length (valid for EX_OK and EX_NRC).
 */
static ExResult exchange(const uint8_t *req, size_t len, uint8_t svc,
                         uint8_t *rsp, size_t max, size_t &got) {
    got = 0;
    if (!diagGuardOk()) { setErr("%s", guardWhy()); return EX_BUSY; }
    if (!diagBusLock(250)) return EX_BUSY;
    const bool read = svc == SSM_RSP_READ || svc == SSM_RSP_BLOCK;
    s_ssmLink.timeoutMs = read ? readWaitMs() : Cfg.ssmTimeoutMs;
    s_inExchange = true;
    flushRx();
    const uint32_t t0 = micros(), atMs = millis();
    if (isoSend(req, len)) {
        got = isoRecv(svc, rsp, max);
        if (read && got) {
            readAnswered(micros() - t0);
        } else if (read && s_silent) {
            // Nothing else on the bus either: the car is going off, not one
            // answer lost. The channel is kept for the whole of ssm_to, as
            // before - no last question into a bus falling silent (`sleep`).
            while (millis() - atMs < Cfg.ssmTimeoutMs && !masterHeardWithin(100)) vTaskDelay(pdMS_TO_TICKS(10));
            s_open = true;
            s_openAtMs = atMs;
            s_openMark = masterEngineAnswers();
        }
    }
    s_inExchange = false;
    diagBusUnlock();

    if (got >= 3 && rsp[0] == SSM_NEGATIVE) {
        s_nrcs++;
        s_lastNrc = rsp[2];
        setErr("ECU refused 0x%02X (code 0x%02X)", rsp[1], rsp[2]);
        return EX_NRC;
    }
    return got ? EX_OK : EX_FAIL;
}

IsoResult isoExchange(uint32_t txId, uint32_t rxId, uint32_t fcId,
                      const uint8_t *req, size_t len, uint8_t *rsp, size_t max, size_t &got,
                      uint32_t timeoutMs, char *why, size_t whyCap) {
    got = 0;
    char none[4];
    IsoLink L = { txId, rxId, fcId, timeoutMs, why && whyCap ? why : none,
                  why && whyCap ? whyCap : sizeof(none), false };
    L.err[0] = '\0';
    if (!s_rxQ || !len) { snprintf(L.err, L.errCap, "not started"); return ISO_BUSY; }
    // A request to every computer at once must fit one frame: their flow
    // controls would all answer a first frame together.
    if (txId == 0x7DF && len > 7) { snprintf(L.err, L.errCap, "too long for 0x7DF"); return ISO_BUSY; }
    if (!diagGuardOk()) { snprintf(L.err, L.errCap, "%s", guardWhy()); return ISO_BUSY; }
    if (!diagBusLock(250)) { snprintf(L.err, L.errCap, "the bus is in use"); return ISO_BUSY; }
    s_link = &L;
    s_rxId = rxId;                     // before s_inExchange: the RX task reads both
    s_toAll = txId == 0x7DF;
    memset(s_others, 0, sizeof(s_others));
    s_inExchange = true;
    flushRx();
    const uint32_t sentAt = millis();
    const bool sent = isoSend(req, len);
    if (sent) got = isoRecv((uint8_t)(req[0] + 0x40), rsp, max);
    if (sent && s_toAll) othersFinish(sentAt);
    s_inExchange = false;
    s_toAll = false;
    s_rxId = SSM_RESPONSE_ID;
    s_link = &s_ssmLink;
    diagBusUnlock();
    // Begun and nobody gave the go-ahead for the rest: that is no answer, not a
    // busy bus. Taken for one, the portal's console asked again for ever, with
    // most of the channel (`long_request_nobody`).
    if (!sent) return L.begun ? ISO_NO_REPLY : ISO_BUSY;
    if (got >= 3 && rsp[0] == SSM_NEGATIVE) {
        snprintf(L.err, L.errCap, "refused 0x%02X (code 0x%02X)", rsp[1], rsp[2]);
        return ISO_NRC;
    }
    return got ? ISO_OK : ISO_NO_REPLY;
}

IsoResult isoProbe(uint32_t txId, const uint8_t *req, size_t len, uint32_t waitMs,
                   IsoHit *hits, size_t maxHits, size_t &nHits, char *why, size_t whyCap) {
    nHits = 0;
    char none[4];
    IsoLink L = { txId, 0, txId, waitMs, why && whyCap ? why : none, why && whyCap ? whyCap : sizeof(none), false };
    L.err[0] = '\0';
    if (!s_rxQ || !len || len > 7) { snprintf(L.err, L.errCap, "not started"); return ISO_BUSY; }
    if (!diagGuardOk()) { snprintf(L.err, L.errCap, "%s", guardWhy()); return ISO_BUSY; }
    if (!diagBusLock(250)) { snprintf(L.err, L.errCap, "the bus is in use"); return ISO_BUSY; }
    s_link = &L;
    s_probeTx  = txId;
    s_probeSvc = req[0];               // before s_inExchange: the RX task reads both
    s_inExchange = true;
    flushRx();
    uint8_t f[8] = {};
    f[0] = (uint8_t)len;
    memcpy(&f[1], req, len);
    const bool sent = tx8(f);
    const uint32_t t0 = millis();
    twai_message_t m;
    while (sent) {
        const uint32_t waited = millis() - t0;
        if (waited >= waitMs || !rxFrame(m, waitMs - waited)) break;
        size_t k = 0;
        while (k < nHits && !(hits[k].id == m.identifier && hits[k].ext == (bool)m.extd)) k++;
        if (k < nHits || nHits >= maxHits) continue;   // one answer a computer is enough
        IsoHit &h = hits[nHits++];
        h.id  = m.identifier;
        h.ext = m.extd;
        h.len = m.data_length_code > 8 ? 8 : m.data_length_code;
        memcpy(h.data, m.data, 8);
    }
    s_inExchange = false;
    s_probeSvc = -1;
    s_link = &s_ssmLink;
    diagBusUnlock();
    if (!sent) return ISO_BUSY;
    return nHits ? ISO_OK : ISO_NO_REPLY;
}

/* ───────────────────────────────── init ──────────────────────────────────── */

/** @return EX_OK, EX_FAIL - or EX_BUSY: the bus was not free, the ECU was not asked. */
static ExResult ssm2Init() {
    const uint8_t req[1] = { SSM_CMD_INIT };
    uint8_t rsp[1 + 3 + 5 + sizeof(s_flags)];
    size_t got;
    const ExResult r = exchange(req, 1, SSM_RSP_INIT, rsp, sizeof(rsp), got);
    if (r == EX_BUSY) return EX_BUSY;
    if (r == EX_NRC) return EX_NRC;        // refused: not an SSM2 computer
    if (r != EX_OK || got < 9) return EX_FAIL;
    if (got != 41 && got != 57 && got != 105)
        log_w("SSM2: init reply is %u bytes (FreeSSM expects 41/57/105) - using it anyway",
              (unsigned)got);

    memcpy(s_sysId, &rsp[1], 3);
    memcpy(s_romId, &rsp[4], 5);
    s_flagCount = (uint8_t)min(got - 9, sizeof(s_flags));
    memset(s_flags, 0, sizeof(s_flags));
    memcpy(s_flags, &rsp[9], s_flagCount);
    s_initOk = true;
    s_initAtMs = millis();
    s_swRefused = 0;
    s_refused.assign(s_table.size(), 0);
    s_suspects.clear();
    if (memcmp(s_romId, s_blkRom, 5)) {      // another ECU, another answer about blocks
        memcpy(s_blkRom, s_romId, 5);
        s_blk = BLK_UNTRIED;
        s_blkTries = s_blkNoN = 0;
    }
    if (s_nrc12SingleOnly && memcmp(s_romId, s_nrc12RomId, 5) == 0) {
        s_batchCeil = 1;
        s_batch     = 1;
    } else {
        s_batchCeil = MAX_ADDR;
        s_batch = max((uint8_t)MIN_ADDR, min((uint8_t)MAX_ADDR, Cfg.ssmBatchMax));
    }

    char sys[8], rom[12], fl[sizeof(Cfg.ecuFlags)];
    hexStr(s_sysId, 3, sys, sizeof(sys));
    hexStr(s_romId, 5, rom, sizeof(rom));
    // The computer it was: what it had it has, and a list with less in it is
    // the answer's fault. Taken at its word it switched values off, and that
    // was saved with the settings (`ssm_short_init`).
    Cfg.lock();
    const size_t before = strlen(Cfg.ecuFlags) / 2;
    if (!strcmp(Cfg.ecuId, rom) && before <= sizeof(s_flags)) {
        bool less = false;
        for (size_t i = 0; i < before; i++) {          // past its end the answer's are 0
            const char two[3] = { Cfg.ecuFlags[2 * i], Cfg.ecuFlags[2 * i + 1], 0 };
            const uint8_t had = (uint8_t)strtoul(two, nullptr, 16);
            if (had & ~s_flags[i]) less = true;
            s_flags[i] |= had;
        }
        if (less) log_w("SSM2: less in its %u capability bytes than this ECU had - what it had stands", s_flagCount);
        if (s_flagCount < before) s_flagCount = (uint8_t)before;
    }
    Cfg.unlock();
    hexStr(s_flags, s_flagCount, fl, sizeof(fl));
    log_i("SSM2: ECU answered - SYS %s ROM %s, %u capability bytes", sys, rom, s_flagCount);

    size_t disabled = 0;
    Cfg.lock();                          // the portal serialises them under it
    bool changed = false;
    if (strcmp(Cfg.ecuId, rom) || strcmp(Cfg.ecuSysId, sys) || strcmp(Cfg.ecuFlags, fl)) {
        strlcpy(Cfg.ecuId, rom, sizeof(Cfg.ecuId));
        strlcpy(Cfg.ecuSysId, sys, sizeof(Cfg.ecuSysId));
        strlcpy(Cfg.ecuFlags, fl, sizeof(Cfg.ecuFlags));
        changed = true;
    }
    if (s_flagCount >= 32) {
        for (auto &e : Cfg.ssm) {
            if (e.enabled && ssm2Supported(e) == 0) {
                e.enabled = false;
                disabled++;
            }
        }
        if (disabled) {
            Cfg.generation++;
            changed = true;
        }
    }
    if (changed) Cfg.requestSave();
    Cfg.unlock();
    updateStatCounts();
    if (disabled)
        log_i("SSM2: auto-disabled %u parameter(s) unsupported by this ECU", (unsigned)disabled);
    return EX_OK;
}

/* ─────────────────────────────── scheduling ──────────────────────────────── */

/**
 * @brief Re-copy the parameter table when the configuration changed.
 *
 * The generation also moves for changes that have nothing to do with SSM2
 * (every signal the learner proposes), and an edit in the portal can shift
 * every row. So refusals and poll times are carried over by address, not by
 * position: otherwise a refusal would land on the wrong parameter, and every
 * slow value would fall due at once after each unrelated change.
 */
static void refreshTable() {
    if (s_tableGen == Cfg.generation) return;
    Cfg.lock();
    const std::vector<RtSsm>    oldTable = s_table;
    const std::vector<uint32_t> oldPoll  = s_lastPoll;
    const std::vector<uint32_t> oldAns   = s_lastAnswer;
    const std::vector<uint8_t>  oldRef   = s_refused;
    s_tableGen = Cfg.generation;
    s_table    = Cfg.ssm;
    // A switch byte listed with the removed addresses is not read at all: the
    // car broadcasts what it holds, or it means nothing on this car (0x121's
    // clutch switch on a CVT).
    s_swRemoved = 0;
    for (uint32_t a : Cfg.ssmRemoved)
        for (int b = 0; b < 6; b++)
            if (SW_BYTES[b] == a) s_swRemoved |= (uint8_t)(1u << b);
    Cfg.unlock();
    s_lastPoll.assign(s_table.size(), 0);
    s_lastAnswer.assign(s_table.size(), 0);
    s_refused.assign(s_table.size(), 0);
    for (size_t i = 0; i < s_table.size(); i++)
        for (size_t j = 0; j < oldTable.size(); j++) {
            if (oldTable[j].address != s_table[i].address) continue;
            if (j < oldPoll.size()) s_lastPoll[i] = oldPoll[j];
            if (j < oldAns.size())  s_lastAnswer[i] = oldAns[j];
            if (j < oldRef.size())  s_refused[i]  = oldRef[j];
            break;
        }
    updateStatCounts();
    s_suspects.clear();
    if (s_cursor >= s_table.size()) s_cursor = 0;
}

/** @brief One address slot of a request and how to read its reply byte(s). */
struct Slot {
    uint16_t metricId;   /**< 0 for a switch byte.              */
    uint8_t  bytes;
    bool     isSigned;
    float    scale, offset;
    uint8_t  firstByte;  /**< Offset in the reply payload.       */
    uint32_t addr;       /**< Address (switch bytes).            */
    int16_t  tableIdx;   /**< Index into s_table, -1 = switch.   */
};

/** @brief Poll outcome. */
enum PollResult : uint8_t { P_IDLE, P_OK, P_FAIL, P_NRC, P_BUSY, P_REFUSED };

/** @brief Publish the values of an answered read. */
static void publishReply(const Slot *slots, size_t nSlot, const uint8_t *rsp, uint32_t now) {
    for (size_t i = 0; i < nSlot; i++) {
        const Slot &s = slots[i];
        if (s.tableIdx >= 0) s_lastPoll[s.tableIdx] = s_lastAnswer[s.tableIdx] = now;
        if (s.metricId == 0) {                       // a switch byte
            const int bi = swByteIndex(s.addr);
            if (bi >= 0) { s_swPoll[bi] = now; s_swSeen |= (uint8_t)(1u << bi); }
            const uint8_t b = rsp[1 + s.firstByte];
            for (const auto &d : SW_TABLE) {
                if (d.addr != s.addr || !swSupported(d)) continue;
                const float on = ((b >> (d.bit - 1)) & 1) ? 1.0f : 0.0f;
                publishMetric(d.metric, on, SRC_SSM);
                if (d.metric == METRIC_ID_SW_LIGHTS)
                    publishMetric(METRIC_ID_NIGHT_SENSE, on, SRC_SSM);
            }
            continue;
        }
        int32_t raw = rsp[1 + s.firstByte];
        if (s.bytes == 2) raw = (raw << 8) | rsp[1 + s.firstByte + 1];
        if (s.isSigned) {
            const int32_t signBit = s.bytes == 2 ? 0x8000 : 0x80;
            if (raw & signBit) raw -= signBit << 1;
        }
        publishMetric(s.metricId, raw * s.scale + s.offset, SRC_SSM);
    }
}

/** @brief Drop one address for good (until the next init). */
static void refuse(const Slot &s) {
    if (s.tableIdx >= 0) {
        s_refused[s.tableIdx] = 1;
        updateStatCounts();
        log_w("SSM2: ECU refuses address 0x%06X - dropped", (unsigned)s.addr);
    } else {
        const int bi = swByteIndex(s.addr);
        if (bi >= 0) s_swRefused |= (1 << bi);
        log_w("SSM2: ECU refuses switch byte 0x%06X - dropped", (unsigned)s.addr);
    }
}

/** @brief A candidate for the next request: table index (or ~switch byte)
 *         and how overdue it is, ms. */
struct Due { int16_t idx; int32_t late; };

/** @brief How far past its period a value is (negative: not due yet). The
 *         elapsed time is taken unsigned, so it stays right across the
 *         millis() wrap and for a value never read at all. */
static int32_t lateness(uint32_t now, uint32_t last, uint32_t period) {
    const uint32_t since = min(now - last, (uint32_t)0x3FFFFFFF);
    return (int32_t)since - (int32_t)period;
}

/**
 * @name An address that is never answered
 *
 * A read that fails is asked again at once - it is still the most overdue. One
 * the ECU passes over in silence (an address it does not have) would be asked
 * for ever, and no other value with it. So after three silent answers in a row
 * the others go first, and if one of them is answered it was this read, not the
 * ECU gone with the ignition: dropped until the next init if it was never
 * answered yet, or at the third time; a block is read one address at a time.
 * (`ssm_silent_address`, `ssm_silent_alone`, `ssm_silent_block`)
 * @{
 */
static struct { uint32_t from, to, atMs; uint8_t n, times; bool block, accused; } s_quiet = {};

/** @brief The rows of the table with a byte in there. */
template <typename F> static void rowsIn(uint32_t from, uint32_t to, F f) {
    for (size_t i = 0; i < s_table.size(); i++)
        if (s_table[i].address < to && s_table[i].address + s_table[i].bytes > from) f(i);
}
/** @brief This read went unanswered. */
static void quietNote(uint32_t from, uint32_t to, bool block) {
    if (!s_silent) return;
    if (s_quiet.from != from || s_quiet.to != to || s_quiet.block != block) s_quiet = { from, to, 0, 0, 0, block, false };
    if (++s_quiet.n < 3) return;
    s_quiet.n = 0;
    s_quiet.accused = true;
    const uint32_t now = s_quiet.atMs = millis();
    rowsIn(from, to, [now](size_t i) { s_lastPoll[i] = now; });
    for (int b = 0; b < 6; b++) if (SW_BYTES[b] >= from && SW_BYTES[b] < to) s_swPoll[b] = now;
}
static void blockRefused(uint32_t from, uint32_t to, const char *why);
/** @brief This one was answered: the ECU is there. */
static void quietEnd(uint32_t from, uint32_t to) {
    if (from <= s_quiet.from && to >= s_quiet.to) { s_quiet = {}; return; }        // the one in question itself
    if (!s_quiet.accused) return;
    s_quiet.accused = false;
    if (millis() - s_quiet.atMs > 5000) return;            // too long ago to say
    s_quiet.times++;
    if (s_quiet.block) { blockRefused(s_quiet.from, s_quiet.to, "never answered"); return; }
    const uint32_t a = s_quiet.from;
    const int bi = swByteIndex(a);
    if (bi >= 0 && (!(s_swSeen >> bi & 1) || s_quiet.times >= 3)) refuse({ 0, 1, false, 1, 0, 0, a, -1 });
    rowsIn(a, s_quiet.to, [](size_t i) {
        if (!s_lastAnswer[i] || s_quiet.times >= 3) refuse({ 0, 1, false, 1, 0, 0, s_table[i].address, (int16_t)i });
    });
}
/** @} */

/* ─────────────────────────────── block reads ───────────────────────────────
 *
 * SSM2's other read: "A0 00 <address> <n - 1>", answered "E0" and the n bytes
 * from that address on. For an ECU that takes one address an 0xA8 read - the
 * owner's answers 7F A8 12 to more - it is several values a request, if the
 * ECU has it. Six bytes at most: request and answer are a frame each then, as
 * the single read's are, and take no longer. A longer answer would: his ECU
 * sends its frames 10 ms apart, the second one 10 to 20 ms after our flow
 * control, and of the four long answers on record one never went on.
 *
 * No recording says whether it does blocks, so the master finds out, once a
 * boot and only while the car stands: two of them, and after each one value in
 * it read the usual way - coolant and intake air, which do not move in 0.1 s.
 * The same, and blocks it is. Refused, silent or anything else, and it stays
 * one address at a time, as before (`ssm_block_*`). `ssm_batch` 1 leaves it out.
 */

/** @brief One 0xA0 read of @p n bytes from @p addr. */
static ExResult blockRead(uint32_t addr, uint8_t n, uint8_t *rsp, size_t max, size_t &got) {
    const uint8_t rq[6] = { SSM_CMD_BLOCK, 0x00, (uint8_t)(addr >> 16), (uint8_t)(addr >> 8),
                            (uint8_t)addr, (uint8_t)(n - 1) };
    return exchange(rq, sizeof rq, SSM_RSP_BLOCK, rsp, max, got);
}

static void blockVerdict(BlockState v, const char *why) {
    s_blk = v;
    if (v == BLK_YES) log_i("SSM2: this ECU reads blocks of addresses - several values a request from now on");
    else log_i("SSM2: no block reads on this ECU (%s) - one address a request", why);
}

/** @brief This block will not do (an address in it the ECU does not have):
 *         one at a time there from now on - or, this often, everywhere. */
static void blockRefused(uint32_t from, uint32_t to, const char *why) {
    if (s_blkNoN >= sizeof s_blkNo / sizeof s_blkNo[0]) { blockVerdict(BLK_NO, why); return; }
    s_blkNo[s_blkNoN++] = { from, to };
    log_i("SSM2: block 0x%03X-0x%03X %s", (unsigned)from, (unsigned)(to - 1), why);
}

/**
 * @brief Find out whether the ECU reads blocks, when there is something to gain
 *        and the car stands.
 * @return true while that is what this turn went to.
 */
static bool blockTrial() {
    if (s_blk != BLK_UNTRIED || s_batchCeil != 1 || Cfg.ssmBatchMax < 2 || s_paceN < PACE_ANSWERS ||
        !s_suspects.empty()) return false;
    float v; uint32_t age; uint8_t src;
    if (!metricLookup(METRIC_ID_SPEED, v, age, src) || age > 3000 || v > 1.0f) return false;
    if (++s_blkTries > 3) { blockVerdict(BLK_NO, "no clear answer"); return false; }
    // Addresses every such ECU has, none between them it might not.
    static constexpr struct { uint8_t from, n, check; } PROBE[] = {
        { 0x07, 4, 0x08 },                       // load, coolant, A/F correction and learning
        { 0x10, 3, 0x12 },                       // speed, timing, intake air
    };
    const uint32_t gap = max((uint32_t)Cfg.ssmGapMs, (uint32_t)50);
    for (const auto &p : PROBE) {
        bool known = false;                      // the ECU's own list says it has the one to check
        for (const RtSsm &e : s_table) known |= e.address == p.check && ssm2Supported(e) == 1;
        if (!known) { blockVerdict(BLK_NO, "nothing to check them with"); return false; }
        uint8_t block[1 + BLK_SPAN], one[2];
        size_t got, got1;
        const ExResult r = blockRead(p.from, p.n, block, sizeof block, got);
        if (r == EX_NRC) { blockVerdict(BLK_NO, "refused"); return true; }
        if (r != EX_OK) { if (r == EX_BUSY) s_blkTries--; return true; }     // the next turn, or the next try
        vTaskDelay(pdMS_TO_TICKS(gap));
        const uint8_t rq[5] = { SSM_CMD_READ, 0x00, 0x00, 0x00, p.check };
        const ExResult r1 = exchange(rq, sizeof rq, SSM_RSP_READ, one, sizeof one, got1);
        if (r1 != EX_OK) { if (r1 == EX_BUSY) s_blkTries--; return true; }
        const int off = got == 1u + p.n && got1 == 2 ? (int)block[1 + p.check - p.from] - (int)one[1] : 99;
        if (off < -1 || off > 1) { blockVerdict(BLK_NO, "other bytes in them"); return true; }
        vTaskDelay(pdMS_TO_TICKS(gap));
    }
    blockVerdict(BLK_YES, "");
    return true;
}

/** @brief A value or switch byte asked for, due or not: a block takes along
 *         what lies in it. */
struct Want { int16_t idx; uint8_t bytes; uint32_t addr; };

/** @brief A block costs one request whatever is in it, so there are turns to
 *         spare: values come round up to four times as often as their periods say. */
static uint32_t blockPeriod(uint32_t period) { return period ? max(period / 4, (uint32_t)250) : 0; }

/**
 * @brief The most overdue one, and in the same block as many others as fit.
 * @return P_IDLE when nothing else lies near a one-byte value: read alone.
 */
static PollResult pollBlock(int16_t first, const std::vector<Want> &want, uint32_t now) {
    uint32_t a0 = 0, n0 = 0;
    for (const Want &w : want) if (w.idx == first) { a0 = w.addr; n0 = w.bytes; }
    if (!n0) return P_IDLE;
    uint32_t from = a0, to = a0 + n0;
    size_t   most = 0;
    uint32_t lo = 0, hi = UINT32_MAX;            // clear of the blocks refused
    for (uint8_t i = 0; i < s_blkNoN; i++) {
        if (s_blkNo[i].to <= a0) lo = max(lo, s_blkNo[i].to);
        else if (s_blkNo[i].from >= a0 + n0) hi = min(hi, s_blkNo[i].from);
        else return P_IDLE;
    }
    for (const Want &w : want) {                 // the block could begin with this one...
        const uint32_t limit = min(hi, w.addr + BLK_SPAN);      // ...and end here
        if (w.addr > a0 || w.addr < lo || a0 + n0 > limit) continue;
        size_t   n = 0;
        uint32_t end = a0 + n0;
        for (const Want &x : want) {
            if (x.addr < w.addr || x.addr + x.bytes > limit) continue;
            n++;
            end = max(end, x.addr + x.bytes);
        }
        if (n > most || (n == most && end - w.addr < to - from)) { most = n; from = w.addr; to = end; }
    }
    if (!most || to - from < 2) return P_IDLE;

    Slot   slots[MAX_ADDR];
    size_t nSlot = 0;
    for (const Want &w : want) {
        if (w.addr < from || w.addr + w.bytes > to || nSlot >= MAX_ADDR) continue;
        const uint8_t at = (uint8_t)(w.addr - from);
        if (w.idx >= 0) {
            const RtSsm &e = s_table[w.idx];
            slots[nSlot++] = { e.metricId, w.bytes, e.isSigned, e.scale, e.offset, at, w.addr, w.idx };
        } else {
            slots[nSlot++] = { 0, 1, false, 1, 0, at, w.addr, -1 };
        }
    }
    uint8_t rsp[1 + BLK_SPAN];
    size_t  got;
    const ExResult r = blockRead(from, (uint8_t)(to - from), rsp, sizeof rsp, got);
    if (r == EX_BUSY) return P_BUSY;
    if (r == EX_NRC) {
        if (s_lastNrc == 0x11 || s_lastNrc == 0x7F) blockVerdict(BLK_NO, "refused");
        else blockRefused(from, to, "refused");
        return P_NRC;
    }
    if (r != EX_OK || got != 1 + to - from) {
        if (r == EX_OK) setErr("reply %u bytes, expected %u", (unsigned)got, (unsigned)(1 + to - from));
        quietNote(from, to, true);
        return P_FAIL;
    }
    quietEnd(from, to);
    publishReply(slots, nSlot, rsp, now);
    masterUpdateDerived();
    s_responses++;
    s_lastOkMs = now;
    s_lastErr[0] = '\0';
    return P_OK;
}

/**
 * @brief Build and run one read of whatever is due, most overdue first.
 *
 * Skipped without costing bus time: anything the ECU disowns or refused, and
 * anything OBD-II or a broadcast frame already delivers - SSM2 is the last
 * resort. While a refused request is being bisected, the suspects are asked
 * instead.
 */
static PollResult ssm2PollOnce() {
    Slot    slots[MAX_ADDR];
    uint8_t req[2 + MAX_ADDR * 3];
    size_t  nAddr = 0, nSlot = 0;
    const bool bisecting = !s_suspects.empty();
    const uint32_t now = millis();
    // The configured ceiling applies at once, not only after the next init.
    const size_t cap = bisecting ? MAX_ADDR
                                 : max((size_t)MIN_ADDR, min((size_t)s_batch, (size_t)Cfg.ssmBatchMax));

    req[0] = SSM_CMD_READ;
    req[1] = 0x00;                       // "padaddr": single read, as FreeSSM

    auto add = [&](uint16_t metric, uint8_t bytes, bool sg, float sc, float of,
                   uint32_t addr, int16_t idx) -> bool {
        if (nAddr + bytes > cap || nSlot >= MAX_ADDR) return false;
        slots[nSlot++] = { metric, bytes, sg, sc, of, (uint8_t)nAddr, addr, idx };
        for (uint8_t b = 0; b < bytes; b++) {
            const uint32_t a = addr + b;
            req[2 + nAddr * 3 + 0] = (uint8_t)(a >> 16);
            req[2 + nAddr * 3 + 1] = (uint8_t)(a >> 8);
            req[2 + nAddr * 3 + 2] = (uint8_t)a;
            nAddr++;
        }
        return true;
    };
    auto addEntry = [&](size_t i) -> bool {
        const RtSsm &e = s_table[i];
        return add(e.metricId, e.bytes == 2 ? 2 : 1, e.isSigned, e.scale, e.offset,
                   e.address, (int16_t)i);
    };

    size_t testing = 0;                  // suspects in this request
    if (bisecting) {
        testing = (s_suspects.size() + 1) / 2;
        for (size_t k = 0; k < testing; k++) {
            const int16_t s = s_suspects[k];
            if (s >= 0) { if ((size_t)s < s_table.size()) addEntry((size_t)s); }
            else        add(0, 1, false, 1, 0, SW_BYTES[~s], -1);
        }
        if (!nAddr) { s_suspects.clear(); return P_IDLE; }
    } else {
        /*
         * Most overdue first. Every candidate is scored by how late it is: a
         * slow value by how far past its period, a needle value (period 0) by
         * how long since it was last read. With room for everything (33
         * addresses, the usual case) that changes nothing; when the request
         * has to be small - the ECU limits it, or it shrank after failures -
         * the slow values still get their turn instead of being crowded out
         * by the fast ones for good.
         */
        static std::vector<Due> due;
        due.clear();
        static std::vector<Want> want;             // with block reads: all there is to read
        want.clear();
        const bool blocks = cap == 1 && s_blk == BLK_YES;
        const size_t total = s_table.size();
        for (size_t k = 0; k < total; k++) {
            const size_t i = (s_cursor + k) % total;       // rotation breaks ties
            const RtSsm &e = s_table[i];
            if (!e.enabled || !e.metricId || s_refused[i]) continue;
            if (ssm2Supported(e) == 0) continue;
            const int32_t late = lateness(now, s_lastPoll[i], blocks ? blockPeriod(e.periodMs) : e.periodMs);
            const bool isDue = !e.periodMs || late >= 0;
            if (!isDue && !blocks) continue;               // not due yet
            // Covered by a better source: not asked - except, for a learned
            // signal, once every learn_recheck_s to check it against the ECU.
            if (metricCoveredAbove(e.metricId, SRC_SSM, Cfg.coverMs) &&
                !(Cfg.learnRecheckS && now - s_lastAnswer[i] >= Cfg.learnRecheckS * 1000UL &&
                  masterRecheckWanted(e.metricId))) continue;
            if (blocks) want.push_back({ (int16_t)i, (uint8_t)(e.bytes == 2 ? 2 : 1), e.address });
            if (isDue) due.push_back({ (int16_t)i, late });
        }
        if (total) s_cursor = (s_cursor + 1) % total;

        if (Cfg.ssmSwitches && s_initOk) {
            // One address a request (cap == 1): a switch byte takes as long as
            // an engine value, so once a second, not five times. And it gives
            // way: ranked SW_YIELD_MS less late than it is, it is asked every
            // second where there is room, and up to that much later where
            // engine values are waiting. On the owner's car - some 12 requests
            // a second, all of them spoken for - fans, fuel pump and starter
            // took a quarter of them from the knock and misfire figures.
            const uint32_t swPeriod = (cap == 1) ? 1000u : (uint32_t)SW_PERIOD_MS;
            for (int b = 0; b < 6; b++) {
                if (s_swRemoved & (1u << b)) continue;     // listed in ssm_removed
                int32_t late = lateness(now, s_swPoll[b], swPeriod);
                if (late < 0 && !blocks) continue;
                // Only a byte some switch is still needed from: supported,
                // not refused, and not already read from the bus.
                bool needed = false;
                for (const auto &d : SW_TABLE)
                    if (d.addr == SW_BYTES[b] && swSupported(d) &&
                        !metricCoveredAbove(d.metric, SRC_SSM, Cfg.coverMs)) needed = true;
                if (!needed) continue;
                if (blocks) want.push_back({ (int16_t)~b, 1, SW_BYTES[b] });
                if (late >= 0) due.push_back({ (int16_t)~b, cap == 1 ? late - SW_YIELD_MS : late });
            }
        }

        // Insertion sort, most overdue first: stable (ties keep the rotation
        // order), and a few dozen entries need no allocation.
        for (size_t a = 1; a < due.size(); a++) {
            const Due x = due[a];
            size_t b = a;
            while (b > 0 && due[b - 1].late < x.late) { due[b] = due[b - 1]; b--; }
            due[b] = x;
        }
        if (blocks && !due.empty()) {
            const PollResult r = pollBlock(due[0].idx, want, now);
            if (r != P_IDLE) return r;                    // P_IDLE: alone, read as below
        }
        // Single-address mode (cap == 1): a 2-byte parameter is read as two
        // sequential single-frame 0xA8 exchanges (addr, addr + 1) so ECUs that
        // reject multi-address 0xA8 with NRC 0x12 still deliver 16-bit values.
        if (cap == 1 && !due.empty() && due[0].idx >= 0 && s_table[due[0].idx].bytes == 2) {
            const size_t idx = (size_t)due[0].idx;
            const RtSsm &e = s_table[idx];
            Slot s = { e.metricId, 2, e.isSigned, e.scale, e.offset, 0, e.address, (int16_t)idx };
            uint8_t comb[3] = { SSM_RSP_READ, 0, 0 };
            for (uint8_t b = 0; b < 2; b++) {
                const uint32_t a = e.address + b;
                const uint8_t r1[5] = { SSM_CMD_READ, 0x00, (uint8_t)(a >> 16),
                                        (uint8_t)(a >> 8), (uint8_t)a };
                uint8_t rsp1[8];
                size_t got1;
                const ExResult er = exchange(r1, sizeof(r1), SSM_RSP_READ, rsp1, sizeof(rsp1), got1);
                if (er == EX_BUSY) return P_BUSY;
                if (er == EX_NRC) {
                    const uint8_t code = s_lastNrc;
                    if (code == 0x11 || code == 0x7F) return P_REFUSED;
                    if (code != 0x13 && code != 0x14) refuse(s);
                    return P_NRC;
                }
                if (er != EX_OK || got1 != 2 || rsp1[0] != SSM_RSP_READ) {
                    if (er == EX_OK) setErr("reply %u bytes, expected 2", (unsigned)got1);
                    quietNote(a, a + 1, false);
                    return P_FAIL;
                }
                comb[1 + b] = rsp1[1];
            }
            quietEnd(e.address, e.address + 2);
            publishReply(&s, 1, comb, now);
            masterUpdateDerived();
            s_responses++;
            s_lastOkMs = now;
            s_lastErr[0] = '\0';
            return P_OK;
        }
        for (const Due &d : due) {
            // A two-byte value that does not fit may leave room for a
            // one-byte one further on.
            const bool added = d.idx >= 0 ? addEntry((size_t)d.idx)
                                          : add(0, 1, false, 1, 0, SW_BYTES[~d.idx], -1);
            if (!added && (nAddr >= cap || nSlot >= MAX_ADDR)) break;
        }
    }
    if (!nAddr) return P_IDLE;

    uint8_t rsp[1 + MAX_ADDR];
    size_t got;
    const ExResult r = exchange(req, 2 + nAddr * 3, SSM_RSP_READ, rsp, sizeof(rsp), got);
    if (r == EX_BUSY) return P_BUSY;

    if (r == EX_NRC) {
        const uint8_t code = s_lastNrc;
        // "Service not supported": this ECU does not do SSM2 reads at all.
        if (code == 0x11 || code == 0x7F) { s_suspects.clear(); return P_REFUSED; }

        // "Sub-function not supported" on a multi-address 0xA8 read: some
        // Subaru CAN ECUs (e.g. 2009 Legacy 5B443C4107) reject ISO-TP
        // multi-address 0xA8 bundles with 7F A8 12 while answering single-
        // address 0xA8 reads cleanly. Step straight down to batch 1 and
        // remember for this ROM ID across re-inits.
        if (code == 0x12 && nAddr > 1) {
            s_suspects.clear();
            s_batchCeil = 1;
            s_batch     = 1;
            s_nrc12SingleOnly = true;
            memcpy(s_nrc12RomId, s_romId, 5);
            log_i("SSM2: ECU refused %u-address read (NRC 0x12) - stepping down to 1-address reads",
                  (unsigned)nAddr);
            return P_NRC;
        }

        if (bisecting) {
            if (testing == 1) {                    // the culprit
                refuse(slots[0]);
                s_suspects.clear();
            } else {
                s_suspects.resize(testing);        // it is in this half
            }
            return P_NRC;
        }
        // Wrong length or too long an answer: the request size, not an address.
        if (code == 0x13 || code == 0x14 || nSlot == 1) {
            if (nSlot == 1 && code != 0x13 && code != 0x14) refuse(slots[0]);
            else {
                s_batchCeil = (uint8_t)max(MIN_ADDR, nAddr - 1);
                s_batch     = (uint8_t)max(MIN_ADDR, nAddr / 2);
            }
            return P_NRC;
        }
        s_suspects.clear();
        for (size_t i = 0; i < nSlot; i++) {
            const int bi = swByteIndex(slots[i].addr);
            s_suspects.push_back(slots[i].tableIdx >= 0 ? slots[i].tableIdx
                                                        : (int16_t)~(bi < 0 ? 0 : bi));
        }
        s_suspectFrom = (uint8_t)nAddr;
        log_i("SSM2: ECU refused a %u-address read (code 0x%02X) - finding the address",
              (unsigned)nAddr, code);
        return P_NRC;
    }
    if (r != EX_OK || got != 1 + nAddr || rsp[0] != SSM_RSP_READ) {
        if (r == EX_OK) setErr("reply %u bytes, expected %u", (unsigned)got, (unsigned)(1 + nAddr));
        if (nAddr == 1) quietNote(slots[0].addr, slots[0].addr + 1, false);
        return P_FAIL;
    }

    if (nAddr == 1) quietEnd(slots[0].addr, slots[0].addr + 1);
    publishReply(slots, nSlot, rsp, now);
    if (bisecting) {
        // This half is innocent. With nothing left, no single address was to
        // blame: the ECU objected to the size of the request.
        s_suspects.erase(s_suspects.begin(), s_suspects.begin() + testing);
        if (s_suspects.empty()) {
            s_batchCeil = (uint8_t)max(MIN_ADDR, (size_t)(s_suspectFrom - 1));
            s_batch     = (uint8_t)max(MIN_ADDR, (size_t)(s_suspectFrom / 2));
            log_i("SSM2: no single address refused - requests kept below %u addresses",
                  s_suspectFrom);
        }
    }
    masterUpdateDerived();
    s_responses++;
    s_lastOkMs = now;
    s_lastErr[0] = '\0';
    return P_OK;
}

/* ─────────────────────────────────── task ────────────────────────────────── */

static void ssm2Task(void *) {
    masterWatchStack("ssm2");
    uint32_t rateWindowMs = millis(), rateCount = 0;

    for (;;) {
        if (s_reinit) {
            s_reinit = false; s_initOk = false; s_initFails = 0; s_lastInitTry = 0;
        }
        if (!diagSsmWanted() || !diagBusAlive() || !diagGuardOk()) {
            s_active = false;
            s_exchPerSec = 0;
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        refreshTable();

        if (!s_initOk) {
            s_active = false;
            // Quick retries first, then back off: an ECU that does not speak
            // SSM2 should not be pestered forever.
            const uint32_t backoff = s_initFails < 3 ? 1000 : 15000;
            if (millis() - s_lastInitTry >= backoff) {
                s_lastInitTry = millis();
                const ExResult ir = ssm2Init();
                // Bus busy: the ECU was never asked - not a failure of its. Soon again.
                if (ir == EX_BUSY) { s_lastInitTry = millis() - backoff + 200; vTaskDelay(pdMS_TO_TICKS(100)); continue; }
                const bool ok = ir == EX_OK;
                s_initFails = ok ? 0 : (uint8_t)min(s_initFails + 1, 200);
                if (ok) { s_okStreak = s_failStreak = 0; }
                if (ok || s_initFails >= 2) diagReportSsm(ok);
                if (!ok) diagSsmInitFailed(ir == EX_NRC);
                if (!ok && s_initFails == 3)
                    log_w("SSM2: no answer to init (%s) - retrying every 15 s", s_lastErr);
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        s_active = true;
        if (readOpen()) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        uint32_t wait = max((uint32_t)Cfg.ssmGapMs, (uint32_t)50);
        if (blockTrial()) { vTaskDelay(pdMS_TO_TICKS(wait)); continue; }
        const PollResult r = ssm2PollOnce();

        switch (r) {
            case P_IDLE:                     // nothing left for SSM2 to do
                wait = 250;
                break;
            case P_OK: {
                rateCount++;
                s_failStreak = 0;
                const uint8_t top = min(s_batchCeil, min((uint8_t)MAX_ADDR, Cfg.ssmBatchMax));
                if (++s_okStreak >= 20 && s_batch < top) {
                    s_batch = min((uint8_t)(s_batch + 4), top);
                    s_okStreak = 0;
                }
                break;
            }
            case P_NRC:                      // handled by bisecting; not a failure
                s_okStreak = 0;
                break;
            case P_REFUSED:
                log_w("SSM2: ECU refuses the read service (code 0x%02X) - asking again later",
                      s_lastNrc);
                s_initOk = false;
                s_initFails = 3;             // the 15 s back-off
                s_lastInitTry = millis();
                diagReportSsm(false);
                break;
            case P_BUSY:
                wait = 20;
                break;
            case P_FAIL:
                s_errors++;
                s_okStreak = 0;
                // Back off exponentially: a struggling ECU gets room, not more.
                wait = min((uint32_t)5000, wait << min((int)s_failStreak, 6));
                if (++s_failStreak == 2 && s_batch > 8) s_batch = max((uint8_t)8, (uint8_t)(s_batch / 2));
                if (s_failStreak >= FAILS_REINIT) {
                    log_w("SSM2: ECU stopped answering (%s) - re-probing", s_lastErr);
                    s_initOk = false;
                    s_initFails = 0;         // try 1 s x 3 first instead of going deaf for 15 s
                    s_lastInitTry = millis();
                    s_failStreak = 0;
                    diagReportSsm(false);
                }
                break;
        }

        const uint32_t t = millis();
        if (t - rateWindowMs >= 1000) {
            s_exchPerSec = rateCount * 1000.0f / (t - rateWindowMs);
            rateWindowMs = t;
            rateCount = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(wait));
    }
}

void ssm2Begin() {
    s_rxQ = xQueueCreate(24, sizeof(twai_message_t));
    if (!s_rxQ) {
        log_e("SSM2: response queue alloc failed");
        return;
    }
    s_batch = min((uint8_t)MAX_ADDR, Cfg.ssmBatchMax);
    // Below the OBD-II task (5): when both want the bus, OBD-II gets it.
    xTaskCreatePinnedToCore(ssm2Task, "ssm2", 6144, nullptr, 4, nullptr, 1);
    log_i("SSM2 task started (%u parameters, %u switches)", (unsigned)Cfg.ssm.size(),
          (unsigned)SW_COUNT);
}
