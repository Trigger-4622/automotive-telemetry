/**
 * @file Computers.cpp
 * @brief Finding the car's computers, asking who they are, searching and
 *        reading their data blocks - see Computers.h.
 */
#include "Computers.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <new>
#include <string.h>

#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Ssm2.h"

static constexpr uint32_t FIRST11     = 0x700, LAST11 = 0x7F7;
static constexpr uint32_t FUNC29      = 0x18DB33F1;  /**< Every 29-bit computer (ISO 15765-4). */
static constexpr uint32_t PROBE_MS    = 50;          /**< A TesterPresent answers well within it. */
static constexpr uint32_t PROBE29_MS  = 200;         /**< ...from every 29-bit computer at once.  */
static constexpr uint32_t ASK_MS      = 150;
static constexpr uint32_t READ_MS     = 150;
static constexpr uint8_t  STEP_ASKS   = 5;           /**< Requests a call of compStep() sends.    */
static constexpr uint8_t  FAILS_SLOW  = 5;           /**< Unanswered reads in a row before...     */
static constexpr uint32_t SLOW_MS     = 10000;       /**< ...that block is asked only this often. */
static constexpr uint8_t  MAX_PARTS   = 8;           /**< Eight bytes a frame-table row: 64 bytes. */

enum Phase : uint8_t { PH_IDLE, PH_FIND11, PH_FIND29, PH_ASK, PH_SEARCH, PH_VERIFY, PH_OUTPUTS, PH_DIDS };
static constexpr uint8_t SVC_ADDED = 0xFF;   /**< s_foundSvc of a computer added by hand. */

/** The questions of "who are you", in CompAsk order. */
static const uint8_t ASK_REQ[ASK_N][3] = {
    { 0x01, 0x00, 0 },          // OBD-II: the PIDs it supports
    { 0xAA, 0, 0 },             // Subaru SSM: system and ROM IDs
    { 0x1A, 0x80, 0 },          // KWP2000: its identification
    { 0x22, 0xF1, 0x97 },       // UDS: system name
    { 0x22, 0xF1, 0x87 },       // UDS: part number
    { 0x1A, 0xA0, 0 },          // its name, as a scan tool asked the car's A/C unit
};
static const uint8_t ASK_LEN[ASK_N] = { 2, 1, 2, 3, 3, 2 };

static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;   /**< s_found, s_st, s_rs. */
static QueueHandle_t s_q = nullptr;
static volatile bool s_scanWanted = false;
static volatile int  s_searchWanted = -1;
static Phase     s_phase = PH_IDLE;
static uint32_t  s_next = FIRST11;
static uint8_t   s_askAt = 0, s_askWhat = 0;
static uint8_t   s_verifyAt = 0;
static uint16_t  s_lid = 1;
static uint8_t   s_lidSilent = 0;
static CompFound *s_found = nullptr;     /**< COMP_MAX, from the heap at the first scan. */
static bool      s_foundMulti[COMP_MAX] = {}; /**< True if discovered via multi-responder broadcast. */
static uint8_t   s_foundSvc[COMP_MAX]   = {}; /**< Probe service that elicited the hit (0x3E / 0x01). */
static uint8_t   s_foundN = 0;
static CompStatus s_st;

/** One row of the reads table as it goes (from the heap, when there is one). */
struct ReadState {
    uint32_t tx; uint8_t lid; uint16_t did;
    uint32_t lastMs, okMs, reads, fails;
    uint8_t  failRun, len;
    char     note[40];
};
static ReadState *s_rs = nullptr;

void compBegin() {
    if (!s_q) s_q = xQueueCreate(12, sizeof(twai_message_t));
}

bool compTakeFrame(twai_message_t &out) {
    return s_q && xQueueReceive(s_q, &out, 0) == pdTRUE;
}

/** The 11-bit 0x700-0x7FF IDs other modules send on (the frame table's). */
static void heard7xx(uint8_t map[32]) {
    memset(map, 0, 32);
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    for (size_t i = 0; i < n; i++) {
        CensusView c;
        if (!masterCensusRow(order[i], c, nullptr) || c.extd || c.id < 0x700 || c.id > 0x7FF) continue;
        map[(c.id - 0x700) >> 3] |= (uint8_t)(1u << (c.id & 7));
    }
}

/** Why a scan or search may not start, or must stop: "" when it may go on. */
static const char *blocked() {
    float v;
    uint32_t age;
    uint8_t src;
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 2.0f) return "not while moving";
    if (!diagBusAlive())    return "the bus is quiet - switch the ignition on";
    if (masterListenOnly()) return "the master is listening only";
    if (diagSettleLeftMs()) return "the bus is still settling";
    if (!diagGuardOk())     return "the bus guard has stopped requests";
    return "";
}

static volatile int s_outputsWanted = -1;
static uint8_t s_outRun = 0, s_outRunCode = 0;   /**< Same refusal in a row, from the first id. */
static volatile int s_didsWanted = -1;
static uint16_t s_didHi = 0;                     /**< The list being asked: "22 hi lo".        */
static uint8_t  s_didLo = 0, s_didStage = 0, s_didAt = 0;
static bool     s_didAny = false;                /**< Any answer to service 22 at all.          */
static volatile bool s_addWanted = false;
static volatile bool s_learning = false;          /**< "Learn everything" under way.   */
static uint8_t  s_learnAt = 0, s_learnStage = 0;
static volatile uint32_t s_addTx = 0, s_addRx = 0;
static bool busyPhase() {
    return s_scanWanted || s_searchWanted >= 0 || s_outputsWanted >= 0 || s_didsWanted >= 0 || s_addWanted ||
           s_phase != PH_IDLE;
}

bool compRequestScan(char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase()) { snprintf(why, cap, "a scan or search is running"); return false; }
    s_scanWanted = true;
    return true;
}

bool compRequestSearch(size_t i, char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase()) { snprintf(why, cap, "a scan or search is running"); return false; }
    if (i >= s_foundN) { snprintf(why, cap, "no such computer - find them first"); return false; }
    s_searchWanted = (int)i;
    return true;
}

bool compRequestOutputs(size_t i, char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase()) { snprintf(why, cap, "a scan or search is running"); return false; }
    if (i >= s_foundN) { snprintf(why, cap, "no such computer - find them first"); return false; }
    s_outputsWanted = (int)i;
    return true;
}

bool compRequestDids(size_t i, char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase()) { snprintf(why, cap, "a scan or search is running"); return false; }
    if (i >= s_foundN) { snprintf(why, cap, "no such computer - find them first"); return false; }
    s_didsWanted = (int)i;
    return true;
}

bool compRequestLearn(char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase() || s_learning) { snprintf(why, cap, "a scan or search is running"); return false; }
    s_learnAt = 0;
    s_learnStage = 0;
    s_learning = true;
    s_scanWanted = true;
    return true;
}

bool compAdd(uint32_t tx, uint32_t rx, char *why, size_t cap) {
    const char *b = blocked();
    if (*b) { snprintf(why, cap, "%s", b); return false; }
    if (busyPhase()) { snprintf(why, cap, "a scan or search is running"); return false; }
    const bool t29 = tx > 0x7FF, r29 = rx > 0x7FF;
    if (!tx || !rx || tx == rx || t29 != r29 || tx > 0x1FFFFFFF || rx > 0x1FFFFFFF) {
        snprintf(why, cap, "two different IDs, both 11-bit or both 29-bit");
        return false;
    }
    if (tx == 0x7DF || (tx >= 0x7E8 && tx <= 0x7EF) || tx == 0x18DB33F1) {
        snprintf(why, cap, "0x%X is not one computer's request ID", (unsigned)tx);
        return false;
    }
    if (!t29 && tx >= 0x700) {
        uint8_t heard[32];
        heard7xx(heard);
        if (heard[(tx - 0x700) >> 3] & (1u << (tx & 7))) {
            snprintf(why, cap, "another module sends on 0x%X", (unsigned)tx);
            return false;
        }
    }
    s_addTx = tx;
    s_addRx = rx;
    s_addWanted = true;
    return true;
}

static void stop(const char *note) {
    s_learning = false;
    portENTER_CRITICAL(&s_mux);
    if (s_phase == PH_SEARCH && s_st.searching >= 0 && s_found[s_st.searching].search == SEARCH_RUNNING)
        s_found[s_st.searching].search = SEARCH_NONE;
    if (s_phase == PH_OUTPUTS && s_st.searching >= 0 && s_found[s_st.searching].outputs == OUT_RUNNING)
        s_found[s_st.searching].outputs = OUT_NONE;
    if (s_phase == PH_DIDS && s_st.searching >= 0 && s_found[s_st.searching].dids == DIDS_RUNNING)
        s_found[s_st.searching].dids = DIDS_NONE;
    s_phase = PH_IDLE;
    s_st.phase = PH_IDLE;
    s_st.searching = -1;
    strlcpy(s_st.note, note, sizeof s_st.note);
    portEXIT_CRITICAL(&s_mux);
    log_i("computers: stopped - %s", note);
}

static void setPhase(Phase p) {
    portENTER_CRITICAL(&s_mux);
    s_phase = p;
    s_st.phase = p;
    portEXIT_CRITICAL(&s_mux);
}

/** Add a computer that answered (once per request and reply ID); PH_VERIFY
 *  re-queries each directly to drop strays before deduplicating by reply ID. */
static void addFound(uint32_t tx, const IsoHit &h, uint8_t svc, bool multi) {
    for (uint8_t i = 0; i < s_foundN; i++)
        if (s_found[i].tx == tx && s_found[i].rx == h.id) return;
    if (s_foundN >= COMP_MAX) return;
    CompFound f;
    f.tx = tx;
    f.rx = h.id;
    memcpy(f.hello, h.data, 8);
    portENTER_CRITICAL(&s_mux);
    s_found[s_foundN]      = f;
    s_foundMulti[s_foundN] = multi;
    s_foundSvc[s_foundN]   = svc;
    s_foundN++;
    s_st.found = s_foundN;
    portEXIT_CRITICAL(&s_mux);
    log_i("computers: 0x%X answers on 0x%X", (unsigned)tx, (unsigned)h.id);
}

/** Deduplicate verified computers that share the same reply CAN ID (e.g. a
 *  module answering both functional 0x700 and physical 0x750 or 0x7DE),
 *  preferring single-responder physical addressing and canonical tx == rx - 8. */
static void dedupByRx() {
    uint8_t w = 0;
    for (uint8_t i = 0; i < s_foundN; i++) {
        int dup = -1;
        for (uint8_t j = 0; j < w; j++)
            if (s_found[j].rx == s_found[i].rx) { dup = (int)j; break; }
        if (dup < 0) {
            if (w != i) {
                s_found[w]      = s_found[i];
                s_foundMulti[w] = s_foundMulti[i];
                s_foundSvc[w]   = s_foundSvc[i];
            }
            w++;
            continue;
        }
        const bool oldMulti = s_foundMulti[dup], newMulti = s_foundMulti[i];
        const bool oldCanon = s_found[dup].tx <= 0x7FF && s_found[dup].tx + 8 == s_found[dup].rx;
        const bool newCanon = s_found[i].tx <= 0x7FF && s_found[i].tx + 8 == s_found[i].rx;
        const bool better = (!newMulti && oldMulti) || (newMulti == oldMulti && newCanon && !oldCanon);
        if (better) {
            log_i("computers: 0x%X preferred over 0x%X for reply 0x%X",
                  (unsigned)s_found[i].tx, (unsigned)s_found[dup].tx, (unsigned)s_found[i].rx);
            s_found[dup]      = s_found[i];
            s_foundMulti[dup] = s_foundMulti[i];
            s_foundSvc[dup]   = s_foundSvc[i];
        } else {
            log_i("computers: dropped duplicate 0x%X for reply 0x%X (kept 0x%X)",
                  (unsigned)s_found[i].tx, (unsigned)s_found[i].rx, (unsigned)s_found[dup].tx);
        }
    }
    portENTER_CRITICAL(&s_mux);
    s_foundN = w;
    s_st.found = s_foundN;
    portEXIT_CRITICAL(&s_mux);
}

/** A request the bus would not take now. @return true: stop here, try later. */
static bool busy(IsoResult r) {
    if (r != ISO_BUSY) return false;
    const char *b = blocked();
    if (*b) stop(b);
    else vTaskDelay(pdMS_TO_TICKS(20));      // the lock was taken: the OBD-II poller goes first
    return true;
}

static void findStep() {
    uint8_t heard[32];
    heard7xx(heard);
    static const uint8_t TP[2]  = { 0x3E, 0x00 };
    static const uint8_t OBD[2] = { 0x01, 0x00 };
    static const uint8_t HELLO[3] = { 0x22, 0xF1, 0x00 };
    IsoHit hits[4];
    size_t n;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS && s_next <= LAST11; k++) {
        const uint32_t id = s_next;
        bool skip = id == 0x7DF || (id >= 0x7E8 && id <= 0x7EF);
        // Another module sends on it: a frame of ours there could meet one of
        // its own in arbitration with the same ID and different data.
        if (!skip && (heard[(id - 0x700) >> 3] & (1u << (id & 7)))) {
            skip = true;
            portENTER_CRITICAL(&s_mux);
            s_st.skipped++;
            portEXIT_CRITICAL(&s_mux);
        }
        for (uint8_t i = 0; i < s_foundN && !skip; i++) skip = s_found[i].rx == id;
        if (!skip) {
            portENTER_CRITICAL(&s_mux);
            s_st.at  = id;
            s_st.pct = (uint8_t)((id - FIRST11) * 65 / (LAST11 - FIRST11 + 1));
            portEXIT_CRITICAL(&s_mux);
            const IsoResult r = isoProbe(id, TP, sizeof TP, PROBE_MS, hits, 4, n, why, sizeof why);
            if (busy(r)) return;                 // the same ID again next time
            uint8_t svc = 0x3E;
            // Emissions ECUs (ECM 0x7E0, TCM 0x7E1...) often ignore 3E 00
            // TesterPresent while answering OBD-II 01 00 cleanly.
            if (n == 0 && id >= 0x7E0 && id <= 0x7E7) {
                const IsoResult r2 = isoProbe(id, OBD, sizeof OBD, PROBE_MS, hits, 4, n, why, sizeof why);
                if (busy(r2)) return;
                svc = 0x01;
            }
            // Silent to "3E": the scan tool's own hello (2026-11-28, to every
            // address it tried) - a refusal says it is there just as well.
            if (n == 0) {
                const IsoResult r3 = isoProbe(id, HELLO, sizeof HELLO, PROBE_MS, hits, 4, n, why, sizeof why);
                if (busy(r3)) return;
                svc = 0x22;
            }
            const bool multi = n > 1;
            for (size_t h = 0; h < n; h++) addFound(id, hits[h], svc, multi);
        }
        s_next = id + 1;
    }
    if (s_next > LAST11) setPhase(PH_FIND29);
}

static void find29Step() {
    static const uint8_t TP[2] = { 0x3E, 0x00 };
    IsoHit hits[8];
    size_t n;
    char why[48];
    portENTER_CRITICAL(&s_mux);
    s_st.at = FUNC29;
    s_st.pct = 68;
    portEXIT_CRITICAL(&s_mux);
    const IsoResult r = isoProbe(FUNC29, TP, sizeof TP, PROBE29_MS, hits, 8, n, why, sizeof why);
    if (busy(r)) return;
    for (size_t h = 0; h < n; h++)
        if (hits[h].ext && (hits[h].id & 0xFFFFFF00u) == 0x18DAF100u)
            addFound(0x18DA00F1u | (hits[h].id & 0xFF) << 8, hits[h], 0x3E, false);
    s_verifyAt = 0;
    s_askAt = 0;
    s_askWhat = 0;
    setPhase(s_foundN ? PH_VERIFY : PH_ASK);
}

/** Directly re-query each discovered (tx, rx) pair to drop stray/late replies
 *  captured during isoProbe() (in-place on heap-backed s_found). */
static void verifyStep() {
    uint8_t rsp[32];
    size_t got;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS && s_verifyAt < s_foundN; k++) {
        if (s_foundSvc[s_verifyAt] == SVC_ADDED) { s_verifyAt++; continue; }   // added by hand: kept as it is
        const uint32_t tx = s_found[s_verifyAt].tx, rx = s_found[s_verifyAt].rx;
        const uint8_t svc = s_foundSvc[s_verifyAt] ? s_foundSvc[s_verifyAt] : (uint8_t)0x3E;
        const uint8_t req[3] = { svc, (uint8_t)(svc == 0x22 ? 0xF1 : 0x00), 0x00 };
        portENTER_CRITICAL(&s_mux);
        s_st.at  = tx;
        s_st.pct = (uint8_t)(68 + s_verifyAt * 7 / (s_foundN ? s_foundN : 1));
        portEXIT_CRITICAL(&s_mux);
        const IsoResult r = isoExchange(tx, rx, tx, req, svc == 0x22 ? 3 : 2, rsp, sizeof rsp, got, PROBE_MS, why,
                                        sizeof why);
        if (busy(r)) return;
        if (r == ISO_OK || r == ISO_NRC) {
            s_verifyAt++;
        } else {
            log_i("computers: dropped stray 0x%X -> 0x%X (no direct reply)", (unsigned)tx, (unsigned)rx);
            portENTER_CRITICAL(&s_mux);
            for (uint8_t j = s_verifyAt; j + 1 < s_foundN; j++) {
                s_found[j]      = s_found[j + 1];
                s_foundMulti[j] = s_foundMulti[j + 1];
                s_foundSvc[j]   = s_foundSvc[j + 1];
            }
            s_foundN--;
            s_st.found = s_foundN;
            portEXIT_CRITICAL(&s_mux);
        }
    }
    if (s_verifyAt >= s_foundN) {
        dedupByRx();
        s_askAt = 0;
        s_askWhat = 0;
        setPhase(PH_ASK);
    }
}

static void askStep() {
    uint8_t rsp[128];
    size_t got;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS && s_askAt < s_foundN; k++) {
        const uint32_t tx = s_found[s_askAt].tx, rx = s_found[s_askAt].rx;
        portENTER_CRITICAL(&s_mux);
        s_st.at  = tx;
        s_st.pct = (uint8_t)(75 + (s_askAt * ASK_N + s_askWhat) * 25 / (s_foundN * ASK_N));
        portEXIT_CRITICAL(&s_mux);
        const IsoResult r = isoExchange(tx, rx, tx, ASK_REQ[s_askWhat], ASK_LEN[s_askWhat], rsp, sizeof rsp,
                                        got, ASK_MS, why, sizeof why);
        if (busy(r)) return;
        CompAnswer a;
        a.how = r == ISO_OK ? HOW_ANSWERED : r == ISO_NRC ? HOW_REFUSED : HOW_SILENT;
        if (r == ISO_NRC) a.code = got >= 3 ? rsp[2] : 0;
        if (r == ISO_OK) {
            a.len = (uint8_t)(got < sizeof a.d ? got : sizeof a.d);
            memcpy(a.d, rsp, a.len);
        }
        portENTER_CRITICAL(&s_mux);
        s_found[s_askAt].ans[s_askWhat] = a;
        portEXIT_CRITICAL(&s_mux);
        if (++s_askWhat >= ASK_N) { s_askWhat = 0; s_askAt++; }
    }
    if (s_askAt >= s_foundN) {
        portENTER_CRITICAL(&s_mux);
        s_phase = PH_IDLE;
        s_st.phase = PH_IDLE;
        s_st.scanned = true;
        s_st.pct = 100;
        s_st.note[0] = '\0';
        portEXIT_CRITICAL(&s_mux);
        log_i("computers: %u found, %u IDs left alone (other modules send on them)", (unsigned)s_foundN,
              (unsigned)s_st.skipped);
    }
}

static void searchStep() {
    const int i = s_st.searching;
    const uint32_t tx = s_found[i].tx, rx = s_found[i].rx;
    uint8_t rsp[128];
    size_t got;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS && s_lid <= 0xFE; k++) {
        portENTER_CRITICAL(&s_mux);
        s_st.at  = s_lid;
        s_st.pct = (uint8_t)(s_lid * 100 / 0xFF);
        portEXIT_CRITICAL(&s_mux);
        const uint8_t req[2] = { 0x21, (uint8_t)s_lid };
        const IsoResult r = isoExchange(tx, rx, tx, req, 2, rsp, sizeof rsp, got, READ_MS, why, sizeof why);
        if (busy(r)) return;
        uint8_t state = SEARCH_RUNNING;
        if (r == ISO_OK && got >= 2 && rsp[0] == 0x61 && rsp[1] == s_lid) {
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            if (f.nLids < COMP_MAX_LIDS) {
                f.lid[f.nLids] = (uint8_t)s_lid;
                f.lidLen[f.nLids] = (uint8_t)(got - 2 > 255 ? 255 : got - 2);
                f.nLids++;
            }
            portEXIT_CRITICAL(&s_mux);
        } else if (r == ISO_NRC && got >= 3 && rsp[2] == 0x11) {
            state = SEARCH_NO_SERVICE;                // no service 21 at all
        } else if (r == ISO_NO_REPLY && ++s_lidSilent >= 3 && s_found[i].nLids == 0 && s_lid <= 3) {
            state = SEARCH_NO_SERVICE;                // silent to the first three: not a 21 computer
        }
        s_lid++;
        if (state == SEARCH_NO_SERVICE || s_lid > 0xFE) {
            portENTER_CRITICAL(&s_mux);
            s_found[i].search = state == SEARCH_NO_SERVICE ? SEARCH_NO_SERVICE : SEARCH_DONE;
            s_phase = PH_IDLE;
            s_st.phase = PH_IDLE;
            s_st.searching = -1;
            s_st.pct = 100;
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: 0x%X has %u data block(s)%s", (unsigned)tx, (unsigned)s_found[i].nLids,
                  state == SEARCH_NO_SERVICE ? " - it does not have service 21" : "");
            return;
        }
    }
}

/**
 * "Find its outputs": "30 <id> 01" for id 0x01-0xFE - KWP2000
 * InputOutputControlByLocalIdentifier with the control parameter
 * reportCurrentState, the one that only reads. A positive answer
 * ("70 <id> 01 state...") is an output and its state; "no such one" (0x31)
 * is passed over; any other refusal is kept too - the identifier is there,
 * the question was not welcome (see CompOutputs). No other control parameter
 * is ever sent: nothing is switched (comp_outputs checks every request).
 */
static void outputsStep() {
    const int i = s_st.searching;
    const uint32_t tx = s_found[i].tx, rx = s_found[i].rx;
    uint8_t rsp[32];
    size_t got;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS && s_lid <= 0xFE; k++) {
        portENTER_CRITICAL(&s_mux);
        s_st.at  = s_lid;
        s_st.pct = (uint8_t)(s_lid * 100 / 0xFF);
        portEXIT_CRITICAL(&s_mux);
        const uint8_t req[3] = { 0x30, (uint8_t)s_lid, 0x01 };
        const IsoResult r = isoExchange(tx, rx, tx, req, 3, rsp, sizeof rsp, got, READ_MS, why, sizeof why);
        if (busy(r)) return;
        uint8_t state = OUT_RUNNING;
        const bool positive = r == ISO_OK && got >= 2 && rsp[0] == 0x70 && rsp[1] == s_lid;
        const uint8_t code = (r == ISO_NRC && got >= 3) ? rsp[2] : 0;
        if (positive || (code && code != 0x31 && code != 0x11)) {
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            if (f.nOut < COMP_MAX_OUTS) {
                const uint8_t o = f.nOut++;
                f.outId[o] = (uint8_t)s_lid;
                f.outCode[o] = positive ? 0 : code;
                const size_t skip = positive ? (got >= 3 && rsp[2] == 0x01 ? 3 : 2) : got;
                const size_t n = got > skip ? got - skip : 0;
                f.outLen[o] = (uint8_t)(n > 255 ? 255 : n);
                memcpy(f.outState[o], rsp + skip, n < 4 ? n : 4);
            }
            portEXIT_CRITICAL(&s_mux);
        }
        // The same refusal for every one from the first: the question, not
        // the outputs, is refused - eight are enough to say so.
        if (code && code != 0x31 && s_outRun == s_lid - 1 && (s_outRun == 0 || code == s_outRunCode)) {
            s_outRunCode = code;
            s_outRun++;
        }
        if (code == 0x11 || (r == ISO_NO_REPLY && ++s_lidSilent >= 3 && s_lid <= 3)) state = OUT_NO_SERVICE;
        else if (s_outRun >= 8) state = OUT_ALL_REFUSED;
        s_lid++;
        if (state != OUT_RUNNING || s_lid > 0xFE) {
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            f.outputs = state == OUT_RUNNING ? OUT_DONE : state;
            if (state == OUT_ALL_REFUSED) { f.outAll = s_outRunCode; f.nOut = 0; }
            s_phase = PH_IDLE;
            s_st.phase = PH_IDLE;
            s_st.searching = -1;
            s_st.pct = 100;
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: 0x%X outputs: %u%s", (unsigned)tx, (unsigned)f.nOut,
                  state == OUT_NO_SERVICE ? " - it does not have service 30" :
                  state == OUT_ALL_REFUSED ? " - every one refused alike" : "");
            return;
        }
    }
}

/**
 * "Find its identifiers": "22 hh00" for hh 0x00-0xFF. A four-byte answer is
 * the list of hh01-hh20 (bit 7 of the first byte = hh01), its last bit "ask
 * hh20 for the next 32"; then every identifier listed is read once for its
 * length (or the refusal it gives). Only service 22 is sent.
 */
static void didsStep() {
    const int i = s_st.searching;
    const uint32_t tx = s_found[i].tx, rx = s_found[i].rx;
    uint8_t rsp[128];
    size_t got;
    char why[48];
    for (uint8_t k = 0; k < STEP_ASKS; k++) {
        uint16_t did;
        if (s_didStage == 0) {
            if (s_didHi > 0xFF) {
                s_didStage = 1;
                s_didAt = 0;
                continue;
            }
            did = (uint16_t)(s_didHi << 8 | s_didLo);
        } else {
            if (s_didAt >= s_found[i].nDids) break;
            did = s_found[i].did[s_didAt];
        }
        portENTER_CRITICAL(&s_mux);
        s_st.at  = did;
        s_st.pct = s_didStage == 0 ? (uint8_t)(s_didHi * 80 / 0x100)
                                   : (uint8_t)(80 + s_didAt * 20 / (s_found[i].nDids ? s_found[i].nDids : 1));
        portEXIT_CRITICAL(&s_mux);
        const uint8_t req[3] = { 0x22, (uint8_t)(did >> 8), (uint8_t)did };
        const IsoResult r = isoExchange(tx, rx, tx, req, 3, rsp, sizeof rsp, got, READ_MS, why, sizeof why);
        if (busy(r)) return;
        const bool positive = r == ISO_OK && got >= 3 && rsp[0] == 0x62 && rsp[1] == req[1] && rsp[2] == req[2];
        const uint8_t code = (r == ISO_NRC && got >= 3) ? rsp[2] : 0;
        if (positive || r == ISO_NRC) s_didAny = true;
        if (s_didStage == 1) {
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            f.didLen[s_didAt]  = positive ? (uint8_t)(got - 3 > 255 ? 255 : got - 3) : 0;
            f.didCode[s_didAt] = code;
            portEXIT_CRITICAL(&s_mux);
            s_didAt++;
            continue;
        }
        if (code == 0x11 || (r == ISO_NO_REPLY && !s_didAny && s_didHi >= 2)) {
            portENTER_CRITICAL(&s_mux);
            s_found[i].dids = DIDS_NO_SERVICE;
            s_phase = PH_IDLE;
            s_st.phase = PH_IDLE;
            s_st.searching = -1;
            s_st.pct = 100;
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: 0x%X does not have service 22", (unsigned)tx);
            return;
        }
        bool next = false;
        if (positive && got == 7) {
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            for (uint8_t n = 0; n < 32; n++) {
                if (!(rsp[3 + n / 8] & (0x80u >> (n % 8)))) continue;
                if (n == 31) { next = true; continue; }
                if (f.nDids < COMP_MAX_DIDS) f.did[f.nDids++] = (uint16_t)(did + n + 1);
            }
            portEXIT_CRITICAL(&s_mux);
        }
        if (next && s_didLo < 0xE0) s_didLo = (uint8_t)(s_didLo + 0x20);
        else { s_didHi++; s_didLo = 0; }
    }
    if (s_didStage == 1 && s_didAt >= s_found[i].nDids) {
        portENTER_CRITICAL(&s_mux);
        CompFound &f = s_found[i];
        f.dids = f.nDids ? DIDS_DONE : s_didAny ? DIDS_NO_LIST : DIDS_NO_SERVICE;
        s_phase = PH_IDLE;
        s_st.phase = PH_IDLE;
        s_st.searching = -1;
        s_st.pct = 100;
        portEXIT_CRITICAL(&s_mux);
        log_i("computers: 0x%X lists %u identifier(s)", (unsigned)tx, (unsigned)f.nDids);
    }
}

/* ─────────────────────────────── the reader ─────────────────────────────── */

/** An answer to "21 <lid>": into the frame table, eight bytes a row. */
static void blockFrames(uint32_t tx, uint8_t lid, const uint8_t *p, size_t n) {
    for (uint8_t part = 0; part * 8u < n && part < MAX_PARTS; part++) {
        twai_message_t m = {};
        m.extd = 1;
        m.identifier = compPseudo(tx, lid, part);
        const size_t k = n - part * 8u;
        m.data_length_code = (uint8_t)(k > 8 ? 8 : k);
        memcpy(m.data, p + part * 8, m.data_length_code);
        if (s_q) xQueueSend(s_q, &m, 0);   // a full queue: the next read brings it again
    }
}

static void readStep() {
    if (!s_rs) {
        Cfg.lock();
        const bool any = !Cfg.reads.empty();
        Cfg.unlock();
        if (!any) return;
        ReadState *rs = new (std::nothrow) ReadState[MasterConfig::MAX_READS];
        if (!rs) return;
        memset(rs, 0, sizeof(ReadState) * MasterConfig::MAX_READS);
        portENTER_CRITICAL(&s_mux);
        s_rs = rs;
        portEXIT_CRITICAL(&s_mux);
    }
    // The row most overdue, picked a row at a time (no copy of the table on
    // the codes task's stack: 48 rows).
    const uint32_t now = millis();
    int pick = -1;
    uint32_t most = 0;
    MasterConfig::RtRead r;
    Cfg.lock();
    const size_t nr = Cfg.reads.size() < MasterConfig::MAX_READS ? Cfg.reads.size() : MasterConfig::MAX_READS;
    for (size_t i = 0; i < nr; i++) {
        const MasterConfig::RtRead &row = Cfg.reads[i];
        ReadState &s = s_rs[i];
        if (s.tx != row.tx || s.lid != row.lid || s.did != row.did) {   // the table changed under it
            portENTER_CRITICAL(&s_mux);
            memset(&s, 0, sizeof s);
            s.tx = row.tx;
            s.lid = row.lid;
            s.did = row.did;
            portEXIT_CRITICAL(&s_mux);
        }
        const uint32_t every = s.failRun >= FAILS_SLOW ? SLOW_MS : row.ms;
        const uint32_t late = s.lastMs ? now - s.lastMs : UINT32_MAX;
        if (late >= every && (pick < 0 || late - every > most)) { pick = (int)i; most = late - every; r = row; }
    }
    Cfg.unlock();
    if (pick < 0) return;
    // "21 lid" (a block), or "22 hh ll" (an identifier).
    const uint8_t req[3] = { (uint8_t)(r.did ? 0x22 : 0x21), r.did ? (uint8_t)(r.did >> 8) : r.lid, (uint8_t)r.did };
    const size_t head = r.did ? 3 : 2;
    uint8_t rsp[3 + MAX_PARTS * 8];
    size_t got;
    char why[40];
    const IsoResult res = isoExchange(r.tx, r.rx, r.tx, req, head, rsp, sizeof rsp, got, READ_MS, why, sizeof why);
    if (res == ISO_BUSY) return;                  // not asked: no failure
    const bool ok = res == ISO_OK && got >= head && rsp[0] == (uint8_t)(req[0] + 0x40) && rsp[1] == req[1] &&
                    (!r.did || rsp[2] == req[2]);
    portENTER_CRITICAL(&s_mux);
    ReadState &s = s_rs[pick];
    s.lastMs = now ? now : 1;
    if (ok) {
        s.reads++;
        s.failRun = 0;
        s.okMs = s.lastMs;
        s.len = (uint8_t)(got - head);
        s.note[0] = '\0';
    } else {
        s.fails++;
        if (s.failRun < 255) s.failRun++;
        if (res == ISO_NRC) snprintf(s.note, sizeof s.note, "refused (code 0x%02X)", got >= 3 ? rsp[2] : 0);
        else snprintf(s.note, sizeof s.note, "%s", *why ? why : "no answer");
    }
    portEXIT_CRITICAL(&s_mux);
    if (ok && !r.did) blockFrames(r.tx, r.lid, rsp + 2, got - 2);
    if (ok && r.did && got > head) {              // an identifier: its first eight bytes, one row
        twai_message_t m = {};
        m.extd = 1;
        m.identifier = compPseudoDid(r.tx, r.did);
        m.data_length_code = (uint8_t)(got - head > 8 ? 8 : got - head);
        memcpy(m.data, rsp + head, m.data_length_code);
        if (s_q) xQueueSend(s_q, &m, 0);
    }
}

/** "Learn everything": once the scan is over, each computer in turn - its
 *  blocks, then its identifiers - but the emissions computers, which the
 *  OBD-II and SSM pollers already ask (and a TCM that set P1718 once). */
static void learnNext() {
    if (!s_learning || s_phase != PH_IDLE || s_scanWanted || s_searchWanted >= 0 || s_didsWanted >= 0 ||
        s_outputsWanted >= 0 || s_addWanted)
        return;
    while (s_learnAt < s_foundN) {
        const CompFound &f = s_found[s_learnAt];
        const bool emissions = f.ans[ASK_OBD].how == HOW_ANSWERED || (f.tx >= 0x7E0 && f.tx <= 0x7E7);
        if (emissions || s_learnStage >= 2) { s_learnAt++; s_learnStage = 0; continue; }
        if (s_learnStage++ == 0) s_searchWanted = s_learnAt;
        else s_didsWanted = s_learnAt;
        return;
    }
    s_learning = false;
    portENTER_CRITICAL(&s_mux);
    s_st.learned = true;
    portEXIT_CRITICAL(&s_mux);
    log_i("computers: learned what %u computer(s) have", (unsigned)s_foundN);
}

void compStep() {
    learnNext();
    if (s_scanWanted || s_searchWanted >= 0 || s_outputsWanted >= 0 || s_didsWanted >= 0 || s_addWanted) {
        if (!s_found) {
            CompFound *f = new (std::nothrow) CompFound[COMP_MAX];
            if (!f) {
                s_scanWanted = false; s_searchWanted = -1; s_outputsWanted = -1; s_didsWanted = -1; s_addWanted = false;
                stop("out of memory");
                return;
            }
            portENTER_CRITICAL(&s_mux);
            s_found = f;
            portEXIT_CRITICAL(&s_mux);
        }
        if (s_addWanted) {
            s_addWanted = false;
            const uint32_t tx = s_addTx, rx = s_addRx;
            uint8_t at = 0;
            while (at < s_foundN && !(s_found[at].tx == tx && s_found[at].rx == rx)) at++;
            if (at >= COMP_MAX) { stop("16 computers at most"); return; }
            portENTER_CRITICAL(&s_mux);
            if (at == s_foundN) {
                s_found[at] = CompFound();
                s_found[at].tx = tx;
                s_found[at].rx = rx;
                s_found[at].added = true;
                s_foundMulti[at] = false;
                s_foundSvc[at] = SVC_ADDED;
                s_foundN++;
            }
            s_askAt = at;
            s_askWhat = 0;
            s_phase = PH_ASK;
            s_st.phase = PH_ASK;
            s_st.found = s_foundN;
            s_st.note[0] = '\0';
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: 0x%X -> 0x%X added by hand", (unsigned)tx, (unsigned)rx);
        } else if (s_scanWanted) {
            s_scanWanted = false;
            portENTER_CRITICAL(&s_mux);
            // Computers added by hand stay: the scan cannot find them.
            uint8_t kept = 0;
            for (uint8_t i = 0; i < s_foundN; i++)
                if (s_foundSvc[i] == SVC_ADDED) { s_found[kept] = s_found[i]; s_foundSvc[kept] = SVC_ADDED; kept++; }
            s_foundN = kept;
            memset(s_foundMulti, 0, sizeof s_foundMulti);
            for (uint8_t i = kept; i < COMP_MAX; i++) s_foundSvc[i] = 0;
            s_next = FIRST11;
            s_phase = PH_FIND11;
            const bool learned = s_st.learned;
            s_st = CompStatus();
            s_st.learned = learned && !s_learning;
            s_st.phase = PH_FIND11;
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: asking 0x%03X-0x%03X and every 29-bit one", (unsigned)FIRST11, (unsigned)LAST11);
        } else if (s_didsWanted >= 0) {
            const int i = s_didsWanted;
            s_didsWanted = -1;
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            f.nDids = 0;
            f.dids = DIDS_RUNNING;
            s_didHi = 0;
            s_didLo = 0;
            s_didStage = 0;
            s_didAt = 0;
            s_didAny = false;
            s_phase = PH_DIDS;
            s_st.phase = PH_DIDS;
            s_st.searching = (int8_t)i;
            s_st.pct = 0;
            s_st.note[0] = '\0';
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: asking 0x%X for its lists of identifiers", (unsigned)f.tx);
        } else if (s_outputsWanted >= 0) {
            const int i = s_outputsWanted;
            s_outputsWanted = -1;
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            f.nOut = 0;
            f.outAll = 0;
            f.outputs = OUT_RUNNING;
            s_lid = 1;
            s_lidSilent = 0;
            s_outRun = 0;
            s_outRunCode = 0;
            s_phase = PH_OUTPUTS;
            s_st.phase = PH_OUTPUTS;
            s_st.searching = (int8_t)i;
            s_st.pct = 0;
            s_st.note[0] = '\0';
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: asking 0x%X for the state of each of its outputs", (unsigned)f.tx);
        } else {
            const int i = s_searchWanted;
            s_searchWanted = -1;
            portENTER_CRITICAL(&s_mux);
            CompFound &f = s_found[i];
            f.nLids = 0;
            f.search = SEARCH_RUNNING;
            s_lid = 1;
            s_lidSilent = 0;
            s_phase = PH_SEARCH;
            s_st.phase = PH_SEARCH;
            s_st.searching = (int8_t)i;
            s_st.pct = 0;
            s_st.note[0] = '\0';
            portEXIT_CRITICAL(&s_mux);
            log_i("computers: searching the data blocks of 0x%X", (unsigned)f.tx);
        }
    }
    if (s_phase != PH_IDLE) {
        const char *b = blocked();
        if (*b) { stop(b); return; }
        switch (s_phase) {
            case PH_FIND11: findStep(); break;
            case PH_FIND29: find29Step(); break;
            case PH_VERIFY: verifyStep(); break;
            case PH_ASK:    askStep(); break;
            case PH_SEARCH: searchStep(); break;
            case PH_OUTPUTS: outputsStep(); break;
            case PH_DIDS:   didsStep(); break;
            default: break;
        }
        return;                                    // the reader waits for it
    }
    readStep();
}

void compGetStatus(CompStatus &out) {
    portENTER_CRITICAL(&s_mux);
    out = s_st;
    out.found = s_foundN;
    // Asked for, not yet begun (the codes task takes it within 100 ms).
    if (s_scanWanted) out.phase = PH_FIND11;
    else if (s_searchWanted >= 0) { out.phase = PH_SEARCH; out.searching = (int8_t)s_searchWanted; }
    else if (s_outputsWanted >= 0) { out.phase = PH_OUTPUTS; out.searching = (int8_t)s_outputsWanted; }
    else if (s_didsWanted >= 0) { out.phase = PH_DIDS; out.searching = (int8_t)s_didsWanted; }
    else if (s_addWanted) out.phase = PH_ASK;
    out.learning = s_learning;
    portEXIT_CRITICAL(&s_mux);
}

bool compFoundAt(size_t i, CompFound &out) {
    bool ok = false;
    portENTER_CRITICAL(&s_mux);
    if (s_found && i < s_foundN) { out = s_found[i]; ok = true; }
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

bool compReadAt(size_t i, CompReadView &out) {
    MasterConfig::RtRead r;
    Cfg.lock();
    const bool have = i < Cfg.reads.size();
    if (have) r = Cfg.reads[i];
    Cfg.unlock();
    if (!have) return false;
    out = CompReadView();
    out.tx = r.tx;
    out.rx = r.rx;
    out.lid = r.lid;
    out.did = r.did;
    out.ms = r.ms;
    portENTER_CRITICAL(&s_mux);
    if (s_rs && i < MasterConfig::MAX_READS && s_rs[i].tx == r.tx && s_rs[i].lid == r.lid && s_rs[i].did == r.did) {
        const ReadState &s = s_rs[i];
        out.reads = s.reads;
        out.fails = s.fails;
        out.len = s.len;
        if (s.okMs) out.ageMs = millis() - s.okMs;
        memcpy(out.note, s.note, sizeof out.note);
    }
    portEXIT_CRITICAL(&s_mux);
    return true;
}
