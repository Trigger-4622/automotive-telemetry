/**
 * @file Learner.cpp
 * @brief Automatic discovery of broadcast CAN signals — see Learner.h.
 *
 * ## Breadth
 *
 * Every value OBD-II or SSM2 returns is a reference, not a fixed list: RPM
 * and speed, but also MAF, timing, every temperature, fuel rate, torque,
 * pedal and throttle channels, the ECU's switch inputs, the check-engine
 * lamp. Whatever the car also happens to broadcast gets found. Up to
 * NA_INT values and NB_INT switches are worked on at once (NA_PS / NB_PS,
 * every value the pollers offer, with the tables in PSRAM); a slot is
 * recycled as soon as its value is learned or goes quiet - or, when another
 * value is moving and waiting for one, once its own value has sat still for
 * half a minute. Every value arrives continuously, so without that the first
 * twenty to turn up (barometric pressure, fuel level…) would hold the slots
 * for good and nothing that only moves later would ever be looked for.
 *
 * ## Memory
 *
 * The candidate tables are sized at boot from the heap that is actually
 * free, keeping a reserve for Wi-Fi and the portal. Candidates that have had
 * a fair chance and follow nothing are evicted for good. With the table full,
 * fields that only start moving later (speed's high byte once the car passes
 * 14.4 km/h) take turns with candidates that have been judged against every
 * value that moved and match none (swapIn), and discovery starts one census
 * row further on each pass, so no frame is always last in line.
 *
 * ## Event-driven frames
 *
 * Many body frames are only sent when something changes. The last value of
 * every frame is held, so such a frame is compared with every reference
 * sample, not only the ones that happen to land right after it was sent.
 */
#include "Learner.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <esp_timer.h>
#include <math.h>

#include <atomic>

#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Computers.h"
#include "Mem.h"

namespace {

constexpr size_t NA_INT      = 20;    /**< Values learned at once, tables in the internal heap. */
constexpr size_t NB_INT      = 12;    /**< Switches learned at once, likewise.                   */
/** With the tables in PSRAM: every value the pollers offer at once - this
 *  car's OBD-II and SSM2 lists come to about a hundred values and thirty
 *  switches; the rest of MAX_WATCH waits for a slot as before. */
constexpr size_t NA_PS       = 128;
constexpr size_t NB_PS       = 48;
constexpr size_t MAX_EX      = MasterConfig::MAX_LEARN_EXCL;  /**< Rejected (field, value) pairs, saved. */
constexpr size_t MAX_DEAD    = 512;   /**< Evicted candidates remembered.  */
constexpr size_t MAX_LEARNED = MAX_RT_SIGNALS;  /**< Metrics on the bus.   */
constexpr size_t MAX_WATCH   = 160;   /**< Values waiting for a slot.      */
constexpr uint32_t STILL_MS  = 30000; /**< Unmoving this long: slot freed. */
constexpr size_t HEAP_RESERVE = 95 * 1024;   /**< Left for Wi-Fi + portal. */
constexpr size_t PS_LEAVE    = 1024 * 1024;  /**< PSRAM left to the rest.   */
constexpr size_t MAX_C       = 400;   /**< Fields at most, wherever they live. */
constexpr size_t MAX_B       = 400;   /**< Bits at most.                    */
constexpr size_t SWAP_MAX    = 8;     /**< Waiting fields swapped in per pass. */
constexpr uint32_t SWAP_MIN_MS = 20000; /**< In the table this long first.  */
constexpr float  SWAP_MIN_N  = 150;   /**< ...and judged on this many samples. */

/* ─────────────────────────── what to require ─────────────────────────────
 *
 * "need" is how far a value must swing - up AND down, twice - before a fit
 * against it means anything; a field only correlates by coincidence over a
 * small or one-way range. Known quantities get a sensible figure; anything
 * else needs 10 % of its own magnitude.
 */
struct NeedDef { uint16_t metric; float need; };
const NeedDef NEEDS[] = {
    { METRIC_ID_RPM, 500 },          { METRIC_ID_SPEED, 20 },
    { METRIC_ID_THROTTLE, 15 },      { METRIC_ID_ACCEL_PEDAL_D, 15 },
    { METRIC_ID_ACCEL_PEDAL_E, 15 }, { METRIC_ID_ACCEL_PEDAL_F, 15 },
    { METRIC_ID_REL_PEDAL, 15 },     { METRIC_ID_REL_THROTTLE, 15 },
    { METRIC_ID_ABS_THROTTLE_B, 15 },{ METRIC_ID_ABS_THROTTLE_C, 15 },
    { METRIC_ID_CMD_THROTTLE, 15 },  { METRIC_ID_SSM_ACCEL_ANGLE, 15 },
    { METRIC_ID_ENGINE_LOAD, 15 },   { METRIC_ID_ABS_LOAD, 15 },
    { METRIC_ID_MAP, 15 },           { METRIC_ID_MAF, 10 },
    { METRIC_ID_TIMING_ADV, 6 },     { METRIC_ID_COOLANT_TEMP, 5 },
    { METRIC_ID_IAT, 4 },            { METRIC_ID_OIL_TEMP, 5 },
    { METRIC_ID_AMBIENT_TEMP, 3 },   { METRIC_ID_SSM_FUEL_TEMP, 3 },
    { METRIC_ID_FUEL_LEVEL, 3 },     { METRIC_ID_BATT_VOLTAGE, 0.6f },
    { METRIC_ID_GEAR, 1.5f },        { METRIC_ID_TORQUE_DEMAND, 15 },
    { METRIC_ID_TORQUE_ACTUAL, 15 }, { METRIC_ID_FUEL_RATE, 2 },
    { METRIC_ID_SSM_BRAKE_BOOST, 20 },{ METRIC_ID_BARO, 3 },
    { METRIC_ID_CAT_TEMP_B1S1, 60 }, { METRIC_ID_CAT_TEMP_B2S1, 60 },
};

float needFor(uint16_t m, float ymin, float ymax) {
    for (const auto &n : NEEDS) if (n.metric == m) return n.need;
    return max(1.0f, 0.1f * max(fabsf(ymin), fabsf(ymax)));
}

/** @return true for a quantity with a figure of its own above. */
bool needKnown(uint16_t m) {
    for (const auto &n : NEEDS) if (n.metric == m) return true;
    return false;
}

/** Values that make no sense to look for on the bus: counters that only
 *  climb, enumerations, our own housekeeping. */
bool learnable(uint16_t m) {
    if ((m & 0xFF00) == 0x1F00) return false;
    switch (m) {
        case METRIC_ID_RUN_TIME:   case METRIC_ID_DIST_MIL:    case METRIC_ID_WARMUPS:
        case METRIC_ID_DIST_CLEARED: case METRIC_ID_TIME_MIL:  case METRIC_ID_TIME_CLEARED:
        case METRIC_ID_FUEL_TYPE:  case METRIC_ID_DTC_COUNT:   case METRIC_ID_FUEL_SYS:
        case METRIC_ID_ODOMETER:   case METRIC_ID_SSM_ODOMETER: case METRIC_ID_TORQUE_REF:
        case METRIC_ID_NIGHT_SENSE: case METRIC_ID_SSM_ALT_MODE: case METRIC_ID_SSM_SI_DRIVE:
            return false;
        default: return true;
    }
}

bool isBitMetric(uint16_t m) { return (m & 0xFF00) == 0x2100 || m == METRIC_ID_MIL; }

/** Discrete/stepped quantities that legitimately take fewer than 12 raw values. */
bool isDiscreteMetric(uint16_t m) {
    switch (m) {
        case METRIC_ID_GEAR:
        case METRIC_ID_GEAR_LEVER:
        case METRIC_ID_SSM_ALT_MODE:
        case METRIC_ID_SSM_SI_DRIVE:
            return true;
        default:
            return (m & 0xFF00) == 0x2100 || (m & 0xFF00) == 0x1200;
    }
}

/** Bitmask of quantities that physically never read raw 0 while the engine
 *  spins > 1000 RPM AND the live ECU reference is still positive (prevents
 *  DFCO fuel-rate on 0x705 from being mislearned as MAF without cross-metric
 *  interference). */
uint8_t nonZeroHighRpmBit(uint16_t m) {
    switch (m) {
        case METRIC_ID_MAF:          return 1u << 0;
        case METRIC_ID_RPM:          return 1u << 1;
        case METRIC_ID_MAP:          return 1u << 2;
        case METRIC_ID_BATT_VOLTAGE: return 1u << 3;
        default:                     return 0;
    }
}

/* ─────────────────────────────── state ─────────────────────────────────── */

static constexpr uint8_t MIN_DISTINCT_RAW = 12;

/** @brief A field of a frame being tried, and its value when first seen
 *         (sums are centred on it for float precision). */
struct Cand {
    uint32_t id;
    uint8_t  start, len;
    bool     be;
    float    x0;
    uint8_t  ci;
    uint32_t bornMs;
    uint16_t seenRaw[MIN_DISTINCT_RAW]; /**< Distinct raw values observed (up to 12). */
    uint8_t  nSeenRaw;
    uint8_t  zeroHighRpmMask;           /**< Bits of nonZeroHighRpmBit() that saw raw 0 at >1000 RPM. */
};
struct BitCand { uint32_t id; uint8_t bit; uint8_t ci; };

/**
 * @brief Running regression of a value on a field, kept as means and
 *        co-moments (Welford) rather than raw sums.
 *
 * Raw sums lose the variance whenever the samples sit far from the point the
 * sums are centred on: a field first seen mid-ramp, then sampled 3800 counts
 * away, left float32 with 0.002 % of its sum to hold the whole variance - r2
 * came out at 1.0075, and a coarse field "fitted" better than the exact one
 * for ever. Means and co-moments are exact to float precision wherever the
 * samples sit. The weights halve as n grows, so old samples fade.
 *
 * @c levels has a bit per band of half the needed movement the value was
 * sampled in: a fit through two levels is always perfect, whatever the
 * field, so a match needs three.
 */
struct Acc     { float n, mx, my, m2x, m2y, cxy; uint32_t levels; };
/** @brief Bit counts: samples, agreements, reference on, bit on - enough for
 *         the phi coefficient - and the switch's flip count when this pair
 *         started, so a match must have seen the switch flip itself. */
struct BitAcc  { uint16_t n, agree, ones, xones, tog0; };

/** @brief One value being learned. metric 0 = free slot. */
struct Ref {
    uint16_t metric;
    uint32_t lastMs, samples;
    uint32_t allocMs, lastMoveMs;   /**< Slot given; value last moved.       */
    bool     init;
    float    y0, ymin, ymax, ext, prevY;
    int8_t   dir;
    uint8_t  swings;
    bool     lastBit;
    uint16_t toggles, ones;
    uint8_t  state;
    float    bestFit;
    int16_t  best;
    uint16_t bestN;
    float    quantum;               /**< Its smallest step seen (0 = none yet). */
    float    levelY;                /**< The level it last settled at...         */
    uint32_t levelSince;            /**< ...and since when (millis).             */
    uint32_t waitMs;                /**< Waiting for a preferred alias since (0 = not). */
};

/**
 * @brief A field that was tried for a value and rejected: its slope then, and
 *        how often. Once, and the same field may be proposed again with a
 *        different slope - the right field first fitted from too little
 *        ("Listen now" takes ten samples) deserves the second look. Twice,
 *        or put back to requests by the user, and it is not proposed again.
 */
struct Excl { uint32_t id; uint8_t start, len; bool be; uint16_t metric; float k; uint8_t strikes; };
struct Dead { uint32_t id; uint8_t start, len; bool be; };
/** An active or confirming signal's bit mask, preventing a second metric from
 *  claiming the same (can_id, start, len) field. */
struct Claim { uint32_t id; uint64_t mask; uint16_t metric; };
/** The learner looks at 11-bit identifiers and at the car's computers' read
 *  blocks (compPseudoId: rows of the frame table, extended IDs no bus here
 *  carries) - never at other extended frames. */
static inline bool learnable(uint32_t id, bool extd) { return !extd || compPseudoId(id, true); }
/** An identifier in 16 bits: an 11-bit one as it is, a computer's read block
 *  folded to 0x8000 | 15 bits (a collision can only make an evicted candidate
 *  look evicted for another field of a read block - never a wrong value). */
static inline uint16_t id16(uint32_t id) {
    return id <= 0x7FF ? (uint16_t)id : (uint16_t)(0x8000 | ((id ^ (id >> 15)) & 0x7FFF));
}
/** An evicted candidate, in four bytes: a field is at most 16 bits long. 512
 *  of them at eight bytes were 4 KB. */
struct Evicted {
    uint16_t id; uint8_t start, lenBe;
    bool is(uint32_t i, uint8_t s, uint8_t l, bool b) const {
        return id == id16(i) && start == s && lenBe == (uint8_t)(l | (b ? 0x80 : 0));
    }
};
struct Sample { uint16_t metric; float value; };
/** @brief A value without a slot: just enough to tell whether it moves. */
struct Watch { uint16_t metric; bool init, lastBit; float lo, hi; uint32_t seenMs, movedMs; };
/** @brief A portal request, run on the learner task. */
struct Cmd { uint8_t op; uint16_t metric; };
enum : uint8_t { CMD_ACCEPT = 1, CMD_UNLEARN = 2 };

QueueHandle_t s_q = nullptr, s_cmdQ = nullptr;
size_t   s_maxC = 0, s_maxB = 0;
bool     s_inPsram = false;   /**< The tables are in PSRAM (Mem.h).          */
Cand    *s_c = nullptr;  Acc    *s_acc  = nullptr;  size_t s_nc = 0;
BitCand *s_b = nullptr;  BitAcc *s_bacc = nullptr;  size_t s_nb = 0;
/** The values (s_ar) and switches (s_br) being worked on: s_slotsA and
 *  s_slotsB of them, NA_INT / NB_INT with the tables in the internal heap and
 *  NA_PS / NB_PS in PSRAM - taken with the tables, never given back. */
size_t   s_slotsA = 0, s_slotsB = 0;
Ref     *s_ar = nullptr, *s_br = nullptr;
Excl     s_ex[MAX_EX];       size_t s_nex = 0, s_exHead = 0;
bool     s_exDirty = false;  /**< Changed since last written to the settings. */
/** Learned rows switched off by hand (rebuilt from the table at every
 *  evaluation): their field is not proposed for their value again. */
constexpr size_t MAX_OFF = 16;
Dead     s_off[MAX_OFF]; uint16_t s_offMetric[MAX_OFF]; size_t s_noff = 0;
Claim    s_claims[MAX_RT_SIGNALS]; size_t s_nClaims = 0;
/** One bit per identifier (hashed) that has a claim: most fields' frames have
 *  none, and fieldClaimedByOther() answers those without scanning the claims
 *  (603 million instructions of the simulator's drive, 2026-12-04). */
uint64_t s_claimIds = 0;
inline uint64_t claimBit(uint32_t id) { return 1ULL << ((id * 0x9E3779B1u) >> 26); }
inline void claimAdd(uint32_t id, uint64_t mask, uint16_t metric) {
    if (s_nClaims >= MAX_RT_SIGNALS) return;
    s_claims[s_nClaims++] = { id, mask, metric };
    s_claimIds |= claimBit(id);
}
Evicted  s_dead[MAX_DEAD];   size_t s_ndead = 0, s_deadHead = 0;
Watch    s_watch[MAX_WATCH]; size_t s_nWatch = 0;
uint16_t s_learned[MAX_LEARNED]; volatile size_t s_nLearned = 0;
volatile bool s_resetReq = false;
bool s_fullLogged = false, s_tableFullLogged = false;
/** Fields that found the table full on this discovery pass (see swapIn()). */
struct Want { uint32_t id; uint8_t start, len; bool be; uint8_t ci; };
Want     s_want[SWAP_MAX]; size_t s_nWant = 0;
size_t   s_discStart = 0;     /**< Census row the next discovery pass starts at. */
uint32_t s_swapped = 0;       /**< Fields swapped in so far (the portal's log). */

/*
 * One-sample look-ahead.
 *
 * A requested value is always some tens of milliseconds older than the frame
 * beside it. For a value that moves smoothly the steadiness test takes care of
 * that, but a value that changes in a step - a gear, every switch - has one
 * sample at each change where the frame already shows the new state and the
 * reference still shows the old one, and nothing about the reference gives it
 * away. Those samples alone held the right field below the match threshold.
 *
 * So a sample is only counted once the NEXT reading shows the value did not
 * change around it; the one right before a change is dropped. That covers the
 * lag whenever the polling interval is longer than the reply takes, which it
 * is for both engines. Holding a sample means holding each field's value as
 * it was then. A switch drops the one right after a flip as well (settled):
 * there the frame can still show the old state, and whether a flip costs the
 * sample before or after it depends on how frame and reading line up.
 */
struct Pend { bool valid; bool yb; float yc; uint32_t band; bool settled; };
Pend    *s_apend = nullptr, *s_bpend = nullptr;   /**< One per slot, as s_ar / s_br. */
float   *s_px  = nullptr;   /**< [slot * s_maxC + cand]: field, NAN = frame missing. */
uint8_t *s_pbx = nullptr;   /**< [slot * s_bBytes + bit/8]: bit value held.       */
uint8_t *s_pbv = nullptr;   /**< ...and whether it was there to hold.             */
size_t   s_bBytes = 0;

inline bool getBit(const uint8_t *m, size_t i) { return (m[i >> 3] >> (i & 7)) & 1; }
inline void putBit(uint8_t *m, size_t i, bool v) {
    if (v) m[i >> 3] |= (uint8_t)(1 << (i & 7)); else m[i >> 3] &= (uint8_t)~(1 << (i & 7));
}

bool alreadyLearned(uint16_t m) {
    for (size_t i = 0; i < s_nLearned; i++) if (s_learned[i] == m) return true;
    return false;
}

int findSlot(Ref *arr, size_t n, uint16_t m) {
    for (size_t i = 0; i < n; i++) if (arr[i].metric == m) return (int)i;
    return -1;
}

/**
 * @brief Give a value a slot, recycling one that is learned, hopeless or
 *        quiet - or, for a value that is moving, one whose own value has
 *        not moved for STILL_MS. Its row of sums is cleared for the newcomer.
 */
int allocSlot(bool bit, uint16_t m, bool moving) {
    Ref *arr = bit ? s_br : s_ar;
    const size_t n = bit ? s_slotsB : s_slotsA;
    int victim = -1;
    uint32_t worst = 0;
    const uint32_t now = millis();
    for (size_t i = 0; i < n; i++) {
        if (!arr[i].metric) { victim = (int)i; break; }
        const Ref &r = arr[i];
        const uint32_t idle = now - r.lastMs, still = now - r.lastMoveMs;
        bool recyclable = r.state == LS_LEARNED || idle > 60000 ||
                          (r.state == LS_NOT_FOUND && r.samples > 4000);
        if (!recyclable && moving && (r.state == LS_NEED_MOVE || r.state == LS_WAIT_REF) &&
            now - r.allocMs > STILL_MS && still > STILL_MS)
            recyclable = true;
        const uint32_t score = max(idle, still);
        if (recyclable && score >= worst) { worst = score; victim = (int)i; }
    }
    if (victim < 0) return -1;
    memset(&arr[victim], 0, sizeof(Ref));
    arr[victim].metric = m;
    arr[victim].best = -1;
    arr[victim].allocMs = arr[victim].lastMoveMs = now;
    (bit ? s_bpend : s_apend)[victim].valid = false;      // the old value's sample
    if (bit) {
        memset(&s_bacc[(size_t)victim * s_maxB], 0, sizeof(BitAcc) * s_nb);
    } else {
        memset(&s_acc[(size_t)victim * s_maxC], 0, sizeof(Acc) * s_nc);
        float *px = &s_px[(size_t)victim * s_maxC];
        for (size_t i = 0; i < s_nc; i++) px[i] = NAN;
    }
    return victim;
}

/**
 * @brief Follow a value that has no slot, cheaply, to see whether it moves.
 * @return true when it moved (half its need, or a switch flipped) in the
 *         last minute - the claim it needs to take a slot from a still value.
 */
bool watchMoving(uint16_t m, bool bit, float y) {
    const uint32_t now = millis();
    Watch *w = nullptr;
    for (size_t i = 0; i < s_nWatch; i++)
        if (s_watch[i].metric == m) { w = &s_watch[i]; break; }
    if (!w) {
        if (s_nWatch < MAX_WATCH) w = &s_watch[s_nWatch++];
        else {                               // replace the longest unseen
            size_t v = 0;
            for (size_t i = 1; i < MAX_WATCH; i++)
                if (now - s_watch[i].seenMs > now - s_watch[v].seenMs) v = i;
            w = &s_watch[v];
        }
        memset(w, 0, sizeof(*w));
        w->metric = m;
    }
    w->seenMs = now;
    if (!w->init) { w->init = true; w->lo = w->hi = y; w->lastBit = y > 0.5f; return false; }
    if (bit) {
        const bool yb = y > 0.5f;
        if (yb != w->lastBit) { w->lastBit = yb; w->movedMs = now; }
    } else {
        w->lo = min(w->lo, y); w->hi = max(w->hi, y);
        if (w->hi - w->lo >= needFor(m, w->lo, w->hi) * 0.5f) { w->movedMs = now; w->lo = w->hi = y; }
    }
    return w->movedMs && now - w->movedMs < 60000;
}

/**
 * @brief This field was rejected for this value with slope @p k (see Excl; a
 *        ring: the oldest exclusion goes when it is full).
 * @param forGood The user's own "Request instead": no second look.
 */
void exclude(uint32_t id, uint8_t start, uint8_t len, bool be, uint16_t metric, float k, bool forGood) {
    s_exDirty = true;
    for (size_t i = 0; i < s_nex; i++) {
        Excl &e = s_ex[i];
        if (e.id == id && e.start == start && e.len == len && e.be == be && e.metric == metric) {
            e.k = k;
            e.strikes = forGood ? 2 : (uint8_t)min(e.strikes + 1, 2);
            return;
        }
    }
    s_ex[s_exHead] = { id, start, len, be, metric, k, (uint8_t)(forGood ? 2 : 1) };
    s_exHead = (s_exHead + 1) % MAX_EX;
    if (s_nex < MAX_EX) s_nex++;
}

/**
 * @brief The exclusions into the settings, oldest first, so that they outlast
 *        a restart. They used to live in memory only, and a rejected learned
 *        row is dropped from the table as soon as it is read: after the next
 *        power cycle the same field could be proposed again, and confirmed
 *        again by the same coincidence (learn_excl_kept).
 */
void saveExclusions() {
    if (s_resetReq) return;         // a reset (Forget) is on its way: it reloads them
    Cfg.lock();
    Cfg.learnExcl.clear();
    for (size_t k = 0; k < s_nex; k++) {
        const Excl &e = s_ex[s_nex < MAX_EX ? k : (s_exHead + k) % MAX_EX];
        Cfg.learnExcl.push_back({ e.id, e.start, e.len, e.be, e.metric, e.k, e.strikes });
    }
    Cfg.requestSave();
    Cfg.unlock();
    s_exDirty = false;
}

/** @brief The saved exclusions back into memory (at start, and after Restart). */
void loadExclusions() {
    Cfg.lock();
    s_nex = s_exHead = 0;
    for (const auto &e : Cfg.learnExcl) {
        if (s_nex >= MAX_EX) break;
        s_ex[s_nex++] = { e.canId, e.start, e.len, e.be, e.metric, e.k, e.strikes };
    }
    s_exHead = s_nex % MAX_EX;
    Cfg.unlock();
    s_exDirty = false;
}

/**
 * @brief The census, a row at a time.
 *
 * The learner used to copy all of it for every batch of readings - 4 KB kept
 * for the purpose - and only ever looks at one frame at once. One row is held,
 * the one last asked for: candidates of one frame sit together, so it is
 * fetched once for all of them.
 */
class Census {
public:
    Census() : _n(masterCensusCount()) { s_at = -1; }
    size_t size() const { return _n; }
    /** Row @p i, or nullptr. Good until the next call. */
    const CensusView *row(size_t i) {
        if (i >= _n) return nullptr;
        if (s_at != (int)i) {
            s_at = -1;
            if (!masterCensusRow(i, s_row)) return nullptr;   // reset under us
            s_at = (int)i;
        }
        return &s_row;
    }
private:
    size_t _n;
    // The row held: the learner task's alone, and not on its stack.
    static CensusView s_row;
    static int        s_at;
};
CensusView Census::s_row;
int        Census::s_at = -1;

const CensusView *lookup(Census &cen, uint32_t id, uint8_t &ci) {
    const CensusView *e = cen.row(ci);
    if (e && e->id == id && learnable(e->id, e->extd)) return e;
    for (size_t i = 0; i < cen.size(); i++) {
        e = cen.row(i);
        if (e && e->id == id && learnable(e->id, e->extd)) { ci = (uint8_t)i; return e; }
    }
    return nullptr;
}

/**
 * @brief lookup() for a loop over fields: fields of one frame sit next to each
 *        other, so the row found for the field before serves the next one -
 *        17.8 million lookups in the simulator's drive (callgrind, 2026-12-04),
 *        most of them for the row just found.
 */
struct RowRun {
    uint32_t id = 0;
    uint8_t  ci = 0xFF;
    const CensusView *e = nullptr;
    inline const CensusView *of(Census &cen, uint32_t fid, uint8_t &fci) {
        if (e && fid == id && fci == ci) return e;
        e  = lookup(cen, fid, fci);              // may move fci to the row's new place
        id = fid;
        ci = fci;
        return e;
    }
};

/** @return true when this field must not be proposed for this value with
 *          slope @p k: rejected twice, or once with this same slope (2 %). */
/** @brief The payload bits a field covers (bit 8 x byte + bit, as the census
 *         numbers them), Intel or Motorola as masterExtract reads them. */
uint64_t fieldMask(uint8_t start, uint8_t len, bool be) {
    uint64_t m = 0;
    if (!be) {
        if (start >= 64 || !len) return 0;
        const uint64_t run = len >= 64 ? ~0ULL : (1ULL << len) - 1;
        return run << start;                     // bits past 63 fall off, as before
    } else {
        const unsigned msb = (start / 8) * 8 + (7 - start % 8);   // offset from the word's MSB
        for (unsigned i = 0; i < len && msb + i < 64; i++) {
            const unsigned o = msb + i;
            m |= 1ULL << ((o / 8) * 8 + 7 - o % 8);
        }
    }
    return m;
}

uint64_t signalMask(const RtSignal &s) {
    if (s.nBits) {
        uint64_t m = 0;
        for (uint8_t i = 0; i < s.nBits; i++)
            if (s.bitList[i] < 64) m |= 1ULL << s.bitList[i];
        return m;
    }
    return fieldMask(s.startBit, s.bitLength, s.bigEndian);
}

/** @return true when any active or confirming signal for a DIFFERENT metric
 *          already claims overlapping bits of @p id. */
bool fieldClaimedByOther(uint32_t id, uint8_t start, uint8_t len, bool be, uint16_t metric) {
    // The field's bits only when another value's signal is on its frame at all
    // (most calls: none is).
    if (!(s_claimIds & claimBit(id))) return false;
    uint64_t mine = 0;
    bool have = false;
    for (size_t i = 0; i < s_nClaims; i++) {
        if (s_claims[i].id != id || s_claims[i].metric == metric) continue;
        if (!have) { mine = fieldMask(start, len, be); have = true; }
        if (s_claims[i].mask & mine) return true;
    }
    return false;
}

/**
 * Readings of one quantity, in the order a field they all fit is given to
 * them - the one the displays show first: the throttle and pedal channels
 * (OBD-II's, and SSM2's accelerator opening), the manifold pressure absolute
 * and relative, the barometer through either service. A field serves one
 * value (fieldClaimedByOther) and the first proposed takes it. With 20 slots
 * the throttle got there first because it got a slot first; with every value
 * looked for at once (PSRAM) whichever settled first won - SSM2's accelerator
 * opening took 0x232 from the throttle, which went on being requested. So a
 * reading waits (aliasDefers) while one ranked before it fits the same bits
 * and is still being looked for. On this car the throttle (0x232 byte 5) and
 * the pedal (bytes 0-1) have fields of their own and both are learned.
 */
struct Alias { uint16_t metric; uint8_t group; };
const Alias ALIASES[] = {
    { METRIC_ID_THROTTLE, 1 },       { METRIC_ID_ACCEL_PEDAL_D, 1 },  { METRIC_ID_ABS_THROTTLE_B, 1 },
    { METRIC_ID_REL_THROTTLE, 1 },   { METRIC_ID_CMD_THROTTLE, 1 },   { METRIC_ID_ABS_THROTTLE_C, 1 },
    { METRIC_ID_ACCEL_PEDAL_E, 1 },  { METRIC_ID_ACCEL_PEDAL_F, 1 },  { METRIC_ID_REL_PEDAL, 1 },
    { METRIC_ID_SSM_ACCEL_ANGLE, 1 },
    { METRIC_ID_MAP, 2 },            { METRIC_ID_SSM_MAP_REL, 2 },
    { METRIC_ID_BARO, 3 },           { METRIC_ID_SSM_ATMOS, 3 },
};
constexpr uint32_t ALIAS_WAIT_MS = 60000;   /**< Longest a reading waits for a preferred one. */

/** @return its place in ALIASES (lower goes first), or -1. */
int aliasRank(uint16_t m) {
    for (size_t i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]); i++)
        if (ALIASES[i].metric == m) return (int)i;
    return -1;
}

/**
 * @return true when this field must not be proposed for this value with
 *         slope @p k. Rejected once: not with this same slope (2 %). For good
 *         - rejected twice, put back to requests by the user, or a learned row
 *         the user switched off - not this field, nor any field sharing a bit
 *         with it: the top byte of a 16-bit field turned down is the same
 *         signal, coarser, and it was learned in its place
 *         (learn_off_respected).
 */
bool excluded(uint32_t id, uint8_t start, uint8_t len, bool be, uint16_t metric, double k) {
    const uint64_t mine = fieldMask(start, len, be);
    for (size_t i = 0; i < s_noff; i++)
        if (s_off[i].id == id && s_offMetric[i] == metric &&
            (fieldMask(s_off[i].start, s_off[i].len, s_off[i].be) & mine)) return true;
    for (size_t i = 0; i < s_nex; i++) {
        const Excl &e = s_ex[i];
        if (e.id != id || e.metric != metric) continue;
        const bool same = e.start == start && e.len == len && e.be == be;
        if (e.strikes >= 2 && (fieldMask(e.start, e.len, e.be) & mine)) return true;
        if (same) return e.strikes >= 2 || fabs(k - e.k) <= 0.02 * fabs(e.k);
    }
    return false;
}

/**
 * @brief A field too coarse to be this value: one step of it is worth more
 *        than a quarter of the movement asked of the value AND more than
 *        three of the value's own steps as the ECU reports it.
 *
 * A broadcast copy of a value is about as fine as the ECU's answer. What
 * correlates in a few big steps is something else that moves with it: the
 * car's "MAP" was a byte worth 10 kPa a step, its "timing advance" a gearbox
 * byte worth 1.66 degrees - verified, and then logged in place of the ECU's
 * own half degrees. A gear, whose own step is 1, is as fine as it gets.
 */
bool tooCoarse(double k, float need, const Ref &r) {
    const double step = fabs(k);
    return step > need * 0.25 && step > 3.0 * r.quantum;
}

bool isDead(uint32_t id, uint8_t start, uint8_t len, bool be) {
    for (size_t i = 0; i < s_ndead; i++)
        if (s_dead[i].is(id, start, len, be)) return true;
    return false;
}

void markDead(uint32_t id, uint8_t start, uint8_t len, bool be) {
    s_dead[s_deadHead] = { id16(id), start, (uint8_t)(len | (be ? 0x80 : 0)) };
    s_deadHead = (s_deadHead + 1) % MAX_DEAD;
    if (s_ndead < MAX_DEAD) s_ndead++;
}

void resetAll() {
    s_nc = s_nb = 0;
    memset(s_ar, 0, sizeof(Ref) * s_slotsA);
    memset(s_br, 0, sizeof(Ref) * s_slotsB);
    memset(s_apend, 0, sizeof(Pend) * s_slotsA);
    memset(s_bpend, 0, sizeof(Pend) * s_slotsB);
    s_nex = s_exHead = s_ndead = s_deadHead = s_nWatch = 0;
    s_fullLogged = s_tableFullLogged = false;
    loadExclusions();       // rejections are not progress: they outlast a restart of learning
}

/* ─────────────────────────── candidate discovery ───────────────────────── */

void initCand(Cand &dst, uint32_t id, uint8_t start, uint8_t len, bool be, uint8_t ci,
              uint64_t raw0, uint32_t now) {
    memset(&dst, 0, sizeof(dst));
    dst.id = id; dst.start = start; dst.len = len; dst.be = be;
    dst.x0 = (float)raw0; dst.ci = ci; dst.bornMs = now;
    dst.seenRaw[0] = (uint16_t)raw0;
    dst.nSeenRaw = 1;
}

void addCand(const CensusView &e, uint8_t ci, uint8_t start, uint8_t len, bool be) {
    if (isDead(e.id, start, len, be)) return;
    for (size_t i = 0; i < s_nc; i++)
        if (s_c[i].id == e.id && s_c[i].start == start && s_c[i].len == len && s_c[i].be == be)
            return;
    if (s_nc >= s_maxC) {
        if (!s_fullLogged) { s_fullLogged = true; log_i("learner: field table full, evicting as it goes"); }
        bool wanted = false;
        for (size_t i = 0; i < s_nWant; i++)
            wanted |= s_want[i].id == e.id && s_want[i].start == start && s_want[i].len == len && s_want[i].be == be;
        if (!wanted && s_nWant < SWAP_MAX) s_want[s_nWant++] = { e.id, start, len, be, ci };
        return;
    }
    initCand(s_c[s_nc], e.id, start, len, be, ci, masterExtract(e.data, e.dlc, start, len, be), millis());
    for (size_t ai = 0; ai < s_slotsA; ai++) {
        s_acc[ai * s_maxC + s_nc] = Acc{};
        s_px[ai * s_maxC + s_nc]  = NAN;  // nothing held yet
    }
    s_nc++;
}

void addBit(const CensusView &e, uint8_t ci, uint8_t bit) {
    if (isDead(e.id, bit, 1, false)) return;
    for (size_t i = 0; i < s_nb; i++)
        if (s_b[i].id == e.id && s_b[i].bit == bit) return;
    if (s_nb >= s_maxB) return;
    s_b[s_nb] = { e.id, bit, ci };
    for (size_t bi = 0; bi < s_slotsB; bi++) {
        s_bacc[bi * s_maxB + s_nb] = BitAcc{};
        putBit(&s_pbv[bi * s_bBytes], s_nb, false);
    }
    s_nb++;
}

/**
 * @brief Turn every byte that has ever changed into candidate fields.
 *
 * Runs every two seconds, so a byte that only starts moving once the car
 * does joins the moment it first changes. 8-bit fields at every byte, 16-bit
 * Intel and Motorola pairs, and 12/14-bit variants where status flags share
 * the top of a byte.
 */
void discover(Census &cen) {
    // Each pass starts one row further on: when places are scarce, the frames
    // at the end of the census would otherwise always be last in line.
    const size_t rows = cen.size();
    if (rows) s_discStart = (s_discStart + 1) % rows;
    s_nWant = 0;
    for (size_t j = 0; j < rows; j++) {
        const size_t i = (s_discStart + j) % rows;
        const CensusView *row = cen.row(i);
        if (!row) continue;
        const CensusView &e = *row;
        if (!learnable(e.id, e.extd) || e.dlc == 0 || e.count < 5 || e.ageMs > 10000) continue;
        if (e.id >= 0x7DF && e.id <= 0x7EF) continue;        // diagnostic replies
        const uint8_t ci = (uint8_t)i;
        for (uint8_t k = 0; k < e.dlc; k++) {
            const uint8_t ch = e.changed[k];
            if (!ch) continue;
            for (uint8_t b = 0; b < 8; b++)
                if (ch & (1 << b)) addBit(e, ci, 8 * k + b);
            // A single changing bit is a flag, not a value.
            if ((ch & (ch - 1)) == 0 && !(k + 1 < e.dlc && e.changed[k + 1])) continue;
            addCand(e, ci, 8 * k, 8, false);
            if (k + 1 < e.dlc && e.changed[k + 1]) {
                const uint8_t hi = e.changed[k + 1];
                addCand(e, ci, 8 * k, 16, false);
                if ((hi & 0xC0) && (hi & 0x3F)) addCand(e, ci, 8 * k, 14, false);
                if ((hi & 0xF0) && (hi & 0x0F)) addCand(e, ci, 8 * k, 12, false);
                addCand(e, ci, 8 * k + 7, 16, true);
                if ((ch & 0xC0) && (ch & 0x3F)) addCand(e, ci, 8 * k + 5, 14, true);
                if ((ch & 0xF0) && (ch & 0x0F)) addCand(e, ci, 8 * k + 3, 12, true);
            }
        }
    }
}

/* ─────────────────────────────── sampling ──────────────────────────────── */

void trackSwing(Ref &r, float y) {
    if (!r.init) {
        r.init = true; r.y0 = r.ymin = r.ymax = r.ext = r.prevY = y; r.dir = 0;
        return;
    }
    if (y < r.ymin || y > r.ymax) r.lastMoveMs = millis();
    r.ymin = min(r.ymin, y); r.ymax = max(r.ymax, y);
    const float h = needFor(r.metric, r.ymin, r.ymax) * 0.5f;
    const uint8_t swings = r.swings;
    if (r.dir == 0) {
        if (y >= r.ext + h)      { r.dir =  1; r.ext = y; }
        else if (y <= r.ext - h) { r.dir = -1; r.ext = y; }
    } else if (r.dir > 0) {
        if (y > r.ext) r.ext = y;
        else if (y <= r.ext - h) { r.dir = -1; r.ext = y; if (r.swings < 255) r.swings++; }
    } else {
        if (y < r.ext) r.ext = y;
        else if (y >= r.ext + h) { r.dir =  1; r.ext = y; if (r.swings < 255) r.swings++; }
    }
    if (r.swings != swings) r.lastMoveMs = millis();
}

/** @brief Count the held analog sample of slot @p ai into its sums.
 *         Slot-major layout (`[ai * s_maxC + i]`) walks PSRAM sequentially
 *         instead of jumping 4.8 KB per step across 32-byte cache lines. */
void commitAnalog(size_t ai) {
    const Pend &p = s_apend[ai];
    const float *px = &s_px[ai * s_maxC];
    Acc *acc = &s_acc[ai * s_maxC];
    for (size_t i = 0; i < s_nc; i++) {
        const float x = px[i];
        if (isnan(x)) continue;                       // frame was not there
        Acc &a = acc[i];
        a.n += 1;
        const float dx = x - a.mx, dy = p.yc - a.my;
        a.mx += dx / a.n;
        a.my += dy / a.n;
        a.m2x += dx * (x - a.mx);
        a.m2y += dy * (p.yc - a.my);
        a.cxy += dx * (p.yc - a.my);
        a.levels |= p.band;
        if (a.n >= 2048) { a.n *= 0.5f; a.m2x *= 0.5f; a.m2y *= 0.5f; a.cxy *= 0.5f; }
    }
}

void sampleAnalog(size_t ai, float y, Census &cen) {
    Ref &r = s_ar[ai];
    const bool first = !r.init;
    trackSwing(r, y);
    r.samples++;
    r.lastMs = millis();
    /*
     * Fit on steady samples only. A requested value is tens of milliseconds
     * older than the broadcast frame beside it; while it moves fast that lag
     * alone scatters the fit. Holding still at a few levels gives clean
     * samples, and the movement still counts toward the swing test. Steady
     * on both sides: the held sample counts only if this one did not move
     * away from it (see Pend).
     */
    const float need = needFor(r.metric, r.ymin, r.ymax);
    const float step = first ? 0 : fabsf(y - r.prevY);
    const bool steady = first || step <= need * Cfg.learnSteady;
    if (step > 1e-6f && (r.quantum == 0 || step < r.quantum)) r.quantum = step;
    r.prevY = y;
    const uint32_t now = millis();
    if (first || fabsf(y - r.levelY) > need * Cfg.learnSteady) { r.levelY = y; r.levelSince = now; }
    Pend &p = s_apend[ai];
    if (p.valid && steady) commitAnalog(ai);
    p.valid = false;
    if (!steady) return;

    // Hold this one until the next reading vouches for it.
    p.valid = true;
    p.yc    = y - r.y0;
    p.band  = 1u << ((uint32_t)(int32_t)floorf(p.yc / (need * 0.5f)) & 31);
    /*
     * Only a frame that arrived after the value settled at this level: one
     * from before may show the level it left. A frame sent ten times a second
     * always is; one sent once a second (the car's 0x705: MAF, fuel level)
     * was paired with readings up to a second newer, every change of the
     * value scattered the fit, and the MAF was never found there
     * (learn_slow_frame).
     */
    const uint32_t settled = now - r.levelSince;
    float liveRpm = 0; uint32_t rpmAge = 0; uint8_t rpmSrc = 0;
    const bool highRpm = metricLookup(METRIC_ID_RPM, liveRpm, rpmAge, rpmSrc) &&
                         rpmAge < 2000 && liveRpm > 1000.0f;
    const uint8_t zbit = nonZeroHighRpmBit(r.metric);
    const bool checkZeroRpm = zbit && highRpm && y > max(2.0f, need * Cfg.learnSteady * 2.0f);
    float *px = &s_px[ai * s_maxC];
    RowRun run;
    for (size_t i = 0; i < s_nc; i++) {
        Cand &c = s_c[i];
        const CensusView *e = run.of(cen, c.id, c.ci);
        if (!e || e->ageMs > 5000 || e->ageMs > settled) {
            px[i] = NAN;
            continue;
        }
        const uint64_t raw64 = masterExtract(e->data, e->dlc, c.start, c.len, c.be);
        const uint16_t raw16 = (uint16_t)raw64;
        if (c.nSeenRaw < MIN_DISTINCT_RAW) {
            bool seen = false;
            for (uint8_t k = 0; k < c.nSeenRaw; k++)
                if (c.seenRaw[k] == raw16) { seen = true; break; }
            if (!seen) c.seenRaw[c.nSeenRaw++] = raw16;
        }
        if (checkZeroRpm && raw64 == 0)
            c.zeroHighRpmMask |= zbit;
        px[i] = (float)raw64 - c.x0;
    }
}

/** @brief Count the held switch sample of slot @p bi into its counts. */
void commitBits(size_t bi, bool yb) {
    const Ref &r = s_br[bi];
    const uint8_t *vx = &s_pbx[bi * s_bBytes], *vv = &s_pbv[bi * s_bBytes];
    BitAcc *bacc = &s_bacc[bi * s_maxB];
    for (size_t i = 0; i < s_nb; i++) {
        if (!getBit(vv, i)) continue;
        const bool xb = getBit(vx, i);
        BitAcc &a = bacc[i];
        if (a.n == 0) a.tog0 = r.toggles;
        a.n++; if (xb == yb) a.agree++; if (yb) a.ones++; if (xb) a.xones++;
        if (a.n >= 60000) { a.n /= 2; a.agree /= 2; a.ones /= 2; a.xones /= 2; }
    }
}

void sampleBit(size_t bi, float y, Census &cen) {
    Ref &r = s_br[bi];
    const bool yb = y > 0.5f;
    const bool same = r.init && yb == r.lastBit;
    if (r.init && !same) {
        if (r.toggles < 65535) r.toggles++;
        r.lastMoveMs = millis();
    }
    r.init = true; r.lastBit = yb;
    r.samples++;
    if (yb && r.ones < 65535) r.ones++;
    r.lastMs = millis();

    // The held sample counts only if the switch held its state on both sides
    // of it: the one right before a flip may pair the old state with a frame
    // that already shows the new one, and the one right after it the new
    // state with a frame that still shows the old - the frame and the ECU's
    // reading are never taken at the same moment (see Pend). Which of the two
    // a flip costs depends on how they happen to line up, so both are left
    // out rather than one.
    Pend &p = s_bpend[bi];
    if (p.valid && p.settled && same) commitBits(bi, p.yb);
    p.valid   = true;
    p.yb      = yb;
    p.settled = same;
    uint8_t *vx = &s_pbx[bi * s_bBytes], *vv = &s_pbv[bi * s_bBytes];
    const uint32_t sinceFlip = millis() - r.lastMoveMs;      // as for values: a frame from
    RowRun run;
    for (size_t i = 0; i < s_nb; i++) {                      // after the switch last flipped
        BitCand &b = s_b[i];
        const CensusView *e = run.of(cen, b.id, b.ci);
        const bool ok = e && e->ageMs <= 5000 && e->ageMs <= sinceFlip && b.bit / 8 < e->dlc;
        putBit(vv, i, ok);
        putBit(vx, i, ok && ((e->data[b.bit / 8] >> (b.bit % 8)) & 1));
    }
}

/* ─────────────────────────────── decisions ─────────────────────────────── */

/** @brief Regression of the value on the field: r2, slope and intercept (in
 *         the centred units the sums use). @p minN samples at least. */
bool fit(const Acc &a, double &r2, double &k, double &cc, float minN) {
    if (a.n < minN) return false;
    const double vx = a.m2x, vy = a.m2y, cv = a.cxy;
    if (vx <= 1e-9 || vy <= 1e-9) return false;
    r2 = min(1.0, cv * cv / (vx * vy));      // rounding can never make it better than perfect
    k  = cv / vx;
    cc = a.my - k * a.mx;
    return true;
}
bool fit(const Acc &a, double &r2, double &k, double &cc) { return fit(a, r2, k, cc, Cfg.learnMinN); }

/** @brief Phi coefficient: +1 the bit follows the switch, -1 is its inverse,
 *         0 unrelated. Not fooled by a mostly-off switch and a stuck bit. */
float phi(const BitAcc &a) {
    const float n = a.n, n11 = (a.agree + a.ones + a.xones - n) * 0.5f;
    const float n1x = a.xones, n0x = n - a.xones, ny1 = a.ones, ny0 = n - a.ones;
    const float den = sqrtf(n1x * n0x * ny1 * ny0);
    return den > 0 ? (n11 * n - n1x * ny1) / den : 0.0f;
}

/**
 * A value with no figure of its own in NEEDS must also have covered eight of
 * its own steps: 10 % of a fuel trim that sits near zero is one step of it,
 * and noise that size "swung" twice - the car's A/F learning was matched to a
 * field of the steering frame that way.
 */
bool moved(const Ref &r) {
    if (!r.metric || r.swings < 2) return false;
    const float range = r.ymax - r.ymin;
    if (!needKnown(r.metric) && range < 8.0f * r.quantum) return false;
    return range >= needFor(r.metric, r.ymin, r.ymax);
}

/**
 * @brief Free the slots of candidates that had a fair chance and match
 *        nothing, so later-moving bytes always find room - when room is
 *        wanted: the table at least 90 % full.
 *
 * "Had a fair chance" means against the values that have moved so far, and
 * an evicted field is dead until learning starts over. With room to spare
 * that cost a value its own field for nothing: after Forget the table held
 * 50 fields of a possible 96, the two values that had moved by then were
 * throttle readings, and engine speed's field (0x231) was evicted for not
 * following them - engine speed was never learned again (portal_actions,
 * clock_wrap; it had only won a race before the verifier's span). With the
 * learner's tables in PSRAM (400 fields) the table is rarely that full.
 */
void evict() {
    // Decided once a pass: a full table sheds every field that has failed,
    // as it always did, not just enough to dip under the line.
    const bool fieldsFull = s_nc * 10 >= s_maxC * 9, bitsFull = s_nb * 10 >= s_maxB * 9;
    for (size_t i = 0; fieldsFull && i < s_nc;) {
        bool tested = false, promising = false;
        for (size_t ai = 0; ai < s_slotsA; ai++) {
            if (!moved(s_ar[ai])) continue;
            const Acc &a = s_acc[ai * s_maxC + i];
            if (a.n < 150) { promising = true; continue; }
            tested = true;
            double r2, k, cc;
            if (fit(a, r2, k, cc) && r2 >= 0.25) promising = true;
        }
        if (tested && !promising) {
            markDead(s_c[i].id, s_c[i].start, s_c[i].len, s_c[i].be);
            const size_t last = --s_nc;
            if (i != last) {
                s_c[i] = s_c[last];
                for (size_t ai = 0; ai < s_slotsA; ai++) {
                    s_acc[ai * s_maxC + i] = s_acc[ai * s_maxC + last];
                    s_px[ai * s_maxC + i]  = s_px[ai * s_maxC + last];
                }
            }
            continue;
        }
        i++;
    }
    for (size_t i = 0; bitsFull && i < s_nb;) {
        bool tested = false, promising = false;
        for (size_t bi = 0; bi < s_slotsB; bi++) {
            if (!s_br[bi].metric || s_br[bi].toggles < 3) continue;
            const BitAcc &a = s_bacc[bi * s_maxB + i];
            if (a.n < 150) { promising = true; continue; }
            tested = true;
            if (fabsf(phi(a)) >= 0.3f) promising = true;
        }
        if (tested && !promising) {
            markDead(s_b[i].id, s_b[i].bit, 1, false);
            const size_t last = --s_nb;
            if (i != last) {
                s_b[i] = s_b[last];
                for (size_t bi = 0; bi < s_slotsB; bi++) {
                    s_bacc[bi * s_maxB + i] = s_bacc[bi * s_maxB + last];
                    uint8_t *vx = &s_pbx[bi * s_bBytes], *vv = &s_pbv[bi * s_bBytes];
                    putBit(vx, i, getBit(vx, last));
                    putBit(vv, i, getBit(vv, last));
                }
            }
            continue;
        }
        i++;
    }
}

/**
 * @brief Fields waiting for a place take turns with candidates that have had
 *        their chance and matched nothing.
 *
 * The table is filled in the first seconds from the bytes that have changed by
 * then, and a 16-bit field needs both of its bytes to have changed: the
 * Impreza's speed moved its high byte only at 14.4 km/h, 23.7 s in, the table
 * was full at 10.2 s, and evict() frees a place only for a field that follows
 * no value at all - so speed's fields never got one in a 40-minute drive
 * (learn_late_field). A candidate gives its place to a waiting field when it
 * has been in the table SWAP_MIN_MS, has SWAP_MIN_N samples against every value
 * that has moved and is still being sampled (not learned, heard within 15 s),
 * matches none of them, and is no value's best field; the weakest goes first. It is not marked dead: it comes back on a later pass,
 * so a field judged before its own value moved gets its chance after all.
 */
void swapIn(Census &cen) {
    if (!s_nWant) return;
    const uint32_t now = millis();
    for (size_t w = 0; w < s_nWant; w++) {
        int victim = -1;
        double weakest = 2.0;
        for (size_t i = 0; i < s_nc; i++) {
            if (now - s_c[i].bornMs < SWAP_MIN_MS) continue;
            bool judged = false, keep = false;
            double best = 0;
            for (size_t ai = 0; ai < s_slotsA && !keep; ai++) {
                const Ref &r = s_ar[ai];
                // Only values still sampled can judge: a learned one is no
                // longer sent to the learner, and a candidate that came after
                // it would wait for its samples for ever (on the Impreza's
                // drive engine speed was learned at 32 s and not one field was
                // swapped in fifteen minutes).
                if (!r.metric || r.state == LS_LEARNED || alreadyLearned(r.metric) ||
                    now - r.lastMs > 15000) continue;
                if (r.best == (int16_t)i) { keep = true; break; }   // a value's best field
                if (!moved(r)) continue;
                const Acc &a = s_acc[ai * s_maxC + i];
                if (a.n < SWAP_MIN_N) { keep = true; break; }        // not judged on it yet
                judged = true;
                double r2, k, cc;
                if (fit(a, r2, k, cc)) best = max(best, r2);
            }
            if (keep || !judged || best >= Cfg.learnR2) continue;
            if (best < weakest) { weakest = best; victim = (int)i; }
        }
        if (victim < 0) break;                     // nothing has had its chance yet
        const Want &f = s_want[w];
        const CensusView *e = lookup(cen, f.id, s_want[w].ci);
        if (!e) continue;
        if (!s_swapped)
            log_i("learner: fields that started moving late take turns with ones that match nothing");
        initCand(s_c[victim], f.id, f.start, f.len, f.be, s_want[w].ci,
                 masterExtract(e->data, e->dlc, f.start, f.len, f.be), now);
        for (size_t ai = 0; ai < s_slotsA; ai++) {
            s_acc[ai * s_maxC + (size_t)victim] = Acc{};
            s_px[ai * s_maxC + (size_t)victim]  = NAN;
        }
        s_swapped++;
    }
    s_nWant = 0;
}

/** @return false when the signal table is full or another metric already claims
 *          these bits (said once in the log when full). */
bool propose(uint16_t metric, uint32_t id, uint8_t start, uint8_t len, bool be,
             float scale, float offset, float vtol, float vspread,
             uint8_t mode = SIG_AUTO) {
    bool added = false, full = false;
    const uint64_t mine = fieldMask(start, len, be);
    Cfg.lock();
    bool claimed = false;
    for (const auto &ex : Cfg.signals) {
        if (ex.extended == (id > 0x7FF) && ex.canId == id && ex.metricId != metric &&
            (ex.publishes() || ex.mode == SIG_AUTO) && (signalMask(ex) & mine)) {
            claimed = true;
            break;
        }
    }
    if (!claimed) {
        if (Cfg.signals.size() < MAX_RT_SIGNALS) {
            RtSignal s;
            s.canId = id; s.extended = id > 0x7FF; s.startBit = start; s.bitLength = len;
            s.bigEndian = be; s.isSigned = false; s.scale = scale; s.offset = offset;
            s.metricId = metric; s.mode = mode; s.refMetric = metric; s.learned = true;
            s.vtol = vtol; s.vspread = vspread;
            snprintf(s.name, sizeof(s.name), "learned %04X", metric);
            Cfg.signals.push_back(s);
            Cfg.generation++;
            Cfg.requestSave();
            added = true;
        } else {
            full = true;
        }
    }
    Cfg.unlock();
    if (added) claimAdd(id, mine, metric);
    if (full && !s_tableFullLogged) {
        s_tableFullLogged = true;
        log_w("learner: the signal table is full (%u) - remove signals to learn more",
              (unsigned)MAX_RT_SIGNALS);
    }
    return added;
}

/** @brief Read back what is on the bus already, what is being confirmed,
 *         and what the verifier rejected (remembered, and removed). */
void syncWithSignals(uint16_t *pending, size_t &nPending) {
    nPending = 0;
    size_t nl = 0;
    Cfg.lock();
    bool changed = false;
    s_noff = 0;
    s_nClaims = 0;
    s_claimIds = 0;
    for (size_t i = 0; i < Cfg.signals.size();) {
        const RtSignal &s = Cfg.signals[i];
        /*
         * A learned row switched off by hand: the owner does not want that
         * field for that value. It used to be invisible here, and the same
         * field was learned again - a second row, in use, undoing the choice
         * (learn_off_respected). The row stays, to be switched on again.
         */
        if (s.mode == SIG_OFF && s.learned && s_noff < MAX_OFF) {
            s_off[s_noff] = { s.canId, s.startBit, s.bitLength, s.bigEndian };
            s_offMetric[s_noff++] = s.metricId;
        }
        if (learnable(s.canId, s.extended) && (s.publishes() || s.mode == SIG_AUTO))
            claimAdd(s.canId, signalMask(s), s.metricId);
        if (s.publishes()) { if (nl < MAX_LEARNED) s_learned[nl++] = s.metricId; }
        else if (s.mode == SIG_AUTO && s.learned) { if (nPending < MAX_RT_SIGNALS) pending[nPending++] = s.metricId; }
        else if (s.mode == SIG_REJECTED && s.learned) {
            exclude(s.canId, s.startBit, s.bitLength, s.bigEndian, s.metricId, s.scale, false);
            log_w("learner: 0x%04X at 0x%03X was rejected by the verifier - searching again",
                  s.metricId, s.canId);
            Cfg.signals.erase(Cfg.signals.begin() + i);
            changed = true;
            continue;
        }
        i++;
    }
    s_nLearned = nl;
    if (changed) { Cfg.generation++; Cfg.requestSave(); }
    Cfg.unlock();
}

bool contains(const uint16_t *a, size_t n, uint16_t m) {
    for (size_t i = 0; i < n; i++) if (a[i] == m) return true;
    return false;
}

/**
 * @return true when value slot @p ai should not take its best field yet: a
 *         reading of the same quantity ranked before it (aliasRank) is still
 *         being looked for and has not found a good field of its own
 *         elsewhere - it may yet want these bits (on the simulator the
 *         throttle, asked less often than SSM2's accelerator opening, had no
 *         fit yet when the opening was ready). It waits at most
 *         ALIAS_WAIT_MS, then takes the field all the same.
 */
bool aliasDefers(size_t ai, uint32_t now) {
    Ref &r = s_ar[ai];
    const int rank = aliasRank(r.metric);
    if (rank < 0 || r.best < 0) { r.waitMs = 0; return false; }
    const Cand &mine = s_c[r.best];
    const uint64_t mask = fieldMask(mine.start, mine.len, mine.be);
    for (size_t j = 0; j < s_slotsA; j++) {
        const Ref &o = s_ar[j];
        if (j == ai || !o.metric || (o.state != LS_NEED_MOVE && o.state != LS_SEARCHING)) continue;
        const int theirs = aliasRank(o.metric);
        if (theirs < 0 || theirs >= rank || ALIASES[theirs].group != ALIASES[rank].group) continue;
        if (o.best >= 0 && o.bestFit >= Cfg.learnR2) {
            const Cand &c = s_c[o.best];
            if (c.id != mine.id || !(fieldMask(c.start, c.len, c.be) & mask)) continue;   // its own field
        }
        if (!r.waitMs) r.waitMs = now ? now : 1;
        return now - r.waitMs < ALIAS_WAIT_MS;
    }
    r.waitMs = 0;
    return false;
}

void evaluate() {
    static uint16_t pending[MAX_RT_SIGNALS]; size_t nPending;
    syncWithSignals(pending, nPending);
    evict();
    const uint32_t now = millis();

    // First every value's state and best field, then the proposals: a value
    // may wait for another one's (aliasDefers), which needs them all.
    for (size_t ai = 0; ai < s_slotsA; ai++) {
        Ref &r = s_ar[ai];
        if (!r.metric) continue;
        uint8_t st;
        r.best = -1; r.bestFit = 0; r.bestN = 0;
        if (alreadyLearned(r.metric))                   st = LS_LEARNED;
        else if (contains(pending, nPending, r.metric)) st = LS_CONFIRM;
        else if (!r.samples || now - r.lastMs > 15000)  st = LS_WAIT_REF;
        else if (!moved(r))                             st = LS_NEED_MOVE;
        else                                            st = LS_SEARCHING;

        double br2 = 0; int best = -1;
        const float need = needFor(r.metric, r.ymin, r.ymax);
        const uint8_t zbit = nonZeroHighRpmBit(r.metric);
        const bool disc = isDiscreteMetric(r.metric);
        const Acc *acc = &s_acc[ai * s_maxC];
        for (size_t i = 0; i < s_nc; i++) {
            const Cand &c = s_c[i];
            const Acc &a = acc[i];
            double r2, k, cc;
            // Every test here only filters: the cheap ones first, the scans
            // of the exclusions and the claims for a field that would win.
            if (!fit(a, r2, k, cc)) continue;
            // A wider field wins only if it halves the residual: the high byte
            // of a 16-bit value also fits well, but coarsely.
            if (!(best < 0 || (1.0 - r2) < (1.0 - br2) * 0.5)) continue;
            if (c.zeroHighRpmMask & zbit) continue;
            if (!disc && c.nSeenRaw < MIN_DISTINCT_RAW) continue;
            /*
             * Guards against a coincidence. The pair must have seen the
             * value at three levels at least - through two, any field that
             * happened to change at the same moment fits perfectly. One step
             * of the field must be worth less than the movement asked of the
             * value: a byte whose one step is 1600 rpm is not the RPM. And
             * the field must be about as fine as the value (tooCoarse).
             */
            if (__builtin_popcount(a.levels) < 3 || fabs(k) > need || tooCoarse(k, need, r)) continue;
            if (excluded(c.id, c.start, c.len, c.be, r.metric, k)) continue;
            if (fieldClaimedByOther(c.id, c.start, c.len, c.be, r.metric)) continue;
            best = (int)i; br2 = r2;
        }
        if (best >= 0) { r.best = best; r.bestFit = (float)br2; r.bestN = (uint16_t)acc[best].n; }
        r.state = st;
    }

    for (size_t ai = 0; ai < s_slotsA; ai++) {
        Ref &r = s_ar[ai];
        if (!r.metric || r.state != LS_SEARCHING) continue;
        if (r.best >= 0 && r.bestFit >= Cfg.learnR2) {
            if (aliasDefers(ai, now)) continue;
            const Cand &c = s_c[r.best];
            double br2, bk, bcc;
            fit(s_acc[ai * s_maxC + (size_t)r.best], br2, bk, bcc);
            const float need = needFor(r.metric, r.ymin, r.ymax);
            const float range = r.ymax - r.ymin;
            if (propose(r.metric, c.id, c.start, c.len, c.be, (float)bk,
                        (float)(r.y0 + bcc - bk * c.x0),
                        max(need * 0.2f, 0.03f * range), need)) {
                log_i("learner: 0x%04X found in 0x%03X start %u len %u %s (r2 %.4f, n %u) - confirming",
                      r.metric, c.id, c.start, c.len, c.be ? "BE" : "LE", br2, r.bestN);
                r.state = LS_CONFIRM;
            }
        } else if (r.samples > 1500 && r.swings >= 6) {
            r.state = LS_NOT_FOUND;
        }
    }

    for (size_t bi = 0; bi < s_slotsB; bi++) {
        Ref &r = s_br[bi];
        if (!r.metric) continue;
        uint8_t st;
        r.best = -1; r.bestFit = 0; r.bestN = 0;
        const bool mv = r.toggles >= 3 && r.ones >= 8 && r.samples - r.ones >= 8;
        if (alreadyLearned(r.metric))                   st = LS_LEARNED;
        else if (contains(pending, nPending, r.metric)) st = LS_CONFIRM;
        else if (!r.samples || now - r.lastMs > 15000)  st = LS_WAIT_REF;
        else if (!mv)                                   st = LS_NEED_MOVE;
        else                                            st = LS_SEARCHING;

        int best = -1; float bq = 0; bool binv = false;
        const BitAcc *bacc = &s_bacc[bi * s_maxB];
        for (size_t i = 0; i < s_nb; i++) {
            const BitAcc &a = bacc[i];
            if (a.n < Cfg.learnMinN || a.ones < 8 || a.n - a.ones < 8) continue;
            // The switch must have flipped three times while this bit was
            // watched: one flip that a status bit happened to share is not a
            // match.
            if ((uint16_t)(r.toggles - a.tog0) < 3) continue;
            const float p = phi(a);
            if (!(fabsf(p) > bq)) continue;              // would not win: skip the scans
            if (excluded(s_b[i].id, s_b[i].bit, 1, false, r.metric, p < 0 ? -1.0 : 1.0)) continue;
            if (fieldClaimedByOther(s_b[i].id, s_b[i].bit, 1, false, r.metric)) continue;
            bq = fabsf(p); best = (int)i; binv = p < 0;
        }
        if (best >= 0) { r.best = best; r.bestFit = bq; r.bestN = bacc[best].n; }
        if (st == LS_SEARCHING && best >= 0 && bq >= Cfg.learnPhi) {
            const BitCand &b = s_b[best];
            if (propose(r.metric, b.id, b.bit, 1, false, binv ? -1.0f : 1.0f, binv ? 1.0f : 0.0f,
                        0.5f, 1.0f)) {
                log_i("learner: 0x%04X found at 0x%03X bit %u%s (phi %.3f) - confirming",
                      r.metric, b.id, b.bit, binv ? " inverted" : "", bq);
                st = LS_CONFIRM;
            }
        } else if (st == LS_SEARCHING && r.toggles >= 12) {
            st = LS_NOT_FOUND;
        }
        r.state = st;
    }
}

/**
 * @brief "Listen now": publish the best match so far, confirmed or not.
 *
 * If the verifier is already checking a learned signal for this value, that
 * one is simply switched on. Otherwise the best-fitting field is added as a
 * live signal straight away - the user has decided it is good enough.
 */
void doAccept(uint16_t m) {
    Cfg.lock();
    for (const auto &s : Cfg.signals)
        if (s.metricId == m && s.publishes()) {        // a second one would only fight it
            Cfg.unlock();
            log_i("learner: 0x%04X is already read from the bus", m);
            return;
        }
    for (auto &s : Cfg.signals)
        if (s.metricId == m && s.learned && s.mode == SIG_AUTO) {
            s.mode = SIG_ON;
            Cfg.generation++;
            Cfg.requestSave();
            Cfg.unlock();
            log_i("learner: 0x%04X accepted by the user (was being confirmed)", m);
            return;
        }
    Cfg.unlock();

    const bool bit = isBitMetric(m);
    const int slot = findSlot(bit ? s_br : s_ar, bit ? s_slotsB : s_slotsA, m);
    if (slot < 0) { log_w("learner: 0x%04X has no learning data to accept", m); return; }
    if (bit) {
        int best = -1; float bq = 0; bool inv = false;
        const BitAcc *bacc = &s_bacc[(size_t)slot * s_maxB];
        for (size_t i = 0; i < s_nb; i++) {
            const BitAcc &a = bacc[i];
            if (a.n < 10 || !a.ones || a.ones == a.n) continue;
            const float p = phi(a);
            // Not a bit the user or the verifier has turned down for this switch.
            if (excluded(s_b[i].id, s_b[i].bit, 1, false, m, p < 0 ? -1.0 : 1.0)) continue;
            if (fieldClaimedByOther(s_b[i].id, s_b[i].bit, 1, false, m)) continue;
            if (fabsf(p) > bq) { bq = fabsf(p); best = (int)i; inv = p < 0; }
        }
        if (best < 0) { log_w("learner: 0x%04X - no candidate bit yet", m); return; }
        if (propose(m, s_b[best].id, s_b[best].bit, 1, false, inv ? -1.0f : 1.0f,
                    inv ? 1.0f : 0.0f, 0.5f, 1.0f, SIG_ON))
            log_i("learner: 0x%04X accepted by the user: 0x%03X bit %u (phi %.2f)",
                  m, s_b[best].id, s_b[best].bit, bq);
        return;
    }
    const Ref &r = s_ar[slot];
    const float range = r.ymax - r.ymin, need = needFor(m, r.ymin, r.ymax);
    double bk = 0, bcc = 0, br2 = 0; int best = -1;
    const Acc *acc = &s_acc[(size_t)slot * s_maxC];
    for (size_t i = 0; i < s_nc; i++) {
        const Cand &c = s_c[i];
        double r2, k, cc;
        if (!fit(acc[i], r2, k, cc, 10)) continue;   // the user decides: 10 is enough
        if (excluded(c.id, c.start, c.len, c.be, m, k)) continue;
        if (fieldClaimedByOther(c.id, c.start, c.len, c.be, m)) continue;
        if (c.zeroHighRpmMask & nonZeroHighRpmBit(m)) continue;
        // ...but not on a field that cannot be the value, however well it
        // follows it for now (see evaluate()).
        if (fabs(k) > need || tooCoarse(k, need, r)) continue;
        if (best < 0 || (1.0 - r2) < (1.0 - br2) * 0.5) {
            best = (int)i; br2 = r2; bk = k; bcc = cc;
        }
    }
    if (best < 0) { log_w("learner: 0x%04X - no candidate field yet", m); return; }
    const Cand &c = s_c[best];
    if (propose(m, c.id, c.start, c.len, c.be, (float)bk, (float)(r.y0 + bcc - bk * c.x0),
                max(need * 0.2f, 0.03f * range), need, SIG_ON))
        log_i("learner: 0x%04X accepted by the user: 0x%03X start %u len %u (r2 %.3f)",
              m, c.id, c.start, c.len, br2);
}

/**
 * @brief "Request instead": drop the learned signal and never propose its
 *        field for this value again. A signal mapped by hand is switched off
 *        rather than deleted, so the mapping is not lost.
 */
void doUnlearn(uint16_t m) {
    Cfg.lock();
    for (size_t i = 0; i < Cfg.signals.size();) {
        RtSignal &s = Cfg.signals[i];
        if (s.metricId == m && s.learned) {
            exclude(s.canId, s.startBit, s.bitLength, s.bigEndian, m, s.scale, true);
            Cfg.signals.erase(Cfg.signals.begin() + i);
            continue;
        }
        if (s.metricId == m && s.publishes()) s.mode = SIG_OFF;
        i++;
    }
    Cfg.generation++;
    Cfg.requestSave();
    Cfg.unlock();
    for (size_t i = 0; i < s_nLearned; i++)
        if (s_learned[i] == m) s_learned[i] = 0;
    log_i("learner: 0x%04X returned to requests by the user", m);
}

/* ─────────────────────────────────── task ──────────────────────────────── */

/*
 * What the learner costs its core. With PSRAM every value the pollers offer
 * has a slot and each reading is compared with up to 400 fields, every one of
 * them a stride through 1.9 MB of PSRAM; that load was never measured on the
 * board. The task waits only when no reading is queued, so a learner that
 * cannot keep up never waits - and core 0's idle task, which must run at
 * least every 5 s, does not get the core: the task watchdog restarts the
 * master (the car, 2026-12-02 08:47, the engine running; learner_rests).
 */
std::atomic<uint32_t> s_dropped{0};   /**< Readings the queue had no room for.        */
std::atomic<uint32_t> s_rests{0};     /**< Ticks given back with readings waiting.    */
std::atomic<uint8_t>  s_busyPct{0};   /**< Share of the last window spent in a pass.  */
uint32_t s_winMs = 0;                 /**< That window's start...                     */
uint64_t s_winBusyUs = 0;             /**< ...and the time spent working in it.       */
constexpr uint32_t LOAD_WIN_MS = 10000;

void work(const Sample *buf, size_t n, uint32_t &lastDisc, uint32_t &lastEval);

void task(void *) {
    masterWatchStack("learner");
    Sample buf[64];
    uint32_t lastDisc = 0, lastEval = 0;

    for (;;) {
        size_t n = 0;
        if (xQueueReceive(s_q, &buf[0], pdMS_TO_TICKS(250)) == pdTRUE) {
            n = 1;
            while (n < 64 && xQueueReceive(s_q, &buf[n], 0) == pdTRUE) n++;
        }
        const int64_t t0 = esp_timer_get_time();
        work(buf, n, lastDisc, lastEval);
        const uint32_t nowMs = millis();
        s_winBusyUs += (uint64_t)(esp_timer_get_time() - t0);
        if (nowMs - s_winMs >= LOAD_WIN_MS) {
            const uint64_t pct = s_winBusyUs / 10 / (nowMs - s_winMs ? nowMs - s_winMs : 1);
            s_busyPct = (uint8_t)(pct > 100 ? 100 : pct);
            s_winMs = nowMs;
            s_winBusyUs = 0;
        }
        // Readings still waiting: behind. A tick for the rest of core 0 -
        // the idle task above all - before the next batch.
        if (uxQueueMessagesWaiting(s_q)) {
            s_rests++;
            vTaskDelay(1);
        }
    }
}

/** One pass: the commands, then @p n readings, discovery and evaluation when due. */
void work(const Sample *buf, size_t n, uint32_t &lastDisc, uint32_t &lastEval) {
    if (s_resetReq) { s_resetReq = false; resetAll(); }
    Cmd cmd;
    while (xQueueReceive(s_cmdQ, &cmd, 0) == pdTRUE) {
        if (cmd.op == CMD_ACCEPT) doAccept(cmd.metric);
        else                      doUnlearn(cmd.metric);
    }
    if (s_exDirty) saveExclusions();
    if (!Cfg.learnEnabled) return;

    const uint32_t now = millis();
    Census cen;
    if (now - lastDisc >= 2000) { lastDisc = now; discover(cen); swapIn(cen); }

    for (size_t i = 0; i < n; i++) {
        const uint16_t m = buf[i].metric;
        const bool bit = isBitMetric(m);
        int slot = findSlot(bit ? s_br : s_ar, bit ? s_slotsB : s_slotsA, m);
        if (slot < 0) slot = allocSlot(bit, m, watchMoving(m, bit, buf[i].value));
        if (slot < 0) continue;                 // all slots busy; next time
        if (bit) sampleBit(slot, buf[i].value, cen);
        else     sampleAnalog(slot, buf[i].value, cen);
    }
    if (now - lastEval >= 2000) { lastEval = now; evaluate(); }
    if (s_exDirty) saveExclusions();
}

/** Free the tables, from whichever heap they came. */
void freeTables() {
    memFree(s_c); memFree(s_acc); memFree(s_px); memFree(s_b); memFree(s_bacc); memFree(s_pbx); memFree(s_pbv);
    memFree(s_ar); memFree(s_br); memFree(s_apend); memFree(s_bpend);
    s_c = nullptr; s_acc = nullptr; s_px = nullptr; s_b = nullptr; s_bacc = nullptr;
    s_pbx = s_pbv = nullptr;
    s_ar = s_br = nullptr; s_apend = s_bpend = nullptr;
}

/** Per field: its sums for every value, and its value in each held sample;
 *  per bit the same, the held values as two bits per switch; per slot its
 *  value's state and the sample it holds. */
size_t perField(size_t slotsA) { return sizeof(Cand) + slotsA * (sizeof(Acc) + sizeof(float)); }
size_t perBit(size_t slotsB)   { return sizeof(BitCand) + slotsB * sizeof(BitAcc) + (slotsB * 2 + 7) / 8; }
size_t slotBytes(size_t slotsA, size_t slotsB) { return (slotsA + slotsB) * (sizeof(Ref) + sizeof(Pend)); }

/** The tables at s_maxC / s_maxB and the s_slotsA / s_slotsB slots: in PSRAM
 *  (@p ps), or the internal heap. @return false (and nothing kept) if one
 *  would not fit. */
bool allocTables(bool ps) {
    auto take = [ps](size_t n, size_t size) { return ps ? memPsCalloc(n, size) : calloc(n, size); };
    s_bBytes = (s_maxB + 7) / 8;
    s_c     = (Cand *)   take(s_maxC, sizeof(Cand));
    s_acc   = (Acc *)    take(s_maxC * s_slotsA, sizeof(Acc));
    s_px    = (float *)  take(s_maxC * s_slotsA, sizeof(float));
    s_b     = (BitCand *)take(s_maxB, sizeof(BitCand));
    s_bacc  = (BitAcc *) take(s_maxB * s_slotsB, sizeof(BitAcc));
    s_pbx   = (uint8_t *)take(s_bBytes * s_slotsB, 1);
    s_pbv   = (uint8_t *)take(s_bBytes * s_slotsB, 1);
    s_ar    = (Ref *)    take(s_slotsA, sizeof(Ref));
    s_br    = (Ref *)    take(s_slotsB, sizeof(Ref));
    s_apend = (Pend *)   take(s_slotsA, sizeof(Pend));
    s_bpend = (Pend *)   take(s_slotsB, sizeof(Pend));
    if (s_c && s_acc && s_px && s_b && s_bacc && s_pbx && s_pbv && s_ar && s_br && s_apend && s_bpend)
        return true;
    freeTables();
    return false;
}

}  // namespace

/* ─────────────────────────────── public API ────────────────────────────── */

size_t learnerPsramNeed() {
    return MAX_C * perField(NA_PS) + MAX_B * perBit(NB_PS) + slotBytes(NA_PS, NB_PS);
}

void learnerBegin() {
    /*
     * With PSRAM (Mem.h) the tables go there, at their own maximum - 400
     * fields and 400 bits, each with a slot for every value the pollers offer
     * (NA_PS, NB_PS: about 1.9 MB) - leaving 1 MB of it to the rest, and the
     * internal heap keeps all it has. Without (or if PSRAM will not take
     * them), as before: NA_INT values and NB_INT switches at a time, the
     * tables sized to the internal heap that is really free less a reserve
     * for Wi-Fi and the portal, about 80 % to value fields, 20 % to bits.
     */
    bool inPs = false;
    MemStats ms;
    memStats(ms);
    if (ms.psFree) {
        s_slotsA = NA_PS; s_slotsB = NB_PS;
        const size_t budget = ms.psFree > 2 * PS_LEAVE ? ms.psFree - PS_LEAVE : ms.psFree / 2;
        if (budget >= learnerPsramNeed()) {
            s_maxC = MAX_C; s_maxB = MAX_B;
        } else {
            const size_t room = budget > slotBytes(NA_PS, NB_PS) ? budget - slotBytes(NA_PS, NB_PS) : 0;
            s_maxC = constrain((room * 8 / 10) / perField(NA_PS), (size_t)48, MAX_C);
            s_maxB = constrain((room * 2 / 10) / perBit(NB_PS), (size_t)48, MAX_B);
        }
        inPs = allocTables(true);
        if (!inPs) log_w("learner: PSRAM would not take %u KB - sizing to the internal heap",
                         (unsigned)((s_maxC * perField(NA_PS) + s_maxB * perBit(NB_PS)) / 1024));
    }
    if (!inPs) {
        s_slotsA = NA_INT; s_slotsB = NB_INT;
        const size_t freeH  = ESP.getFreeHeap();
        const size_t budget = freeH > HEAP_RESERVE + 30 * 1024 ? freeH - HEAP_RESERVE : 30 * 1024;
        s_maxC = constrain((budget * 8 / 10) / perField(NA_INT), (size_t)48, MAX_C);
        s_maxB = constrain((budget * 2 / 10) / perBit(NB_INT), (size_t)48, MAX_B);
        allocTables(false);
    }
    s_q    = xQueueCreate(96, sizeof(Sample));
    s_cmdQ = xQueueCreate(8, sizeof(Cmd));
    if (!s_c || !s_q || !s_cmdQ) {
        log_e("learner: out of memory - automatic learning disabled");
        freeTables();
        s_slotsA = s_slotsB = 0;
        if (s_q)    vQueueDelete(s_q);
        if (s_cmdQ) vQueueDelete(s_cmdQ);
        s_q = s_cmdQ = nullptr;
        return;
    }
    s_inPsram = inPs;
    resetAll();
    xTaskCreatePinnedToCore(task, "learner", 6144, nullptr, 2, nullptr, 0);
    log_i("learner started: %u fields x %u values, %u bits x %u switches (%u KB %s, %u KB internal left)",
          (unsigned)s_maxC, (unsigned)s_slotsA, (unsigned)s_maxB, (unsigned)s_slotsB,
          (unsigned)((s_maxC * perField(s_slotsA) + s_maxB * perBit(s_slotsB)
                      + slotBytes(s_slotsA, s_slotsB)) / 1024),
          inPs ? "in PSRAM" : "internal", (unsigned)(ESP.getFreeHeap() / 1024));
}

bool learnerInPsram() { return s_inPsram; }

void learnerOnRef(uint16_t metric, float value) {
    if (!s_q || !learnable(metric) || alreadyLearned(metric)) return;
    const Sample s = { metric, value };
    if (xQueueSend(s_q, &s, 0) != pdTRUE) s_dropped++;     // never block the publisher
}

size_t learnerStatusRows() { return s_slotsA + s_slotsB + MAX_LEARNED; }

bool learnerStatusRow(size_t i, LearnView &v) {
    if (i < s_slotsA + s_slotsB) {                          // a slot being worked on
        const bool isBit = i >= s_slotsA;
        const Ref &r = isBit ? s_br[i - s_slotsA] : s_ar[i];
        if (!r.metric) return false;
        v.metric = r.metric; v.state = r.state; v.isBit = isBit;
        v.fit = r.bestFit; v.samples = r.bestN;
        if (isBit) v.progress = min(1.0f, r.toggles / 3.0f);
        else {
            const float need = needFor(r.metric, r.ymin, r.ymax);
            v.progress = 0.5f * min(1.0f, (r.ymax - r.ymin) / need) + 0.5f * min(1.0f, r.swings / 2.0f);
        }
        v.canId = 0; v.start = v.len = 0; v.be = false;
        if (r.best >= 0) {
            if (isBit && (size_t)r.best < s_nb) {
                v.canId = s_b[r.best].id; v.start = s_b[r.best].bit; v.len = 1;
            } else if (!isBit && (size_t)r.best < s_nc) {
                v.canId = s_c[r.best].id; v.start = s_c[r.best].start;
                v.len = s_c[r.best].len; v.be = s_c[r.best].be;
            }
        }
        return true;
    }
    /*
     * Values already read from the bus whose slot has since gone to another
     * value. A learned value frees its slot, so listing slots alone made the
     * portal's count of listening values fall back towards zero as learning
     * went on - the better it worked, the less it seemed to have done.
     */
    const size_t k = i - (s_slotsA + s_slotsB);
    if (k >= s_nLearned) return false;
    const uint16_t m = s_learned[k];
    if (!m) return false;
    for (size_t j = 0; j < s_slotsA; j++) if (s_ar[j].metric == m) return false;  // listed with its slot
    for (size_t j = 0; j < s_slotsB; j++) if (s_br[j].metric == m) return false;
    for (size_t j = 0; j < k; j++) if (s_learned[j] == m) return false;   // listed already
    memset(&v, 0, sizeof(v));
    v.metric = m; v.state = LS_LEARNED; v.isBit = isBitMetric(m);
    v.progress = 1.0f; v.fit = 1.0f;
    return true;
}

size_t learnerStatus(LearnView *out, size_t max) {
    size_t w = 0;
    const size_t rows = learnerStatusRows();
    for (size_t i = 0; i < rows && w < max; i++)
        if (learnerStatusRow(i, out[w])) w++;
    return w;
}

void learnerCounts(uint16_t &fields, uint16_t &bits) {
    fields = (uint16_t)s_nc; bits = (uint16_t)s_nb;
}

void learnerLoad(LearnerLoad &out) {
    out.busyPct = s_busyPct;
    out.dropped = s_dropped;
    out.rests   = s_rests;
}

void learnerReset() { s_resetReq = true; }

/* Queued rather than a single flag, so two quick clicks on two values both
 * happen. */
void learnerAccept(uint16_t metric) {
    const Cmd c = { CMD_ACCEPT, metric };
    if (s_cmdQ) xQueueSend(s_cmdQ, &c, 0);
}
void learnerUnlearn(uint16_t metric) {
    const Cmd c = { CMD_UNLEARN, metric };
    if (s_cmdQ) xQueueSend(s_cmdQ, &c, 0);
}

void learnerForget() {
    Cfg.lock();
    for (size_t i = 0; i < Cfg.signals.size();)
        if (Cfg.signals[i].learned) Cfg.signals.erase(Cfg.signals.begin() + i);
        else i++;
    Cfg.learnExcl.clear();          // everything starts over, rejections included
    Cfg.generation++;
    Cfg.requestSave();
    Cfg.unlock();
    s_nLearned = 0;
    learnerReset();
}
