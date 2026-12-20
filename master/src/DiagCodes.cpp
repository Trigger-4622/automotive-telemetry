/**
 * @file DiagCodes.cpp
 * @brief Multi-ECU trouble codes (OBD-II, UDS ISO 14229, KWP2000 ISO 14230) and
 *        ECM identity over ISO-TP CAN - see DiagCodes.h.
 */
#include "DiagCodes.h"
#include "RawRec.h"
#include "Biu.h"
#include "Computers.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <new>
#include <string.h>

#include "DtcText.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Ssm2.h"

struct BaseEcuDef {
    uint32_t    tx, rx;
    uint8_t     module;
    bool        preferKwp;
    const char *label;
};

/** 5th-gen Subaru BM Legacy HS-CAN diagnostic modules. */
static const BaseEcuDef BASE_ECUS[] = {
    { 0x7E0, 0x7E8, DTC_ENGINE,       false, "Engine"         },
    { 0x7E1, 0x7E9, DTC_TRANSMISSION, false, "CVT / TCM"      },
    { 0x750, 0x758, DTC_BIU,          true,  "Body (BIU)"     },
    { 0x7B0, 0x7B8, DTC_ABS_VDC,      false, "ABS / VDC"      },
    { 0x746, 0x74E, DTC_EPS,          false, "Steering (EPS)" },
    { 0x780, 0x788, DTC_SRS,          true,  "Airbag (SRS)"   },
    { 0x7C0, 0x7C8, DTC_METER,        true,  "Cluster"        },
    { 0x7C4, 0x7CC, DTC_AC,           true,  "Climate (A/C)"  },
};
static constexpr uint8_t BASE_ECU_N = sizeof(BASE_ECUS) / sizeof(BASE_ECUS[0]);
static const uint8_t SERVICE[3] = { 0x03, 0x07, 0x0A };   /**< By DtcKind. */

static constexpr uint32_t FIRST_READ_MS = 8000;
static constexpr uint32_t RETRY_MS      = 5000;
static constexpr uint32_t PUBLISH_MS    = 500;
static constexpr uint32_t REPLY_MS      = 150;
static constexpr uint8_t  IDENT_TRIES   = 3;
static constexpr uint8_t  KEEP_READS    = 2;
static constexpr uint8_t  SILENT_READS  = 3;
static constexpr uint8_t  ASK_EVERY     = 10;

struct EcuSlotState {
    uint32_t tx = 0, rx = 0;
    uint8_t  module = 0;
    bool     preferKwp = false;
    uint8_t  proto = DTC_PROTO_NONE;
    uint8_t  kwpFmt = 0;             /**< 0: 18 00 FF 00, 1: 18 02 FF 00, 2: 18. */
    uint8_t  state = LIST_NOT_ASKED;
    uint8_t  count = 0;
    uint8_t  silent = 0, skipped = 0, missed = 0;
    char     label[16] = "";
};

struct CodesRuntime {
    EcuSlotState slots[CODES_ECU_MAX];
    uint8_t      nSlots = 0;
    DtcEntry     scratch[CODES_MAX];
    uint8_t      rsp[128];
};

static SemaphoreHandle_t s_mx = nullptr;
static CodesStatus       s_st = {};
static CodesRuntime     *s_rt = nullptr;
static volatile bool     s_readWanted = false, s_readAllWanted = false, s_clearWanted = false;
static volatile int      s_clearSlot  = -1;
static bool              s_forceAllNext = false;
static uint32_t          s_readAtMs = 0;
static bool              s_identDone = false;
static uint8_t           s_identTries = 0;
static uint8_t           s_missed[2][3] = {};

static CodesRuntime *ensureRuntime() {
    if (s_rt) return s_rt;
    CodesRuntime *rt = new (std::nothrow) CodesRuntime();
    if (!rt) return nullptr;
    rt->nSlots = BASE_ECU_N;
    for (uint8_t i = 0; i < BASE_ECU_N; i++) {
        EcuSlotState &s = rt->slots[i];
        s.tx        = BASE_ECUS[i].tx;
        s.rx        = BASE_ECUS[i].rx;
        s.module    = BASE_ECUS[i].module;
        s.preferKwp = BASE_ECUS[i].preferKwp;
        strlcpy(s.label, BASE_ECUS[i].label, sizeof s.label);
    }
    s_rt = rt;
    return s_rt;
}

/** Map 11-bit IDs heard broadcasting on the bus (0x700..0x7FF) so we never send on them. */
static void heard7xx(uint8_t map[32]) {
    masterHeard7xx(map);
}

static bool containsTag(const CompFound &f, const char *needle) {
    for (uint8_t q = 0; q < ASK_N; q++) {
        if (f.ans[q].how != HOW_ANSWERED) continue;
        char buf[20];
        size_t w = 0;
        for (uint8_t k = 0; k < f.ans[q].len && w + 1 < sizeof buf; k++) {
            const uint8_t ch = f.ans[q].d[k];
            if (ch >= 32 && ch < 127) buf[w++] = (char)ch;
        }
        buf[w] = '\0';
        if (strstr(buf, needle)) return true;
    }
    return false;
}

/** Incorporate verified reply addresses & extra ECUs discovered by Computers. */
static void syncDiscoveredEcus(CodesRuntime &rt) {
    CompFound f;
    for (size_t i = 0; compFoundAt(i, f); i++) {
        int match = -1;
        for (uint8_t s = 0; s < rt.nSlots; s++) {
            if (rt.slots[s].tx == f.tx || rt.slots[s].rx == f.rx) { match = (int)s; break; }
        }
        if (match >= 0) {
            if (rt.slots[match].tx == f.tx) rt.slots[match].rx = f.rx;
            continue;
        }
        if (rt.nSlots >= CODES_ECU_MAX) break;
        EcuSlotState &ns = rt.slots[rt.nSlots++];
        ns = EcuSlotState();
        ns.tx = f.tx;
        ns.rx = f.rx;
        if (containsTag(f, "VDC") || containsTag(f, "ABS")) {
            ns.module = DTC_ABS_VDC;
            strlcpy(ns.label, "ABS / VDC", sizeof ns.label);
        } else if (containsTag(f, "EPS")) {
            ns.module = DTC_EPS;
            strlcpy(ns.label, "Steering (EPS)", sizeof ns.label);
        } else if (containsTag(f, "BIU")) {
            ns.module = DTC_BIU;
            ns.preferKwp = true;
            strlcpy(ns.label, "Body (BIU)", sizeof ns.label);
        } else if (containsTag(f, "METER")) {
            ns.module = DTC_METER;
            ns.preferKwp = true;
            strlcpy(ns.label, "Cluster", sizeof ns.label);
        } else {
            ns.module = DTC_OTHER;
            if (f.tx > 0x7FF) snprintf(ns.label, sizeof ns.label, "29b %02X", (unsigned)((f.tx >> 8) & 0xFF));
            else              snprintf(ns.label, sizeof ns.label, "ECU 0x%03X", (unsigned)f.tx);
        }
    }
}

static void syncViewsLocked(const CodesRuntime &rt, bool showAll) {
    const uint8_t limit = showAll ? rt.nSlots : 2;
    s_st.nEcus = limit;
    for (uint8_t i = 0; i < limit; i++) {
        CodesEcuView &v = s_st.ecus[i];
        v.tx     = rt.slots[i].tx;
        v.rx     = rt.slots[i].rx;
        v.module = rt.slots[i].module;
        v.state  = rt.slots[i].state;
        v.proto  = rt.slots[i].proto;
        v.count  = rt.slots[i].count;
        strlcpy(v.label, rt.slots[i].label, sizeof v.label);
    }
}

/* ───────────────────────────── one request ─────────────────────────────── */

static IsoResult askSlot(const EcuSlotState &slot, bool useFunc7df, const uint8_t *req, size_t len,
                         uint8_t *rsp, size_t max, size_t &got, char *why, size_t whyCap) {
    const IsoResult r = isoExchange(useFunc7df ? obdFunctionalId() : slot.tx, slot.rx, slot.tx,
                                    req, len, rsp, max, got, REPLY_MS, why, whyCap);
    vTaskDelay(pdMS_TO_TICKS(20));
    return r;
}

static void addCodeUnique(uint16_t raw, uint8_t kind, uint8_t module, DtcEntry *out, uint8_t &n) {
    if (!raw || n >= CODES_MAX) return;
    for (uint8_t k = 0; k < n; k++)
        if (out[k].raw == raw && out[k].kind == kind && out[k].module == module) return;
    out[n++] = { raw, kind, module };
}

/** Positive reply to OBD-II 03/07/0A: `4x NN (hi lo)*`, or pairs without count. */
static uint8_t parseObdCodes(const uint8_t *r, size_t got, uint8_t kind, uint8_t module,
                             DtcEntry *out, uint8_t &n) {
    if (got < 2) return 0;
    const uint8_t before = n;
    size_t first = 1, pairs = (got - 1) / 2;
    if ((got - 2) % 2 == 0 && (size_t)r[1] * 2 + 2 <= got) { first = 2; pairs = r[1]; }
    for (size_t i = 0; i < pairs && n < CODES_MAX; i++) {
        const uint16_t raw = (uint16_t)((uint16_t)r[first + 2 * i] << 8 | r[first + 2 * i + 1]);
        addCodeUnique(raw, kind, module, out, n);
    }
    return (uint8_t)(n - before);
}

/** Positive reply to UDS 19 02 FF: `59 02 <availMask> (<hi> <mid> <lo> <status>)*`. */
static uint8_t parseUdsCodes(const uint8_t *r, size_t got, uint8_t module,
                             DtcEntry *out, uint8_t &n) {
    if (got < 3 || r[0] != 0x59 || r[1] != 0x02) return 0;
    const uint8_t before = n;
    const size_t recs = (got - 3) / 4;
    for (size_t i = 0; i < recs && n < CODES_MAX; i++) {
        const size_t off = 3 + 4 * i;
        const uint16_t raw = (uint16_t)((uint16_t)r[off] << 8 | r[off + 1]);
        const uint8_t  st  = r[off + 3];
        if (!raw || !st) continue;
        const uint8_t kind = (st & 0x08) ? DTC_STORED : DTC_PENDING;
        addCodeUnique(raw, kind, module, out, n);
    }
    return (uint8_t)(n - before);
}

/** Positive reply to KWP2000 18: `58 <count> (<hi> <lo> <status>)*` (Subaru BIU:
 *  `58 01 82 21 00` -> B0221), or headerless `58 (<hi> <lo> <status>)*`. */
static uint8_t parseKwpCodes(const uint8_t *r, size_t got, uint8_t module,
                             DtcEntry *out, uint8_t &n) {
    if (got < 2 || r[0] != 0x58) return 0;
    if (got == 2 && r[1] == 0) return 0;
    const uint8_t before = n;
    size_t first = 2, count = r[1];
    if ((size_t)count * 3 + 2 > got) {
        if ((got - 1) % 3 == 0) { first = 1; count = (got - 1) / 3; }
        else count = (got - 2) / 3;
    }
    for (size_t i = 0; i < count && n < CODES_MAX; i++) {
        const size_t off = first + 3 * i;
        if (off + 2 >= got) break;
        const uint16_t raw = (uint16_t)((uint16_t)r[off] << 8 | r[off + 1]);
        const uint8_t  st  = r[off + 2];
        if (!raw) continue;
        // ISO 14230-3 status bit 6 (0x40) = validated & stored; 0x00 / 0x20 = pending/temporary
        const uint8_t kind = (st == 0x00 || st == 0x20) ? DTC_PENDING : DTC_STORED;
        addCodeUnique(raw, kind, module, out, n);
    }
    return (uint8_t)(n - before);
}

/** Try reading codes from @p slot via UDS 19 02 FF. */
static IsoResult tryReadUds(EcuSlotState &slot, uint8_t *rsp, size_t rspCap,
                            DtcEntry *codes, uint8_t &n, char *why, size_t whyCap) {
    static const uint8_t REQ[3] = { 0x19, 0x02, 0xFF };
    size_t got = 0;
    const IsoResult r = askSlot(slot, false, REQ, sizeof REQ, rsp, rspCap, got, why, whyCap);
    if (r == ISO_OK && got >= 3 && rsp[0] == 0x59 && rsp[1] == 0x02) {
        slot.proto = DTC_PROTO_UDS;
        slot.state = LIST_ANSWERED;
        slot.count = parseUdsCodes(rsp, got, slot.module, codes, n);
        return ISO_OK;
    }
    return r;
}

/** Try reading codes from @p slot via KWP2000 18 00 FF 00 / 18 02 FF 00 / 18. */
static IsoResult tryReadKwp(EcuSlotState &slot, uint8_t *rsp, size_t rspCap,
                            DtcEntry *codes, uint8_t &n, char *why, size_t whyCap) {
    static const uint8_t REQ0[4] = { 0x18, 0x00, 0xFF, 0x00 };
    static const uint8_t REQ1[4] = { 0x18, 0x02, 0xFF, 0x00 };
    static const uint8_t REQ2[1] = { 0x18 };
    const uint8_t *reqs[3] = { REQ0, REQ1, REQ2 };
    const size_t   lens[3] = { 4, 4, 1 };

    const uint8_t startFmt = slot.proto == DTC_PROTO_KWP ? slot.kwpFmt : 0;
    IsoResult lastR = ISO_NO_REPLY;
    for (uint8_t attempt = 0; attempt < 3; attempt++) {
        const uint8_t fmt = (uint8_t)((startFmt + attempt) % 3);
        size_t got = 0;
        const IsoResult r = askSlot(slot, false, reqs[fmt], lens[fmt], rsp, rspCap, got, why, whyCap);
        lastR = r;
        if (r == ISO_BUSY || r == ISO_NO_REPLY) return r;
        if (r == ISO_OK && got >= 2 && rsp[0] == 0x58) {
            slot.proto  = DTC_PROTO_KWP;
            slot.kwpFmt = fmt;
            slot.state  = LIST_ANSWERED;
            slot.count  = parseKwpCodes(rsp, got, slot.module, codes, n);
            return ISO_OK;
        }
        // NRC 0x11 = service 0x18 not supported at all; NRC 0x12/0x13 = try shorter/other sub-function.
        if (r == ISO_NRC && got >= 3 && rsp[2] == 0x11) return ISO_NRC;
        if (slot.proto == DTC_PROTO_KWP) break;
    }
    return lastR;
}

static void ascii(const uint8_t *p, size_t n, char *out, size_t cap) {
    size_t w = 0;
    for (size_t i = 0; i < n && w + 1 < cap; i++)
        if (p[i] > 0x20 && p[i] < 0x7F) out[w++] = (char)p[i];
    out[w] = '\0';
}

/* ──────────────────────────────── a read ───────────────────────────────── */

static void readIdentity(CodesRuntime &rt) {
    size_t got = 0;
    char why[40];
    const uint8_t vin[2] = { 0x09, 0x02 }, cal[2] = { 0x09, 0x04 }, cvn[2] = { 0x09, 0x06 };
    char v[18] = "", c[2][17] = { "", "" }, h[2][9] = { "", "" };
    bool gotV = false, gotC = false, gotH = false;
    int  settled = 0;
    IsoResult r;

    r = askSlot(rt.slots[0], false, vin, 2, rt.rsp, sizeof rt.rsp, got, why, sizeof why);
    settled += r == ISO_OK || r == ISO_NRC;
    if (r == ISO_OK && got >= 20 && rt.rsp[0] == 0x49 && rt.rsp[1] == 0x02) {
        ascii(&rt.rsp[got - 17], 17, v, sizeof v);
        gotV = true;
    }
    r = askSlot(rt.slots[0], false, cal, 2, rt.rsp, sizeof rt.rsp, got, why, sizeof why);
    settled += r == ISO_OK || r == ISO_NRC;
    if (r == ISO_OK && got >= 19 && rt.rsp[0] == 0x49 && rt.rsp[1] == 0x04) {
        for (size_t i = 0; i < 2 && 3 + 16 * (i + 1) <= got; i++) ascii(&rt.rsp[3 + 16 * i], 16, c[i], 17);
        gotC = true;
    }
    r = askSlot(rt.slots[0], false, cvn, 2, rt.rsp, sizeof rt.rsp, got, why, sizeof why);
    settled += r == ISO_OK || r == ISO_NRC;
    if (r == ISO_OK && got >= 7 && rt.rsp[0] == 0x49 && rt.rsp[1] == 0x06) {
        for (size_t i = 0; i < 2 && 3 + 4 * (i + 1) <= got; i++)
            snprintf(h[i], 9, "%02X%02X%02X%02X",
                     rt.rsp[3 + 4 * i], rt.rsp[4 + 4 * i], rt.rsp[5 + 4 * i], rt.rsp[6 + 4 * i]);
        gotH = true;
    }
    if (settled == 3 || ++s_identTries >= IDENT_TRIES) s_identDone = true;
    if (!gotV && !gotC && !gotH) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (gotV) strlcpy(s_st.vin, v, sizeof s_st.vin);
    for (int i = 0; i < 2; i++) {
        if (gotC) strlcpy(s_st.calId[i], c[i], sizeof s_st.calId[i]);
        if (gotH) strlcpy(s_st.cvn[i], h[i], sizeof s_st.cvn[i]);
    }
    xSemaphoreGive(s_mx);
    log_i("OBD-II: VIN %s, calibration %s %s, CVN %s", v[0] ? v : "-", c[0][0] ? c[0] : "-", c[1], h[0]);
    Cfg.lock();
    if ((v[0] && strcmp(Cfg.vin, v)) || (c[0][0] && strcmp(Cfg.ecuCalId, c[0]))) {
        if (v[0])    strlcpy(Cfg.vin, v, sizeof Cfg.vin);
        if (c[0][0]) strlcpy(Cfg.ecuCalId, c[0], sizeof Cfg.ecuCalId);
        Cfg.requestSave();
    }
    Cfg.unlock();
}

enum ReadResult : uint8_t {
    READ_NOTHING_SENT,
    READ_DONE,
    READ_SOME_BUSY,
};

static uint8_t countForModule(const DtcEntry *codes, uint8_t n, uint8_t mod) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < n; i++) {
        if (codes[i].module != mod) continue;
        bool dup = false;
        for (uint8_t k = 0; k < i; k++)
            dup |= codes[k].module == mod && codes[k].raw == codes[i].raw;
        if (!dup) c++;
    }
    return c;
}

static ReadResult readCodes(CodesRuntime &rt, bool byUser, bool scanAll) {
    if (scanAll) syncDiscoveredEcus(rt);

    DtcEntry *codes = rt.scratch;
    uint8_t   n = 0, list[2][3] = {};
    size_t    got = 0;
    char      why[40] = "";
    bool      sent = false, tcmFunc = s_st.tcmFunctional, someBusy = false;

    uint8_t heard[32];
    if (scanAll) heard7xx(heard);

    // 1. Engine (0x7E0) and Transmission / Lineartronic CVT (0x7E1) - or
    // their 29-bit addresses, on a car found to answer OBD-II that way.
    if (obdIds29())
        for (uint8_t m = 0; m < 2; m++) {
            rt.slots[m].tx = obdRequestId(m);
            rt.slots[m].rx = obdResponseId(m);
        }
    for (uint8_t m = 0; m < 2; m++) {
        EcuSlotState &slot = rt.slots[m];
        if (m == DTC_TRANSMISSION && !byUser && slot.silent >= SILENT_READS) {
            if (++slot.skipped < ASK_EVERY) {
                list[m][0] = list[m][1] = list[m][2] = LIST_NO_REPLY;
                slot.state = LIST_NO_REPLY;
                continue;
            }
            slot.skipped = 0;
        }

        // If TCM already proved it speaks UDS or KWP rather than OBD-II, ask that directly.
        if (m == DTC_TRANSMISSION && (slot.proto == DTC_PROTO_UDS || slot.proto == DTC_PROTO_KWP)) {
            const IsoResult r = slot.proto == DTC_PROTO_UDS
                ? tryReadUds(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why)
                : tryReadKwp(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
            if (r == ISO_BUSY) { someBusy = true; list[m][0] = LIST_NOT_ASKED; continue; }
            sent = true;
            if (r == ISO_OK) {
                list[m][0] = LIST_ANSWERED;
                list[m][1] = list[m][2] = LIST_REFUSED;
                slot.silent = slot.skipped = slot.missed = 0;
            } else {
                list[m][0] = list[m][1] = list[m][2] = (r == ISO_NRC ? LIST_REFUSED : LIST_NO_REPLY);
                slot.state = list[m][0];
            }
            continue;
        }

        for (uint8_t k = 0; k < 3; k++) {
            const uint8_t req[1] = { SERVICE[k] };
            IsoResult r = askSlot(slot, m == DTC_TRANSMISSION && s_st.tcmFunctional,
                                  req, 1, rt.rsp, sizeof rt.rsp, got, why, sizeof why);
            if (r == ISO_NO_REPLY && m == DTC_TRANSMISSION && k == DTC_STORED && !tcmFunc) {
                s_st.tcmFunctional = true;
                r = askSlot(slot, true, req, 1, rt.rsp, sizeof rt.rsp, got, why, sizeof why);
                if (r == ISO_OK) { tcmFunc = true; log_i("codes: the transmission answers only on 0x7DF"); }
                else s_st.tcmFunctional = false;
            }
            if (r == ISO_BUSY) { list[m][k] = LIST_NOT_ASKED; someBusy = true; continue; }
            sent = true;
            if (r == ISO_OK && rt.rsp[0] == SERVICE[k] + 0x40) {
                list[m][k] = LIST_ANSWERED;
                slot.proto = DTC_PROTO_OBD;
                parseObdCodes(rt.rsp, got, k, slot.module, codes, n);
            } else if (r == ISO_NRC) {
                // JDM / CVT TCM alive on 0x7E1 but refusing OBD-II 03: try UDS 19 02 FF then KWP 18!
                if (m == DTC_TRANSMISSION && k == DTC_STORED) {
                    IsoResult ru = tryReadUds(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
                    if (ru != ISO_OK && ru != ISO_BUSY)
                        ru = tryReadKwp(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
                    if (ru == ISO_OK) {
                        list[m][0] = LIST_ANSWERED;
                        list[m][1] = list[m][2] = LIST_REFUSED;
                        break;
                    }
                }
                list[m][k] = LIST_REFUSED;
            } else {
                list[m][k] = LIST_NO_REPLY;
                if (k == DTC_STORED) { list[m][1] = list[m][2] = LIST_NO_REPLY; break; }
            }
        }

        const bool anyAns = list[m][0] == LIST_ANSWERED || list[m][1] == LIST_ANSWERED || list[m][2] == LIST_ANSWERED;
        const bool anyRef = list[m][0] == LIST_REFUSED  || list[m][1] == LIST_REFUSED  || list[m][2] == LIST_REFUSED;
        slot.state = anyAns ? LIST_ANSWERED : anyRef ? LIST_REFUSED : list[m][0];
    }

    // Track TCM silence backoff
    {
        EcuSlotState &tcm = rt.slots[DTC_TRANSMISSION];
        const uint8_t *t = list[DTC_TRANSMISSION];
        const bool spoke = t[0] == LIST_ANSWERED || t[0] == LIST_REFUSED ||
                           t[1] == LIST_ANSWERED || t[1] == LIST_REFUSED ||
                           t[2] == LIST_ANSWERED || t[2] == LIST_REFUSED;
        if (spoke) tcm.silent = tcm.skipped = 0;
        else if (t[0] == LIST_NO_REPLY && tcm.silent < 255 &&
                 (byUser || tcm.silent < SILENT_READS || tcm.skipped == 0)) tcm.silent++;
        if (tcm.silent == SILENT_READS && !spoke && t[0] == LIST_NO_REPLY && tcm.skipped == 0)
            log_i("codes: the transmission computer has not answered %u reads - asked at every %uth from now",
                  (unsigned)SILENT_READS, (unsigned)ASK_EVERY);
    }

    // 2. Body & chassis ECUs (BIU, ABS/VDC, EPS, SRS, Meter, A/C + extra discovered ECUs)
    uint8_t extraAnswered = 0;
    if (scanAll) {
        for (uint8_t s = 2; s < rt.nSlots; s++) {
            EcuSlotState &slot = rt.slots[s];
            // The built-in body and chassis addresses are the BM Legacy's: its
            // fork asks them; on another car they may be anything. The
            // computers the scan found (after them) are asked on every car.
            if (s < BASE_ECU_N && !vehicle().bmBodyComputers) {
                slot.state = LIST_NOT_ASKED;
                continue;
            }
            // Never transmit on an 11-bit ID that another module broadcasts on.
            if (slot.tx <= 0x7FF && (heard[(slot.tx - 0x700) >> 3] & (1u << (slot.tx & 7)))) {
                slot.state = LIST_NO_REPLY;
                continue;
            }
            if (!byUser && slot.silent >= SILENT_READS) {
                if (++slot.skipped < ASK_EVERY) continue;
                slot.skipped = 0;
            }

            IsoResult r = ISO_NO_REPLY;
            if (slot.proto == DTC_PROTO_UDS) {
                r = tryReadUds(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
            } else if (slot.proto == DTC_PROTO_KWP) {
                r = tryReadKwp(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
            } else if (slot.preferKwp) {
                r = tryReadKwp(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
                if (r == ISO_NRC)
                    r = tryReadUds(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
            } else {
                r = tryReadUds(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
                if (r == ISO_NRC)
                    r = tryReadKwp(slot, rt.rsp, sizeof rt.rsp, codes, n, why, sizeof why);
            }

            if (r == ISO_BUSY) { slot.state = LIST_NOT_ASKED; someBusy = true; continue; }
            sent = true;
            if (r == ISO_OK) {
                slot.silent = slot.skipped = slot.missed = 0;
                extraAnswered++;
            } else if (r == ISO_NRC) {
                slot.state = LIST_REFUSED;
                slot.count = 0;
                slot.silent = slot.skipped = slot.missed = 0;
            } else {
                slot.state = LIST_NO_REPLY;
                if (slot.missed < 255) slot.missed++;
                if (slot.silent < 255 && (byUser || slot.silent < SILENT_READS || slot.skipped == 0))
                    slot.silent++;
            }
        }
    }

    if (!sent) return READ_NOTHING_SENT;

    bool answered = extraAnswered > 0;
    for (uint8_t m = 0; m < 2; m++)
        for (uint8_t k = 0; k < 3; k++) {
            const uint8_t l = list[m][k];
            answered  |= l == LIST_ANSWERED;
            someBusy  |= l == LIST_NOT_ASKED;
            if (l == LIST_ANSWERED || l == LIST_REFUSED) s_missed[m][k] = 0;
            else if (s_missed[m][k] < 255) s_missed[m][k]++;
        }

    // Preserve codes across transient missed replies (and preserve previously scanned
    // body/chassis codes during an ECM+TCM-only background poll).
    bool kept = false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (uint8_t i = 0; i < s_st.n && n < CODES_MAX; i++) {
        const DtcEntry &e = s_st.codes[i];
        if (e.module < 2 && e.kind < 3) {
            if (rt.slots[e.module].proto == DTC_PROTO_OBD || rt.slots[e.module].proto == DTC_PROTO_NONE) {
                if (s_missed[e.module][e.kind] && s_missed[e.module][e.kind] <= KEEP_READS) {
                    addCodeUnique(e.raw, e.kind, e.module, codes, n);
                    kept = true;
                }
            }
        } else if (!scanAll) {
            addCodeUnique(e.raw, e.kind, e.module, codes, n);
        } else {
            for (uint8_t s = 2; s < rt.nSlots; s++) {
                if (rt.slots[s].module == e.module && rt.slots[s].missed > 0 && rt.slots[s].missed <= KEEP_READS) {
                    addCodeUnique(e.raw, e.kind, e.module, codes, n);
                    kept = true;
                    break;
                }
            }
        }
    }
    xSemaphoreGive(s_mx);

    // Refresh per-slot code counts
    for (uint8_t s = 0; s < rt.nSlots; s++)
        rt.slots[s].count = countForModule(codes, n, rt.slots[s].module);

    uint8_t totalAnsEcus = 0;
    const uint8_t countLim = (scanAll || s_st.allScanned) ? rt.nSlots : 2;
    for (uint8_t s = 0; s < countLim; s++)
        if (rt.slots[s].state == LIST_ANSWERED) totalAnsEcus++;

    char note[128];
    if (!answered) {
        snprintf(note, sizeof note, "%s (%s)",
                 scanAll ? "No computer answered" : "Neither computer answered",
                 why[0] ? why : "no reply");
    } else if (!n) {
        if (scanAll) snprintf(note, sizeof note, "No codes across %u answering computer%s",
                              (unsigned)totalAnsEcus, totalAnsEcus == 1 ? "" : "s");
        else         snprintf(note, sizeof note, "No codes");
    } else {
        if (scanAll) snprintf(note, sizeof note, "%u code%s across %u answering computer%s%s",
                              (unsigned)n, n == 1 ? "" : "s", (unsigned)totalAnsEcus,
                              totalAnsEcus == 1 ? "" : "s",
                              kept ? " (an unanswered list kept from last read)" : "");
        else         snprintf(note, sizeof note, "%u code%s%s", (unsigned)n, n == 1 ? "" : "s",
                              kept ? " (an unanswered list kept from the last read)" : "");
    }
    if (!scanAll && answered && !kept && rt.slots[DTC_TRANSMISSION].silent >= SILENT_READS)
        strlcat(note, " - the transmission computer does not answer", sizeof note);

    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (answered) {
        memcpy(s_st.codes, codes, sizeof(s_st.codes));
        s_st.n = n;
        s_st.haveRead = true;
        if (scanAll) s_st.allScanned = true;
        s_readAtMs = millis();
        s_st.reads++;
    }
    memcpy(s_st.list, list, sizeof list);
    syncViewsLocked(rt, scanAll || s_st.allScanned || Cfg.dtcAllEcus);
    strlcpy(s_st.note, note, sizeof s_st.note);
    xSemaphoreGive(s_mx);

    if (answered) {
        char line[192] = "";
        size_t w = 0;
        for (uint8_t i = 0; i < n && w < sizeof line - 20; i++) {
            char c[6];
            dtcCode(codes[i].raw, c);
            w += snprintf(line + w, sizeof line - w, " %s(%s:%c)", c,
                          dtcModuleName(codes[i].module), "SPX"[codes[i].kind & 3]);
        }
        log_i("codes: %s%s", note, line);
    } else {
        log_w("codes: %s", note);
    }
    return someBusy ? READ_SOME_BUSY : READ_DONE;
}

/* ──────────────────────────────── clearing ──────────────────────────────── */

static bool engineIsOff() {
    float v = 0; uint32_t age = 0; uint8_t src = 0;
    return !(metricLookup(METRIC_ID_RPM, v, age, src) && age < 3000 && v > 50.0f);
}

static const char *clearOneSlot(EcuSlotState &slot, uint8_t slotIdx, uint8_t *rsp, size_t rspCap,
                                char *why, size_t whyCap) {
    size_t got = 0;
    const bool useFunc = (slotIdx == DTC_TRANSMISSION && s_st.tcmFunctional);

    // 1. OBD-II Service 04 (default for ECM & TCM unless UDS/KWP was used)
    if (slotIdx < 2 && slot.proto != DTC_PROTO_UDS && slot.proto != DTC_PROTO_KWP) {
        const uint8_t req[1] = { 0x04 };
        const IsoResult r = askSlot(slot, useFunc, req, 1, rsp, rspCap, got, why, whyCap);
        if (r == ISO_OK && got >= 1 && rsp[0] == 0x44) return "cleared";
        if (r == ISO_NRC && got >= 3 && rsp[2] == 0x22) return "refused - switch the engine off, ignition on";
        if (r == ISO_NRC) return "refused";
        return r == ISO_BUSY ? why : "no reply";
    }

    // 2. UDS ClearDiagnosticInformation (14 FF FF FF -> 54)
    if (slot.proto == DTC_PROTO_UDS || (!slot.preferKwp && slot.proto == DTC_PROTO_NONE)) {
        static const uint8_t UDS_CLR[4] = { 0x14, 0xFF, 0xFF, 0xFF };
        IsoResult r = askSlot(slot, false, UDS_CLR, 4, rsp, rspCap, got, why, whyCap);
        if (r == ISO_NRC && got >= 3 && (rsp[2] == 0x7F || rsp[2] == 0x80) && engineIsOff()) {
            const uint8_t sess[2] = { 0x10, 0x03 };
            if (askSlot(slot, false, sess, 2, rsp, rspCap, got, why, whyCap) == ISO_OK)
                r = askSlot(slot, false, UDS_CLR, 4, rsp, rspCap, got, why, whyCap);
        }
        if (r == ISO_OK && got >= 1 && rsp[0] == 0x54) return "cleared";
        if (r == ISO_NRC && got >= 3 && rsp[2] == 0x22) return "refused - switch the engine off, ignition on";
        if (slot.proto == DTC_PROTO_UDS) return r == ISO_NRC ? "refused" : (r == ISO_BUSY ? why : "no reply");
    }

    // 3. KWP2000 ClearDiagnosticInformation (14 FF 00 -> Subaru BIU 14 40 00 -> 14 00 00 -> 54)
    static const uint8_t KWP_GRPS[3][3] = {
        { 0x14, 0xFF, 0x00 },
        { 0x14, 0x40, 0x00 },
        { 0x14, 0x00, 0x00 },
    };
    IsoResult lastR = ISO_NO_REPLY;
    uint8_t lastNrc = 0;
    for (int g = 0; g < 3; g++) {
        IsoResult r = askSlot(slot, false, KWP_GRPS[g], 3, rsp, rspCap, got, why, whyCap);
        if (r == ISO_NRC && got >= 3 && (rsp[2] == 0x7F || rsp[2] == 0x80) && engineIsOff()) {
            const uint8_t sess[2] = { 0x10, 0xC0 };
            if (askSlot(slot, false, sess, 2, rsp, rspCap, got, why, whyCap) == ISO_OK)
                r = askSlot(slot, false, KWP_GRPS[g], 3, rsp, rspCap, got, why, whyCap);
        }
        lastR = r;
        if (r == ISO_OK && got >= 1 && rsp[0] == 0x54) return "cleared";
        if (r == ISO_NRC && got >= 3) {
            lastNrc = rsp[2];
            if (lastNrc == 0x22) return "refused - switch the engine off, ignition on";
            if (lastNrc == 0x11) break;
        }
        if (r == ISO_NO_REPLY || r == ISO_BUSY) break;
    }
    if (lastR == ISO_NRC) return "refused";
    return lastR == ISO_BUSY ? why : "no reply";
}

static void clearCodes(CodesRuntime &rt, int targetSlot) {
    char why[40] = "", note[160] = "";
    size_t w = snprintf(note, sizeof note, "Clear:");
    uint8_t clearedModsMask = 0;
    int attempted = 0;

    for (uint8_t s = 0; s < rt.nSlots; s++) {
        if (targetSlot >= 0) {
            if ((int)s != targetSlot) continue;
        } else {
            // Wildcard Clear All always clears ECM (0) & TCM (1), plus any other
            // non-SRS computer that answered (SRS requires explicit module clear).
            if (s >= 2) {
                if (rt.slots[s].module == DTC_SRS) continue;
                if (rt.slots[s].state != LIST_ANSWERED && rt.slots[s].count == 0) continue;
            }
        }
        const char *what = clearOneSlot(rt.slots[s], s, rt.rsp, sizeof rt.rsp, why, sizeof why);
        if (strcmp(what, "cleared") == 0) {
            rt.slots[s].count = 0;
            if (rt.slots[s].module < 8) clearedModsMask |= (uint8_t)(1u << rt.slots[s].module);
        }
        w += snprintf(note + w, w < sizeof note ? sizeof note - w : 0, "%s %s %s",
                      attempted ? ";" : "", dtcModuleName(rt.slots[s].module), what);
        if (w >= sizeof note) w = sizeof note - 1;
        attempted++;
    }
    if (!attempted) snprintf(note, sizeof note, "Clear: no target computer");

    log_i("codes: %s", note);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (clearedModsMask) {
        uint8_t keepN = 0;
        for (uint8_t i = 0; i < s_st.n; i++) {
            const uint8_t mod = s_st.codes[i].module;
            if (mod < 8 && (clearedModsMask & (1u << mod))) continue;
            if (targetSlot >= 0 && mod == rt.slots[targetSlot].module) continue;
            s_st.codes[keepN++] = s_st.codes[i];
        }
        s_st.n = keepN;
    }
    syncViewsLocked(rt, s_st.allScanned || Cfg.dtcAllEcus || targetSlot >= 2);
    strlcpy(s_st.clearNote, note, sizeof s_st.clearNote);
    s_st.clears++;
    xSemaphoreGive(s_mx);

    if (targetSlot >= 2 || s_st.allScanned) s_forceAllNext = true;
}

/* ──────────────────────────────── the task ─────────────────────────────── */

static void publish() {
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const bool have = s_st.haveRead;
    const uint8_t n = s_st.n;
    DtcEntry c[CODES_MAX];
    memcpy(c, s_st.codes, sizeof c);
    xSemaphoreGive(s_mx);
    if (!have) return;
    DtcEntry out[CODES_MAX];
    uint8_t total = 0;
    for (uint8_t kind = 0; kind < 3; kind++)
        for (uint8_t i = 0; i < n; i++) {
            if (c[i].kind != kind) continue;
            bool seen = false;
            for (uint8_t k = 0; k < total; k++)
                seen |= out[k].raw == c[i].raw && out[k].module == c[i].module;
            if (!seen) out[total++] = c[i];
        }
    // A code this drive has not seen before: the black box keeps it. (The
    // codes of the first read were there before - not new.)
    static uint32_t seen[CODES_MAX];
    static uint8_t  nSeen = 0;
    static bool     first = true;
    bool fresh = false;
    for (uint8_t i = 0; i < total; i++) {
        const uint32_t key = (uint32_t)out[i].raw | (uint32_t)out[i].module << 16;
        bool known = false;
        for (uint8_t k = 0; k < nSeen; k++) known |= seen[k] == key;
        if (known) continue;
        if (nSeen < CODES_MAX) seen[nSeen++] = key;
        fresh = true;
    }
    if (fresh && !first) rawRecTrigger(BBW_CODE);
    first = false;
    publishMetric(METRIC_ID_DTC_TOTAL, (float)total, SRC_DERIVED);
    for (uint8_t i = 0; i < total && i < DTC_SLOTS; i++)
        publishMetric(METRIC_ID_DTC_1 + i, dtcPack(out[i].raw, out[i].kind, out[i].module), SRC_DERIVED);
}

/** Stored codes read through the OBD chip (ObdChip.cpp, a car without CAN):
 *  the engine's, published as a CAN read's are. */
void codesFromChip(const uint16_t *raw, uint8_t n) {
    const uint8_t total = n < DTC_SLOTS ? n : (uint8_t)DTC_SLOTS;
    publishMetric(METRIC_ID_DTC_TOTAL, (float)n, SRC_DERIVED);
    for (uint8_t i = 0; i < total; i++)
        publishMetric(METRIC_ID_DTC_1 + i, dtcPack(raw[i], DTC_STORED, DTC_ENGINE), SRC_DERIVED);
    if (n) {
        char c[6];
        dtcCode(raw[0], c);
        log_i("OBD chip: %u stored code(s), first %s", (unsigned)n, c);
    }
}

static void codesTask(void *) {
    masterWatchStack("codes");
    CodesRuntime *rt = ensureRuntime();
    bool     wasAlive = false;
    uint32_t nextRead = 0, lastPub = 0;
    float    lastMil = -1, lastCount = -1;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        compStep();
        biuStep();
        const uint32_t now = millis();
        if (!diagBusAlive()) { wasAlive = false; continue; }
        if (!wasAlive) {
            wasAlive = true;
            nextRead = now + FIRST_READ_MS;
            if (rt) {
                for (uint8_t s = 0; s < rt->nSlots; s++)
                    rt->slots[s].silent = rt->slots[s].skipped = 0;
            }
        }
        float v; uint32_t age; uint8_t src;
        if (metricLookup(METRIC_ID_MIL, v, age, src) && age < 5000) {
            if (lastMil >= 0 && v != lastMil) nextRead = now + 1000;
            if (lastMil == 0 && v >= 1) rawRecTrigger(BBW_MIL);   // came on: the black box keeps it
            lastMil = v;
        }
        if (metricLookup(METRIC_ID_DTC_COUNT, v, age, src) && age < 5000) {
            if (lastCount >= 0 && v != lastCount) nextRead = now + 1000;
            lastCount = v;
        }

        const bool due = Cfg.dtcPollS && nextRead && (int32_t)(now - nextRead) >= 0;
        if (rt && (s_clearWanted || s_readWanted || due)) {
            xSemaphoreTake(s_mx, portMAX_DELAY);
            s_st.busy = true;
            xSemaphoreGive(s_mx);
            if (s_clearWanted) {
                const int slot = s_clearSlot;
                s_clearWanted = false;
                s_clearSlot = -1;
                clearCodes(*rt, slot);
                nextRead = millis() + 1500;
            } else {
                const bool byUser  = s_readWanted;
                const bool scanAll = s_readAllWanted || s_forceAllNext || Cfg.dtcAllEcus;
                s_readWanted = false;
                s_readAllWanted = false;
                s_forceAllNext = false;
                const ReadResult r = readCodes(*rt, byUser, scanAll);
                if (r != READ_NOTHING_SENT && !s_identDone) readIdentity(*rt);
                const uint32_t every = (Cfg.dtcPollS ? Cfg.dtcPollS : 60) * 1000UL;
                nextRead = millis() + (r == READ_DONE ? every : RETRY_MS);
            }
            xSemaphoreTake(s_mx, portMAX_DELAY);
            s_st.busy = false;
            xSemaphoreGive(s_mx);
        }
        if (now - lastPub >= PUBLISH_MS) { lastPub = now; publish(); }
    }
}

/* ──────────────────────────────── the API ──────────────────────────────── */

void codesBegin() {
    if (!s_mx) s_mx = xSemaphoreCreateMutex();
    ensureRuntime();
    xTaskCreatePinnedToCore(codesTask, "codes", 6144, nullptr, 3, nullptr, 1);
}

void codesRequestRead(bool allEcus) {
    if (allEcus) s_readAllWanted = true;
    s_readWanted = true;
}

bool codesRequestClearModule(int slot, char *why, size_t cap) {
    float v; uint32_t age; uint8_t src;
    if (!diagBusAlive()) { snprintf(why, cap, "the car is off - switch the ignition on"); return false; }
    if (Cfg.diagMode == DIAG_MODE_SILENT) { snprintf(why, cap, "requests are off (listen only)"); return false; }
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 2.0f) {
        snprintf(why, cap, "stop the car first");
        return false;
    }
    if (slot >= (int)CODES_ECU_MAX || (s_rt && slot >= (int)s_rt->nSlots)) {
        snprintf(why, cap, "no such computer");
        return false;
    }
    s_clearSlot = slot;
    s_clearWanted = true;
    return true;
}

bool codesRequestClear(char *why, size_t cap) {
    return codesRequestClearModule(-1, why, cap);
}

void codesGetStatus(CodesStatus &out) {
    if (!s_mx) { out = {}; return; }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    out = s_st;
    out.readAgeMs = s_st.haveRead ? millis() - s_readAtMs : 0;
    xSemaphoreGive(s_mx);
}

void codesName(uint16_t raw, char out[6]) { dtcCode(raw, out); }
const char *codesText(uint16_t raw)       { return dtcText(raw); }
