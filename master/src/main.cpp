/**
 * @file main.cpp
 * @ingroup master
 * @brief CAN Telemetry Bridge — MASTER NODE reference implementation.
 *
 * Architecture (FreeRTOS, ESP32-S3):
 *
 *   ┌─────────────┐   twai_receive   ┌──────────────┐  publishMetric  ┌──────────────┐
 *   │ Vehicle CAN │ ───────────────► │ twaiRxTask   │ ──────────────► │ Metric store │
 *   │  (TWAI +    │                  │ · OBD resp   │                 │ (192 slots,  │
 *   │ SN65HVD230) │ ◄─────────────── │ · RAW table  │                 │  spinlock,   │
 *   └─────────────┘  twai_transmit   │ · verifier   │                 │  per-source  │
 *          ▲                         └──────────────┘                 │  priority)   │
 *          │                                                          └──────┬───────┘
 *   ┌──────┴───────┐  ┌──────────────┐                     ┌────────────────▼──────────┐
 *   │ obdPollTask  │  │ ssm2Task     │  one dialogue       │ broadcastTask (25 Hz)     │
 *   │ 0x7DF PIDs   │  │ 0x7E0 ISO-TP │  at a time (mutex)  │ changed metrics + keep-   │
 *   └──────────────┘  └──────────────┘                     │ alives → ≤28/frame BURST  │
 *                                                          │ → ESP-NOW FF:…FF          │
 *                                                          └───────────────────────────┘
 *
 * The node has ZERO UI knowledge: it never knows what a slave renders.
 * Everything vehicle-specific is in include/CanDecoderConfig.h and the SSM2
 * seed table in MasterConfig.cpp. Full design rationale:
 * MASTER_NODE_BLUEPRINT.md (next to platformio.ini)
 */
#include <Arduino.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/semphr.h>
#include <algorithm>
#include <type_traits>
#include <vector>
#include <LittleFS.h>
#include "driver/twai.h"
#include "driver/gpio.h"
#include "hal/twai_ll.h"
#include "esp_rom_gpio.h"
#include <nvs.h>
#include "soc/gpio_sig_map.h"
#if defined(ESP_PLATFORM)
#include "soc/gpio_reg.h"         // the restart latch (__wrap_esp_restart_noos)
#include "soc/rtc_cntl_reg.h"
#include "hal/twai_hal.h"         // ISR ECC capture (__wrap_twai_hal_get_events)
#endif

#include "MasterPacket.h"
#include "CanDecoderConfig.h"
#include "MasterConfig.h"
#include "Mem.h"
#include "JsonFile.h"
#include "FrameBits.h"
#include "LastSecond.h"
#include "MsClock.h"
#include "MasterTelemetry.h"
#include "Learner.h"
#include "Ssm2.h"
#include "Computers.h"
#include "AirApi.h"
#include "DiagCodes.h"
#include "ObdChip.h"
#include "FwUpdate.h"
#include "DriveLog.h"
#include "PhoneLink.h"
#include "RawRec.h"
#include "Elm327.h"
#include "WebPortal.h"

/**
 * @defgroup master Master Node
 * @brief CAN acquisition and the ESP-NOW broadcaster.
 *
 * Vehicle-specific configuration lives entirely in
 * @ref CanDecoderConfig.h; nothing in this file needs editing to port the
 * bridge to another car.
 * @{
 */

/* ═══════════════════════════ metric store ════════════════════════════════ */

/** @brief Capacity of the master's metric store.
 *
 *  More than @ref TELEMETRY_MAX_METRICS on purpose: the broadcaster splits
 *  the store into multi-frame bursts, so the total channel count is not
 *  limited by the 250-byte ESP-NOW frame.
 */
static constexpr size_t MAX_MASTER_METRICS = 192;

/** A value from a higher-ranked source blocks lower-ranked writers for this
 *  long. Long enough to cover one poll period of the faster source, short
 *  enough that a source going away hands over within half a second. */
/* The hold time is Cfg.sourceHoldMs - editable in the portal. */

/** @brief One parsed channel awaiting broadcast. Small members together: 32
 *         bytes a slot rather than 36, times 192. */
struct MasterMetric {
    uint16_t id;            /**< Metric ID — see @ref MetricIDs.        */
    uint8_t  source;        /**< @ref MetricSource of the last write.   */
    bool     used;          /**< Slot has been claimed.                 */
    bool     everSent;      /**< At least one broadcast has carried it. */
    uint8_t  repeats;       /**< Bursts still to carry its last change. */
    uint8_t  meta;          /**< @ref META_STATE, and its row of THRESHOLD_TABLE + 1 (0: none). */
    float    value;         /**< Latest engineering-unit value.         */
    uint32_t lastUpdateMs;  /**< millis() of the last update, for TTL.  */
    float    sentValue;     /**< Value in the last broadcast.           */
    uint32_t sentMs;        /**< millis() of the last broadcast.        */
    /** The ECU's latest answer for it (OBD-II or SSM2), kept whatever the
     *  source priority let through: the reference learned signals are
     *  checked against, even while one of them is what gets published. */
    float    reqValue;
    uint32_t reqMs;         /**< millis() of that answer; 0 = none yet.  */
};
static_assert(sizeof(MasterMetric) == 32, "MasterMetric grew: 192 of them are static RAM");
/** @name MasterMetric::meta, worked out once, when its slot is claimed
 *  @{ */
static constexpr uint8_t META_STATE  = 0x80;   /**< An on/off value or a position (isStateMetric()). */
static constexpr uint8_t META_LIMITS = 0x7F;   /**< Its row of THRESHOLD_TABLE, counted from 1.      */
/** @} */

/** @brief The metric store, shared between the CAN and broadcast tasks. */
static MasterMetric s_metrics[MAX_MASTER_METRICS] = {};
/** @brief Slots claimed: always the first ones of @ref s_metrics, never given
 *         back - so whoever goes through the store stops there. */
static volatile uint8_t s_metricsUsed = 0;
static_assert(MAX_MASTER_METRICS <= 255, "s_metricsUsed and the index hold a slot number in a byte");
/** @brief Guards @ref s_metrics across the task boundary. */
static portMUX_TYPE s_metricMux = portMUX_INITIALIZER_UNLOCKED;
/** @brief Latest night-mode decision, stamped onto every outgoing entry. */
static volatile bool s_night = false;

/** @name Counters for the 5 s serial heartbeat
 *  @{ */
static volatile uint32_t s_canFramesRx  = 0;  /**< CAN frames received.     */
static volatile uint32_t s_obdResponses = 0;  /**< OBD replies decoded.     */
static volatile uint32_t s_espnowFrames = 0;  /**< Broadcasts accepted.     */
static volatile uint32_t s_espnowFailed = 0;  /**< Broadcasts refused.      */
/**
 * Metric entries actually carried, which is the number that answers "is data
 * flowing". Frames alone are misleading once the broadcaster is change-driven:
 * a quiet bench with five unchanging housekeeping channels produces a handful
 * of keep-alive frames per second, while a running engine produces far more
 * than the old send-everything-every-burst scheme ever did. Counting payload
 * makes that visible instead of alarming.
 */
static volatile uint32_t s_espnowMetrics = 0;
/** millis() of the last CAN frame. Zero means none since boot. */
static volatile uint32_t s_lastCanMs = 0;
/** millis() when the bus last came up: its first frame since boot, or after
 *  BUS_QUIET_MS without one. The settle wait counts from here. */
static volatile uint32_t s_busUpMs = 0;
static volatile uint32_t s_busSession = 0;      /**< Times it came up (0 = never). */
static volatile uint32_t s_settledSession = 0;  /**< The one whose wait is over, */
static volatile uint32_t s_settledAtMs = 0;     /**< ...and since when.          */
/** @} */

/* ═══════════════════════════ evidence log ════════════════════════════════
 *
 * A small persistent record of what the master was doing when the bus misbehaved,
 * so one drive can say which fault it is instead of a shrug. Boot and reset
 * reasons (a brownout at cranking looks nothing like a clean power-on), the bus
 * coming up and settling, every guard trip with the error counters and what we
 * were transmitting at the time, bus-off, and sleep. Kept in a ring on LittleFS
 * (its own file, so it survives a firmware update alongside the config) and shown
 * in the portal's Diagnostics tab.
 *
 * Writing is split in two: evLog() only appends to the RAM ring under a spinlock
 * (safe from any task, no I/O), and loop() flushes the ring to flash when it is
 * dirty - so the CAN receive path never touches the filesystem.
 */
enum EvType : uint8_t {
    EV_BOOT = 0,     /**< a = esp_reset_reason(), b = cfg version.            */
    EV_BUS_UP,       /**< the bus produced its first frame (a = session).     */
    EV_SETTLE_END,   /**< the settle wait ended; requests allowed.            */
    EV_TX_TRIP,      /**< bus guard: errors during our own frames (a = count).*/
    EV_RX_TRIP,      /**< receive-error guard: we were corrupting frames (a=REC).*/
    EV_BUS_OFF,      /**< the controller went bus-off.                        */
    EV_SLEEP,        /**< entering deep sleep.                                */
    EV_RESUME,       /**< the guard was cleared from the portal.              */
    EV_TYPE_COUNT
};

/** What the master was transmitting when an event happened, as a bitmask, so a
 *  burst can be pinned to what provoked it. */
static uint8_t diagActivityMask();

struct EvRecord {
    uint32_t ms;    /**< millis() when it happened.                 */
    uint8_t  type;  /**< @ref EvType.                               */
    uint8_t  act;   /**< diagActivityMask() at the time.            */
    uint16_t a;     /**< Type-specific (reset reason, error count). */
    uint16_t b;     /**< Type-specific.                             */
};

static constexpr size_t EV_MAX = 48;
static EvRecord s_ev[EV_MAX] = {};
static volatile uint8_t s_evHead = 0;    /**< Next write slot.        */
static volatile uint8_t s_evCount = 0;   /**< Records held (<= EV_MAX).*/
static portMUX_TYPE s_evMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool    s_evDirty     = false;
static volatile bool    s_evUrgent    = false;
static volatile uint8_t s_evBusOffRun = 0;
/** One writer of the file at a time: loop() flushes it, and the sleep path
 *  flushes it from the housekeeping task. */
static SemaphoreHandle_t s_evSaveMutex = nullptr;
static constexpr const char *EV_PATH = "/evlog.json";
static constexpr const char *EV_TMP  = "/evlog.tmp";

/** Append one event to the RAM ring. No I/O: loop() writes it to flash. */
static void evLog(uint8_t type, uint16_t a = 0, uint16_t b = 0) {
    const uint32_t now = millis();
    const uint8_t act = diagActivityMask();
    portENTER_CRITICAL(&s_evMux);
    EvRecord &r = s_ev[s_evHead];
    r.ms = now; r.type = type; r.act = act; r.a = a; r.b = b;
    s_evHead = (uint8_t)((s_evHead + 1) % EV_MAX);
    if (s_evCount < EV_MAX) s_evCount++;
    if (type == EV_BUS_OFF) {
        if (s_evBusOffRun < 255) s_evBusOffRun = s_evBusOffRun + 1;
        if (s_evBusOffRun <= 3 || b != 0) s_evUrgent = true;
    } else {
        s_evBusOffRun = 0;
        s_evUrgent = true;
    }
    s_evDirty = true;
    portEXIT_CRITICAL(&s_evMux);
    rawRecEvent(type, a, b);         // in a raw recording too, where it happened
    if (type == EV_BUS_OFF) rawRecTrigger(BBW_BUSOFF);   // the black box keeps it, if bb_events says so
}

/** Load the ring from flash at boot, oldest first, so history survives a reset. */
static void evLoad() {
    File f = LittleFS.open(EV_PATH, "r");
    if (!f && LittleFS.exists(EV_TMP)) f = LittleFS.open(EV_TMP, "r");
    if (!f) return;
    JsonDocument d(memJson());
    JsonFileReader rd(f);
    const DeserializationError err = deserializeJson(d, rd);
    f.close();
    if (err || !d.is<JsonArrayConst>()) return;
    for (JsonVariantConst v : d.as<JsonArrayConst>()) {
        if (!v.is<JsonArrayConst>()) continue;
        JsonArrayConst rec = v.as<JsonArrayConst>();
        if (rec.size() < 5) continue;
        EvRecord &r = s_ev[s_evHead];
        r.ms   = rec[0] | 0u;
        r.type = (uint8_t)(rec[1] | 0);
        r.act  = (uint8_t)(rec[2] | 0);
        r.a    = (uint16_t)(rec[3] | 0);
        r.b    = (uint16_t)(rec[4] | 0);
        s_evHead = (uint8_t)((s_evHead + 1) % EV_MAX);
        if (s_evCount < EV_MAX) s_evCount++;
    }
}

/** Copy the ring oldest-first into @p out. */
static size_t evSnapshot(EvRecord *out, size_t max) {
    portENTER_CRITICAL(&s_evMux);
    const uint8_t n = s_evCount;
    const uint8_t start = (uint8_t)((s_evHead + EV_MAX - n) % EV_MAX);
    size_t w = 0;
    for (uint8_t i = 0; i < n && w < max; i++)
        out[w++] = s_ev[(start + i) % EV_MAX];
    portEXIT_CRITICAL(&s_evMux);
    return w;
}

/** Flush the ring to flash (atomic tmp+rename, like the config). */
static void evSaveNow() {
    if (!s_evSaveMutex) return;
    xSemaphoreTake(s_evSaveMutex, portMAX_DELAY);
    static EvRecord snap[EV_MAX];
    const size_t n = evSnapshot(snap, EV_MAX);
    JsonDocument d(memJson());
    JsonArray arr = d.to<JsonArray>();
    for (size_t i = 0; i < n; i++) {
        JsonArray r = arr.add<JsonArray>();
        r.add(snap[i].ms); r.add(snap[i].type); r.add(snap[i].act);
        r.add(snap[i].a);  r.add(snap[i].b);
    }
    {
        const FlashWrite writing;                    // it holds the CAN interrupt off
        File f = LittleFS.open(EV_TMP, "w");
        if (f) {
            const size_t expected = measureJson(d);
            size_t written;
            {
                JsonFileWriter w(f);
                serializeJson(d, w);
                w.flush();
                written = w.written();
            }
            f.close();
            if (!written || written != expected) {
                LittleFS.remove(EV_TMP);              // a short write never replaces the log
            } else if (!LittleFS.rename(EV_TMP, EV_PATH)) {
                LittleFS.remove(EV_PATH);
                LittleFS.rename(EV_TMP, EV_PATH);
            }
        }
    }
    xSemaphoreGive(s_evSaveMutex);
}

/** Called from loop(): write the ring to flash when it changed, at most every
 *  few seconds - and during an unguarded bus-off storm (hundreds of consecutive
 *  EV_BUS_OFF events), at most once a minute so repeated LittleFS sector erases
 *  do not stall the TWAI RX interrupt and overflow the 64-byte hardware FIFO. */
static void evService() {
    static uint32_t lastSave = 0;
    if (!s_evDirty) return;
    const uint32_t minGap = s_evUrgent ? 3000u : 60000u;
    if (lastSave && millis() - lastSave < minGap) return;
    portENTER_CRITICAL(&s_evMux);
    s_evDirty  = false;
    s_evUrgent = false;
    portEXIT_CRITICAL(&s_evMux);
    lastSave = millis();
    evSaveNow();
}

/** Human-readable event names, shared by the serial log and the portal. */
static const char *evName(uint8_t type) {
    static const char *N[] = { "boot", "bus-up", "settled", "tx-guard-trip",
                               "rx-guard-trip", "bus-off", "sleep", "resume" };
    return type < EV_TYPE_COUNT ? N[type] : "?";
}

/*
 * The metric store's index: metric ID -> slot + 1, open addressing. Every
 * publish and every lookup went through a scan of the 192 slots - the
 * firmware's busiest function, 16 % of all its work in the simulator's drive
 * (callgrind, 2026-12-04). Slots are claimed under s_metricMux and never given
 * back, so entries are only ever added; at most 192 in 256 keeps every probe
 * short and always ends at an empty entry. 256 bytes.
 */
static uint8_t s_slotIndex[256] = {};
static inline uint8_t slotHash(uint16_t id) { return (uint8_t)(((uint32_t)id * 0x9E37u) >> 8); }

static MasterMetric *findSlot(uint16_t id) {
    uint8_t h = slotHash(id);
    for (size_t n = 0; n < sizeof s_slotIndex; n++, h++) {     // h wraps at 256
        const uint8_t e = s_slotIndex[h];
        if (!e) return nullptr;
        MasterMetric &m = s_metrics[e - 1];
        if (m.id == id) return &m;
    }
    return nullptr;
}

/** @brief Enter a newly claimed slot in the index (under s_metricMux). */
static void indexSlot(const MasterMetric *m) {
    const uint8_t slot1 = (uint8_t)(m - s_metrics + 1);
    uint8_t h = slotHash(m->id);
    for (size_t n = 0; n < sizeof s_slotIndex; n++, h++)
        if (!s_slotIndex[h]) { s_slotIndex[h] = slot1; return; }
}

/**
 * @brief Physical-range guard for raw CAN signals: inherently non-negative
 *        quantities (MAF, RPM, speed, MAP, voltages, levels) must never let a
 *        bad offset, DFCO drop-to-zero, or signed-float glitch overwrite a
 *        live OBD-II/SSM2 reading.
 * @return true when @p id may be negative at all.
 */
static bool metricRawPlausible(uint16_t id) {
    switch (id) {
        case METRIC_ID_MAF:
        case METRIC_ID_RPM:
        case METRIC_ID_SPEED:
        case METRIC_ID_BATT_VOLTAGE:
        case METRIC_ID_FUEL_RATE:
            return false;
        default:
            return true;
    }
}

static SemaphoreHandle_t s_bcastWake = nullptr;
static inline bool isStateMetric(uint16_t id) {
    return (id & 0xFF00) == 0x1200 || (id & 0xFF00) == 0x2100 || id == METRIC_ID_GEAR_LEVER ||
           id == METRIC_ID_GEAR_MANUAL;
}

/**
 * @brief How old @p stamp is at @p now, both millis().
 *
 * Another task may have stamped since the clock was read - the receive task
 * runs on the other core. That is an age of 0; the plain difference is 49 days:
 * a value just heard was "older than hold_ms" and gave way to a derived one, was
 * left out of a broadcast, or logged as not known (`stamp_races`).
 */
static inline uint32_t ageAt(uint32_t now, uint32_t stamp) {
    const uint32_t d = now - stamp;
    return d > 0xFFFFFFFFu - 60000u ? 0 : d;       // newer than now by up to a minute
}

/** @brief A value's MasterMetric::meta. */
static uint8_t metaOf(uint16_t id) {
    static_assert(sizeof THRESHOLD_TABLE / sizeof THRESHOLD_TABLE[0] <= META_LIMITS, "a row fits META_LIMITS");
    const uint8_t state = isStateMetric(id) ? META_STATE : 0;
    uint8_t row = 0;
    for (const auto &t : THRESHOLD_TABLE) {
        row++;
        if (t.metric_id == id) return state | row;
    }
    return state;
}

/** What publishLocked() leaves to be done once the lock is let go. */
enum : uint8_t { PUB_WAKE = 1, PUB_FULL = 2 };
static volatile uint16_t s_metricRefused = 0;     /**< The last value there was no room for. */

/** @brief @p id's slot, a new one for a value not seen before (under
 *         s_metricMux). A slot is never given back or moved, so whoever comes
 *         again and again may remember where it is.
 *  @return nullptr when there is no room for a new value. */
static MasterMetric *slotLocked(uint16_t id) {
    MasterMetric *slot = findSlot(id);
    if (slot) return slot;
    if (s_metricsUsed >= MAX_MASTER_METRICS) { s_metricRefused = id; return nullptr; }
    slot = &s_metrics[s_metricsUsed];
    slot->used = true; slot->id = id;
    slot->everSent = false; slot->repeats = 0; slot->source = SRC_NONE;
    slot->reqMs = 0;
    slot->meta = metaOf(id);
    s_metricsUsed = s_metricsUsed + 1;
    indexSlot(slot);
    return slot;
}

/**
 * @brief One value into its slot (under s_metricMux).
 * @return PUB_WAKE: an on/off value or a position changed, which the
 *         broadcaster sends at once; PUB_FULL: there was no slot for it.
 */
static uint8_t storeLocked(MasterMetric *slot, float value, uint8_t source, uint32_t now) {
    if (!slot) return PUB_FULL;
    if (source == SRC_OBD || source == SRC_SSM) {
        slot->reqValue = value;
        slot->reqMs    = now ? now : 1;
    }
    /*
     * Source priority. A raw broadcast frame at 50 Hz must not be
     * overwritten by the same quantity from a 5 Hz OBD poll a moment
     * later - the needle would jitter between two sample clocks. So a
     * lower-ranked writer yields while a higher-ranked one is fresh.
     */
    if (slot->source > source && ageAt(now, slot->lastUpdateMs) < Cfg.sourceHoldMs) return 0;
    const bool wake    = (slot->meta & META_STATE) && (!slot->everSent || slot->value != value);
    slot->value        = value;
    slot->source       = source;
    slot->lastUpdateMs = now;
    return wake ? PUB_WAKE : 0;
}
static inline uint8_t publishLocked(uint16_t id, float value, uint8_t source, uint32_t now) {
    return storeLocked(slotLocked(id), value, source, now);
}

/** @brief ...and what is left to do after it, for one value or several. */
static void publishDone(uint8_t todo) {
    if ((todo & PUB_WAKE) && s_bcastWake) xSemaphoreGive(s_bcastWake);
    // Store full: say so once, rather than a value that silently never shows.
    static volatile bool s_storeFullTold = false;
    if ((todo & PUB_FULL) && !s_storeFullTold) {
        s_storeFullTold = true;
        log_w("metrics: store full (%u values) - 0x%04X and any other new value are not published",
              (unsigned)MAX_MASTER_METRICS, s_metricRefused);
    }
}

/** A NaN would defeat the broadcaster's change test (NaN != NaN) and go out
 *  every burst; and see metricRawPlausible(). */
static inline bool publishable(uint16_t id, float value, uint8_t source) {
    return isfinite(value) && (value >= 0.0f || source != SRC_RAW || metricRawPlausible(id));
}

static void publishMetricAt(uint16_t id, float value, uint8_t source, uint32_t now) {
    if (!publishable(id, value, source)) return;
    portENTER_CRITICAL(&s_metricMux);
    const uint8_t todo = publishLocked(id, value, source, now);
    portEXIT_CRITICAL(&s_metricMux);
    if (todo) publishDone(todo);
    // Every requested value is a reference the learner can match the bus
    // against - that is how requests teach the master to stop requesting.
    // Not where the row asked to be left out ("learn": false).
    if ((source == SRC_OBD || source == SRC_SSM) && !Cfg.noLearnHas(id)) learnerOnRef(id, value);
}

/**
 * Values worked out together and stored together: one lock and one wake-up of
 * the broadcaster for all of them (masterUpdateDerived(), gDerive()).
 */
class DerivedBatch {
public:
    explicit DerivedBatch(uint32_t now) : _now(now) {}
    ~DerivedBatch() { flush(); }
    DerivedBatch(const DerivedBatch &) = delete;
    DerivedBatch &operator=(const DerivedBatch &) = delete;
    void add(uint16_t id, float value) {
        if (!publishable(id, value, SRC_DERIVED)) return;
        if (_n == ROOM) flush();
        _e[_n++] = { id, value };
    }
    void flush() {
        if (!_n) return;
        uint8_t todo = 0;
        portENTER_CRITICAL(&s_metricMux);
        for (uint8_t i = 0; i < _n; i++) todo |= publishLocked(_e[i].id, _e[i].value, SRC_DERIVED, _now);
        portEXIT_CRITICAL(&s_metricMux);
        _n = 0;
        if (todo) publishDone(todo);
    }
private:
    static constexpr uint8_t ROOM = 12;
    struct { uint16_t id; float value; } _e[ROOM];
    uint8_t  _n = 0;
    uint32_t _now;
};

void publishMetric(uint16_t id, float value, uint8_t source) {
    publishMetricAt(id, value, source, millis());
}

bool metricLookup(uint16_t id, float &value, uint32_t &ageMs, uint8_t &source) {
    bool ok = false;
    portENTER_CRITICAL(&s_metricMux);
    const MasterMetric *m = findSlot(id);
    if (m) {
        value  = m->value;
        ageMs  = millis() - m->lastUpdateMs;
        source = m->source;
        ok = true;
    }
    portEXIT_CRITICAL(&s_metricMux);
    return ok;
}

void metricLookupBatch(const uint16_t *ids, float *values, uint32_t *ages, size_t n) {
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_metricMux);
    for (size_t i = 0; i < n; i++) {
        const MasterMetric *m = findSlot(ids[i]);
        if (m) {
            values[i] = m->value;
            ages[i]   = ageAt(now, m->lastUpdateMs);
        } else {
            values[i] = NAN;
            ages[i]   = 0xFFFFFFFFu;
        }
    }
    portEXIT_CRITICAL(&s_metricMux);
}

bool metricCoveredAbove(uint16_t id, uint8_t below, uint32_t maxAgeMs) {
    bool covered = false;
    portENTER_CRITICAL(&s_metricMux);
    const MasterMetric *m = findSlot(id);
    if (m) covered = m->source > below && millis() - m->lastUpdateMs < maxAgeMs;
    portEXIT_CRITICAL(&s_metricMux);
    return covered;
}

/**
 * @brief Map a value onto its wire flags.
 * @param limits Its row of @ref THRESHOLD_TABLE, counted from 1 (0: it has none).
 * @param v      Value to classify.
 * @return @ref METRIC_FLAG_VALID plus any warning/critical/night bits. A NAN
 *         bound in the table disables that comparison.
 */
static uint8_t computeFlags(uint8_t limits, float v) {
    uint8_t flags = METRIC_FLAG_VALID;
    if (limits) {
        const ThresholdDef &t = THRESHOLD_TABLE[limits - 1];
        if ((!isnan(t.crit_low)  && v <= t.crit_low) ||
            (!isnan(t.crit_high) && v >= t.crit_high))
            flags |= METRIC_FLAG_CRITICAL;
        else if ((!isnan(t.warn_low)  && v <= t.warn_low) ||
                 (!isnan(t.warn_high) && v >= t.warn_high))
            flags |= METRIC_FLAG_WARNING;
    }
    if (s_night) flags |= METRIC_FLAG_NIGHT;
    return flags;
}

/* ═══════════════════════ diagnostics arbitration ═════════════════════════
 *
 * Both engines transmit to the ECU and both listen on 0x7E8. Left to
 * themselves they would interleave on the bus, and an OBD single-frame reply
 * landing in the middle of an SSM2 multi-frame exchange corrupts both. So a
 * mutex serialises dialogues, and the arbiter decides which engine runs at
 * all: in AUTO the order is listen, then OBD-II, then SSM2 (see
 * diagSsmWanted below). Each engine skips whatever a better-ranked source
 * already delivers, so no value is asked for twice.
 */
static SemaphoreHandle_t s_busMutex   = nullptr;
static volatile uint8_t  s_ssmAnswers = 0;   /**< 0 unknown, 1 yes, 2 no. */
static volatile uint8_t  s_obdAnswers = 0;
static volatile bool     s_obdActive  = false;

/** No frame for this long and the bus counts as down (car off, or wiring). */
static constexpr uint32_t BUS_QUIET_MS = 2000;

bool diagBusAlive() {
    const uint32_t last = s_lastCanMs;
    return last && millis() - last < BUS_QUIET_MS;
}

/**
 * Nothing heard for this long and nothing is sent. A running car puts a frame
 * on the bus every millisecond or so, and every request is answered within
 * P2CAN (50 ms), so a quarter second of silence means the car has gone off -
 * or our receiver has. Either way a frame of ours would be on wires nobody is
 * listening to: unacknowledged, retransmitted back to back by the controller
 * (an error-passive sender's acknowledgement errors never put it bus-off),
 * the kind of traffic that wakes sleeping modules. busGuardTask aborts one
 * already queued once this much has passed.
 */
static constexpr uint32_t TX_LIVE_MS = 250;
static bool heardWithin(uint32_t ms) {
    const uint32_t last = s_lastCanMs;
    return last && millis() - last < ms;
}
bool masterHeardWithin(uint32_t ms) { return heardWithin(ms); }

static volatile bool s_obdSettled = false;   /**< One full OBD pass done. */
bool diagObdSettled() { return s_obdSettled; }

/*
 * AUTO is "listen, then OBD-II, then SSM2". OBD-II always runs (it skips any
 * PID a broadcast frame already delivers). SSM2 starts only once OBD-II has
 * finished a full pass - so it can see what OBD-II covers and ask for the
 * rest - or once OBD-II has proved the ECU will not answer it at all.
 */
/*
 * Which car this is (Vehicle.cpp: the fork this build is, and the make its
 * VIN names). SSM2 is Subaru's own protocol - another make's engine computer
 * may refuse its requests, ignore them, or read them as something else - so in
 * Auto a generic build asks it only of a Subaru, or of a car whose VIN it has
 * not read yet, and that only until the engine computer refuses SSM2's opening
 * question or leaves it unanswered three times. A Subaru fork always asks.
 */
static volatile uint8_t  s_ssmInitMisses = 0;
static volatile bool     s_ssmNotHere    = false;  /**< This drive: no SSM2.   */
static volatile uint32_t s_ssmNotHereSession = 0;  /**< ...the bus session it was decided in. */
void diagSsmInitFailed(bool refused) {
    if (vehicleIsSubaru()) return;
    if (!refused && ++s_ssmInitMisses < 3) return;
    if (!s_ssmNotHere)
        log_i("SSM2: the engine computer does not speak it (%s) - not asked again until the car is next started",
              refused ? "it refused" : "three times unanswered");
    s_ssmNotHere = true;
    s_ssmNotHereSession = s_busSession;
}
/** A new drive (the bus came up again): an engine computer that was not
 *  ready for SSM2 last time gets its three questions again. */
static bool ssmNotHereNow() {
    if (s_ssmNotHere && s_busSession != s_ssmNotHereSession) {
        s_ssmNotHere = false;
        s_ssmInitMisses = 0;
    }
    return s_ssmNotHere;
}

bool diagSsmWanted() {
    switch (Cfg.diagMode) {
        case DIAG_MODE_SSM: case DIAG_MODE_BOTH: return true;
        case DIAG_MODE_AUTO:
            // Another make by its VIN, or one whose engine computer would not
            // answer SSM2: OBD-II alone.
            if (!vehicleIsSubaru() && (Cfg.vin[0] || ssmNotHereNow())) return false;
            return s_obdAnswers == 2 || s_obdSettled;
        default: return false;
    }
}

/** In Auto, SSM2 left out on this car: another make by its VIN, or (not known
 *  to be a Subaru) an engine computer that refused it or left it unanswered.
 *  For the portal; a Subaru fork never is. */
bool diagSsmGated() {
    return Cfg.diagMode == DIAG_MODE_AUTO && !vehicleIsSubaru() && (Cfg.vin[0] || s_ssmNotHere);
}

bool diagObdWanted() {
    // A car read through the OBD chip (ObdChip.h) has no CAN on its port: the
    // CAN poller stands down. Never true without chip_on.
    if (obdChipReading()) return false;
    switch (Cfg.diagMode) {
        case DIAG_MODE_OBD: case DIAG_MODE_BOTH: return true;
        case DIAG_MODE_AUTO: return true;
        default: return false;
    }
}

void diagReportSsm(bool answered) { s_ssmAnswers = answered ? 1 : 2; }
void diagReportObd(bool answered) { s_obdAnswers = answered ? 1 : 2; }

/* ═══════════════════════════════ bus guard ═══════════════════════════════
 *
 * In normal mode the controller does more than transmit: it also ACKs every
 * frame and, when it sees a bit or stuff error, signals it with an error
 * frame - which destroys the frame in flight for EVERY module. If our link
 * is marginal (a missing ground, the module's own 120 ohm terminator left
 * fitted, a sample point the bus dislikes) that turns us into a source of
 * errors for the whole car, and other modules log CAN faults.
 *
 * So errors are watched and attributed, the moment they happen (the driver
 * raises an alert): an error counts against us only when our transmit error
 * counter rose with it, which the controller does for errors in frames it was
 * sending and nothing else. (An earlier version also blamed us for any error
 * within 5 ms of one of our frames. With SSM2 and OBD-II running we transmit
 * about every 5 ms, so that blamed us for nearly every error on the bus: in
 * simulation, two unrelated errors a second tripped the guard three times and
 * silenced the master for errors it did not cause.) Three of ours in ten
 * seconds pause every request for 30 s, and so does going bus-off. A third
 * pause in one session puts the controller into listen-only mode, where it
 * cannot drive the bus at all, until the user resumes from the portal, turns
 * the guard off, or the master sleeps and wakes.
 *
 * The controller's mode always follows the settings: listen-only in SILENT,
 * after the guard gave up, or while the bus settles after coming up (see
 * settleLeft), normal otherwise - switched live, no reboot.
 */
static volatile uint32_t s_errWhileTx   = 0;
static volatile uint32_t s_errIdle      = 0;
/** A pause is a start and a length, not an end time: compared as elapsed
 *  time it stays right across the millis() wrap (an end time of 0 compared
 *  as signed would read as "paused" once the uptime passed 24.8 days). */
static volatile uint32_t s_guardPauseAt = 0;
static volatile uint32_t s_guardPauseMs = 0;
static volatile uint8_t  s_guardTrips   = 0;
static volatile bool     s_guardSilent  = false;
/** The receive-error guard's own listen-only latch. Separate from s_guardSilent
 *  so it protects even with the (transmit-side) bus guard turned off - which is
 *  how the car is configured - and clears on its own setting, not the guard's. */
static volatile bool     s_rxGuardSilent = false;
/** Bus-off storm circuit-breaker: >= BO_STORM_MAX bus-offs within
 *  BO_STORM_WIN_MS latches listen-only - only while the bus guard or the
 *  receive-error guard is on. With both off the owner has taken the risk and
 *  the master never stops asking by itself (no latch, no backoff:
 *  `busoff_guards_off`),
 *  preventing hundreds of consecutive bus-offs (P1718 risk). Cleared by
 *  diagGuardReset() (portal Resume). */
static volatile bool     s_busOffStorm   = false;
static constexpr uint32_t BO_STORM_WIN_MS = 30000;
static constexpr uint8_t  BO_STORM_MAX    = 3;
static volatile uint32_t s_boBackoffAt   = 0;
static volatile uint32_t s_boBackoffMs   = 0;
static volatile uint8_t  s_boBackoffStep = 0;
static volatile bool     s_boStormReset  = false;   /**< Reset busGuardTask's storm history. */
static volatile bool     s_twaiReinstall = false;   /**< RX task reinstalls TWAI. */
static volatile bool     s_twaiWantSilent = false;  /**< ...in this mode.        */
static volatile bool     s_twaiSilentNow  = false;  /**< Mode actually installed. */
static volatile bool     s_twaiShutdown   = false;  /**< Sleep: RX task removes it. */
static volatile bool     s_twaiDown       = false;  /**< ...and it has.            */
/** Held around anything that stops, starts or reinstalls the driver, so the
 *  bus-off recovery can never restart a controller that is being replaced. */
static SemaphoreHandle_t s_twaiCtl = nullptr;
/** Held around every change to the controller's registers or driver - the
 *  reinstall, the bus-off restart and the passive-mode TEC top-up. Unlike
 *  s_twaiCtl it is never held while waiting for an alert, so a lower-priority
 *  request task gets it at once. Order: s_twaiCtl before s_twaiReg. */
static SemaphoreHandle_t s_twaiReg = nullptr;

/** The tasks whose stack headroom the portal and the heartbeat report: an
 *  overflow is a panic, and a panic is a restart in the middle of a drive. */
static struct { TaskHandle_t h; const char *name; uint16_t size; } s_tasks[] = {
    { nullptr, "twai_rx", 6144 }, { nullptr, "obd_poll", 4096 }, { nullptr, "broadcast", 6144 },
    { nullptr, "housekeep", 4096 }, { nullptr, "busguard", 4096 }, { nullptr, "loopTask", 12 * 1024 },
    // Started by their own modules, which report in with masterWatchStack():
    // these four were never watched, and stacks are 61 KB of the heap - the
    // figures say which of them could be smaller.
    { nullptr, "ssm2", 6144 }, { nullptr, "codes", 6144 }, { nullptr, "learner", 6144 },
    { nullptr, "drivelog", 6144 },
    // The raw recorder: 4 KB, 6 with a black box (it writes the saved one
    // through LittleFS) - it says which. Never reported before: its name was
    // not in this table.
    { nullptr, "rawrec", 4096 },
    { nullptr, "elm327", 6144 },
    { nullptr, "chip", 5120 },          // ObdChip.cpp, only with chip_on
    { nullptr, "phone", 4096 },         // PhoneLink.cpp, only with phone_link
};

void masterWatchStack(const char *name, uint16_t size) {
    for (auto &t : s_tasks)
        if (!t.h && !strcmp(t.name, name)) {
            t.h = xTaskGetCurrentTaskHandle();
            if (size) t.size = size;
            return;
        }
}

size_t masterStacks(StackView *out, size_t max) {
    size_t w = 0;
    for (const auto &t : s_tasks) {
        if (!t.h || w >= max) continue;
        out[w++] = { t.name, t.size, (uint32_t)uxTaskGetStackHighWaterMark(t.h) };   // bytes on ESP-IDF
    }
    return w;
}

/** @brief Milliseconds of guard pause left (0 = not paused). */
static uint32_t guardPauseLeft() {
    const uint32_t len = s_guardPauseMs, elapsed = millis() - s_guardPauseAt;
    return elapsed < len ? len - elapsed : 0;
}

/** @brief Milliseconds of exponential post-bus-off TX backoff left (0 = ready). */
static uint32_t boBackoffLeft() {
    const uint32_t len = s_boBackoffMs, elapsed = millis() - s_boBackoffAt;
    return elapsed < len ? len - elapsed : 0;
}

/**
 * @brief The settle wait: listen only for Cfg.startDelayS after the bus comes
 *        up (BUS_SETTLE_S explains why). Milliseconds left, 0 = over or off.
 *
 * Counted from the bus, not from boot. On the always-live OBD port the master
 * is often already awake when the car is switched on - it was restarted
 * within sleep_idle_s of being switched off - and the bus needs the time just
 * as much then. While the bus is quiet the whole wait is still ahead, so the
 * controller stays listen-only until the car wakes.
 *
 * The setting is read live, so a wait in progress can be lengthened,
 * shortened, or ended with 0. Once a wait is over it stays over until the bus
 * next goes quiet and comes back: raising the setting mid-drive never
 * silences a running bus.
 *
 * @param graceMs Count this much longer: the controller takes a moment to
 *        switch back to normal after the wait (see masterGetStats).
 */
static uint32_t settleLeft(uint32_t graceMs = 0) {
    // The RX task writes s_busUpMs, s_busSession and then s_lastCanMs.
    // Reading them in the reverse order, and the clock last, never pairs a
    // new frame time with the previous bus-up - which would end the wait at
    // once.
    const uint32_t last    = s_lastCanMs;
    const uint32_t session = s_busSession;
    const uint32_t up      = s_busUpMs;
    const uint32_t now     = millis();
    const uint32_t len     = Cfg.startDelayS * 1000UL;
    if (!session || now - last >= BUS_QUIET_MS) return len;   // all still ahead
    if (s_settledSession != session) {
        const uint32_t since = now - up;
        if (since < len) return len - since;
        // Over. Any task may note it: each writes the session it saw, so a
        // late write can never mark a newer session as settled.
        s_settledAtMs    = now;
        s_settledSession = session;
    }
    const uint32_t after = now - s_settledAtMs;
    return after < graceMs ? graceMs - after : 0;
}

/* ═══════════════ a quiet OBD port (gateway cars) and the supply ══════════════
 *
 * Some cars' OBD port carries nothing until a tester asks: a gateway between
 * it and the car's own buses passes the diagnostic answers only. To the master
 * such a car is always off, and "Off means off" sends nothing - so obd_wake
 * (MasterConfig.h) lets it ask a quiet port, but only on evidence that the car
 * is on which is not the bus: the supply on vbat_pin at the alternator's
 * voltage (1), or the master's own power on a switched supply (2). 0 - the
 * default, and the owner's - is "Off means off" as it always was: s_quietUpMs
 * stays 0 and every check below reads as before.
 *
 * While it is on: diagGuardOk() and the OBD-II poller do not wait for traffic
 * (they would wait for ever); the settle wait counts from the moment it came
 * on, not from the first frame (on such a car the first frame is the answer to
 * the first question, and a wait counted from it would stop the asking that
 * keeps the answers coming); the master does not sleep. busGuardTask still
 * aborts a frame of ours that nobody acknowledges. With obd_wake 1 the master
 * also wakes from sleep every VBAT_WAKE_S to look at the supply, and goes
 * straight back to sleep while the engine is off (setup()).
 */
static constexpr uint32_t VBAT_WAKE_S = 30;
static volatile float    s_vbat          = NAN;   /**< The supply, V (NAN: not wired). */
static volatile bool     s_engineByVolts = false; /**< At the charging voltage.        */
static volatile uint32_t s_quietUpMs     = 0;     /**< Asking a quiet port came on (0: off). */

/** The supply now, from vbat_pin through its divider (NAN when not wired). */
static float vbatReadNow() {
    if (Cfg.vbatPin < 0) return NAN;
    uint32_t mv = 0;
    for (int i = 0; i < 4; i++) mv += analogReadMilliVolts((uint8_t)Cfg.vbatPin);
    return mv / 4.0f / 1000.0f * Cfg.vbatDiv;
}

/** obd_wake allows asking a quiet port, now. */
static bool quietPortWanted() {
    switch (Cfg.obdWake) {
        case 1: return s_engineByVolts;
        case 2: return true;
        default: return false;
    }
}

/** housekeepingTask, every 250 ms: the supply and what it says. The engine runs
 *  once the supply has held the charging voltage 2 s, and has stopped once it
 *  has been 0.4 V under it for 10 s (a heavy load at idle dips it). */
static void quietPortTick() {
    static uint32_t lastMs = 0, aboveAt = 0, belowAt = 0;
    static bool above = false, below = false;      // flags, not a 0 stamp: any ms may be 0
    // Neither asked for nor wired - the default, the owner's: nothing to do,
    // not even a look at the clock (the task runs exactly as it always did).
    if (!Cfg.obdWake && Cfg.vbatPin < 0 && !s_quietUpMs && !s_engineByVolts && !above && !below) return;
    const uint32_t now = millis();
    if (now - lastMs < 250) return;
    lastMs = now;
    if (Cfg.vbatPin >= 0) {
        const float v = vbatReadNow();
        const float was = s_vbat;
        const float f = isnan(was) ? v : was + 0.3f * (v - was);
        s_vbat = f;
        if (f >= Cfg.vbatRunV) { below = false; if (!above) { above = true; aboveAt = now; } }
        else if (f < Cfg.vbatRunV - 0.4f) { above = false; if (!below) { below = true; belowAt = now; } }
        else above = below = false;
        // (Tenths as whole numbers: this task's stack is small for printf's floats.)
        const unsigned dv = isnan(f) || f < 0 ? 0u : (unsigned)(f * 10.0f + 0.5f);
        if (!s_engineByVolts && above && now - aboveAt >= 2000) {
            s_engineByVolts = true;
            log_i("supply %u.%u V: the engine runs", dv / 10, dv % 10);
        } else if (s_engineByVolts && below && now - belowAt >= 10000) {
            s_engineByVolts = false;
            log_i("supply %u.%u V: the engine has stopped", dv / 10, dv % 10);
        }
    } else {
        s_vbat = NAN;
        s_engineByVolts = false;
        above = below = false;
    }
    const bool on = quietPortWanted();
    if (on && !s_quietUpMs) {
        s_quietUpMs = now ? now : 1;               // 0 means off; one ms early at worst
        log_i("quiet OBD port: asking allowed (%s) - requests after the %u s settle wait",
              Cfg.obdWake == 1 ? "the engine runs" : "a switched supply", (unsigned)Cfg.startDelayS);
    } else if (!on && s_quietUpMs) {
        s_quietUpMs = 0;
        log_i("quiet OBD port: asking stopped");
    }
}

/** The settle wait as everything that transmits sees it: from the bus coming
 *  up, or - asking a quiet port - from the moment that came on. */
static uint32_t txSettleLeft(uint32_t graceMs = 0) {
    const uint32_t up = s_quietUpMs;
    if (!up) return settleLeft(graceMs);
    const uint32_t now = millis();
    const uint32_t len = Cfg.startDelayS * 1000UL;
    const uint32_t since = now - up;
    if (since < len) return len - since;
    return since - len < graceMs ? graceMs - (since - len) : 0;
}

float masterSupplyV() { return s_vbat; }
bool masterEngineByVolts() { return s_engineByVolts; }
bool masterQuietPortOn() { return s_quietUpMs != 0; }
uint32_t masterQuietPortForMs() {
    const uint32_t up = s_quietUpMs;               // the stamp first, then the clock
    return up ? millis() - up : 0;
}

uint32_t diagSettleLeftMs() { return txSettleLeft(); }

bool diagGuardOk() {
    // A listen-only controller cannot transmit whatever the guard setting,
    // and nothing is sent while the bus settles, onto a bus that has gone
    // quiet, in SILENT (the moment it is chosen, not once the controller has
    // been switched), during a bus-off storm or post-bus-off backoff, or while
    // the driver is being replaced or removed.
    if (s_guardSilent || s_rxGuardSilent || s_busOffStorm || s_twaiSilentNow || txSettleLeft()) return false;
    if (boBackoffLeft() > 0) return false;
    // A quiet port may be asked when obd_wake says the car is on (above).
    if ((!heardWithin(TX_LIVE_MS) && !s_quietUpMs) || Cfg.diagMode == DIAG_MODE_SILENT) return false;
    if (s_twaiReinstall || s_twaiShutdown) return false;
    if (!Cfg.guardEnabled) return true;
    return guardPauseLeft() == 0;
}

/** What the master was transmitting, as a bitmask, for the evidence log. */
static uint8_t diagActivityMask() {
    uint8_t m = 0;
    if (s_obdActive)                        m |= 0x01;   // OBD-II poller running
    if (txSettleLeft())                     m |= 0x02;   // in the settle wait
    if (s_guardSilent || s_rxGuardSilent || s_busOffStorm || s_twaiSilentNow) m |= 0x04;  // listen-only
    if (!(m & 0x04) && guardPauseLeft() == 0 && boBackoffLeft() == 0 && !txSettleLeft()) m |= 0x08; // free to transmit
    m |= (uint8_t)((Cfg.diagMode & 0x0F) << 4);
    return m;
}

void diagGuardReset() {
    s_guardPauseMs = 0;
    s_guardTrips = 0;
    s_guardSilent = false;           // the guard task switches the mode back
    s_rxGuardSilent = false;         // and leaves the receive-error listen-only
    s_busOffStorm = false;           // and clears a bus-off storm latch
    s_boBackoffMs = 0;
    s_boBackoffStep = 0;
    s_boStormReset = true;
    evLog(EV_RESUME);
    log_i("bus guard: reset by user - requests resumed");
}

/** @brief One guard trip: pause requests, or give up and go listen-only. */
static void guardTrip(const char *why) {
    s_guardTrips++;
    if (s_guardTrips >= Cfg.guardTrips) {
        s_guardSilent = true;
        log_e("bus guard: %s - switching to listen-only for this session", why);
    } else {
        s_guardPauseMs = 0;              // never a half-updated pause
        s_guardPauseAt = millis();
        s_guardPauseMs = Cfg.guardPauseS * 1000UL;
        log_w("bus guard: %s - requests paused for %u s (trip %u of %u)",
              why, Cfg.guardPauseS, s_guardTrips, Cfg.guardTrips);
    }
    evLog(EV_TX_TRIP, s_guardTrips, s_guardSilent ? 1 : 0);
}

static void txPassiveTopUp();

bool diagBusLock(uint32_t timeoutMs) {
    if (!diagGuardOk()) return false;
    if (!(s_busMutex && xSemaphoreTake(s_busMutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE)) return false;
    // Asked again: the guard may have tripped, or listen-only begun, while we
    // waited for the bus.
    if (!diagGuardOk()) {
        xSemaphoreGive(s_busMutex);
        return false;
    }
    txPassiveTopUp();                // nothing of ours in flight now
    return true;
}
void diagBusUnlock() { if (s_busMutex) xSemaphoreGive(s_busMutex); }

/* ═══════════════════════════ CAN ID census ═══════════════════════════════
 *
 * A running tally of every distinct identifier seen on the bus, printed with
 * the heartbeat. This is the single most useful thing to have while bringing
 * a new vehicle up: it turns "is anything happening?" into a list of exactly
 * which modules are talking and how often, which is where RAW_SIGNAL_TABLE
 * entries come from. It also proves the wiring and bitrate are right long
 * before any decoding is attempted - a wrong bitrate yields zero IDs, not
 * wrong ones.
 *
 * Written only by twaiRxTask - a reset from the portal is a request that task
 * carries out - and read by loop(), the portal and the learner. The values
 * are word sized and a torn read costs at most one misprinted count, so this
 * stays lock-free on purpose: taking the metric spinlock on every received
 * frame would be a real cost for a diagnostic.
 */
static constexpr size_t MAX_CENSUS = 128;

/**
 * @brief One distinct CAN identifier: how often, and what it last said.
 *
 * The payload and the "bits that have ever changed" mask are what make the
 * census usable for mapping. An ID count alone says a module is talking; the
 * bytes say where in the frame the moving value sits, and the change mask
 * separates live data from constants and counters at a glance.
 */
struct CanIdCount {
    uint32_t id;         /**< Identifier, as received.             */
    uint32_t count;      /**< Frames seen since reset.             */
    Payload  data;       /**< Last payload.                        */
    Payload  changed;    /**< Bits that have toggled since reset.  */
    uint8_t  dlc;        /**< Payload length of the last one.      */
    bool     extd;       /**< 29-bit identifier.                   */
    bool     skipNext;   /**< The last frame was timed late: its gap too (missAccount). */
    /** Flips of each bit (bit n = byte n/8, bit n%8), counting up and
     *  wrapping at 256. Teach-by-doing reads them twice or more a second and
     *  takes differences: a turn signal flashing inside the ON step counts its
     *  flashes exactly, however slowly the phone polls. */
    uint8_t  edges[64];
    uint32_t lastMs;     /**< millis() of the last frame.          */
    /** @name Missed frames (missAccount)
     *  @{ */
    uint32_t lastUs;      /**< micros() of the last frame.                  */
    uint32_t periodUs;    /**< Its period as learned; 0 = not yet.          */
    uint16_t regular;     /**< Gaps within 30 % of the period.              */
    uint16_t irregular;   /**< Gaps that fit no whole number of periods.    */
    uint32_t blindSeen;   /**< s_blindEpoch at the last frame.              */
    uint32_t stallSeen;   /**< s_stallEpoch at the last frame.              */
    uint32_t missed[2];   /**< Its frames the master did not receive, by
                               mode: [0] normal, [1] listen-only.           */
    uint32_t expected[2]; /**< Its frames due over the same gaps.           */
    /** @} */
};
/**
 * The first CENSUS_FIXED rows are always there; a bus with more identifiers
 * gets the rest in blocks of CENSUS_BLOCK, up to MAX_CENSUS as before. All 128
 * as one table held 17 KB for a car that sends about 25 identifiers - RAM the
 * learner sizes its tables from. A block is taken by the receive task when
 * the row is first needed and never given back, so a row once handed out
 * stays where it is for every reader. Blocks come out of the heap the learner
 * left for the portal (2 KB each): none on this car (census_rows).
 */
static constexpr size_t CENSUS_FIXED = 48;
static constexpr size_t CENSUS_BLOCK = 16;
static CanIdCount s_census[CENSUS_FIXED] = {};
static CanIdCount *s_censusMore[(MAX_CENSUS - CENSUS_FIXED) / CENSUS_BLOCK] = {};
static volatile uint8_t s_censusUsed = 0;

/** Row @p i of the census. Only for i below s_censusUsed. */
static inline CanIdCount &censusAt(size_t i) {
    if (i < CENSUS_FIXED) return s_census[i];
    const size_t k = i - CENSUS_FIXED;
    return s_censusMore[k / CENSUS_BLOCK][k % CENSUS_BLOCK];
}

/** @name Bus-load and transmit accounting
 *  Bits on the wire, estimated per frame, so the portal can show load as a
 *  percentage of the bitrate rather than a frame count whose meaning depends
 *  on payload sizes.
 *  @{ */
static volatile uint32_t s_busBitsRx  = 0;
static volatile uint32_t s_canTxCount = 0;
void masterCountTx() { s_canTxCount++; }
/** @} */
static volatile bool    s_censusFull = false;
static volatile bool    s_censusResetReq = false;

/* ═════════════════════════ frames the master missed ══════════════════════
 *
 * Most of the car's broadcasts are periodic, so a frame the master misread -
 * rejected by its controller with a bus error while the rest of the car took
 * it - shows as a gap of two or more periods in that ID. Counted per ID, that
 * says whose frames the master cannot read and how often, in listen-only and
 * normal mode alike, without trusting an error counter: with errors let pass
 * (tx_passive) a misread frame is simply dropped, and the gap is all that is
 * left of it.
 *
 * A gap only counts if the master was listening throughout. Anything that
 * makes it deaf for a moment calls masterBusBlind() - a reinstall, a TEC write
 * (reset mode), a flash write (the cache is off, and the CAN interrupt with
 * it), frames dropped for a full queue - and a gap across one is left out,
 * its missing and its expected frames both.
 */
static volatile uint32_t s_blindEpoch = 0;
/** ...and a stall: the frames around it were timed late (a flash write held
 *  the CAN interrupt off, or the queue overflowed), so the gaps next to it say
 *  nothing about the rhythm either. */
static volatile uint32_t s_stallEpoch = 0;
void masterBusBlind() { s_blindEpoch = s_blindEpoch + 1; rawRecDeaf(); }
void masterBusStall() { s_stallEpoch = s_stallEpoch + 1; masterBusBlind(); }
bool masterFlashBegin() {
    const bool held = s_busMutex && xSemaphoreTake(s_busMutex, pdMS_TO_TICKS(200)) == pdTRUE;
    masterBusStall();
    return held;
}
void masterFlashEnd(bool held) { if (held) xSemaphoreGive(s_busMutex); }

/** Frames received and bus errors counted, by mode: [0] normal, [1] listen-only. */
static volatile uint32_t s_rxByMode[2]  = {0, 0};
static volatile uint32_t s_errByMode[2] = {0, 0};

/** Periodic enough to judge: 20 regular gaps, no more than one in eight not. */
static bool idPeriodic(const CanIdCount &c) {
    return c.regular >= 20 && c.irregular * 8u <= c.regular;
}
/** Diagnostic requests and replies come when asked, not on a clock. */
static bool idOnRequest(const CanIdCount &c) {
    // Diagnostic answers, and the computers' answers in the frame table
    // (Computers.h): they come when asked, not to a rhythm.
    return obdIsDiagId(c.id, c.extd) || compPseudoId(c.id, c.extd);
}

/** No car broadcast repeats faster than this. Frames of one ID closer than
 *  that are a burst out of the receive queue, not their rhythm (see below). */
static constexpr uint32_t MIN_PERIOD_US = 2000;

/** @brief ...one that can be judged. @tparam U Wide enough for 13 gaps or periods. */
template <typename U>
static inline void missJudge(CanIdCount &c, uint32_t gap, bool blind, bool silent) {
    const U g = gap, p = c.periodUs;
    const auto relearn = [&]() { c.periodUs = gap; c.regular = c.irregular = 0; };
    // Learning: a shorter gap is the shorter period, and a far longer one says
    // the first guess was wrong (or the bus paused) - start over from it.
    if (!p || (c.regular < 20 && (g * 10 < p * 7 || g > p * 11))) { relearn(); return; }
    if (g > p * 11) return;                             // a pause, not ours to judge
    if (c.regular == 0xFFFF || c.irregular == 0xFFFF) { // halved together: the ratio counts,
        c.regular /= 2;                                 // and a long drive must not tip it
        c.irregular /= 2;
    }
    const uint8_t m = silent ? 1 : 0;
    if (g * 10 >= p * 7 && g * 10 <= p * 13) {          // on time
        c.regular++;
        using S = typename std::make_signed<U>::type;
        c.periodUs = (uint32_t)((S)p + ((S)g - (S)p) / 16);     // its real rate
        if (!blind && idPeriodic(c)) c.expected[m]++;
        return;
    }
    if (g * 10 > p * 13) {
        const U k = (g + p / 2) / p;                    // periods in the gap
        const U off = g > k * p ? g - k * p : k * p - g;
        if (k >= 2 && k <= 10 && off * 10 <= p * 3) {   // whole periods: k - 1 missing
            if (!blind && idPeriodic(c)) {
                c.missed[m]   += (uint32_t)(k - 1);
                c.expected[m] += (uint32_t)k;
            }
            return;
        }
    }
    // Sooner than its period, or no whole number of them. An ID that keeps
    // doing it has changed its rate, or never had one: learn it again.
    if (++c.irregular * 4 > c.regular) relearn();
}

/**
 * @brief Book the gap before this frame of @p c (see above).
 *
 * Frames are timed as the RX task takes them from the queue, not as they
 * crossed the wire. After a stall - a flash write holding the CAN interrupt
 * off - the queued ones come out microseconds apart, the first of them late,
 * and the gap after it short. None of those gaps is the ID's rhythm: learning
 * from them taught periods of microseconds, after which every real gap looked
 * like a pause and the ID was never judged again. So a gap across a stall, a
 * gap inside a burst, and the gap after either are all skipped.
 *
 * @param silent Listen-only now: the mode the gap is booked under.
 */
static void missAccount(CanIdCount &c, uint32_t nowUs, bool silent) {
    const uint32_t gap = nowUs - c.lastUs;
    const uint32_t epoch = s_blindEpoch, stall = s_stallEpoch;
    const bool blind = epoch != c.blindSeen, stalled = stall != c.stallSeen;
    c.blindSeen = epoch;
    c.stallSeen = stall;
    if (stalled || gap < MIN_PERIOD_US) { c.skipNext = true; return; }   // timed late, or a burst
    if (c.skipNext) { c.skipNext = false; return; }      // it began at a frame timed late
    // Slow IDs' gaps would overflow the sums below in 32 bits: those (over a
    // minute, none on this car) are judged in 64.
    if ((gap | c.periodUs) < 1u << 26) missJudge<uint32_t>(c, gap, blind, silent);
    else                               missJudge<uint64_t>(c, gap, blind, silent);
}

/** Open-addressed index: CAN ID -> census row + 1 (0 = empty, <= 128 in 256). */
static uint8_t s_censusIndex[256] = {};
static inline uint8_t censusHash(uint32_t id, bool extd) {
    const uint32_t k = id ^ (extd ? 0x80000000u : 0u);
    return (uint8_t)(((k ^ (k >> 11)) * 0x9E3779B1u) >> 24);
}
static inline int censusFind(uint32_t id, bool extd) {
    uint8_t h = censusHash(id, extd);
    for (size_t n = 0; n < sizeof(s_censusIndex); n++, h++) {
        const uint8_t e = s_censusIndex[h];
        if (!e) return -1;
        const uint8_t row = (uint8_t)(e - 1);
        if (row < s_censusUsed) {
            const CanIdCount &c = censusAt(row);
            if (c.id == id && c.extd == extd) return row;
        }
    }
    return -1;
}
static inline void censusIndexRow(uint32_t id, bool extd, uint8_t row) {
    uint8_t h = censusHash(id, extd);
    for (size_t n = 0; n < sizeof(s_censusIndex); n++, h++)
        if (!s_censusIndex[h]) { s_censusIndex[h] = (uint8_t)(row + 1); return; }
}

/** @brief Carry out a census reset asked for by the portal (RX task only). */
static void censusServiceReset() {
    if (!s_censusResetReq) return;
    s_censusResetReq = false;
    s_censusUsed = 0;
    s_censusFull = false;
    memset(s_censusIndex, 0, sizeof(s_censusIndex));
    memset(s_census, 0, sizeof(s_census));
    for (CanIdCount *blk : s_censusMore)
        if (blk) memset(blk, 0, CENSUS_BLOCK * sizeof(CanIdCount));
}

/** @brief One more flip of every bit set in @p bits (CanIdCount::edges). */
static inline void countFlips(uint8_t *edges, uint32_t bits) {
    for (; bits; bits &= bits - 1) edges[__builtin_ctz(bits)]++;
}

/**
 * @brief Record one frame in the census.
 * @param msg   Frame just received...
 * @param data  ...and its payload (payloadOf()).
 * @param rxMs  millis() captured for this frame...
 * @param nowUs ...and micros(), from the same reading of the clock.
 */
static void censusAdd(const twai_message_t &msg, const Payload &data, uint32_t rxMs, uint32_t nowUs) {
    const uint8_t dlc = msg.data_length_code > 8 ? 8 : msg.data_length_code;
    const int hit = censusFind(msg.identifier, (bool)msg.extd);
    if (hit >= 0) {
        CanIdCount &c = censusAt((size_t)hit);
        c.count++;
        c.dlc = dlc;
        const Payload has = payloadMask(dlc);          // a shorter frame leaves the rest as it was
        const uint32_t lo = (c.data.lo ^ data.lo) & has.lo, hi = (c.data.hi ^ data.hi) & has.hi;
        if (lo) { c.changed.lo |= lo; c.data.lo ^= lo; countFlips(c.edges, lo); }
        if (hi) { c.changed.hi |= hi; c.data.hi ^= hi; countFlips(c.edges + 32, hi); }
        c.lastMs = rxMs;
        if (!idOnRequest(c)) missAccount(c, nowUs, s_twaiSilentNow);
        c.lastUs = nowUs;
        return;
    }
    if (s_censusUsed >= MAX_CENSUS) { s_censusFull = true; return; }
    if (s_censusUsed >= CENSUS_FIXED) {
        CanIdCount *&blk = s_censusMore[(s_censusUsed - CENSUS_FIXED) / CENSUS_BLOCK];
        if (!blk) {
            blk = (CanIdCount *)calloc(CENSUS_BLOCK, sizeof(CanIdCount));
            if (!blk) { s_censusFull = true; return; }    // as when the table is full
            log_i("census: more than %u identifiers on this bus - %u more rows (%u bytes of heap)",
                  (unsigned)s_censusUsed, (unsigned)CENSUS_BLOCK,
                  (unsigned)(CENSUS_BLOCK * sizeof(CanIdCount)));
        }
    }
    const uint8_t row = s_censusUsed;
    CanIdCount &c = censusAt(row);
    c.id     = msg.identifier;
    c.count  = 1;
    c.dlc    = dlc;
    c.extd   = msg.extd;
    c.data   = data;
    c.changed = Payload();
    memset(c.edges, 0, sizeof(c.edges));
    c.lastMs = rxMs;
    c.lastUs = nowUs;
    c.periodUs = 0;
    c.regular = c.irregular = 0;
    c.blindSeen = s_blindEpoch;
    c.stallSeen = s_stallEpoch;
    c.skipNext  = false;
    memset(c.missed, 0, sizeof(c.missed));
    memset(c.expected, 0, sizeof(c.expected));
    s_censusUsed = (uint8_t)(row + 1);
    censusIndexRow(c.id, c.extd, row);
}

/** @brief Print the census, busiest identifiers first. */
static void censusPrint() {
    const uint8_t n = s_censusUsed;
    if (n == 0) {
        Serial.println("[bus ] no CAN frames yet - check CANH/CANL, bitrate, "
                       "and that the ignition is on");
        return;
    }
    Serial.printf("[bus ] %u distinct IDs%s\n", n,
                  s_censusFull ? " (census full)" : "");
    // Simple selection print: n is small and this runs once every 5 s.
    bool shown[MAX_CENSUS] = {false};
    const uint8_t lines = n < 12 ? n : 12;
    for (uint8_t k = 0; k < lines; k++) {
        uint8_t best = 0xFF;
        for (uint8_t i = 0; i < n; i++)
            if (!shown[i] && (best == 0xFF || censusAt(i).count > censusAt(best).count))
                best = i;
        if (best == 0xFF) break;
        shown[best] = true;
        Serial.printf("        %s0x%03X  dlc %u  x%u\n",
                      censusAt(best).extd ? "ext " : "", censusAt(best).id,
                      censusAt(best).dlc, censusAt(best).count);
    }
}

/* ═══════════════════════ DBC-style signal extraction ═════════════════════ */

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "frame words are loaded little-endian");

/** @brief A signal's raw reading: its field (FrameBits.h), or its bits gathered. */
static uint32_t extractRaw(const Payload &data, uint8_t dlc, const RtSignal &s) {
    if (s.nBits) {                       // a bit combination: gather its bits
        uint32_t v = 0;
        for (uint8_t i = 0; i < s.nBits; i++) {
            const uint8_t b = s.bitList[i];
            if ((b >> 3) < dlc && (((b & 32 ? data.hi : data.lo) >> (b & 31)) & 1)) v |= 1u << i;
        }
        return v;
    }
    return fieldOf(data, s.startBit, s.bitLength, s.bigEndian);
}

/**
 * @brief A bit combination's code that is in none of its table's entries:
 *        the entry it is plainly nearest to, or NaN.
 *
 * A lever taught as a combination takes in every bit that changed with it on
 * the day, and one of those - a park/neutral switch, a lamp - can change on
 * its own while driving: one wrong bit and the whole reading was lost. So a
 * code within a quarter of the combination's width (one bit at least) of one
 * entry, and nearer to it than to any other, reads as that entry. Equally near
 * two - between positions - stays unknown. Numeric fields keep exact matches:
 * code 3 is not "nearly 1" there.
 */
static float nearestCode(uint32_t raw, const RtSignal &s) {
    if (s.nBits < 2) return NAN;
    const int tol = max(1, s.nBits / 4);
    int best = 65, second = 65;
    float val = NAN;
    for (uint8_t k = 0; k < s.nMap; k++) {
        const int dist = __builtin_popcount(raw ^ s.mapRaw[k]);
        if (dist < best) { second = best; best = dist; val = s.mapVal[k]; }
        else if (dist < second) second = dist;
    }
    return best <= tol && best < second ? val : NAN;
}

/**
 * @brief The lever's own field inside a saved bit combination: the shortest
 *        run of neighbouring bits that tells every entry of the table apart
 *        by itself - the rule the portal's teach page chooses by
 *        (teachPositions).
 *
 * A combination taught before that rule holds every bit that changed with the
 * lever on the day, and some of those are not the lever. The car's eight of
 * 0x253 held five that say what the gearbox is doing: standing still they
 * told R from the rest, and at speed in D they read as they do in reverse -
 * one bit from the R entry, which nearestCode() takes for R
 * (lever_own_field). Read from its own field alone, the other bits can do as
 * they like. The saved table is not touched.
 *
 * @return The field as a mask over the combination's code bits; 0 when it has
 *         no such field, or is one already.
 */
static uint16_t leverOwnMask(const RtSignal &s) {
    if (s.nBits < 2 || s.nBits > MAX_SIG_BITS || s.nMap < 2) return 0;
    uint8_t order[MAX_SIG_BITS];             // code bits, in payload order
    for (uint8_t i = 0; i < s.nBits; i++) order[i] = i;
    std::sort(order, order + s.nBits,
              [&s](uint8_t a, uint8_t b) { return s.bitList[a] < s.bitList[b]; });
    uint16_t pick = 0;
    uint8_t  pickLen = s.nBits;              // only a run shorter than the whole list
    for (uint8_t a = 0; a < s.nBits; a++) {
        uint16_t mask = 0;
        for (uint8_t b = a; b < s.nBits; b++) {
            if (b > a && s.bitList[order[b]] != s.bitList[order[b - 1]] + 1) break;   // not neighbours
            if (b - a + 1 >= pickLen) break;
            mask |= (uint16_t)(1u << order[b]);
            bool apart = true;
            for (uint8_t i = 0; i < s.nMap && apart; i++)
                for (uint8_t j = i + 1; j < s.nMap; j++)
                    if ((s.mapRaw[i] & mask) == (s.mapRaw[j] & mask)) { apart = false; break; }
            if (apart) { pick = mask; pickLen = (uint8_t)(b - a + 1); break; }
        }
    }
    return pick;
}

/**
 * @brief Decode one CAN signal to its engineering value.
 * @param exact Out, if given: false when a bit combination's reading is the
 *              entry it is nearest to rather than one it matches.
 * @return `raw * scale + offset`, sign-extended first when `s.isSigned`; for a
 *         signal with a value table, the value its raw reading maps to, or NaN
 *         (publishes nothing) for a raw reading that is not in the table
 *         (a bit combination: nor plainly near one entry, nearestCode()).
 */
static float decodeSignal(const Payload &data, uint8_t dlc, const RtSignal &s, bool *exact = nullptr) {
    const uint32_t raw = extractRaw(data, dlc, s);
    if (exact) *exact = true;
    for (uint8_t k = 0; k < s.nNa; k++)      // "not available" (RtSignal::naRaw)
        if (raw == s.naRaw[k]) return NAN;
    if (s.nMap) {
        if (s.ownMask) {                     // its own field alone (leverOwnMask)
            for (uint8_t k = 0; k < s.nMap; k++)
                if ((raw & s.ownMask) == (uint32_t)(s.mapRaw[k] & s.ownMask)) return s.mapVal[k];
            return NAN;                      // a position that was not taught
        }
        for (uint8_t k = 0; k < s.nMap; k++)
            if (raw == s.mapRaw[k]) return s.mapVal[k];
        if (exact) *exact = false;
        return nearestCode(raw, s);
    }
    // 32-bit integers become floats in one instruction; 64-bit ones in a call.
    const float v = s.isSigned ? (float)signedField(raw, s.bitLength) : (float)raw;
    return v * s.scale + s.offset;
}

/* ═══════════════════════ raw signal verification ═════════════════════════
 *
 * A signal in AUTO is decoded on every matching frame and compared with the
 * ECU's own figure for the same quantity. Agreement over enough samples,
 * spread over a wide enough range that coincidence is ruled out, promotes it
 * - and the other AUTO signals in the same frame that have no reference of
 * their own are promoted with it, because the frame layout is now known to
 * be the one the ECU agrees with. Sustained disagreement rejects it.
 *
 * The thresholds are per quantity: 75 rpm is nothing, 75 km/h is everything.
 */
static constexpr size_t MAX_SIGNALS = MAX_RT_SIGNALS;

struct VerifyState {
    uint16_t agree, disagree;
    float    lastVal, lastRef, minVal, maxVal;
    bool     seen, haveRef;
    bool     held;           /**< A comparison waits for the next reference. */
    uint8_t  rcBad;          /**< Re-checks in a row that disagreed.        */
    float    heldRef, heldVal;
    uint32_t refStamp;       /**< When the reference in hand was written.   */
    uint32_t firstMs;        /**< When it first agreed (VERIFY_SPAN_MS).    */
    /** @name Re-check of a learned signal in use (recheckSample)
     *  @{ */
    float    rcVal;          /**< Its value since it last moved...          */
    uint32_t rcSince;        /**< ...and since when (0 = not yet seen).     */
    uint32_t rcStamp;        /**< The ECU answer last compared.             */
    /** @} */
};
static VerifyState s_verify[MAX_SIGNALS] = {};
static std::vector<RtSignal> s_sigs;        /**< RX task's copy of the table. */
/** One bit per identifier (hashed) the table has a signal on: a frame whose
 *  bit is clear has none, and decodeSignals() is done with it at once
 *  instead of comparing it with every row (most of this car's frames). */
static uint32_t s_sigIds[2] = {};
static inline uint8_t sigIdBit(uint32_t id, bool ext) {
    return (uint8_t)(((id ^ (ext ? 0x80000000u : 0)) * 0x9E3779B1u) >> 26);
}
static inline bool sigIdHas(uint8_t bit) { return (s_sigIds[bit >> 5] >> (bit & 31)) & 1; }
/** O(1) per-CAN-ID chain over s_sigs without reordering s_sigs (preserving
 *  s_verify[i] and setSignalMode(i) indices): s_sigHead[h] holds head+1 for
 *  distinct (canId, extended), and s_sigNext[i] chains ascending indices. */
static uint8_t s_sigHead[128] = {};
static int8_t  s_sigNext[MAX_SIGNALS] = {};
/** Their slots in the metric store (slotNumber()). */
struct SigSlots { uint8_t value, ref; };
static SigSlots s_sigSlots[MAX_SIGNALS] = {};
static inline uint8_t sigIdHash(uint32_t id, bool ext) {
    return (uint8_t)((((id ^ (ext ? 0x80000000u : 0u)) * 0x9E3779B1u) >> 25) & 127u);
}
static void rebuildSigIndex() {
    memset(s_sigHead, 0, sizeof(s_sigHead));
    for (size_t i = 0; i < MAX_SIGNALS; i++) s_sigNext[i] = -1;
    memset(s_sigSlots, 0, sizeof(s_sigSlots));
    memset(s_sigIds, 0, sizeof(s_sigIds));
    for (size_t k = s_sigs.size(); k > 0; k--) {
        const size_t i = k - 1;
        const RtSignal &sg = s_sigs[i];
        const uint8_t bit = sigIdBit(sg.canId, sg.extended);
        s_sigIds[bit >> 5] |= 1u << (bit & 31);
        uint8_t h = sigIdHash(sg.canId, sg.extended);
        for (size_t p = 0; p < sizeof(s_sigHead); p++, h = (uint8_t)((h + 1) & 127u)) {
            const uint8_t e = s_sigHead[h];
            if (!e) {
                s_sigHead[h] = (uint8_t)(i + 1);
                s_sigNext[i] = -1;
                break;
            }
            const RtSignal &cur = s_sigs[e - 1];
            if (cur.canId == sg.canId && cur.extended == sg.extended) {
                s_sigNext[i] = (int8_t)(e - 1);
                s_sigHead[h] = (uint8_t)(i + 1);
                break;
            }
        }
    }
}
static uint32_t s_sigGen = 0xFFFFFFFF;
static volatile bool s_verifyClearReq = false;  /**< Portal: start over.      */
/** @name The lever against a separate "reverse" bit (receive task only)
 *  The last reading of a taught gear lever that matched an entry of its table.
 *  @{ */
static constexpr uint32_t LEVER_FRESH_MS = 1000;
static uint32_t s_leverReadMs = 0;      /**< millis() of it; 0 = none yet.   */
static char     s_leverRead   = 0;      /**< Its letter.                     */
static bool     s_reverseTold = false;  /**< The disagreement, logged once.  */
/** @} */

static void verifyLimits(uint16_t metric, float &absTol, float &spread) {
    switch (metric) {
        case METRIC_ID_RPM:           absTol = 75;  spread = 300; return;
        case METRIC_ID_SPEED:         absTol = 4;   spread = 15;  return;
        case METRIC_ID_COOLANT_TEMP:
        case METRIC_ID_OIL_TEMP:
        case METRIC_ID_IAT:           absTol = 4;   spread = 3;   return;
        case METRIC_ID_GEAR:          absTol = 0.5f; spread = 1;  return;
        case METRIC_ID_BATT_VOLTAGE:  absTol = 0.3f; spread = 0.5f; return;
        case METRIC_ID_FUEL_LEVEL:    absTol = 4;   spread = 2;   return;
        case METRIC_ID_MAP:           absTol = 5;   spread = 10;  return;
        case METRIC_ID_NIGHT_SENSE:   absTol = 0.5f; spread = 1;  return;
        default:
            if ((metric & 0xFF00) == 0x2100) { absTol = 0.5f; spread = 1; return; }
            absTol = 6; spread = 15;            // percentages and the rest
    }
}

/** @brief Same decode and same reference: verification progress carries over. */
static bool sameSignal(const RtSignal &a, const RtSignal &b) {
    return a.canId == b.canId && a.extended == b.extended && a.startBit == b.startBit &&
           a.bitLength == b.bitLength && a.bigEndian == b.bigEndian &&
           a.isSigned == b.isSigned && a.scale == b.scale && a.offset == b.offset &&
           a.metricId == b.metricId && a.refMetric == b.refMetric;
}

/** No earlier row to carry from (verifyCarry). */
static constexpr uint8_t CARRY_NONE = 0xFF;

/**
 * @brief Move the verifier's counters to where their signals now are, in
 *        place: row i becomes what row from[i] was, or empty for CARRY_NONE.
 *
 * This used to be done from a second copy of the whole table, 4.6 KB kept for
 * the moment a table changes. Without one, the order matters: a row is
 * written only once nothing still waits to read what it held, and rows that
 * wait on each other in a ring go round through one spare row.
 *
 * Never inlined: its spare row is on the receive task's stack only while it
 * runs, not under the log lines of the refresh that calls it.
 *
 * @param n Rows in the new table; the rows after them are emptied.
 */
static void __attribute__((noinline)) verifyCarry(VerifyState *v, const uint8_t *from, size_t n, size_t cap) {
    static constexpr uint8_t DONE = 0xFE;
    static uint8_t src[MAX_SIGNALS];        // receive task only; not on its stack
    if (cap > MAX_SIGNALS) cap = MAX_SIGNALS;
    for (size_t i = 0; i < cap; i++) {
        src[i] = i < n ? from[i] : CARRY_NONE;
        if (src[i] != CARRY_NONE && src[i] >= cap) src[i] = CARRY_NONE;
        if (src[i] == i) src[i] = DONE;                 // stays where it is
    }
    const auto wanted = [&](size_t i) {                 // does a row still to be written read row i?
        for (size_t k = 0; k < cap; k++)
            if (k != i && src[k] == i) return true;
        return false;
    };
    for (bool moved = true; moved;) {
        moved = false;
        for (size_t i = 0; i < cap; i++) {
            if (src[i] == DONE || wanted(i)) continue;
            if (src[i] == CARRY_NONE) memset(&v[i], 0, sizeof(VerifyState));
            else                      v[i] = v[src[i]];
            src[i] = DONE;
            moved = true;
        }
    }
    // What is left reads each other in rings (two rows that swapped places).
    for (size_t i = 0; i < cap; i++) {
        if (src[i] == DONE) continue;
        const VerifyState spare = v[i];
        size_t at = i;
        while (src[at] != i) {
            const size_t next = src[at];
            v[at] = v[next];
            src[at] = DONE;
            at = next;
        }
        v[at] = spare;
        src[at] = DONE;
    }
}

/**
 * @brief Re-copy the signal table when the portal or the learner changed it.
 *
 * The table changes often while the learner works - every proposal, every
 * rejection - so the counters of a signal still being checked are carried
 * across by identity. Clearing them all on every change would mean a signal
 * could only be verified in a quiet spell long enough to collect all its
 * samples at once, which on a moving car may never come.
 *
 * The old table is compared with the new one before it is replaced, and the
 * counters are moved in place (verifyCarry): this used to keep a second copy
 * of both, the table's on the heap from its first change on.
 */
static void refreshSignals() {
    if (s_sigGen == Cfg.generation) return;
    // Never wait for the settings here: a save holds them while it builds its
    // document (tens of milliseconds for the car's), and meanwhile the frames
    // pile up in the driver's queue and are dropped once it is full. The old
    // table serves until the next frame finds them free
    // (rx_never_waits_on_settings).
    if (!Cfg.tryLock()) return;
    const bool clear = s_verifyClearReq;
    s_verifyClearReq = false;

    static uint8_t from[MAX_SIGNALS];       // receive task only; not on its stack
    s_sigGen = Cfg.generation;
    const size_t n = Cfg.signals.size() < MAX_SIGNALS ? Cfg.signals.size() : MAX_SIGNALS;
    for (size_t i = 0; i < n; i++) {
        from[i] = CARRY_NONE;
        const RtSignal &sg = Cfg.signals[i];
        // A candidate's progress, and a learned signal's re-checks.
        const bool rechecked = sg.learned && sg.publishes();
        if (clear || (sg.mode != SIG_AUTO && !rechecked)) continue;
        for (size_t j = 0; j < s_sigs.size(); j++)
            if (s_sigs[j].mode == sg.mode && sameSignal(s_sigs[j], sg)) {
                from[i] = (uint8_t)j;
                break;
            }
    }
    if (s_sigs.capacity() < n) {
        // Room for a few more than there are, the old table let go first: the
        // learner adds rows one at a time, and each used to be a new block
        // taken while the old one was still held.
        std::vector<RtSignal>().swap(s_sigs);
        s_sigs.reserve(n + 8 < MAX_SIGNALS ? n + 8 : MAX_SIGNALS);
    }
    s_sigs.assign(Cfg.signals.begin(), Cfg.signals.begin() + n);
    Cfg.unlock();
    rebuildSigIndex();
    verifyCarry(s_verify, from, n, MAX_SIGNALS);
    // Any metric whose raw signal was switched off or rejected immediately
    // yields to live OBD-II / SSM2 readings instead of holding SRC_RAW priority.
    // (The signals' slots marked, then the store gone through once: comparing
    // every value with every signal held the lock, and the CAN interrupt off,
    // for some 5,000 comparisons on this car.)
    uint8_t hasRaw[(MAX_MASTER_METRICS + 7) / 8] = {};
    portENTER_CRITICAL(&s_metricMux);
    for (const auto &sg : s_sigs) {
        const MasterMetric *m = sg.publishes() ? findSlot(sg.metricId) : nullptr;
        if (m) hasRaw[(m - s_metrics) >> 3] |= (uint8_t)(1u << ((m - s_metrics) & 7));
    }
    for (size_t i = 0; i < s_metricsUsed; i++)
        if (s_metrics[i].source == SRC_RAW && !((hasRaw[i >> 3] >> (i & 7)) & 1)) s_metrics[i].source = SRC_NONE;
    portEXIT_CRITICAL(&s_metricMux);
    for (auto &sg : s_sigs) {
        sg.ownMask = leverOwnMask(sg);
        if (!sg.ownMask) continue;
        // Said once for each such signal, not at every change of the table.
        static struct { uint32_t id; uint16_t metric, mask; } told[4];
        static uint8_t nTold = 0;
        bool known = false;
        for (uint8_t t = 0; t < nTold; t++)
            known |= told[t].id == sg.canId && told[t].metric == sg.metricId && told[t].mask == sg.ownMask;
        if (known) continue;
        told[nTold % 4] = { sg.canId, sg.metricId, sg.ownMask };
        if (nTold < 4) nTold++;
        log_i("signal '%s' (0x%03X): read from its own field, %u of its %u saved bits",
              sg.name, sg.canId, (unsigned)__builtin_popcount(sg.ownMask), (unsigned)sg.nBits);
    }
}

/**
 * @brief Write a mode change back to the configuration.
 *
 * Promoting a signal promotes the reference-less AUTO signals of the same
 * frame with it. Skipped if the portal rewrote the table under us; the next
 * frame simply starts over from the new table.
 */
static void setSignalMode(size_t idx, uint8_t mode, bool promoteSiblings) {
    Cfg.lock();
    if (Cfg.generation == s_sigGen && idx < Cfg.signals.size()) {
        Cfg.signals[idx].mode = mode;
        s_sigs[idx].mode = mode;
        if (promoteSiblings) {
            for (size_t j = 0; j < Cfg.signals.size() && j < s_sigs.size(); j++) {
                RtSignal &o = Cfg.signals[j];
                if (j != idx && o.canId == s_sigs[idx].canId &&
                    o.extended == s_sigs[idx].extended &&
                    o.mode == SIG_AUTO && o.refMetric == 0) {
                    o.mode = SIG_VERIFIED;
                    s_sigs[j].mode = SIG_VERIFIED;
                    log_i("signal '%s' verified along with its frame 0x%03X",
                          o.name, o.canId);
                }
            }
        }
        Cfg.generation++;
        s_sigGen = Cfg.generation;      // our own change; no re-copy needed
        Cfg.requestSave();
    }
    Cfg.unlock();
}

/** @brief A value with the moment it was written (not its age, which moves
 *         between two calls to millis()) - several, all as of one moment. */
struct MetricRef { float value; uint32_t stampMs; uint8_t source; bool ok; };
static void metricRefs(const uint16_t *ids, MetricRef *out, size_t n) {
    portENTER_CRITICAL(&s_metricMux);
    for (size_t i = 0; i < n; i++) {
        const MasterMetric *m = findSlot(ids[i]);
        out[i] = m ? MetricRef{ m->value, m->lastUpdateMs, m->source, true } : MetricRef{ 0, 0, SRC_NONE, false };
    }
    portEXIT_CRITICAL(&s_metricMux);
}

/** @brief The ECU's latest answer for @p id and when it came (MasterMetric::
 *         reqValue) - whatever is being published for it. */
static bool metricRequested(uint16_t id, float &value, uint32_t &stampMs) {
    bool ok = false;
    portENTER_CRITICAL(&s_metricMux);
    const MasterMetric *m = findSlot(id);
    if (m && m->reqMs) { value = m->reqValue; stampMs = m->reqMs; ok = true; }
    portEXIT_CRITICAL(&s_metricMux);
    return ok;
}

/**
 * How long a reading of the reference stands, waiting for the next one to
 * settle it. This was 600 ms - less than the interval of every value asked
 * for once a second or slower (coolant, intake air, oil temperature: 1 s;
 * fuel level, barometer: 2 s). Their readings never met, not one comparison
 * was made, and a correct candidate for any of them stayed "confirming" for
 * ever: the only way to such a value was "Listen now", which takes the best
 * match unchecked (verify_slow_value). Twelve seconds covers both slow OBD-II
 * PIDs and single-address SSM2 rounds (25+ addresses at 200 ms = 5-9 s).
 * Nothing else depends on it: a pair is only compared if the value did not
 * move between its two readings.
 */
static constexpr uint32_t REF_CHAIN_MS = 12000;

/**
 * How long a candidate's agreements must span before it is verified. Thirty
 * comparisons used to be enough however close together: a value asked for
 * fifteen times a second was verified in two seconds, and a field that
 * follows it with a slow drift of its own agrees for that long. With 8 MB of
 * PSRAM the learner holds every field of a busy bus at once, and engine speed
 * was verified on a look-alike (engine speed plus a 600 rpm wobble over 38 s,
 * 43 agreements in 3 s; learn_late_field under run.py --psram) - on the car,
 * the gearbox's turbine speed is engine speed exactly while the converter is
 * locked up. Thirty seconds, the re-check's own interval: a slow value (one
 * comparison every 1-4 s) takes that long anyway.
 */
static constexpr uint32_t VERIFY_SPAN_MS = 30000;

/** @brief One decoded AUTO sample against its reference.
 *  @param now The frame's millis(). */
static void verifySample(size_t i, float val, uint32_t now) {
    VerifyState &st = s_verify[i];
    const RtSignal &s = s_sigs[i];
    if (!s.refMetric) return;

    float ref; uint32_t stamp;
    if (!metricRequested(s.refMetric, ref, stamp) || ageAt(now, stamp) > REF_CHAIN_MS) {
        st.haveRef = false;
        st.held = false;                 // a gap breaks the chain of readings
        return;
    }
    st.haveRef = true;
    st.lastRef = ref;
    if (st.held && stamp == st.refStamp) return;   // same reading: already held

    float absTol, spread;
    verifyLimits(s.refMetric, absTol, spread);
    // A learned signal carries tolerances sized to what was actually seen.
    if (s.vtol > 0)    absTol = s.vtol;
    if (s.vspread > 0) spread = s.vspread;

    /*
     * One comparison per reading of the reference, settled by the next one.
     *
     * A requested value is some tens to hundreds of milliseconds old by the
     * time it arrives (a slow PID is asked only every 250-1000 ms); the frame
     * is not. Compared frame by frame, every step in the value leaves a run
     * of frames that already show the new state against a reference that
     * still shows the old one - and nothing in the reference gives it away,
     * because it has not changed yet. For a slowly polled value that was
     * about 10 % disagreement: never enough to reject, always too much to
     * verify, so a correct signal stayed "confirming" for ever and its
     * requests never stopped.
     *
     * So the frame's value is held when a new reading arrives, and counted
     * only if the NEXT reading shows the value did not move in between: then
     * the frame and the reading describe the same state.
     */
    const bool held = st.held;
    const float heldRef = st.heldRef, heldVal = st.heldVal;
    const uint32_t dtRef = held ? (stamp - st.refStamp) : 0;
    const uint32_t refAge = ageAt(now, stamp);
    st.held = true;
    st.heldRef = ref;
    st.heldVal = val;
    st.refStamp = stamp;

    float cmpVal = heldVal, cmpRef = heldRef;
    if (!held) return;
    if (fabsf(ref - heldRef) > absTol * 0.5f) {
        // Slow-polled channel (e.g. 1.2-9 s single-address SSM2 round) paired
        // with a fast broadcast frame arriving right after the ECU reply: if
        // average slew over 50 ms turnaround is <= 0.35 * absTol, compare now.
        if (dtRef >= 1000 && refAge <= 80 && s.bitLength > 1 &&
            fabsf(ref - heldRef) * 50.0f <= absTol * 0.35f * (float)dtRef) {
            cmpVal = val;
            cmpRef = ref;
        } else {
            return;   // it moved: not comparable
        }
    }

    /*
     * 3 % of the value's size as well, for the built-in figures: 75 rpm is
     * fair at idle and mean at 6000. Not on top of a learned signal's own
     * tolerance, which is sized to the range the value moved over: for a
     * battery voltage 3 % is 0.42 V - more than it ever moves - and nothing
     * that sat near 14 V could be told from it, or rejected
     * (candidate_judged).
     */
    const float tol = s.vtol > 0 ? absTol : max(absTol, 0.03f * fabsf(cmpRef));
    const bool agree = fabsf(cmpVal - cmpRef) <= tol;
    val = cmpVal;                        // the value that was compared
    ref = cmpRef;

    /*
     * The range is the range it AGREED over. Counted over every comparison,
     * a candidate right at one level only was verified by its first
     * disagreement: a hundred agreeing samples at idle, then one sample
     * somewhere else - wrong, but it supplied the "spread", and one wrong in
     * a hundred is within the allowance. Engine speed with a scale 8 % out
     * was promoted that way (candidate_second_look).
     */
    if (agree) {
        if (st.agree == 0) {
            st.minVal = st.maxVal = val;
            st.firstMs = now ? now : 1;
        }
        else { st.minVal = min(st.minVal, val); st.maxVal = max(st.maxVal, val); }
        if (st.agree < 0xFFFF) st.agree++;
    } else {
        if (st.disagree < 0xFFFF) st.disagree++;
    }

    if (st.agree >= Cfg.verifyN && st.disagree * 10 <= st.agree &&
        (st.maxVal - st.minVal) >= spread && now - st.firstMs >= VERIFY_SPAN_MS) {
        log_i("signal '%s' (0x%03X) VERIFIED: %u agree, %u disagree, range %.1f..%.1f over %u s",
              s.name, s.canId, st.agree, st.disagree, st.minVal, st.maxVal,
              (unsigned)((now - st.firstMs) / 1000));
        setSignalMode(i, SIG_VERIFIED, true);
    } else if ((st.disagree >= Cfg.verifyN && st.disagree > st.agree * 2) ||
               ((uint32_t)st.agree + st.disagree >= 6u * Cfg.verifyN && st.disagree * 10 > st.agree) ||
               (st.disagree >= 2u * Cfg.verifyN)) {
        /*
         * Mostly wrong, or - given six times the comparisons a good signal
         * needs - wrong too often ever to be verified (more than one in
         * eleven). Without the second, a candidate right at idle and wrong
         * above it was neither: "confirming" for ever, its value requested
         * for ever, and the learner, which waits for the verdict, never
         * looking at another field for it.
         */
        log_w("signal '%s' (0x%03X) REJECTED: %u agree, %u disagree (last %.1f vs ECU %.1f)",
              s.name, s.canId, st.agree, st.disagree, val, ref);
        setSignalMode(i, SIG_REJECTED, false);
    }
}

/**
 * @name Re-checking learned signals in use
 *
 * Once a learned signal is published its value is no longer requested, and it
 * was never compared with the ECU again. A match confirmed by a coincidence
 * stayed for good: the car's intake temperature was confirmed on the coolant
 * byte during a warm-up, when the two rise together, and the displays and the
 * drive log went on showing a figure that followed the coolant
 * (learn_recheck). So every learn_recheck_s the value is asked for once more
 * (masterRecheckWanted(): the OBD-II poller and SSM2 ask a covered value
 * anyway), and the answer is compared with the frame - only when the frame
 * held still for RECHECK_STEADY_MS before the answer came, so that the two
 * describe the same moment. RECHECK_BAD disagreements in a row and the signal
 * is rejected: the value is requested again, and the learner leaves that field
 * alone for it (learn_excl). A hand-made signal is never touched.
 * @{
 */
static constexpr uint32_t RECHECK_STEADY_MS = 300;
static constexpr uint8_t  RECHECK_BAD       = 4;

static portMUX_TYPE      s_recheckMux   = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_recheckGen   = 0xFFFFFFFFu;
static volatile uint64_t s_recheckBloom = 0;
static uint16_t          s_recheckIds[MAX_SIGNALS] = {};
static uint8_t           s_recheckN     = 0;

static inline uint64_t recheckBit(uint16_t m) {
    return 1ULL << (((uint32_t)m * 0x9E3779B1u) >> 26);
}

bool masterRecheckWanted(uint16_t metric) {
    if (!Cfg.learnRecheckS) return false;
    if (s_recheckGen != Cfg.generation && Cfg.tryLock()) {
        uint64_t bloom = 0;
        uint16_t tmp[MAX_SIGNALS];
        uint8_t  cnt = 0;
        const uint32_t gen = Cfg.generation;
        for (const auto &s : Cfg.signals) {
            if (s.learned && s.publishes() && s.refMetric && !s.nMap && cnt < MAX_SIGNALS) {
                bloom |= recheckBit(s.refMetric);
                tmp[cnt++] = s.refMetric;
            }
        }
        Cfg.unlock();
        portENTER_CRITICAL(&s_recheckMux);
        memcpy(s_recheckIds, tmp, cnt * sizeof(uint16_t));
        s_recheckN     = cnt;
        s_recheckBloom = bloom;
        s_recheckGen   = gen;
        portEXIT_CRITICAL(&s_recheckMux);
    }
    if (!(s_recheckBloom & recheckBit(metric))) return false;
    bool want = false;
    portENTER_CRITICAL(&s_recheckMux);
    for (uint8_t i = 0; i < s_recheckN; i++)
        if (s_recheckIds[i] == metric) { want = true; break; }
    portEXIT_CRITICAL(&s_recheckMux);
    return want;
}

/** @brief A signal in use that is checked against the ECU now and then. */
static inline bool recheckable(const RtSignal &s) {
    return s.learned && s.refMetric && !s.nMap && Cfg.learnRecheckS;
}

/** @brief One decoded sample of such a signal, against the ECU's latest answer
 *         for its value.
 *  @param ref   That answer...
 *  @param stamp ...and when it came (MasterMetric::reqMs; 0 = none yet).
 *  @param now   The frame's millis(). */
static void recheckSample(size_t i, float val, float ref, uint32_t stamp, uint32_t now) {
    const RtSignal &s = s_sigs[i];
    VerifyState &st = s_verify[i];
    float absTol, spread;
    verifyLimits(s.refMetric, absTol, spread);
    if (s.vtol > 0) absTol = s.vtol;
    if (!st.rcSince || fabsf(val - st.rcVal) > absTol * 0.5f) { st.rcVal = val; st.rcSince = now ? now : 1; }

    if (!stamp || stamp == st.rcStamp) return;
    st.rcStamp = stamp;
    const uint32_t age = ageAt(now, stamp);
    if (age > 500) return;                                      // not this answer's moment
    if (now - st.rcSince < age + RECHECK_STEADY_MS) return;     // the frame moved around it

    const float tol = s.vtol > 0 ? absTol : max(absTol, 0.03f * fabsf(ref));
    if (fabsf(val - ref) <= tol) { st.rcBad = 0; return; }
    if (++st.rcBad < RECHECK_BAD) return;
    log_w("signal '%s' (0x%03X) no longer agrees with the ECU: %u checks in a row off (%.1f against the "
          "ECU's %.1f) - requesting the value again", s.name, s.canId, (unsigned)st.rcBad, val, ref);
    setSignalMode(i, SIG_REJECTED, false);
}
/** @} */

/* ═══════════════════════════ OBD-II engine ═══════════════════════════════ */

static constexpr uint32_t OBD_FUNCTIONAL_ID = 0x7DF; /**< to every ECU        */
static constexpr uint32_t OBD_PHYSICAL_ID   = 0x7E0; /**< to the engine ECU   */
static constexpr uint32_t OBD_RESPONSE_MIN  = 0x7E8; /**< ECU replies …       */
static constexpr uint32_t OBD_RESPONSE_MAX  = 0x7EF; /**< … 0x7E8-0x7EF       */

/*
 * ISO 15765-4 addressing. Most cars answer OBD-II on 11-bit identifiers
 * (0x7DF to every computer, 0x7E0+n to computer n, its answer on 0x7E8+n);
 * some (GM, some Asian and European makes) on 29-bit ones: 0x18DB33F1 to
 * every computer, 0x18DAxxF1 to the computer at address xx, its answer on
 * 0x18DAF1xx. obd_id_bits says which (11, 29) or 0: find out - 11-bit
 * first, 29-bit once neither the engine computer nor anyone else has answered
 * an 11-bit probe. Everything that asks the emissions computers (the poller,
 * the code reader, the ELM327 bridge's pass-through) goes through obdRequestId
 * / obdResponseId, so a 29-bit car is asked as an 11-bit one is. In 29-bit
 * form a computer's slot n is the order its address was first heard in; slot
 * 0, the engine, is 0x10 (J1979's convention) until a probe shows another.
 */
static constexpr uint32_t OBD29_FUNCTIONAL = 0x18DB33F1;
static constexpr uint32_t OBD29_PHYS_BASE  = 0x18DA00F1;  /**< | address << 8      */
static constexpr uint32_t OBD29_RESP_BASE  = 0x18DAF100;  /**< | address           */
static volatile bool    s_obd29 = false;                  /**< This car: 29-bit.  */
/** The 29-bit form being tried (obdTry29): the poller's own probe asks and
 *  hears in it, while everything else still sees the car as 11-bit. */
static volatile bool    s_obd29Probe = false;
static volatile uint8_t s_obd29Addr[8] = { 0x10, 0x18, 0, 0, 0, 0, 0, 0 };

bool obdIds29() { return s_obd29; }
uint32_t obdFunctionalId() { return s_obd29 ? OBD29_FUNCTIONAL : OBD_FUNCTIONAL_ID; }
uint32_t obdRequestId(uint8_t n) {
    n &= 7;
    if (!s_obd29) return OBD_PHYSICAL_ID + n;
    const uint8_t a = s_obd29Addr[n] ? s_obd29Addr[n] : (uint8_t)(0x10 + n);
    return OBD29_PHYS_BASE | ((uint32_t)a << 8);
}
uint32_t obdResponseId(uint8_t n) {
    n &= 7;
    if (!s_obd29) return OBD_RESPONSE_MIN + n;
    const uint8_t a = s_obd29Addr[n] ? s_obd29Addr[n] : (uint8_t)(0x10 + n);
    return OBD29_RESP_BASE | a;
}
/** The slot of an OBD-II answer (11-bit 0x7E8-0x7EF, or 29-bit 0x18DAF1xx),
 *  -1 for anything else. A 29-bit address not seen before takes a free slot. */
int obdEcuOf(uint32_t id, bool ext) {
    if (!ext) return (id >= OBD_RESPONSE_MIN && id <= OBD_RESPONSE_MAX) ? (int)(id - OBD_RESPONSE_MIN) : -1;
    // An 11-bit car's 29-bit answers are the computers' scan's, not OBD-II.
    if (!(s_obd29 || s_obd29Probe) || (id & 0xFFFFFF00u) != OBD29_RESP_BASE) return -1;
    const uint8_t a = (uint8_t)(id & 0xFF);
    for (int n = 0; n < 8; n++) if (s_obd29Addr[n] == a) return n;
    for (int n = 2; n < 8; n++)
        if (!s_obd29Addr[n]) { s_obd29Addr[n] = a; return n; }
    return 7;
}
/** A diagnostic request or answer of either form: on request, never periodic. */
bool obdIsDiagId(uint32_t id, bool ext) {
    if (!ext) return id >= OBD_FUNCTIONAL_ID && id <= OBD_RESPONSE_MAX;
    return id == OBD29_FUNCTIONAL || (id & 0xFFFF0000u) == 0x18DA0000u;
}
/** The ELM327 bridge's apps speak 11-bit: their 0x7DF / 0x7E0-0x7E7 /
 *  0x7E8-0x7EF in the car's own form, anything else as it is. */
uint32_t obdCarId(uint32_t appId) {
    if (!s_obd29) return appId;
    if (appId == OBD_FUNCTIONAL_ID) return OBD29_FUNCTIONAL;
    if (appId >= OBD_PHYSICAL_ID && appId < OBD_PHYSICAL_ID + 8) return obdRequestId((uint8_t)(appId - OBD_PHYSICAL_ID));
    if (appId >= OBD_RESPONSE_MIN && appId <= OBD_RESPONSE_MAX) return obdResponseId((uint8_t)(appId - OBD_RESPONSE_MIN));
    return appId;
}

static SemaphoreHandle_t s_obdSem      = nullptr;  /**< Reply arrived.      */
static volatile uint8_t  s_obdWaitPid  = 0xFF;     /**< PID in flight.      */
static volatile bool     s_obdWaitPhys = true;     /**< ...sent to 0x7E0.   */
static volatile uint8_t  s_obdNrc      = 0;        /**< ...refused, code.   */
static uint8_t           s_pidSupport[32] = {0};   /**< Bitmap, PID 0-255.  */
static volatile bool     s_pidSupportKnown = false;
static volatile uint8_t  s_pidSupportCount = 0;
/** Supported-PID ranges whose bitmap has arrived: bit n = PID 0x20·n. */
static volatile uint8_t  s_rangeGot = 0;
/**
 * Physical addressing: requests go to the engine ECU alone on 0x7E0 instead
 * of to every ECU on 0x7DF. Mode-01 data lives in the engine ECU, so nothing
 * is lost - but the transmission ECU is no longer asked every question and
 * no longer answers the ones it happens to share, which halves the reply
 * traffic and keeps the diagnostics away from the module whose CAN code
 * started this. Falls back to functional if the ECU ignores physical.
 */
static volatile bool     s_obdPhysical = true;

/**
 * Who answers each PID: bit n = the computer replying on 0x7E8 + n (bit 0 the
 * engine ECU), as of its last exchange. A request to every computer (0x7DF)
 * is finished when each one known to answer it has, instead of at the first
 * reply - the next request must not reach a computer still answering this
 * one - and where the engine ECU answers a PID, another computer's reading of
 * the same PID is not published over it: the transmission ECU's "no lamp, no
 * codes" used to alternate with the engine ECU's on the same value.
 */
static volatile uint8_t  s_pidResponders[256] = {0};
static volatile uint8_t  s_obdGot      = 0;        /**< Replied to the request in flight. */
static volatile bool     s_obdPending  = false;    /**< ...with "still working" (0x78).   */
/** @name How long the ECU takes to answer (Sources tab, serial [diag])
 *  @{ */
static volatile uint32_t s_obdSentAtUs = 0;        /**< micros() of the last request.     */
static volatile uint8_t  s_obdLastPid  = 0xFF;     /**< Its PID...                        */
static volatile bool     s_obdLastOpen = false;    /**< ...and that no reply has come.    */
static volatile uint32_t s_obdLatAvgUs = 0, s_obdLatMaxUs = 0;
static volatile uint32_t s_obdLate     = 0;        /**< Replies that came after the wait. */
/** @} */
/** After "still working" (0x78) the ECU has P2*CAN, 5 s by the standard; no
 *  Service-01 answer takes that long, and the bus is held meanwhile. */
static constexpr uint32_t OBD_PENDING_MS = 2000;

static bool obdPidSupported(uint8_t pid) {
    if (!s_pidSupportKnown) return pid == 0x00;
    return (s_pidSupport[pid >> 3] >> (pid & 7)) & 1;
}

bool masterPidSupported(uint8_t pid) {
    return s_pidSupportKnown && obdPidSupported(pid);
}

bool masterObdSupportKnown() {
    return s_pidSupportKnown;
}

/**
 * @brief Fire one Service-01 single-frame request.
 * @param pid        The PID to request.
 * @param functional Send to 0x7DF (all ECUs) instead of 0x7E0.
 * @return false if the controller would not take the frame.
 * @note Transmits, so it requires TWAI_MODE_NORMAL.
 */
static bool obdRequest(uint8_t pid, bool functional) {
    twai_message_t msg = {};
    if (s_obd29Probe && !s_obd29) {                  // obdTry29's one question
        msg.identifier = functional ? OBD29_FUNCTIONAL : (OBD29_PHYS_BASE | ((uint32_t)s_obd29Addr[0] << 8));
        msg.extd       = 1;
    } else {
        msg.identifier = functional ? obdFunctionalId() : obdRequestId(0);
        msg.extd       = s_obd29 ? 1 : 0;
    }
    msg.data_length_code = 8;
    msg.data[0] = 0x02;      // ISO-TP single frame, 2 payload bytes
    msg.data[1] = 0x01;      // Service 01: show current data
    msg.data[2] = pid;
    // Pad with 0x00, as J2534 interfaces do and as this ECU pads its replies.
    for (int i = 3; i < 8; i++) msg.data[i] = 0x00;
    return masterTransmit(msg, 20);
}

/** @brief Decode one Mode 01 PID's payload bytes against @ref OBD_POLL_TABLE. */
static bool decodeObdPidData(uint8_t pid, const uint8_t *d, uint8_t avail) {
    bool any = false;
    for (const auto &def : OBD_POLL_TABLE) {
        if (def.pid != pid || def.off + def.bytes > avail) continue;
        uint32_t raw = 0;
        for (uint8_t b = 0; b < def.bytes; b++) raw = (raw << 8) | d[def.off + b];
        raw >>= def.shift;
        if (def.mask) raw &= def.mask;
        int64_t v = raw;
        if (def.is_signed && !def.mask) {
            const uint8_t nb = def.bytes * 8 - def.shift;
            if (raw & (1UL << (nb - 1))) v -= (int64_t)1 << nb;
        }
        publishMetric(def.metric_id, (float)v * def.scale + def.offset, SRC_OBD);
        any = true;
    }
    if (any) s_obdResponses++;
    return any;
}

/**
 * @brief Parse a 0x7E8-0x7EF reply against @ref OBD_POLL_TABLE.
 *
 * Every row of the table with this PID is decoded, so a PID that returns two
 * values publishes both. Replies to someone else's scanner are decoded too:
 * in silent mode that is free data.
 *
 * @param msg Received frame, already known to be in the response ID range.
 * @note Single-frame only; every Mode-01 PID fits in one.
 */
static void handleObdResponse(const twai_message_t &msg, int slot) {
    if (msg.data_length_code < 4)   return;
    if ((msg.data[0] & 0xF0) != 0)  return;    // single frame only
    const uint8_t len = msg.data[0] & 0x0F;    // service + PID + data bytes

    /*
     * Negative response to Service 01 (7F 01 code). Only the engine ECU's, to
     * a physical request, ends the wait: to a functional one another module
     * may refuse a PID the engine ECU is about to answer. 0x78 means the
     * answer is still coming, so the wait goes on.
     */
    if (len >= 3 && msg.data[1] == 0x7F && msg.data[2] == 0x01) {
        if (s_obdWaitPhys && slot == 0 && s_obdWaitPid != 0xFF && s_obdSem) {
            if (msg.data[3] == 0x78) s_obdPending = true;          // obdAsk() waits on
            else s_obdNrc = msg.data[3] ? msg.data[3] : 0xFF;
            xSemaphoreGive(s_obdSem);
        }
        return;
    }
    if (len < 3 || msg.data[1] != 0x41) return;
    elmSniffObdFrame(OBD_RESPONSE_MIN + (uint32_t)slot, msg.data, msg.data_length_code);
    const uint8_t pid   = msg.data[2];
    const uint8_t avail = (uint8_t)min((int)len - 2, (int)msg.data_length_code - 3);
    const uint8_t *d    = &msg.data[3];
    const uint8_t who   = (uint8_t)(1u << slot);
    const bool engine   = slot == 0;
    const bool awaited  = pid == s_obdWaitPid;

    // How long the answer took - the first one to a request, and one that
    // came after its wait had ended (late: obd_to and obd_p2can are both
    // shorter than this ECU takes).
    if (awaited ? s_obdGot == 0 : (pid == s_obdLastPid && s_obdLastOpen)) {
        const uint32_t us = micros() - s_obdSentAtUs;
        if (us < 5000000u) {
            s_obdLatAvgUs = s_obdLatAvgUs ? s_obdLatAvgUs - s_obdLatAvgUs / 8 + us / 8 : us;
            if (us > s_obdLatMaxUs) s_obdLatMaxUs = us;
        }
        if (!awaited) s_obdLate = s_obdLate + 1;
        s_obdLastOpen = false;
    }

    if ((pid & 0x1F) == 0 && pid <= 0xC0) {
        if (avail < 4) return;
        /*
         * Supported-PID bitmap: bit 7 of A is PID base+1 … bit 0 of D is
         * base+32. Bits are only ever SET: with functional addressing the
         * transmission ECU answers too, and its much shorter list must not
         * erase what the engine ECU reported.
         */
        for (uint8_t i = 0; i < 32; i++) {
            if (!((d[i / 8] >> (7 - i % 8)) & 1)) continue;
            const uint16_t p = pid + 1 + i;
            if (p <= 0xFF) s_pidSupport[p >> 3] |= (1 << (p & 7));
        }
        // Only the engine ECU's list completes a range: the transmission
        // ECU's shorter one answering first must not stand in for it.
        if (engine) s_rangeGot |= (uint8_t)(1 << (pid >> 5));
    } else if (engine || !(s_pidResponders[pid] & 0x01)) {
        // (Another computer's reading of a PID the engine ECU answers is
        // left out - see s_pidResponders.)
        decodeObdPidData(pid, d, (uint8_t)avail);
    }
    s_pidResponders[pid] = s_pidResponders[pid] | who;
    if (awaited && s_obdSem) {
        s_obdGot = s_obdGot | who;
        xSemaphoreGive(s_obdSem);
    }
}

/** @brief SAE J1979 wire byte width of a Mode 01 PID's data payload (0 = unknown). */
static uint8_t obdPidDataBytes(uint8_t pid) {
    if ((pid & 0x1F) == 0 && pid <= 0xC0) return 4;
    if (pid == 0x01) return 4;   // SAE J1979 PID 01 is A..D (4 B); table reads byte A
    if (pid == 0x03) return 2;   // SAE J1979 PID 03 is A, B (2 B); table reads byte A
    uint8_t w = 0;
    for (const auto &def : OBD_POLL_TABLE)
        if (def.pid == pid && def.off + def.bytes > w)
            w = (uint8_t)(def.off + def.bytes);
    return w;
}

/** One Mode 01 answer read another way (ObdChip.cpp: a car without CAN),
 *  decoded and published exactly as a CAN answer is. */
bool masterObdDecode(uint8_t pid, const uint8_t *d, uint8_t n) { return decodeObdPidData(pid, d, n); }
void masterObdHold(uint8_t pid, const uint8_t *d, uint8_t n) {
    const uint32_t answers = s_obdResponses;            // a reading again, not a new answer: the
    decodeObdPidData(pid, d, n);                        // rate the portal shows counts only those
    s_obdResponses = answers;                           // (the CAN poller stands down meanwhile)
}

/** @brief How one request went. */
enum AskResult : uint8_t {
    ASK_OK,        /**< The ECU answered.                                  */
    ASK_NO_REPLY,  /**< Nothing within the timeout.                        */
    ASK_NRC,       /**< The ECU refused it (negative response).            */
    ASK_BUSY,      /**< Never sent: bus held, guard up, or TX refused.     */
};

/**
 * @brief Send one request and wait for its reply, holding the bus.
 *
 * "Busy" is kept apart from "no reply": a request that never left must not
 * count against the ECU, or SSM2 holding the bus for a moment would look
 * like an ECU that does not speak OBD-II.
 */
/** millis() when obdAsk() last put a request on the bus. Pacing counts from
 *  here, not from when the poller asked for the bus: in AUTO an SSM2 exchange
 *  can hold the bus for tens of ms first. */
static uint32_t s_obdSentAtMs = 0;
/** Requests the engine computer answered (masterEngineAnswers). */
static volatile uint32_t s_obdEngineOk = 0;
uint32_t masterEngineAnswers() { return s_obdEngineOk; }

/**
 * The bus stays ours until the request is settled: answered by every computer
 * known to answer it, refused, or P2CAN (obd_p2can, 50 ms - what ISO 15765-4
 * gives an ECU) has passed since it went out, whichever is first. obd_to
 * alone used to end the wait - 20-25 ms on the car - and with it the hold on
 * the bus: an ECU answering in 35 ms was counted as silent (its PIDs backed
 * off to a trickle), and in AUTO the SSM2 engine put a 15-frame request into
 * the window the ECU was still answering in. An ECU that answers at once is
 * waited for exactly as long as before; obd_p2can 0 gives the old wait back.
 */
static AskResult obdAsk(uint8_t pid, uint32_t waitMs, bool functional) {
    if (!diagBusLock(250)) return ASK_BUSY;
    xSemaphoreTake(s_obdSem, 0);            // clear a stale give
    s_obdNrc = 0;
    s_obdGot = 0;
    s_obdPending = false;
    s_obdWaitPhys = !functional;
    // Physical: the engine ECU alone. Functional: whoever answered this PID
    // last time; nobody known yet (0) listens the window out, once.
    const uint8_t expect = functional ? (uint8_t)s_pidResponders[pid] : 0x01;
    s_obdLastOpen = false;
    s_obdLastPid  = pid;
    s_obdSentAtUs = micros();
    s_obdWaitPid  = pid;
    const bool sent = obdRequest(pid, functional);
    const uint32_t sentAt = millis();
    if (sent) { s_obdSentAtMs = sentAt; s_obdSentAtUs = micros(); }
    uint32_t window = max(waitMs, (uint32_t)Cfg.obdP2CanMs);
    while (sent) {
        const uint32_t waited = millis() - sentAt;
        if (waited >= window) break;
        if (xSemaphoreTake(s_obdSem, pdMS_TO_TICKS(window - waited)) != pdTRUE) break;
        if (s_obdPending) {                 // "still working": it answers later
            s_obdPending = false;
            window = max(window, (uint32_t)(millis() - sentAt) + OBD_PENDING_MS);
            continue;
        }
        if (s_obdNrc) break;
        if (expect && (s_obdGot & expect) == expect) break;
    }
    const uint8_t got = s_obdGot;
    s_obdWaitPid = 0xFF;
    // Who answers this PID is whoever just did: one that has stopped is not
    // waited for again, and its place as the preferred source goes with it.
    if (functional && got) s_pidResponders[pid] = got;
    if (got & 0x01) s_obdEngineOk = s_obdEngineOk + 1;
    if (sent && !got && !s_obdNrc) s_obdLastOpen = true;   // a reply from here on is late
    diagBusUnlock();
    if (!sent) return ASK_BUSY;
    if (s_obdNrc) return ASK_NRC;
    return got ? ASK_OK : ASK_NO_REPLY;
}
static AskResult obdAsk(uint8_t pid, uint32_t waitMs) {
    return obdAsk(pid, waitMs, !s_obdPhysical);
}

/**
 * @brief Packed multi-PID Service-01 query on physical 0x7E0 (SAE J1979 allows
 *        up to 6 PIDs in one single-frame request: 01 <p1>..<p6>, answered by
 *        a single or multi-frame ISO-TP 0x41 <p1><data1><p2><data2>... reply).
 */
static AskResult obdAskMulti(const uint8_t *batch, uint8_t count, uint32_t waitMs, uint8_t &gotMask) {
    gotMask = 0;
    if (count < 2 || count > 6) return ASK_BUSY;
    uint8_t req[7];
    req[0] = 0x01;
    memcpy(&req[1], batch, count);
    uint8_t rsp[48];
    size_t got = 0;
    const uint32_t t0Us = micros();
    const uint32_t window = max(waitMs, (uint32_t)Cfg.obdP2CanMs);
    const IsoResult ir = isoExchange(obdRequestId(0), obdResponseId(0), obdRequestId(0),
                                     req, (size_t)(1 + count), rsp, sizeof(rsp), got,
                                     window, nullptr, 0);
    if (ir == ISO_BUSY) return ASK_BUSY;
    s_obdSentAtMs = millis();
    if (ir == ISO_NRC) return rsp[2] == 0x21 || rsp[2] == 0x22 ? ASK_NO_REPLY : ASK_NRC;   // busy, not now: no refusal
    if (ir != ISO_OK || got < 2 || rsp[0] != 0x41) return ASK_NO_REPLY;

    const uint32_t us = micros() - t0Us;
    if (!diagSsmWanted() && us < 500000u) {
        s_obdLatAvgUs = s_obdLatAvgUs ? s_obdLatAvgUs - s_obdLatAvgUs / 8 + us / 8 : us;
        if (got <= 7 && us > s_obdLatMaxUs) s_obdLatMaxUs = us;
        else if (!s_obdLatMaxUs) s_obdLatMaxUs = us;
    }

    size_t pos = 1;
    while (pos < got) {
        const uint8_t rpid = rsp[pos];
        int kFound = -1;
        for (uint8_t k = 0; k < count; k++)
            if (batch[k] == rpid) { kFound = k; break; }
        if (kFound < 0) break;   // trailing ISO-TP padding or unexpected byte
        const uint8_t dlen = obdPidDataBytes(rpid);
        if (!dlen || pos + 1 + dlen > got) break;
        const uint8_t *d = &rsp[pos + 1];
        decodeObdPidData(rpid, d, dlen);
        s_pidResponders[rpid] = s_pidResponders[rpid] | 0x01;
        if (dlen <= 4) {
            uint8_t sf[8] = { (uint8_t)(2 + dlen), 0x41, rpid, 0, 0, 0, 0, 0 };
            memcpy(&sf[3], d, dlen);
            elmSniffObdFrame(OBD_RESPONSE_MIN, sf, 8);
        }
        gotMask |= (uint8_t)(1u << kFound);
        pos += 1 + dlen;
    }
    if (gotMask) s_obdEngineOk = s_obdEngineOk + 1;
    return gotMask ? ASK_OK : ASK_NO_REPLY;
}

uint32_t masterObdSupportMask(uint8_t basePid, bool &probed) {
    probed = (basePid <= 0xC0) && ((s_rangeGot & (1u << (basePid >> 5))) != 0);
    uint32_t mask = 0;
    for (uint8_t i = 0; i < 32; i++) {
        const uint16_t p = (uint16_t)basePid + 1u + i;
        if (p <= 0xFF && ((s_pidSupport[p >> 3] >> (p & 7)) & 1))
            mask |= (1UL << (31 - i));
    }
    return mask;
}

/** @name OBD-II request pacing
 *  The overall request budget (req_max_hz), shared by obdPollTask and Tier-3
 *  on-demand ELM327 queries so total OBD-II TX rate never exceeds req_max_hz.
 *  @{ */
static volatile uint32_t s_reqLastSendMs = 0;
/** @brief Wait for the budget's next request (req_max_hz 0: no wait). It
 *         delays, never drops. */
static void obdPace() {
    if (!Cfg.reqMaxHz) return;
    const uint32_t minGap = max((uint32_t)1, (uint32_t)(1000u / Cfg.reqMaxHz));
    const uint32_t since  = millis() - s_reqLastSendMs;
    if (since < minGap) vTaskDelay(pdMS_TO_TICKS(minGap - since));
}
/** @} */

uint8_t masterObdQueryPid(uint8_t pid, uint32_t waitMs) {
    if (!diagGuardOk() || !masterHeardWithin(250)) return (uint8_t)ASK_BUSY;
    if (Cfg.reqMaxHz) {
        obdPace();
        if (!diagGuardOk() || !masterHeardWithin(250)) return (uint8_t)ASK_BUSY;
    }
    const AskResult r = obdAsk(pid, waitMs);
    if (r != ASK_BUSY) s_reqLastSendMs = s_obdSentAtMs;
    return (uint8_t)r;
}

/**
 * @brief Fetch every supported-PID bitmap after 0x00 that is known to exist
 *        and has not arrived yet, in order (each one says whether the next
 *        exists). A transient miss is retried, and whatever is still missing
 *        is fetched on a later pass instead of being lost for the session.
 * @return true once every existing range is in.
 */
static bool obdProbeRanges() {
    for (uint16_t base = 0x20; base <= 0xC0; base += 0x20) {
        // Bit 0 of the previous range's D says whether this one exists.
        if (!((s_pidSupport[base >> 3] >> (base & 7)) & 1)) break;
        if (s_rangeGot & (1 << (base >> 5))) continue;
        bool got = false;
        for (int attempt = 0; attempt < 3 && !got; attempt++) {
            const AskResult r = obdAsk((uint8_t)base, 150);
            got = r == ASK_OK && (s_rangeGot & (1 << (base >> 5)));
            if (r == ASK_NRC) break;           // refused: it will not change
        }
        if (!got) return false;
    }
    return true;
}

/** @brief Supported PIDs, and the count the portal shows. */
static void obdCountSupported() {
    uint8_t cnt = 0;
    for (int p = 1; p < 256; p++)
        if ((s_pidSupport[p >> 3] >> (p & 7)) & 1) cnt++;
    s_pidSupportCount = cnt;
}

/**
 * @brief Auto-disable configured OBD-II PIDs the ECU's live supported-PID
 *        bitmap reports as unsupported (bit 0). Only called once every
 *        existing range (0x00/20/40/60...) has been read, so a transient miss
 *        on one range never disables supported PIDs.
 */
static void autoDisableUnsupportedPids() {
    size_t disabled = 0;
    Cfg.lock();
    for (auto &p : Cfg.pids) {
        if (!p.enabled) continue;
        if (!((s_pidSupport[p.pid >> 3] >> (p.pid & 7)) & 1)) {
            p.enabled = false;
            disabled++;
        }
    }
    if (disabled) {
        Cfg.generation++;
        Cfg.requestSave();
    }
    Cfg.unlock();
    if (disabled)
        log_i("OBD-II: auto-disabled %u PID(s) unsupported by this ECU", (unsigned)disabled);
}

/**
 * @brief Read the supported-PID bitmaps 0x00, 0x20 … 0xC0.
 *
 * Asks the engine ECU directly first. If it will not answer a physical
 * request, asks everyone and stays functional from then on.
 *
 * @return ASK_OK when the ECU answered PID 0x00, ASK_BUSY when the question
 *         could not be put, ASK_NO_REPLY when nobody answered it.
 */
/** A physical (0x7E0) request has answered this session: once true, the probe
 *  never reverts to functional 0x7DF, which would reach the transmission ECU. */
static bool    s_physicalConfirmed = false;
static uint8_t s_physMisses = 0;   /**< Consecutive physical probe misses (auto). */
static bool    s_multiPidConfirmed   = false;
static bool    s_multiPidUnsupported = false;
static uint8_t  s_multiPidMax    = 6;      /**< PIDs a request it answers.    */
static uint8_t  s_multiPidSilent = 0;      /**< Tries nobody answered yet...  */
static uint32_t s_multiPidTryMs  = 0;      /**< ...the last of them then.     */

/** The car's answer to the probe came on 29-bit identifiers, though asked on
 *  11-bit ones? No: the 29-bit form is tried as a question of its own, once
 *  neither the engine computer (physical) nor anyone (functional) answered
 *  in 11-bit form (obd_id_bits 0). Answered, the car is 29-bit for this power
 *  cycle; the engine is the computer that answered from 0x10, else the first
 *  that answered at all. */
static bool s_obd29Confirmed = false;
static AskResult obdTry29() {
    if (Cfg.obdIdBits != 0 || s_obd29Confirmed || s_physicalConfirmed) return ASK_NO_REPLY;
    s_obd29Probe = true;
    const AskResult r = obdAsk(0x00, 150, true);   // 0x18DB33F1 01 00
    s_obd29Probe = false;
    if (r != ASK_OK) return r;
    const uint8_t got = s_obdGot;
    if (!(got & 0x01))
        for (int n = 1; n < 8; n++)
            if (got & (1u << n)) {                  // that one is the engine computer
                const uint8_t a = s_obd29Addr[n];
                s_obd29Addr[n] = s_obd29Addr[0];
                s_obd29Addr[0] = a;
                break;
            }
    s_obd29 = true;                                 // from here on, everyone's form
    s_obd29Confirmed = true;
    s_physMisses = 0;
    s_obdPhysical = true;
    log_i("OBD-II: the car answers on 29-bit identifiers (engine computer 0x%02X)", s_obd29Addr[0]);
    return ASK_OK;
}

static AskResult obdProbe(bool &rangesComplete) {
    // Identifiers: 11 or 29 bits as set, or (0) 11 until the car shows 29.
    if (Cfg.obdIdBits == 29) s_obd29 = true;
    else if (Cfg.obdIdBits == 11) s_obd29 = false;
    // Addressing: 1 = engine ECU only, 2 = all ECUs, 0 = try the first.
    if (Cfg.obdAddressing == 2) s_obdPhysical = false;
    else if (Cfg.obdAddressing == 1) s_obdPhysical = true;
    AskResult r;
    if (Cfg.obdAddressing == 2) {
        r = obdAsk(0x00, 150, true);
        if (r != ASK_OK && (r == ASK_BUSY || (r = obdTry29()) != ASK_OK)) return r;
        if (s_obd29Confirmed) s_obdPhysical = false;
    } else {
        r = obdAsk(0x00, 150, false);           // the engine ECU directly, on 0x7E0
        if (r == ASK_OK) { s_physicalConfirmed = true; s_physMisses = 0; }
        else if (r == ASK_BUSY || Cfg.obdAddressing == 1) return r;
        // Never revert to functional once physical has worked, and give physical
        // several tries before ever addressing every ECU - a transient miss at
        // startup must not switch us to 0x7DF, which the transmission ECU answers.
        else if (s_physicalConfirmed || ++s_physMisses < 4) return r;
        else {
            r = obdAsk(0x00, 150, true);        // last resort: functional 0x7DF
            if (r == ASK_OK) {
                s_obdPhysical = false;
                log_w("OBD-II: engine ECU ignored %u physical probes - falling back to 0x7DF",
                      s_physMisses);
            } else if (r == ASK_BUSY || (r = obdTry29()) != ASK_OK) {
                return r;                       // nobody, in either form
            }
        }
    }
    rangesComplete = obdProbeRanges();
    obdCountSupported();
    s_pidSupportKnown = true;
    if (rangesComplete) autoDisableUnsupportedPids();
    log_i("OBD-II: ECU supports %u PIDs (%s addressing)%s", s_pidSupportCount,
          s_obdPhysical ? (s_obd29 ? "physical 29-bit" : "physical 0x7E0")
                        : (s_obd29 ? "functional 0x18DB33F1" : "functional 0x7DF"),
          rangesComplete ? "" : " - some ranges still to read");
    return ASK_OK;
}

/** @brief Is every value this PID returns already arriving from a better
 *         source?  Then asking for it again is pure bus time. */
static bool obdPidCovered(uint8_t pid) {
    bool anyRow = false;
    for (const auto &def : OBD_POLL_TABLE) {
        if (def.pid != pid) continue;
        anyRow = true;
        // Cfg.coverMs (2.5 s by default): longer than the slowest refresh of
        // a broadcast value, so a slow-but-live one is never taken for missing.
        if (!metricCoveredAbove(def.metric_id, SRC_OBD, Cfg.coverMs)) return false;
    }
    return anyRow;
}

/** Requests in a row with no answer at all that mean the ECU has stopped. */
static constexpr uint8_t OBD_GONE_RUN = 10;

/**
 * @name OBD-II poll order
 *
 * The table asks for more than fits: the car's 66 PIDs at their periods come
 * to some 200 requests a second, and with a 20 ms pause the bus carries about
 * 40. Asked each in turn, every PID quicker than one round of the table was
 * asked once a round - with all of them supported, engine speed (50 ms) and
 * coolant (1000 ms) both every 1.3 s. The period meant nothing.
 *
 * So the PID asked next is the one most overdue for its own period: late by
 * the largest share of it. With more due than there is time for, the quick
 * ones are then slowed by the same factor rather than to the same interval;
 * with time to spare, a 50 ms PID is not kept waiting behind ten 1 s ones
 * that fell due together. Two limits keep that from costing the slow ones: no
 * PID waits more than OBD_LATE_MAX_MS past its time, and none is left until
 * its value would age out of the broadcast (metric_ttl_ms). Those go first,
 * the longest over first - which with no time to spare at all is each in turn
 * again.
 *
 * The requests and their pacing are the same; only which PID a request
 * carries changes. obd_order 1 gives the old order back.
 *
 * Times are kept as "scheduled at" and "wait", and compared as time elapsed -
 * never as a signed distance to a deadline: a deadline more than 24.8 days
 * old reads as one in the future. (Zeroing the deadlines when the ECU answered
 * again did exactly that on a master powered for longer: no PID was asked
 * until the clock wrapped, up to 24.8 days on.)
 * @{
 */
static constexpr uint32_t OBD_LATE_MAX_MS = 1000;

static struct {
    uint32_t at[256];      /**< millis() the PID was last scheduled: asked,
                                found covered, or found the bus busy.         */
    uint16_t wait[256];    /**< Not before this long after that: its period,
                                or the back-off of one that does not answer.  */
    uint8_t  misses[256];  /**< Requests in a row it did not answer.          */
    uint8_t  seen[32];     /**< Bit per PID: scheduled since the poll began.  */
    uint16_t recheckAt[256]; /**< Seconds (millis / 1000, wrapping) of its last
                                  re-check (masterRecheckWanted).             */
} s_poll;

/** @brief A covered PID due to be asked anyway, so that the learned signal
 *         standing in for it is checked against the ECU (recheckSample). */
static bool obdRecheckDue(uint8_t pid) {
    // Elapsed seconds in 16 bits: right for any interval under 18 hours.
    const uint16_t since = (uint16_t)(millis() / 1000) - s_poll.recheckAt[pid];
    if (!Cfg.learnRecheckS || since < Cfg.learnRecheckS) return false;
    for (const auto &def : OBD_POLL_TABLE)
        if (def.pid == pid && masterRecheckWanted(def.metric_id)) return true;
    return false;
}

static bool pollSeen(uint8_t pid) { return (s_poll.seen[pid >> 3] >> (pid & 7)) & 1; }

/** @brief @p pid is not looked at again for @p waitMs. */
static void pollSchedule(uint8_t pid, uint32_t waitMs) {
    s_poll.at[pid]   = millis();
    s_poll.wait[pid] = (uint16_t)min(waitMs, (uint32_t)60000);
    s_poll.seen[pid >> 3] |= (uint8_t)(1 << (pid & 7));
}

/** @brief Begin again: every PID is asked once, in table order, and is back
 *         on its own period (the ECU has been away). */
static void pollRestart() {
    memset(s_poll.misses, 0, sizeof(s_poll.misses));
    memset(s_poll.seen, 0, sizeof(s_poll.seen));
    s_multiPidConfirmed   = false;
    s_multiPidUnsupported = false;
    s_multiPidSilent      = 0;
    s_multiPidMax         = 6;
}

/**
 * @brief The PID to ask now.
 * @param last     Index of the one chosen before ("each in turn" goes on from it).
 * @param skip     Optional 256-bit mask of PIDs already chosen for this batch.
 * @param allSeen  Out: every enabled, supported PID has had its first turn.
 * @param idleMs   Out: with nothing due, how long until something is (1-10 ms).
 * @return Index into @p pids, or -1 with nothing due.
 */
static int obdPickNext(const std::vector<RtPid> &pids, int last, const uint8_t *skip,
                       bool &allSeen, uint32_t &idleMs) {
    const bool     inTurn  = Cfg.obdOrder == 1;
    const uint32_t now     = millis();
    const uint32_t ttl     = Cfg.metricTtlMs;
    const uint32_t staleAt = ttl - min(ttl / 4, (uint32_t)500);   // with room for the ones ahead
    const int      n       = (int)pids.size();
    int      best = -1;
    bool     bestFirst = false;        // the best so far has never been asked
    bool     bestOver  = false;        // ...or is past one of the two limits
    uint32_t bestBy = 0, bestLate = 0, bestWait = 1;
    allSeen = true;
    idleMs  = 10;
    for (int k = 0; k < n; k++) {
        const int    i = inTurn ? (int)(((uint32_t)(last + 1) + (uint32_t)k) % (uint32_t)n) : k;
        const RtPid &p = pids[i];
        if (!p.enabled || !obdPidSupported(p.pid)) continue;
        const bool first = !pollSeen(p.pid);
        if (first) allSeen = false;
        if (skip && ((skip[p.pid >> 3] >> (p.pid & 7)) & 1)) continue;
        if (bestFirst || (inTurn && best >= 0)) continue;     // chosen; only counting now
        if (first) { best = i; bestFirst = true; continue; }  // its first turn, in table order
        const uint32_t wait  = s_poll.wait[p.pid] ? s_poll.wait[p.pid] : 1;
        const uint32_t since = now - s_poll.at[p.pid];
        if (since < wait) { idleMs = min(idleMs, wait - since); continue; }
        if (inTurn) { best = i; continue; }
        const uint32_t late  = since - wait;
        const uint32_t limit = min(wait + OBD_LATE_MAX_MS, max(wait, staleAt));
        static_assert(OBD_LATE_MAX_MS * 60000ull < 0xFFFFFFFFull, "late x wait below, of two not past their limits");
        const bool     over  = since >= limit;
        const uint32_t by    = over ? since - limit : 0;
        bool better;
        if (best < 0)              better = true;
        else if (over != bestOver) better = over;
        else if (over)             better = by > bestBy;
        else                       better = late * bestWait > bestLate * wait;   // under 1,000 x 60,000: fits
        if (better) { best = i; bestOver = over; bestBy = by; bestLate = late; bestWait = wait; }
    }
    if (idleMs < 1) idleMs = 1;
    return best;
}
/** @} */

static uint32_t pollMissPeriod(uint8_t pid, uint16_t baseMs) {
    uint32_t period = baseMs ? baseMs : 100;
    if (s_poll.misses[pid] < 255) s_poll.misses[pid]++;
    if (s_poll.misses[pid] >= 3) {
        const uint32_t back = min((uint32_t)10000,
                                  (uint32_t)500 << min(s_poll.misses[pid] - 3, 5));
        period = max(period, back);
    }
    return period;
}

/**
 * @brief PID scheduler with per-PID periods, one request in flight at a time.
 *
 * Waits for each reply rather than a fixed gap, so a quick ECU is polled
 * quickly and a slow one is never flooded. Learns the supported-PID bitmap
 * first and only ever asks for what the ECU claims, then skips anything a
 * better source already delivers.
 *
 * A PID the ECU claims but does not answer (or refuses) is asked less and
 * less often - down to once every 10 s - instead of costing a full timeout
 * every period; one answer puts it straight back on its normal period. With
 * the ECU asleep and the bus still awake that turns a steady stream of
 * unanswered requests into a trickle.
 */
static void obdPollTask(void *) {
    std::vector<RtPid> pids;
    uint32_t pidGen = 0xFFFFFFFF;
    uint32_t lastProbe = 0, lastRanges = 0;
    uint8_t  probeFails = 0, rangeTries = 0;
    bool     rangesComplete = true;
    uint8_t  unanswered = 0;           /**< Requests in a row nothing answered. */
    bool     wasGone = false;          /**< Back to probing after such a run.   */
    int      last = -1;                /**< Index of the PID chosen last.       */

    for (;;) {
        if (!diagObdWanted() || !(diagBusAlive() || s_quietUpMs) || !diagGuardOk()) {
            s_obdActive = false;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        if (pidGen != Cfg.generation) {
            Cfg.lock(); pidGen = Cfg.generation; pids = Cfg.pids; Cfg.unlock();
        }
        // A fixed addressing choice from the portal applies at once; "auto"
        // keeps whatever the probe found.
        if (Cfg.obdAddressing == 1) s_obdPhysical = true;
        else if (Cfg.obdAddressing == 2) s_obdPhysical = false;

        if (!s_pidSupportKnown) {
            s_obdActive = false;
            const uint32_t now = millis();
            if (now - lastProbe >= (probeFails < 3 ? 1000u : 10000u)) {
                lastProbe = lastRanges = now;
                const AskResult r = obdProbe(rangesComplete);
                if (r == ASK_OK) {
                    // Back after being away (a probe went unanswered first):
                    // every PID straight back on its normal period, not on the
                    // back-off it ran up while nothing answered.
                    if (wasGone && probeFails) {
                        pollRestart();
                        last = -1;
                        log_i("OBD-II: the ECU answers again - polling resumed");
                    }
                    wasGone = false;
                    probeFails = 0;
                    diagReportObd(true);
                }
                else if (r != ASK_BUSY) {
                    probeFails = (uint8_t)min(probeFails + 1, 200);
                    if (probeFails == 3) {
                        diagReportObd(false);
                        log_w("OBD-II: no answer to PID 0x00 three times - retrying every 10 s");
                    }
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        s_obdActive = true;

        // Bitmap ranges that did not arrive at the probe: try again now and
        // then, so PIDs above 0x20 are not lost to one missed reply.
        if (!rangesComplete && millis() - lastRanges >= 15000) {
            lastRanges = millis();
            rangesComplete = obdProbeRanges();
            obdCountSupported();
            if (rangesComplete) {
                autoDisableUnsupportedPids();
                log_i("OBD-II: all PID ranges read - ECU supports %u PIDs", s_pidSupportCount);
            } else if (++rangeTries >= 20) {           // 5 minutes: it is not coming
                rangesComplete = true;
                log_w("OBD-II: some PID ranges never arrived - using the %u PIDs known",
                      s_pidSupportCount);
            }
        }

        // The PID to ask. One a better source already delivers is not asked:
        // it is looked at again in a second, and the next one chosen.
        int idx; bool allSeen; uint32_t idleMs;
        bool recheck = false;
        for (;;) {
            idx = obdPickNext(pids, last, nullptr, allSeen, idleMs);
            if (idx < 0) break;
            last = idx;
            if (!obdPidCovered(pids[idx].pid)) break;
            if ((recheck = obdRecheckDue(pids[idx].pid))) break;   // asked anyway, once
            pollSchedule(pids[idx].pid, 1000);
        }
        if (allSeen) s_obdSettled = true;    // every PID has had a turn: coverage is known
        if (idx < 0) { vTaskDelay(pdMS_TO_TICKS(idleMs)); continue; }
        const RtPid &p = pids[idx];

        obdPace();

        // Packed multi-PID Mode 01 (up to 6 due data PIDs per physical 0x7E0
        // request). Falls back to single-PID if the ECU refuses it, or ignores
        // it three times, two seconds apart: one answer that did not come may
        // have been lost - one in eleven on the car's drive of 2026-12-04 - and
        // the first one lost left it off for the drive (`obd_multi_first_lost`).
        int     batchIdx[6]  = { idx };
        uint8_t batchPids[6] = { p.pid };
        uint8_t batchCount   = 1;
        if (!recheck && Cfg.obdMulti && s_obdPhysical && !s_multiPidUnsupported &&
            (!s_multiPidSilent || millis() - s_multiPidTryMs >= 2000) &&
            Cfg.obdOrder == 0 && (p.pid & 0x1F) != 0 && obdPidDataBytes(p.pid) > 0) {
            uint8_t picked[32] = {};
            picked[p.pid >> 3] |= (uint8_t)(1u << (p.pid & 7));
            while (batchCount < s_multiPidMax) {
                bool dummySeen; uint32_t dummyIdle;
                const int ni = obdPickNext(pids, last, picked, dummySeen, dummyIdle);
                if (ni < 0) break;
                const uint8_t npid = pids[ni].pid;
                picked[npid >> 3] |= (uint8_t)(1u << (npid & 7));
                if (obdPidCovered(npid)) {
                    if (!obdRecheckDue(npid)) pollSchedule(npid, 1000);
                    continue;
                }
                if ((npid & 0x1F) == 0 || obdPidDataBytes(npid) == 0) continue;
                batchIdx[batchCount]  = ni;
                batchPids[batchCount] = npid;
                batchCount++;
            }
        }

        if (batchCount >= 2) {
            uint8_t gotMask = 0;
            const AskResult mr = obdAskMulti(batchPids, batchCount, Cfg.obdTimeoutMs, gotMask);
            if (mr != ASK_BUSY) s_reqLastSendMs = s_obdSentAtMs;
            if (mr == ASK_OK) {
                s_multiPidConfirmed = true;
                s_multiPidSilent    = 0;
                unanswered = 0;
                // The first few answered and none after them: an ECU that takes
                // that many a request (`obd_multi_few`). The others were not
                // missed: they are asked next.
                const bool few = (gotMask & (gotMask + 1)) == 0 && gotMask != (1u << batchCount) - 1;
                if (few) {
                    s_multiPidMax = (uint8_t)__builtin_popcount(gotMask);
                    if (s_multiPidMax < 2) s_multiPidUnsupported = true;
                    log_i("OBD-II: the ECU answers %u PID(s) of a request", (unsigned)s_multiPidMax);
                }
                for (uint8_t k = 0; k < batchCount; k++) {
                    const RtPid &bp = pids[batchIdx[k]];
                    if (few && !((gotMask >> k) & 1)) continue;
                    if ((gotMask >> k) & 1) {
                        s_poll.misses[bp.pid] = 0;
                        pollSchedule(bp.pid, bp.periodMs ? bp.periodMs : 100);
                    } else {
                        pollSchedule(bp.pid, pollMissPeriod(bp.pid, bp.periodMs));
                    }
                }
                masterUpdateDerived();
                vTaskDelay(pdMS_TO_TICKS(Cfg.obdGapMs ? Cfg.obdGapMs : 1));
                continue;
            }
            if (mr == ASK_BUSY) {
                pollSchedule(p.pid, 20);
                vTaskDelay(pdMS_TO_TICKS(Cfg.obdGapMs ? Cfg.obdGapMs : 1));
                continue;
            }
            if (!s_multiPidConfirmed) {
                s_multiPidTryMs = millis();
                if (mr == ASK_NRC || ++s_multiPidSilent >= 3) {
                    s_multiPidUnsupported = true;
                    log_i("OBD-II: ECU does not answer multi-PID Mode 01 - using single-PID requests");
                }
                unanswered = 0;
                vTaskDelay(pdMS_TO_TICKS(Cfg.obdGapMs ? Cfg.obdGapMs : 1));
                continue;
            }
            if (mr == ASK_NRC) {
                // One PID in the batch caused an NRC: let the next pass ask p.pid
                // on its own so only the unsupported PID backs off.
                unanswered = 0;
                obdPace();
            } else {
                // ASK_NO_REPLY after multi-PID was already confirmed working.
                if (++unanswered >= OBD_GONE_RUN) {
                    unanswered = 0;
                    wasGone = true;
                    s_pidSupportKnown = false;
                    s_obdActive = false;
                    s_obdSettled = true;
                    probeFails = 0;
                    lastProbe = millis();
                    diagReportObd(false);
                    log_w("OBD-II: %u requests in a row unanswered - the ECU has stopped; probing "
                          "it instead of polling every PID", (unsigned)OBD_GONE_RUN);
                    continue;
                }
                for (uint8_t k = 0; k < batchCount; k++) {
                    const RtPid &bp = pids[batchIdx[k]];
                    pollSchedule(bp.pid, pollMissPeriod(bp.pid, bp.periodMs));
                }
                vTaskDelay(pdMS_TO_TICKS(Cfg.obdGapMs ? Cfg.obdGapMs : 1));
                continue;
            }
        }

        const AskResult r = obdAsk(p.pid, Cfg.obdTimeoutMs);
        if (recheck && r != ASK_BUSY) s_poll.recheckAt[p.pid] = (uint16_t)(millis() / 1000);
        // The budget counts from when the request really went out (see
        // s_obdSentAtMs); a request that never went out does not count.
        if (r != ASK_BUSY) s_reqLastSendMs = s_obdSentAtMs;
        // A run of requests nothing answered - not one PID, all of them: the
        // ECU has stopped (ignition off with the bus kept up by another
        // module, or not answering at all). Each PID's own back-off would
        // still ask every one of them every 10 s - with the car's 60-odd
        // PIDs, six requests a second for as long as the bus stays up, the
        // kind of traffic that keeps modules from going to sleep. Back to
        // the probe instead: one request every 10 s until it answers.
        if (r == ASK_OK || r == ASK_NRC) unanswered = 0;
        else if (r == ASK_NO_REPLY && ++unanswered >= OBD_GONE_RUN) {
            unanswered = 0;
            wasGone = true;
            s_pidSupportKnown = false;
            s_obdActive = false;
            s_obdSettled = true;             // it has shown what it will answer
            probeFails = 0;
            lastProbe = millis();
            diagReportObd(false);
            log_w("OBD-II: %u requests in a row unanswered - the ECU has stopped; probing "
                  "it instead of polling every PID", (unsigned)OBD_GONE_RUN);
            continue;
        }
        uint32_t period = p.periodMs ? p.periodMs : 100;
        if (r == ASK_OK) {
            s_poll.misses[p.pid] = 0;
            masterUpdateDerived();
        } else if (r == ASK_BUSY) {
            period = 20;                 // not the ECU's fault: soon again
        } else {
            period = pollMissPeriod(p.pid, p.periodMs);
        }
        pollSchedule(p.pid, period);
        vTaskDelay(pdMS_TO_TICKS(Cfg.obdGapMs ? Cfg.obdGapMs : 1));
    }
}

/* ═══════════════════════════ derived channels ════════════════════════════ */

/** A broadcast period above which an answer's own moment counts (masterUpdateDerived()). */
static constexpr uint16_t DERIVE_EVERY_MS = 200;
static void deriveValues();

/**
 * @brief The pollers', after every answer. The broadcaster works the derived
 *        values out before each packet anyway, fifty times a second on this
 *        car, and nothing sees them in between: only with packets far apart
 *        does it matter that an answer's values are used while they are new.
 */
void masterUpdateDerived() {
    if (Cfg.broadcastMs > DERIVE_EVERY_MS) deriveValues();
}

/**
 * @brief Publish the channels that are computed rather than read.
 *
 * Boost in bar for the gauges, AFR from lambda, injector duty from pulse
 * width and RPM, and the electrical channels the displays already have gauges
 * for: the ECU's supply voltage is the 12 V rail, and once the engine turns
 * it is the alternator's output. Each has an SSM2 route and an OBD-II route,
 * so the gauges work whichever engine is talking.
 */
static void deriveValues() {
    struct Snap { float v; uint32_t age; uint8_t src; bool ok; };
    static const uint16_t IDS[] = {
        METRIC_ID_SSM_MAP_REL, METRIC_ID_MAP, METRIC_ID_SSM_ATMOS, METRIC_ID_BARO,
        METRIC_ID_SSM_LAMBDA, METRIC_ID_WB_B1S1_LAMBDA, METRIC_ID_WBC_B1S1_LAMBDA,
        METRIC_ID_RPM, METRIC_ID_SSM_INJ_PW1, METRIC_ID_BATT_VOLTAGE,
        METRIC_ID_GEAR_LEVER, METRIC_ID_REVERSE, METRIC_ID_PARK, METRIC_ID_NEUTRAL, METRIC_ID_DRIVE,
        METRIC_ID_DOOR_OPEN, METRIC_ID_DOOR_FL, METRIC_ID_DOOR_FR, METRIC_ID_DOOR_RL,
        METRIC_ID_DOOR_RR, METRIC_ID_TRUNK, METRIC_ID_HOOD,
        METRIC_ID_SSM_ODOMETER, METRIC_ID_ODOMETER,
        METRIC_ID_TORQUE_NM, METRIC_ID_TURBINE_RPM
    };
    enum {
        K_SSM_MAP_REL, K_MAP, K_SSM_ATMOS, K_BARO,
        K_SSM_LAM, K_WB_LAM, K_WBC_LAM,
        K_RPM, K_INJ_PW1, K_BATT,
        K_LEVER, K_REV, K_PARK, K_NEUT, K_DRV,
        K_DOOR_OPEN, K_DFL, K_DFR, K_DRL, K_DRR, K_TRUNK, K_HOOD,
        K_SSM_ODO, K_ODO, K_TORQUE, K_TURBINE, K_COUNT
    };
    // Where each of them is in the store: looked for until it is there, then
    // known for good (a slot is never given back). 0: not yet; else slot + 1.
    static uint8_t at[K_COUNT] = {};
    Snap sn[K_COUNT];
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_metricMux);
    for (size_t i = 0; i < K_COUNT; i++) {
        if (!at[i])
            if (const MasterMetric *found = findSlot(IDS[i])) at[i] = (uint8_t)(found - s_metrics + 1);
        const MasterMetric *m = at[i] ? &s_metrics[at[i] - 1] : nullptr;
        if (m) sn[i] = { m->value, ageAt(now, m->lastUpdateMs), m->source, true };
        else   sn[i] = { 0.0f, 0xFFFFFFFFu, SRC_NONE, false };
    }
    portEXIT_CRITICAL(&s_metricMux);
    DerivedBatch out(now);                 // stored together at the end

    const uint32_t FRESH = 600;
    if (sn[K_SSM_MAP_REL].ok && sn[K_SSM_MAP_REL].age < FRESH)
        out.add(METRIC_ID_BOOST, sn[K_SSM_MAP_REL].v / 100.0f);
    else if (sn[K_MAP].ok && sn[K_MAP].age < FRESH) {
        if (sn[K_SSM_ATMOS].ok && sn[K_SSM_ATMOS].age < 5000)
            out.add(METRIC_ID_BOOST, (sn[K_MAP].v - sn[K_SSM_ATMOS].v) / 100.0f);
        else if (sn[K_BARO].ok && sn[K_BARO].age < 5000)
            out.add(METRIC_ID_BOOST, (sn[K_MAP].v - sn[K_BARO].v) / 100.0f);
    }

    static const uint8_t LAM_K[] = { K_SSM_LAM, K_WB_LAM, K_WBC_LAM };
    for (uint8_t k : LAM_K)
        if (sn[k].ok && sn[k].age < FRESH && sn[k].v > 0.3f && sn[k].v < 3.0f) {
            out.add(METRIC_ID_AFR, sn[k].v * 14.7f);
            break;
        }

    const bool haveRpm = sn[K_RPM].ok && sn[K_RPM].age < FRESH;
    if (haveRpm && sn[K_INJ_PW1].ok && sn[K_INJ_PW1].age < FRESH)
        out.add(METRIC_ID_SSM_INJ_DUTY, sn[K_RPM].v * sn[K_INJ_PW1].v / 1200.0f);

    // Power from the engine's own torque figure (negative on the overrun),
    // and the torque converter's slip: engine speed less the CVT's input.
    if (haveRpm && sn[K_TORQUE].ok && sn[K_TORQUE].age < FRESH)
        out.add(METRIC_ID_POWER_KW, roundf(sn[K_TORQUE].v * sn[K_RPM].v / 9549.3f * 10.0f) / 10.0f);
    if (haveRpm && sn[K_TURBINE].ok && sn[K_TURBINE].age < FRESH)
        out.add(METRIC_ID_TC_SLIP, sn[K_RPM].v - sn[K_TURBINE].v);

    if (sn[K_BATT].ok && sn[K_BATT].age < 1500) {
        out.add(METRIC_ID_RAIL_12V, sn[K_BATT].v);
        if (haveRpm && sn[K_RPM].v > 400.0f)
            out.add(METRIC_ID_ALT_VOLTAGE, sn[K_BATT].v);
    }

    /*
     * The gear lever and "a door is open", from switches taught one at a
     * time: a lever whose positions are separate bits (P in one byte, R in
     * another), and doors the car reports one by one. A field taught onto the
     * lever or onto "door open" itself wins; these only stand in for it.
     * Body frames can be slow, hence the longer freshness.
     */
    const uint32_t BODY_FRESH = 2500;
    if (!(sn[K_LEVER].ok && sn[K_LEVER].src == SRC_RAW && sn[K_LEVER].age < BODY_FRESH)) {
        static const struct { uint8_t k; char c; } POS[] = {
            { K_REV, 'R' }, { K_PARK, 'P' }, { K_NEUT, 'N' }, { K_DRV, 'D' } };
        for (const auto &p : POS)
            if (sn[p.k].ok && sn[p.k].age < BODY_FRESH && sn[p.k].v >= 0.5f) {
                out.add(METRIC_ID_GEAR_LEVER, (float)p.c);
                break;
            }
    }
    if (!(sn[K_DOOR_OPEN].ok && sn[K_DOOR_OPEN].src == SRC_RAW && sn[K_DOOR_OPEN].age < BODY_FRESH)) {
        static const uint8_t DOORS[] = { K_DFL, K_DFR, K_DRL, K_DRR, K_TRUNK, K_HOOD };
        bool known = false, open = false;
        for (uint8_t k : DOORS)
            if (sn[k].ok && sn[k].age < BODY_FRESH) {
                known = true;
                open |= sn[k].v >= 0.5f;
            }
        if (known) out.add(METRIC_ID_DOOR_OPEN, open ? 1.0f : 0.0f);
    }

    // Oil change due: the interval on from the odometer at the last change.
    if (Cfg.oilAtKm >= 0) {
        float odo = 0.0f;
        bool haveOdo = false;
        if (sn[K_SSM_ODO].ok && sn[K_SSM_ODO].age < 20000 && sn[K_SSM_ODO].v > 0) {
            odo = sn[K_SSM_ODO].v; haveOdo = true;
        } else if (sn[K_ODO].ok && sn[K_ODO].age < 30000 && sn[K_ODO].v > 0) {
            odo = sn[K_ODO].v; haveOdo = true;
        }
        if (haveOdo)
            out.add(METRIC_ID_SERVICE_KM, (float)((double)Cfg.oilAtKm + Cfg.oilEveryKm - odo));
    }
}

bool masterOdometer(float &km) {
    float v; uint32_t age; uint8_t src;
    // SSM2 reads it every 5 s; OBD-II PID A6 on cars that have it.
    if (metricLookup(METRIC_ID_SSM_ODOMETER, v, age, src) && age < 20000 && v > 0) { km = v; return true; }
    if (metricLookup(METRIC_ID_ODOMETER, v, age, src) && age < 30000 && v > 0)     { km = v; return true; }
    return false;
}

bool masterServiceReset(char *why, size_t cap) {
    float odo;
    if (!masterOdometer(odo)) {
        snprintf(why, cap, "the odometer has not been read - switch the ignition on");
        return false;
    }
    Cfg.lock();
    Cfg.oilAtKm = (int32_t)lroundf(odo);
    Cfg.unlock();
    Cfg.requestSave();
    log_i("service: oil changed at %ld km, next at %ld km", (long)Cfg.oilAtKm,
          (long)(Cfg.oilAtKm + (int32_t)Cfg.oilEveryKm));
    return true;
}

/*
 * The road's slope and bank, as an aircraft's attitude indicator shows them.
 *
 * The stability unit's accelerometers measure the car's acceleration plus
 * gravity's share along each axis: standing on a hill the longitudinal one
 * reads g * sin(slope) although nothing moves (this car's 0x333 byte 3 reads
 * up to 4 counts parked, its two G bytes calibrated against the wheel speeds
 * - test_host/README.md). The speed's slope, and sideways speed x yaw rate,
 * are the acceleration alone. So
 *     pitch = asin(longitudinal sensor - speed's slope)   nose up +
 *     roll  = asin(lateral sensor - speed x yaw)           right side low +
 * the sensor averaged over the very second the speed's slope is fitted over
 * (a least-squares slope stands for the middle of its window), smoothed -
 * more slowly while the car accelerates or turns hard, when a scale error
 * would show as a slope - and less what the car reads on level ground
 * (att_pitch0 / att_roll0, the portal's "Level here"). Only from a sensor, a
 * field taught onto the G channels (SRC_RAW): gDerive's own G is the
 * kinematic part itself. The body's dive under braking and its roll in a
 * bend are in the reading, as an aircraft's attitude includes its own.
 */
static constexpr int ATT_N = 64;               /**< Sensor samples kept (~1.3 s at 50 Hz). */
static float s_attPitchRaw = NAN, s_attRollRaw = NAN;   /**< Smoothed, before the level offsets. */

/** @param lon,lat The G channels as they are in the store.
 *  @param out     Where the slope and the bank go. */
static void attitudeDerive(uint32_t now, bool haveLon, float lonKin, bool haveYaw, float latKin,
                           const MetricRef &lon, const MetricRef &lat, DerivedBatch &out) {
    static LastSecond::Sample lonRoom[ATT_N], latRoom[ATT_N];
    static LastSecond lonR(lonRoom, ATT_N), latR(latRoom, ATT_N);
    static uint32_t lastMs = 0;
    if (lon.ok && lon.source == SRC_RAW) lonR.update(now, lon.stampMs, lon.value);
    else                                 lonR.expire(now);
    // Sideways, the residual of each sample: speed x yaw moves with the bend.
    if (haveYaw && lat.ok && lat.source == SRC_RAW) latR.update(now, lat.stampMs, lat.value - latKin);
    else                                            latR.expire(now);

    const float dt = lastMs ? (float)(now - lastMs) / 1000.0f : 0.0f;
    lastMs = now;
    const bool hard = fabsf(lonKin) > 0.15f || fabsf(latKin) > 0.20f;
    const auto smooth = [dt, hard](float &state, float g) {
        const float deg = asinf(constrain(g, -0.9f, 0.9f)) * (float)(180.0 / M_PI);
        const float tau = hard ? 2.5f : 0.8f;          // seconds
        if (isnan(state) || dt <= 0 || dt > 2.0f) { state = deg; return; }
        state += (deg - state) * min(1.0f, dt / tau);
    };
    if (haveLon && lonR.count() >= 5)      smooth(s_attPitchRaw, lonR.mean() - lonKin);
    else if (now - lonR.newest() > 1500)   s_attPitchRaw = NAN;
    if (latR.count() >= 5)                 smooth(s_attRollRaw, latR.mean());
    else if (now - latR.newest() > 1500)   s_attRollRaw = NAN;
    if (!isnan(s_attPitchRaw)) {
        const float p = s_attPitchRaw - Cfg.attPitch0;
        out.add(METRIC_ID_ROAD_PITCH, roundf(p * 10) / 10);
        out.add(METRIC_ID_ROAD_GRADE, roundf(tanf(p * (float)M_PI / 180) * 1000) / 10);
    }
    if (!isnan(s_attRollRaw))
        out.add(METRIC_ID_ROAD_ROLL, roundf((s_attRollRaw - Cfg.attRoll0) * 10) / 10);
}

bool masterAttitudeLevel(char *why, size_t cap) {
    float v; uint32_t age; uint8_t src;
    if (!metricLookup(METRIC_ID_SPEED, v, age, src) || age > 1500 || v > 0.5f) {
        snprintf(why, cap, "the car must be standing still (and the speed known)");
        return false;
    }
    const float p = s_attPitchRaw, r = s_attRollRaw;
    if (isnan(p) && isnan(r)) {
        snprintf(why, cap, "no slope or bank yet - the stability unit's G fields must be taught");
        return false;
    }
    Cfg.lock();
    if (!isnan(p)) Cfg.attPitch0 = constrain(p, -20.0f, 20.0f);
    if (!isnan(r)) Cfg.attRoll0  = constrain(r, -20.0f, 20.0f);
    Cfg.unlock();
    Cfg.requestSave();
    log_i("attitude: level here - pitch %.1f, roll %.1f deg read as 0 from now on", p, r);
    return true;
}

/**
 * @brief Longitudinal and lateral G for the G-meter when the car does not
 *        broadcast them, or they are not taught yet.
 *
 * Longitudinal: the slope of the speed over the last second (least squares -
 * OBD-II speed comes in whole km/h, and a two-point difference of those is
 * 0.14 g of noise at 5 Hz). Lateral: speed times yaw rate, when a yaw rate is
 * known. Signs per ISO 8855: speeding up and turning left are positive.
 * A field taught onto either outranks these (SRC_RAW over SRC_DERIVED).
 * Called from the broadcast task only: it keeps its samples between calls.
 */
static void gDerive() {
    static LastSecond::Sample room[24];
    static LastSecond speeds(room, 24);
    static double lonKin = 0;                  // the speed's slope [g]...
    static bool   haveLon = false;             // ...when three samples give one
    static const uint16_t IDS[] = { METRIC_ID_SPEED, METRIC_ID_YAW_RATE, METRIC_ID_LON_ACCEL, METRIC_ID_LAT_ACCEL };
    MetricRef ref[4];
    // The samples' own time stamps, not millis() minus their ages: two clock
    // reads a tick apart made the same sample look new, and it went in twice.
    metricRefs(IDS, ref, 4);
    const MetricRef &speed = ref[0], &yaw = ref[1];
    const uint32_t now = millis();
    if (!speed.ok || (int32_t)(now - speed.stampMs) > 1500) { speeds.clear(); haveLon = false; return; }
    if (speeds.update(now, speed.stampMs, speed.value)) {
        haveLon = false;
        if (speeds.count() >= 3) lonKin = speeds.slope(haveLon) * (1.0 / 3.6 / 9.80665);
    }
    DerivedBatch out(now);
    // Three samples of a tenth of a second say nothing: 0.3 s of them at least.
    const bool lonOk = haveLon && now - speeds.oldest() >= 300;
    if (lonOk) out.add(METRIC_ID_LON_ACCEL, (float)lonKin);
    const bool haveYaw = yaw.ok && ageAt(now, yaw.stampMs) < 500 && yaw.source != SRC_DERIVED;
    const float latKin = haveYaw ? (float)((double)speed.value * yaw.value * (M_PI / 180.0 / 3.6 / 9.80665)) : 0.0f;
    if (haveYaw) out.add(METRIC_ID_LAT_ACCEL, latKin);
    attitudeDerive(now, lonOk, lonOk ? (float)lonKin : 0.0f, haveYaw, latKin, ref[2], ref[3], out);
}

static void setupTwai(bool silent);
static void errKindAdd(uint8_t code, bool silent, uint32_t errors);
static void applyRadioPower();

/** @brief Sleep the master when the bus has been quiet long enough.
 *  Defined further down, next to the rest of the sleep handling. */
static void sleepCheck();

/* ═══════════════════════ CAN TX line held recessive ══════════════════════
 *
 * A CAN bus idles recessive (high) and is pulled dominant (low) only while a
 * node transmits. Nothing here holds GPIO CAN_TX_GPIO high across a reset or a
 * brown-out, so if the transceiver's TX input floats or is driven low while the
 * ESP32 restarts - which is exactly what a cranking voltage dip can cause - the
 * transceiver drives the bus dominant and jams every module, the transmission
 * ECU included. The window before this firmware runs can only be covered by an
 * external pull-up on the TX line (see the flash checklist); what firmware can
 * do is drive the pin recessive the instant it starts, and latch it recessive
 * across deep sleep. Opt out of the sleep latch with tx_hold.
 */
/**
 * @brief Take the TX pad away from the CAN controller and drive it recessive.
 *
 * The level goes into the GPIO latch first and the pad becomes a GPIO output
 * second (gpio_set_direction routes it to the latch, away from the controller's
 * TX signal). The other way round - pinMode, then digitalWrite - the pad shows
 * the latch's reset value, 0 = dominant, for the moment in between.
 * txPadAttach() - or the next twai_driver_install() - routes the pad back to
 * the controller.
 */
/** The pad is the controller's, and the controller was started in normal mode
 *  with it: the one state a frame may be handed over in (masterTransmit). */
static volatile bool s_txLive = false;

/*
 * The transceiver's silent pin (can_xcvr 1: the TJA1051T/3 of the Adafruit CAN
 * Pal, its SLNT on can_slnt). High, the transceiver's transmitter is off and
 * the bus pins stay recessive whatever its TX input does; it still receives.
 * It follows the TX pad: high whenever the pad is off the controller - from
 * boot, in listen-only and the settle wait, around a TEC write, before a
 * restart, a sleep or a crash - and low only once the pad is given to a
 * controller live in normal mode (txPadAttach). Where the TX latch guards the
 * bus in software, SLNT does it in the transceiver: the listen-only erratum's
 * error flags, or a pad routed wrongly, cannot reach the car while it is high.
 * The SN65HVD230 (can_xcvr 0, the default) has nothing to drive: as before.
 */
/*
 * The CAN pair's pins (can_tx, can_rx; GPIO 5 and 4 unless moved). TX is
 * driven recessive the instant setup() runs, before the settings are read,
 * so its pin is also kept in NVS ("can"/"tx") - written only when it differs
 * from what is there, an absent entry meaning GPIO 5: a master that never
 * moved it boots exactly as before and never writes the entry.
 */
/** The TX pin for this boot, in internal RAM for the restart hook. */
static DRAM_ATTR volatile int8_t s_txPin = CAN_TX_GPIO;
static volatile int8_t s_rxPin = CAN_RX_GPIO;           /**< The RX pin for this boot. */
/** @return The TX pin NVS remembers (-1: none remembered). */
static int canTxPinStored() {
    nvs_handle_t h;
    int8_t v = -1;
    if (nvs_open("can", NVS_READONLY, &h) != ESP_OK) return -1;
    if (nvs_get_i8(h, "tx", &v) != ESP_OK) v = -1;
    nvs_close(h);
    return v;
}
/** The TX pin to drive before the settings are read. */
static int canTxPinAtBoot() {
    const int v = canTxPinStored();
    return MasterConfig::canPinOk(v) ? v : CAN_TX_GPIO;
}

/** SLNT's GPIO for this boot (-1: none), in internal RAM for the restart hook. */
static DRAM_ATTR volatile int8_t s_slntPin = -1;
static volatile bool s_slntHigh = false;     /**< What SLNT was last driven to. */
static void slntSet(bool silent) {
    const int p = s_slntPin;
    if (p < 0) return;
    gpio_set_level((gpio_num_t)p, silent ? 1 : 0);
    s_slntHigh = silent;
}
/** After the settings are read: SLNT driven silent, then any latch from before
 *  a restart or sleep released - driven first, so it is never left floating. */
static void slntBoot() {
    s_slntPin = (Cfg.canXcvr == XCVR_TJA1051 && Cfg.canSlntPin >= 0) ? Cfg.canSlntPin : -1;
    const int p = s_slntPin;
    if (p < 0) return;
    esp_rom_gpio_pad_select_gpio((uint32_t)p);
    gpio_set_level((gpio_num_t)p, 1);
    gpio_set_direction((gpio_num_t)p, GPIO_MODE_OUTPUT);
    s_slntHigh = true;
    gpio_hold_dis((gpio_num_t)p);
    log_i("CAN transceiver: TJA1051 (CAN Pal), SLNT on GPIO %d - silent until the controller is live", p);
}
/** SLNT latched silent through a restart or a sleep (with tx_hold). */
static void slntHold() {
    const int p = s_slntPin;
    if (p < 0) return;
    slntSet(true);
    gpio_hold_en((gpio_num_t)p);
}

static void txPadRecessive() {
    s_txLive = false;
    gpio_set_level((gpio_num_t)s_txPin, 1);
    gpio_set_direction((gpio_num_t)s_txPin, GPIO_MODE_OUTPUT);
    slntSet(true);                           // and the transceiver silent
}
/** Give the TX pad back to the controller: the very call twai_driver_install()
 *  routes it with (after gpio_config, which txPadRecessive() has done). The
 *  transceiver first: SLNT low while the pad still shows the recessive latch,
 *  so the controller's first frame goes out. */
static void txPadAttach() {
    slntSet(false);
    esp_rom_gpio_connect_out_signal(s_txPin, TWAI_TX_IDX, false, false);
    s_txLive = true;
}
static void txRecessiveBoot() {
    // Drive it first, release the latch second: a latch from before a restart
    // or a sleep keeps the pad recessive until the very moment the GPIO takes
    // over, instead of leaving it unconfigured in between.
    txPadRecessive();                         // recessive = bus idle
    gpio_pullup_en((gpio_num_t)s_txPin);      // and pulled up should the pin float
    gpio_hold_dis((gpio_num_t)s_txPin);       // release any latch from before
}
/** After the settings are read: the CAN pair they name. A TX pin moved since
 *  the last boot is driven recessive first, then the old one let go (an input
 *  with its pull-up, as at reset); NVS learns the new one for the next boot. */
static void canPinsFromConfig() {
    s_rxPin = Cfg.canRxPin;
    const int was = s_txPin;
    if (Cfg.canTxPin != was) {
        s_txPin = Cfg.canTxPin;
        txRecessiveBoot();
        gpio_hold_dis((gpio_num_t)was);
        gpio_reset_pin((gpio_num_t)was);
    }
    const int stored = canTxPinStored();
    if (stored < 0 ? s_txPin != CAN_TX_GPIO : stored != s_txPin) {
        nvs_handle_t h;
        if (nvs_open("can", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_i8(h, "tx", (int8_t)s_txPin);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    if (s_txPin != CAN_TX_GPIO || s_rxPin != CAN_RX_GPIO)
        log_i("CAN pins: TX on GPIO %d, RX on GPIO %d", (int)s_txPin, (int)s_rxPin);
}
/*
 * The bus's bitrate (bitrate_kbps; 0 = find it, the default on a new master -
 * most cars' OBD-II CAN is 500 kbit/s, some 250, a few 125 or 1000). Found by
 * listening: until three frames have come in clean at a rate, more than the
 * errors seen at it, the controller is listen-only with its TX pad off (and
 * the CAN Pal silent), so a wrong rate can neither acknowledge, nor flag, nor
 * send anything on the car's bus. Errors, more than four for every clean
 * frame, mean the wrong rate: the next one is tried after 400 ms.
 * A silent bus (the car off) proves nothing either way; the rate in hand waits.
 * The rate found is kept in NVS ("can"/"rate") and tried first next time.
 */
static volatile uint16_t s_rateKbps      = CAN_BITRATE_KBPS;  /**< Installed at.   */
static volatile bool     s_rateProven    = true;   /**< Set, or heard at it.        */
static volatile uint32_t s_rateFrames    = 0;      /**< Clean frames at this rate.   */
static volatile uint32_t s_rateInstallMs = 0;
static const uint16_t RATE_TRY[] = { 500, 250, 125, 1000 };
static const int RATE_N = (int)(sizeof RATE_TRY / sizeof RATE_TRY[0]);
/* Kept as its place in RATE_TRY, one byte, as the TX pin is. */
static int rateStored() {
    nvs_handle_t h;
    int8_t v = -1;
    if (nvs_open("can", NVS_READONLY, &h) != ESP_OK) return -1;
    if (nvs_get_i8(h, "rate", &v) != ESP_OK) v = -1;
    nvs_close(h);
    return v >= 0 && v < RATE_N ? RATE_TRY[v] : -1;
}
static void rateStore(uint16_t k) {
    if (rateStored() == k) return;
    int i = 0;
    while (i < RATE_N && RATE_TRY[i] != k) i++;
    if (i == RATE_N) return;
    nvs_handle_t h;
    if (nvs_open("can", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i8(h, "rate", (int8_t)i);
    nvs_commit(h);
    nvs_close(h);
}
static void rateFromConfig() {
    if (Cfg.bitrateKbps) {
        s_rateKbps = Cfg.bitrateKbps;
        s_rateProven = true;
        return;
    }
    const int st = rateStored();
    if (Cfg.obdWake) {
        // A quiet port (obd_wake) carries nothing to listen to until asked:
        // the rate found before, else 500 kbit/s (ISO 15765-4's usual one).
        s_rateKbps = st > 0 ? (uint16_t)st : RATE_TRY[0];
        s_rateProven = true;
        log_i("CAN bitrate: %u kbit/s - a quiet port has nothing to listen to (set bitrate_kbps to change)",
              (unsigned)s_rateKbps);
        return;
    }
    s_rateKbps = st > 0 ? (uint16_t)st : RATE_TRY[0];
    s_rateProven = false;
    log_i("CAN bitrate: finding it - listening at %u kbit/s first", (unsigned)s_rateKbps);
}
uint16_t masterBitrateKbps() { return s_rateKbps; }
bool masterBitrateFound() { return s_rateProven; }

static void txRecessiveForSleep() {
    if (!Cfg.txRecessiveHold) return;
    txPadRecessive();
    gpio_hold_en((gpio_num_t)s_txPin);        // latch it high for the whole sleep
    slntHold();                               // and the transceiver silent
    gpio_deep_sleep_hold_en();
}

/*
 * The TX pad through a restart nobody planned. Every reset short of a power
 * cut goes through esp_restart_noos(): esp_restart() (a planned restart), a
 * panic (abort, a failed assert, a stack overflow, the interrupt watchdog) and
 * the brownout interrupt. It resets the CPUs only - the CAN controller keeps
 * its clock through the restart (start-up leaves the clocks of a CPU reset
 * running), still in normal mode with the TX pad routed to it, until the next
 * boot's setup() takes the pad back. And only a planned restart passes
 * masterBeforeRestart(), which takes the pad and latches it. So the linker
 * routes every esp_restart_noos() through the wrapper below first
 * (-Wl,--wrap=esp_restart_noos in platformio.ini): the pad is taken from the
 * controller, driven recessive and - with tx_hold, the default - latched by
 * the RTC pad hold, which a restart leaves in place until txRecessiveBoot()
 * releases it. Register writes and one ROM routine only: no locks and nothing
 * in flash (the cache may be off), from either core, with interrupts off.
 */
/** Cfg.txRecessiveHold, in internal RAM for the wrapper (kept current by loop()). */
static DRAM_ATTR volatile bool s_txHoldOnReset = true;
#if defined(ESP_PLATFORM)
static_assert(CAN_TX_GPIO >= 0 && CAN_TX_GPIO <= 21,
              "the restart latch uses the RTC pad hold: bit n of RTC_CNTL_PAD_HOLD_REG is GPIO n for 0-21");
extern "C" void __real_esp_restart_noos(void) __attribute__((noreturn));
extern "C" void IRAM_ATTR __attribute__((noreturn)) __wrap_esp_restart_noos(void) {
    const int tx = s_txPin;                                                    // can_tx: GPIO 0-21
    if (tx >= 0 && tx <= 21) {
        REG_WRITE(GPIO_OUT_W1TS_REG, BIT(tx));                                 // latch high: recessive
        esp_rom_gpio_connect_out_signal(tx, SIG_GPIO_OUT_IDX, false, false);   // pad from the latch (ROM)
        REG_WRITE(GPIO_ENABLE_W1TS_REG, BIT(tx));                              // as an output
        if (s_txHoldOnReset) SET_PERI_REG_MASK(RTC_CNTL_PAD_HOLD_REG, BIT(tx));
    }
    // The CAN Pal's SLNT silent too (a GPIO output already: slntBoot), latched
    // likewise; can_slnt is GPIO 0-21, so one bit of each register.
    const int slnt = s_slntPin;
    if (slnt >= 0 && slnt <= 21) {
        REG_WRITE(GPIO_OUT_W1TS_REG, BIT(slnt));
        REG_WRITE(GPIO_ENABLE_W1TS_REG, BIT(slnt));
        if (s_txHoldOnReset) SET_PERI_REG_MASK(RTC_CNTL_PAD_HOLD_REG, BIT(slnt));
    }
    __real_esp_restart_noos();
}
#endif

/* ═══════════════════════ ISR ECC capture ═════════════════════════════════
 *
 * On SJA1000 / ESP32 TWAI hardware, reading the error-code-capture register
 * (ECC) clears it and rearms BEI, and ESP-IDF's twai_hal_get_events() does
 * that inside the TWAI ISR on every running bus error. By the time
 * busGuardTask wakes and reads TWAI.error_code_capture_reg.val, the register
 * is already 0x00 (unless bus-off froze it). Linker-wrapping
 * twai_hal_get_events() in IRAM captures ECC before ESP-IDF clears it and
 * queues non-zero codes in a lock-free DRAM ring for busGuardTask.
 */
static constexpr size_t ECC_RING_SZ = 64;
static DRAM_ATTR uint8_t s_eccRing[ECC_RING_SZ] = {};
static DRAM_ATTR volatile uint32_t s_eccHead = 0;
static DRAM_ATTR volatile uint32_t s_eccTail = 0;

static inline void IRAM_ATTR eccIsrPush(uint8_t ecc) {
    if (!ecc) return;
    const uint32_t h = s_eccHead;
    if (h - s_eccTail < ECC_RING_SZ) {
        s_eccRing[h & (ECC_RING_SZ - 1)] = ecc;
        s_eccHead = h + 1;
    }
}

#if defined(ESP_PLATFORM)
extern "C" uint32_t __real_twai_hal_get_events(twai_hal_context_t *hal_ctx);
extern "C" uint32_t IRAM_ATTR __wrap_twai_hal_get_events(twai_hal_context_t *hal_ctx) {
    // Capture ECC before __real_twai_hal_get_events() clears it via
    // twai_ll_clear_err_code_cap(). Never read interrupt_reg here: reading it
    // clears all pending IRQ flags before ESP-IDF sees them.
    const uint8_t ecc = (hal_ctx && hal_ctx->dev)
        ? (uint8_t)(hal_ctx->dev->error_code_capture_reg.val & 0xFF)
        : 0;
    const uint32_t ev = __real_twai_hal_get_events(hal_ctx);
    if (ecc && (ev & (TWAI_HAL_EVENT_BUS_ERR | TWAI_HAL_EVENT_BUS_OFF)))
        eccIsrPush(ecc);
    return ev;
}
#else
void masterIsrCaptureEcc(uint8_t ecc) { eccIsrPush(ecc); }
#endif

/** @name Passive transmit mode (Cfg.txPassive)
 *  TEC is set this high right after the controller starts in normal mode,
 *  and topped up whenever the node's own successful frames (-1 each) have
 *  brought it down to the low mark. 184 stays well above the 128 error-passive
 *  floor while leaving room for nine transmit errors (+8 each) before bus-off
 *  at 256 (up from four at 220).
 *  @{ */
static constexpr uint32_t TEC_PASSIVE     = 184;
static constexpr uint32_t TEC_PASSIVE_LOW = 152;
/**
 * TEC in listen-only (listenOnlyErratumFix), well clear of 128: on the car
 * the S3 read 128 back as 127 straight after leaving reset mode, which left
 * the controller error-active - counting rounds of its own unheard error
 * flags. Pinned again below TEC_LISTEN_LOW, should it wind down.
 */
static constexpr uint32_t TEC_LISTEN     = 200;
static constexpr uint32_t TEC_LISTEN_LOW = 160;
/** TEC as read back after the last listen-only pin, and how often it had to
 *  be pinned again while listening. */
static volatile uint32_t s_lomTecRead = 0, s_lomRepins = 0;
/** TEC writes of ours - the passive-mode top-ups, the start in normal mode,
 *  the listen-only fix - so busGuardTask never takes the jump for an error in
 *  our own frame. */
static volatile uint32_t s_tecWrites = 0;
/**
 * The controller's error counters, from its own registers - never from
 * twai_get_status_info(). In ESP-IDF v4.4.7 (the Arduino core this builds on)
 * a driver installed listen-only reports TEC = REC = 0 there, whatever the
 * controller holds ("frozen ... thus are meaningless", twai.c). Read that way
 * the listen-only counters "fell to 0 within milliseconds" on the bench
 * (2026-09-30) and busGuardTask pinned them again every 50 ms - 75 times in
 * 4 s, each pin a moment in reset mode, deaf to the bus. Only with the driver
 * installed (the peripheral clocked): callers hold s_twaiReg, under which
 * nothing installs or removes it.
 */
static void twaiCounters(twai_status_info_t &st) {
    st.tx_error_counter = twai_ll_get_tec(&TWAI);
    st.rx_error_counter = twai_ll_get_rec(&TWAI);
}
/** The counters as busGuardTask last read them, for the portal. */
static volatile uint32_t s_tecSeen = 0, s_recSeen = 0;

/**
 * Write TEC - and REC, when @p rec is not negative - in reset mode (a moment:
 * a frame being received is lost to us), and read TEC back. A write meant to
 * make the controller error-passive is tried up to three times until it reads
 * that way: an error-active controller must not be given the TX pad on the
 * strength of a write that did not take. Only with nothing of ours queued or
 * on the wire - the caller makes sure.
 * @return TEC as read back after the last write.
 */
/**
 * The reset-mode window of a TEC write, closed to the TWAI interrupt. In reset
 * mode the addresses of the receive window are the acceptance filter: the
 * driver's interrupt, running in between, read it as a frame - all zero to
 * accept everything, so a standard frame, ID 0x000, no data - and handed it
 * over as received (the car, 2026-12-03: five of them in a drive, once a
 * 26-address SSM2 read made top-ups several a second; reset_window_no_junk).
 * The driver's interrupt is allocated on the core that installed it - core 1,
 * from setup() or the receive task - and every caller of tecWrite() runs
 * there too, so masking it on this core closes the window. A few register
 * accesses: microseconds.
 */
static portMUX_TYPE s_resetMux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t tecWrite(uint32_t tec, int rec = -1) {
    // Keep the TX pad detached recessive across reset-mode entry/exit when
    // called from normal mode (txPassiveTopUp), so a controller reset toggle
    // can never glitch the transceiver TXD pin.
    const bool detach = s_txLive;
    if (detach) txPadRecessive();
    uint32_t got = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        masterBusBlind();            // a frame arriving now is lost to us
        s_tecWrites = s_tecWrites + 1;
        portENTER_CRITICAL(&s_resetMux);
        twai_ll_enter_reset_mode(&TWAI);
        twai_ll_set_tec(&TWAI, tec);
        if (rec >= 0) twai_ll_set_rec(&TWAI, (uint32_t)rec);
        twai_ll_exit_reset_mode(&TWAI);
        got = twai_ll_get_tec(&TWAI);
        portEXIT_CRITICAL(&s_resetMux);
        if (tec < 128 || got >= 128) break;
    }
    if (detach) txPadAttach();
    return got;
}
static void tecSet(uint32_t tec) { tecWrite(tec); }

/**
 * @brief Passive mode: bring TEC back up before a request goes out.
 *
 * Called by diagBusLock() once the caller holds the bus mutex - every request
 * and SSM2 exchange takes it first, so nothing of ours is queued or on the
 * wire. The register lock keeps it clear of a reinstall or a bus-off restart.
 * Our own successful frames wind TEC down by one each; from TEC_PASSIVE to the
 * low mark is fifty frames, so a top-up every few requests keeps it passive.
 */
static volatile bool s_passiveTopUpReq = false;

static void txPassiveTopUp() {
    if (!Cfg.txPassive || s_twaiSilentNow || !s_twaiReg) return;
#if defined(ESP_PLATFORM)
    // Never enter SJA1000 reset mode from Core 0 (e.g. elmTask): the TWAI RX
    // ISR is pinned to Core 1, where portENTER_CRITICAL on Core 0 cannot mask
    // it, causing twai_hal_read_rx_fifo() to read ACR/AMR filter registers as
    // phantom frames (0x000 dlc=0 or 00 FF FF FF FF). Delegate to Core 1.
    if (xPortGetCoreID() != 1) { s_passiveTopUpReq = true; return; }
#endif
    if (xSemaphoreTake(s_twaiReg, pdMS_TO_TICKS(40)) != pdTRUE) return;
    twai_status_info_t st;
    if (!s_twaiReinstall && !s_twaiSilentNow && twai_get_status_info(&st) == ESP_OK) {
        twaiCounters(st);
        if (st.state == TWAI_STATE_RUNNING && st.msgs_to_tx == 0 && st.tx_error_counter < TEC_PASSIVE_LOW)
            tecSet(TEC_PASSIVE);
        s_passiveTopUpReq = false;
    }
    xSemaphoreGive(s_twaiReg);
}
/** @} */

/**
 * @brief Every frame the master sends goes through here.
 *
 * Under the register lock, which every start, stop, reinstall and TEC write
 * holds, so the controller cannot change state between the check and the
 * hand-over: a frame is only ever given to a controller running in normal
 * mode with its pad attached, never to one in reset mode for a TEC write -
 * where the transmit buffer's addresses are the acceptance filter, so the
 * frame would overwrite the filter and the driver would wait for ever for a
 * completion that never comes - and never to one being replaced or removed.
 * The guard is asked again here too: everything that makes the master quiet
 * (listen-only, the settle wait, a quiet bus, SILENT) holds from the frame
 * it happens before, not from the next request.
 */
bool masterTransmit(const twai_message_t &msg, uint32_t waitMs) {
    if (!s_twaiReg || xSemaphoreTake(s_twaiReg, pdMS_TO_TICKS(waitMs)) != pdTRUE) return false;
    const bool ok = s_txLive && !s_twaiSilentNow && diagGuardOk() &&
                    twai_transmit(&msg, pdMS_TO_TICKS(waitMs)) == ESP_OK;
    xSemaphoreGive(s_twaiReg);
    if (ok) {
        masterCountTx();
        rawRecTx(msg);               // the controller does not receive its own
    }
    return ok;
}

bool masterListenOnly() { return s_twaiSilentNow; }

/**
 * @brief Espressif's listen-only erratum - fixed here, because the Arduino core
 *        this builds on is compiled without ESP-IDF's own fix.
 *
 * On the ESP32, S2, S3 and C3 a TWAI controller in listen-only mode still sends
 * an ACTIVE error flag - six dominant bits, which destroy the frame for every
 * module on the bus - whenever it detects an error in a frame. Listen-only also
 * freezes the error counters, and twai_start() leaves REC at 0, so the
 * controller stays error-active for as long as it listens. On a link where it
 * misreads a frame it destroys every retransmission of it and never backs off:
 * a normal-mode node's REC climbs past 127 within ~15 tries and makes it
 * error-passive (harmless) before the sender's TEC reaches bus-off, but a
 * frozen REC never does, so the SENDER is driven bus-off instead - on this car
 * the engine ECU, whose broadcasts the transmission ECU then loses: P1718. This
 * is why the master showed 100 000+ errors in listen-only and set the MIL faster
 * than the firmware before it, which stayed in normal mode throughout: the
 * settle wait and the receive-error guard had made listen-only the mode it
 * falls back to exactly when the link is bad.
 *
 * ESP-IDF's fix (CONFIG_TWAI_ERRATA_FIX_LISTEN_ONLY_DOM, "not set" in the
 * Arduino core's sdkconfig) sets REC to 128 before leaving reset mode: the
 * controller is error-passive, its error flags are recessive, and the frozen
 * counter keeps it there. The same is done here straight after twai_start() -
 * REC can only be written in reset mode. And setupTwai() takes the TX pad away
 * from the controller for as long as it listens, so nothing it does can reach
 * the transceiver whatever the silicon gets up to.
 */
static void listenOnlyErratumFix() {
    /*
     * TEC as well as REC. REC alone did not hold on the car: with errors
     * streaming, the portal showed REC back at 0 in listen-only - a good frame
     * winds REC down (from above 127 straight to 119..127, then by one) - and
     * an error-active controller whose error flags the detached TX pad keeps
     * off the bus reads its own flag back recessive, calls that a bit error,
     * flags again, and counts every round: the million errors a drive. TEC
     * should only move when the controller transmits, which it never does in
     * listen-only - but the S3 on the car read 128 back as 127 at once, so
     * it is written as TEC_LISTEN, and busGuardTask pins it again should it
     * ever wind down below TEC_LISTEN_LOW. (The "REC back at 0" above, and the
     * bench's "TEC and REC 0 within milliseconds" of 2026-09-30, were read
     * through twai_get_status_info(), which reports 0 for a driver installed
     * listen-only whatever the controller holds - see twaiCounters(). Both
     * counters are written all the same: it costs nothing.)
     */
    const uint32_t tec = tecWrite(TEC_LISTEN, 128);
    s_lomTecRead = tec;
    if (tec < 128) log_e("listen-only erratum fix did not take (TEC %u)", (unsigned)tec);
}

/**
 * @brief Start the controller with its TX pad kept off the bus until the
 *        controller is in the state it is meant to be in there.
 *
 * twai_start() clears both error counters, and a controller with both below
 * 128 is error-active: an error it detects, it answers with six dominant bits
 * that destroy the frame for every module. So the pad is a recessive GPIO
 * while the controller starts and goes back to it only after that - once it
 * is error-passive with errors let pass (TEC_PASSIVE), or at once when that is
 * switched off. In listen-only it never goes back (listenOnlyErratumFix).
 * Every start goes through here: boot, a mode switch, the restart after
 * bus-off.
 */
static bool twaiGoLive(bool silent) {
    txPadRecessive();
    gpio_hold_dis((gpio_num_t)s_txPin);       // setupTwai's latch: the pad is a recessive GPIO now
    if (twai_start() != ESP_OK) return false;
    if (silent) {
        listenOnlyErratumFix();
        return true;
    }
    if (Cfg.txPassive) {
        const uint32_t tec = tecWrite(TEC_PASSIVE);
        // Requests are not given up for it (the owner's rule): the controller
        // goes on the bus as it would with tx_passive off, and the receive-
        // error guard watches it as it would then.
        if (tec < 128)
            log_e("errors let pass did not take: TEC %u after three writes - this "
                  "controller can flag errors actively", (unsigned)tec);
    }
    txPadAttach();
    return true;
}

/* ═══════════════════════════ FreeRTOS tasks ══════════════════════════════ */

/** Where a signal's value and its reference are in the metric store, counted
 *  from 1 (0: not looked up yet, or not there yet). The receive task's own,
 *  cleared when it copies the table (refreshSignals()). */
static inline uint8_t slotNumber(const MasterMetric *m) { return m ? (uint8_t)(m - s_metrics + 1) : 0; }

/** One signal of a frame, decoded: to be stored with the frame's others. */
struct Decoded { float value; uint8_t sig; };
static constexpr uint8_t DECODED_MAX = 12;
static_assert(MAX_SIGNALS <= 255 && DECODED_MAX <= 32, "Decoded::sig, storeDecoded()'s bits");

/**
 * @brief The values one frame carried into the store, under one lock and with
 *        one wake-up of the broadcaster - and the ones that are checked against
 *        the ECU, checked.
 *
 * Each value used to take the lock for itself and once more to look up the
 * ECU's answer, and read the clock for it: with this car's settings some 4,000
 * values a second, and more time in locks and clock readings than in decoding
 * the frames.
 */
static void storeDecoded(const Decoded *d, uint8_t n, uint32_t rxMs) {
    float    ref[DECODED_MAX];
    uint32_t refMs[DECODED_MAX];
    uint8_t  todo = 0;
    uint32_t recheck = 0;                  // bit k: value k is one that is checked
    portENTER_CRITICAL(&s_metricMux);
    for (uint8_t k = 0; k < n; k++) {
        const RtSignal &rs = s_sigs[d[k].sig];
        SigSlots &at = s_sigSlots[d[k].sig];
        if (publishable(rs.metricId, d[k].value, SRC_RAW)) {
            if (!at.value) at.value = slotNumber(slotLocked(rs.metricId));
            todo |= storeLocked(at.value ? &s_metrics[at.value - 1] : nullptr, d[k].value, SRC_RAW, rxMs);
        }
        if (!recheckable(rs)) continue;
        if (!at.ref) at.ref = slotNumber(findSlot(rs.refMetric));
        const MasterMetric *m = at.ref ? &s_metrics[at.ref - 1] : nullptr;
        ref[k]   = m ? m->reqValue : 0;
        refMs[k] = m ? m->reqMs : 0;
        recheck |= 1u << k;
    }
    portEXIT_CRITICAL(&s_metricMux);
    if (todo) publishDone(todo);
    for (uint8_t k = 0; recheck; k++, recheck >>= 1)
        if (recheck & 1) recheckSample(d[k].sig, d[k].value, ref[k], refMs[k], rxMs);
}

/**
 * @brief Every signal of the frame's identifier, decoded and published (or
 *        compared, for one being verified). The receive task's - for a frame
 *        off the bus and for the computers' answers (Computers.h) alike.
 */
static void decodeSignals(const twai_message_t &msg, const Payload &data, uint32_t rxMs) {
    /*
     * The runtime table, not the compiled one. Editing a signal in the
     * portal has to take effect on the next frame - the whole point is
     * finding a value by trial while sitting in the car, and a rebuild
     * between attempts would make that unusable.
     */
    refreshSignals();
    if (!sigIdHas(sigIdBit(msg.identifier, msg.extd))) return;
    int head = -1;
    uint8_t h = sigIdHash(msg.identifier, (bool)msg.extd);
    for (size_t p = 0; p < sizeof(s_sigHead); p++, h = (uint8_t)((h + 1) & 127u)) {
        const uint8_t e = s_sigHead[h];
        if (!e) return;
        const RtSignal &cur = s_sigs[e - 1];
        if (cur.canId == msg.identifier && cur.extended == (bool)msg.extd) {
            head = (int)(e - 1);
            break;
        }
    }
    if (head < 0) return;
    Decoded got[DECODED_MAX];
    uint8_t n = 0;
    for (int s = head; s >= 0; s = s_sigNext[s]) {
        const size_t i = (size_t)s;
        const RtSignal &rs = s_sigs[i];
        if (rs.mode == SIG_OFF || rs.mode == SIG_REJECTED) continue;
        bool exact = true;
        float val = decodeSignal(data, msg.data_length_code, rs, &exact);
        if (isnan(val)) continue;          // a table signal between positions
        s_verify[i].seen = true;
        s_verify[i].lastVal = val;
        if (!rs.publishes()) {
            verifySample(i, val, rxMs);
            continue;
        }
        /*
         * The lever's own position outranks a separate "reverse" bit.
         * Such a bit was on in reverse the day it was mapped; it can
         * be on for other reasons (the car's is, at speed in D), and
         * the displays put Reverse before the lever's letter. While
         * the lever itself reads another position, Reverse is off.
         */
        if (rs.metricId == METRIC_ID_GEAR_LEVER && exact) {
            s_leverRead   = (char)lroundf(val);
            s_leverReadMs = rxMs ? rxMs : 1;
        } else if (rs.metricId == METRIC_ID_REVERSE && val >= 0.5f && s_leverReadMs &&
                   rxMs - s_leverReadMs < LEVER_FRESH_MS && s_leverRead != 'R') {
            val = 0;
            if (!s_reverseTold) {
                s_reverseTold = true;
                log_w("signal '%s' (0x%03X bit %u) reads reverse while the gear lever reads %c - "
                      "following the lever", rs.name, rs.canId, (unsigned)rs.startBit, s_leverRead);
            }
        }
        if (n == DECODED_MAX) { storeDecoded(got, n, rxMs); n = 0; }
        got[n++] = { val, (uint8_t)i };
    }
    if (n) storeDecoded(got, n, rxMs);
}

/**
 * @brief Blocking CAN receiver: diagnostic replies plus the raw signal table.
 *
 * Pinned to core 1 so CAN timing never contends with the Wi-Fi stack.
 * Never returns.
 */
static void twaiRxTask(void *) {
    twai_message_t msg;
    MsClock clock;
    uint8_t noDriver = 0;                    /**< 200 ms passes without a driver. */
    for (;;) {
        if (s_twaiShutdown) {
            // Going to sleep: the driver goes, and so does this task's use of it.
            // The TX pad leaves the controller first, recessive, so no state the
            // stopping controller passes through can reach the bus.
            xSemaphoreTake(s_twaiCtl, portMAX_DELAY);
            xSemaphoreTake(s_twaiReg, portMAX_DELAY);
            txPadRecessive();
            twai_stop();
            twai_driver_uninstall();
            s_twaiDown = true;
            xSemaphoreGive(s_twaiReg);
            xSemaphoreGive(s_twaiCtl);
            for (;;) vTaskDelay(portMAX_DELAY);
        }
        if (s_twaiReinstall) {
            // Only this task consumes the driver's queue, so only it may
            // tear the driver down and bring it back in another mode.
            xSemaphoreTake(s_twaiCtl, portMAX_DELAY);
            xSemaphoreTake(s_twaiReg, portMAX_DELAY);
            s_twaiReinstall = false;
            masterBusBlind();
            txPadRecessive();                // off the bus while it changes
            // No driver at all (an install that failed): nothing to remove.
            twai_status_info_t had;
            const bool installed = twai_get_status_info(&had) == ESP_OK;
            twai_stop();
            if (!installed || twai_driver_uninstall() == ESP_OK) {
                setupTwai(s_twaiWantSilent);
            } else {
                // Bus-off recovery still running: the driver keeps the
                // controller. The TX pad stays off it; busGuardTask restarts
                // or replaces it once the recovery is over.
                log_w("TWAI mode switch deferred: the controller is recovering from bus-off");
            }
            xSemaphoreGive(s_twaiReg);
            xSemaphoreGive(s_twaiCtl);
        }
        // Finding the bitrate: errors, and far more of them than clean frames
        // (a wrong rate can now and then decode one) - the next rate.
        if (!s_rateProven && !s_twaiReinstall && millis() - s_rateInstallMs > 400) {
            twai_status_info_t st;
            if (twai_get_status_info(&st) == ESP_OK && st.bus_error_count >= 3 &&
                st.bus_error_count > 4 * s_rateFrames) {
                int i = 0;
                while (i < RATE_N && RATE_TRY[i] != s_rateKbps) i++;
                const uint16_t was = s_rateKbps;
                s_rateKbps = RATE_TRY[(i + 1) % RATE_N];
                log_i("CAN bitrate: %u bus errors and no frame at %u kbit/s - trying %u",
                      (unsigned)st.bus_error_count, (unsigned)was, (unsigned)s_rateKbps);
                s_twaiWantSilent = true;
                s_twaiReinstall  = true;
            }
        }
        censusServiceReset();
        // The computers' answers, read by the codes task: into the frame
        // table and through the signals like a frame (never the recording).
        for (twai_message_t pm; compTakeFrame(pm);) {
            const uint64_t pmUs = (uint64_t)esp_timer_get_time();
            const uint32_t pmMs = (uint32_t)(pmUs / 1000);
            const Payload data = payloadOf(pm.data, pm.data_length_code);
            censusAdd(pm, data, pmMs, (uint32_t)pmUs);
            decodeSignals(pm, data, pmMs);
        }
        const esp_err_t rr = twai_receive(&msg, pdMS_TO_TICKS(200));
        if (rr == ESP_ERR_INVALID_STATE) {
            // No driver (install failed: memory, an interrupt, the timing).
            // Returning at once, this loop would hold core 1 at top priority
            // and starve everything else on it. Nothing else would ever install
            // it again - busGuardTask sees no driver and waits - so every 2 s it
            // is tried here, listen-only; the guard switches it on from there.
            vTaskDelay(pdMS_TO_TICKS(200));
            if (++noDriver >= 10 && !s_twaiReinstall) {
                noDriver = 0;
                s_twaiWantSilent = true;
                s_twaiReinstall  = true;
            }
            continue;
        }
        noDriver = 0;
        if (rr != ESP_OK) continue;

        // The frame's one reading of the clock: the recorder's, the census's
        // and the values' time. (Each used to read it for itself, up to a dozen
        // times a frame - most of a microsecond every time.)
        const uint64_t rxUs = (uint64_t)esp_timer_get_time();
        const uint32_t rxMs = clock.at(rxUs);
        // As the driver hands it over: a DLC of 9-15 (legal on the wire, 8
        // bytes follow) comes with data[8], and a remote frame keeps its DLC
        // but carries no data (the driver zeroes it). Nothing below may read
        // past data[8], and a remote frame is bus activity, not values.
        const Payload data = payloadOf(msg.data, msg.data_length_code);
        rawRecRx(msg, data, rxUs);           // every frame as it came, before anything is made of it
        if (!s_rateProven && ++s_rateFrames >= 3) {
            twai_status_info_t st;           // clean frames, and more of them than errors
            if (twai_get_status_info(&st) == ESP_OK && st.bus_error_count < s_rateFrames) {
                s_rateProven = true;         // the guard puts the controller in normal mode
                rateStore(s_rateKbps);
                log_i("CAN bitrate: %u kbit/s (%u frames heard clean, %u errors)", (unsigned)s_rateKbps,
                      (unsigned)s_rateFrames, (unsigned)st.bus_error_count);
            }
        }
        if (msg.data_length_code > 8) msg.data_length_code = 8;
        const bool remote = msg.rtr;
        if (remote) msg.data_length_code = 0;
        s_canFramesRx++;
        s_rxByMode[s_twaiSilentNow ? 1 : 0]++;
        // The first frame since boot, or after the bus was quiet, is the bus
        // coming up: the settle wait counts from it. Written before
        // s_lastCanMs, since settleLeft() reads them in the other order.
        if (!s_busSession || rxMs - s_lastCanMs >= BUS_QUIET_MS) {
            s_busUpMs    = rxMs;
            s_busSession = s_busSession + 1;
            evLog(EV_BUS_UP, (uint16_t)s_busSession);
        }
        s_lastCanMs = rxMs;                  // the sleep timer's only input
        // SOF..EOF + IFS is 47 bits standard, 67 extended, plus ~10% stuffing.
        s_busBitsRx += ((msg.extd ? 67 : 47) + 8 * msg.data_length_code) * 11 / 10;
        if (remote) continue;                // nothing to decode, learn or count as a period
        censusAdd(msg, data, rxMs, (uint32_t)rxUs);
        if (ssm2FeedFrame(msg)) continue;    // mid-exchange SSM2/ISO-TP reply
        const int obdSlot = obdEcuOf(msg.identifier, msg.extd);
        if (obdSlot >= 0) handleObdResponse(msg, obdSlot);
        else              decodeSignals(msg, data, rxMs);
    }
}

/* ══════════════════════ bus errors against the radio ═════════════════════
 *
 * One 3.3 V rail feeds the ESP32 and the CAN transceiver, and the radio draws
 * its biggest current spikes while it transmits - the kind that browned the
 * master out on the car. If the transceiver misreads while the rail sags, the
 * bus errors bunch up around the display broadcasts. So each error is checked
 * against the radio: transmitting, or within RADIO_TAIL_US of it (the rail
 * recovering, and the guard task waking)? Errors that have nothing to do with
 * the radio land that close to it about as often as the radio is that busy,
 * which is measured alongside.
 */
static constexpr uint32_t RADIO_TAIL_US = 3000;
static portMUX_TYPE s_radioMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_radioInFlight   = 0;  /**< Packets handed over, not yet sent.   */
static uint32_t s_radioBurstUs    = 0;  /**< When the current burst began.        */
static uint32_t s_radioHotUntilUs = 0;  /**< End of the last one + RADIO_TAIL_US. */
static uint64_t s_radioHotUs      = 0;  /**< Hot time while the bus was up.       */
static uint64_t s_radioSeenUs     = 0;  /**< Bus-up time, on the same clock.      */
static volatile uint32_t s_errNearRadio = 0, s_errRadioChecked = 0;

/** @brief A packet goes to the radio (broadcastTask, before esp_now_send). */
static void radioTxBegin() {
    portENTER_CRITICAL(&s_radioMux);
    if (s_radioInFlight++ == 0) s_radioBurstUs = micros();
    portEXIT_CRITICAL(&s_radioMux);
}
/** @brief esp_now_send refused it: it never reached the air. */
static void radioTxAbort() {
    portENTER_CRITICAL(&s_radioMux);
    if (s_radioInFlight) s_radioInFlight--;
    portEXIT_CRITICAL(&s_radioMux);
}
/** @brief The radio has sent a packet (ESP-NOW send callback, Wi-Fi task). */
static void onEspNowSent(const uint8_t *mac, esp_now_send_status_t how) {
    if (mac && !(mac[0] & 1)) airApiSent(how == ESP_NOW_SEND_SUCCESS);   // not a broadcast: the node at home's
    const uint32_t now = micros();
    const bool alive = diagBusAlive();
    portENTER_CRITICAL(&s_radioMux);
    if (s_radioInFlight && --s_radioInFlight == 0) {
        const uint32_t until = now + RADIO_TAIL_US;
        // Only what the last burst's tail has not already counted.
        const uint32_t from = (int32_t)(s_radioHotUntilUs - s_radioBurstUs) > 0 ? s_radioHotUntilUs
                                                                                : s_radioBurstUs;
        if (alive && (int32_t)(until - from) > 0) s_radioHotUs += until - from;
        s_radioHotUntilUs = until;
    }
    portEXIT_CRITICAL(&s_radioMux);
}
/** @brief A message for the master (ESP-NOW receive callback, Wi-Fi task): only
 *         the node at home sends any, asking its API to be read out. */
static void onEspNowHeard(const uint8_t *mac, const uint8_t *data, int len) { airApiHeard(mac, data, len); }
bool masterAirSend(const uint8_t mac[6], const uint8_t *data, size_t len) {
    if (!esp_now_is_peer_exist(mac)) {
        esp_now_peer_info_t peer = {};
        memcpy(peer.peer_addr, mac, 6);
        peer.channel = Cfg.wifiChannel;
        peer.ifidx   = Portal.running() ? WIFI_IF_AP : WIFI_IF_STA;
        if (esp_now_add_peer(&peer) != ESP_OK) return false;
    }
    radioTxBegin();
    const bool sent = esp_now_send(mac, data, len) == ESP_OK;
    if (!sent) radioTxAbort();
    return sent;
}
/** @brief Book @p n bus errors against the radio (busGuardTask, as they arrive). */
static void radioNoteErrors(uint32_t n) {
    const uint32_t now = micros();
    portENTER_CRITICAL(&s_radioMux);
    const bool hot = s_radioInFlight || (int32_t)(s_radioHotUntilUs - now) > 0;
    portEXIT_CRITICAL(&s_radioMux);
    s_errRadioChecked = s_errRadioChecked + n;
    if (hot) s_errNearRadio = s_errNearRadio + n;
}
/** @brief Bus-up time for the hot share (busGuardTask, every pass). */
static void radioObserve(bool alive) {
    static uint32_t last = 0;
    const uint32_t now = micros();
    portENTER_CRITICAL(&s_radioMux);
    if (alive && last) s_radioSeenUs += now - last;
    // A send whose callback never came must not leave the radio "hot" for good.
    if (s_radioInFlight && now - s_radioBurstUs > 200000) s_radioInFlight = 0;
    portEXIT_CRITICAL(&s_radioMux);
    last = now;
}

/**
 * @brief 25 Hz firehose + sub-5 ms event-driven state wakeups. Broadcasts
 *        every metric whose value changed since its last frame, plus a
 *        keep-alive for the ones that did not, as a MULTI-FRAME BURST: as many
 *        ≤250-byte frames as needed, each one a complete valid packet with its
 *        own sequence_id. Slaves merge frames by metric_id, so the total
 *        channel count is unbounded.
 *
 * Change-driven rather than everything-every-time: with a hundred channels
 * in the store and most of them temperatures, sending only what moved cuts
 * the radio traffic to a fraction and leaves the fast channels their full
 * cadence. A night-flag change forces a full burst, since it rides on every
 * entry's flags.
 *
 * Broadcasts are not acknowledged, and a packet the displays miss leaves them
 * on the old value until the keep-alive. For a needle that is a moment's lag;
 * for a lamp it is the wrong state, and a flashing indicator (lit 350 ms) loses
 * the flash. So a change to an on/off value or a position (@ref isStateMetric)
 * wakes this task immediately (< 5 ms) and rides in the next STATE_REPEATS
 * scheduled bursts too: a loss costs one burst period.
 */
static constexpr uint8_t STATE_REPEATS = 3;

static void broadcastTask(void *) {
    static const uint8_t BCAST[6] = TELEMETRY_BROADCAST_ADDR;
    static uint32_t seq = 0;
    MasterTelemetryPacket pkt;
    MetricEntry fresh[MAX_MASTER_METRICS];
    uint8_t     slotOf[MAX_MASTER_METRICS];
    bool        changed[MAX_MASTER_METRICS];
    bool lastNight = false;
    bool earlyWake = false;
    uint32_t lastSendMs = 0;
    uint32_t nextTickMs = millis() + Cfg.broadcastMs;

    for (;;) {
        // Derived channels from whatever is live now.
        deriveValues();
        if (!earlyWake) gDerive();
        if (s_bcastWake) xSemaphoreTake(s_bcastWake, 0);

        const uint32_t now = millis();
        const bool night = s_night;
        const bool forceAll = night != lastNight;
        lastNight = night;
        const uint32_t keepaliveMs = Cfg.keepaliveMs;
        // ageAt(now, stamp) <= metric_ttl_ms, for every value in the store, in
        // one comparison: newer than now by up to a minute is an age of 0.
        const uint32_t fromMs = now + 60000u, spanMs = Cfg.metricTtlMs + 60000u;

        // Snapshot under lock (fast copy, no radio inside lock)
        size_t total = 0;
        portENTER_CRITICAL(&s_metricMux);
        for (size_t i = 0, used = s_metricsUsed; i < used; i++) {
            const MasterMetric &m = s_metrics[i];
            if (fromMs - m.lastUpdateMs > spanMs) continue;
            const bool moved = !m.everSent || m.value != m.sentValue;
            if (!moved && !m.repeats && now - m.sentMs < keepaliveMs && !forceAll) continue;
            // Woken ahead of time: only the on/off values and positions that changed.
            if (earlyWake && !forceAll && !(moved && (m.meta & META_STATE))) continue;
            fresh[total].metric_id = m.id;
            fresh[total].value     = m.value;
            fresh[total].flags     = m.meta & META_LIMITS;   // worked out outside the lock, below
            slotOf[total]  = (uint8_t)i;
            changed[total] = moved;
            total++;
        }
        portEXIT_CRITICAL(&s_metricMux);

        for (size_t i = 0; i < total; i++)
            fresh[i].flags = computeFlags(fresh[i].flags, fresh[i].value);

        // Burst: chunk into frames of ≤ TELEMETRY_MAX_METRICS entries
        for (size_t off = 0; off < total; off += TELEMETRY_MAX_METRICS) {
            const uint8_t n =
                (uint8_t)min(total - off, (size_t)TELEMETRY_MAX_METRICS);
            pkt.sequence_id  = seq++;
            pkt.timestamp_ms = now;
            pkt.metric_count = n;
            memcpy(pkt.metrics, &fresh[off], n * sizeof(MetricEntry));

            radioTxBegin();
            const bool sent = esp_now_send(BCAST, (const uint8_t *)&pkt,
                                           TELEMETRY_PACKET_SIZE(n)) == ESP_OK;
            if (!sent) radioTxAbort();
            if (sent) { s_espnowFrames++; s_espnowMetrics += n; }
            else      { s_espnowFailed++; }

            if (sent) {
                portENTER_CRITICAL(&s_metricMux);
                for (size_t k = 0; k < n; k++) {
                    MasterMetric &m = s_metrics[slotOf[off + k]];
                    m.sentValue = fresh[off + k].value;
                    m.sentMs    = now;
                    m.everSent  = true;
                    if (changed[off + k] && (m.meta & META_STATE)) m.repeats = STATE_REPEATS;
                    else if (!earlyWake && m.repeats) m.repeats--;
                }
                portEXIT_CRITICAL(&s_metricMux);
            }
            if (total > TELEMETRY_MAX_METRICS)
                vTaskDelay(1);               // let the radio drain the burst
        }

        lastSendMs = millis();
        const uint32_t periodMs = Cfg.broadcastMs ? Cfg.broadcastMs : 1;
        if (!earlyWake) nextTickMs = lastSendMs + periodMs;
        const int32_t rem = (int32_t)(nextTickMs - lastSendMs);
        if (rem <= 0) {
            earlyWake = false;
            continue;
        }
        const uint32_t waitMs = min((uint32_t)rem, periodMs);
        if (s_bcastWake && xSemaphoreTake(s_bcastWake, pdMS_TO_TICKS(waitMs)) == pdTRUE) {
            const uint32_t sinceLast = millis() - lastSendMs;
            const uint32_t coalesceMs = sinceLast < 3 ? (3 - sinceLast) : 1;
            const int32_t remAfter = (int32_t)(nextTickMs - millis());
            if (remAfter > (int32_t)coalesceMs) {
                vTaskDelay(pdMS_TO_TICKS(coalesceMs));
                earlyWake = (int32_t)(nextTickMs - millis()) > 0;
            } else {
                if (remAfter > 0) vTaskDelay(pdMS_TO_TICKS((uint32_t)remAfter));
                earlyWake = false;
            }
        } else {
            earlyWake = false;
        }
    }
}

/**
 * @brief Night detection (LDR or vehicle data), bus-health metrics and sleep.
 *        (Bus-off recovery lives in busGuardTask.) Never returns.
 */
static void housekeepingTask(void *) {
    for (;;) {
        if (Cfg.nightSource == NIGHT_SOURCE_LDR) {
            const int adc = analogRead(NIGHT_LDR_GPIO);
            if      (adc < Cfg.ldrDark)  s_night = true;
            else if (adc > Cfg.ldrLight) s_night = false;
            publishMetric(METRIC_ID_NIGHT_SENSE, s_night ? 1.0f : 0.0f, SRC_DERIVED);
        } else if (Cfg.nightSource == NIGHT_SOURCE_VEHICLE) {
            // The light switch itself if it is known (learned from the bus or
            // read over SSM2), else whatever else publishes the night flag.
            float v; uint32_t age; uint8_t src;
            if (metricLookup(METRIC_ID_SW_LIGHTS, v, age, src) && age < 3000)
                s_night = v > 0.5f;
            else if (metricLookup(METRIC_ID_NIGHT_SENSE, v, age, src) && age < 3000)
                s_night = v > 0.5f;
        } else {
            s_night = false;
        }
        publishMetric(METRIC_ID_MASTER_UPTIME, millis() / 1000.0f, SRC_DERIVED);

        /*
         * Bus health as telemetry, not just serial.
         *
         * Rates rather than totals: a total that stops rising is easy to
         * misread as a live value on a gauge, whereas a rate that falls to
         * zero is unmistakable. Computed over the interval between passes so
         * it stays correct if the task period ever changes.
         */
        static uint32_t lastRxCount = 0, lastObdCount = 0, lastSsmCount = 0, lastRateMs = 0;
        const uint32_t nowMs = millis();
        if (lastRateMs && nowMs > lastRateMs) {
            const float dt = (nowMs - lastRateMs) / 1000.0f;
            publishMetric(METRIC_ID_MASTER_CAN_RX,
                          (s_canFramesRx  - lastRxCount)  / dt, SRC_DERIVED);
            publishMetric(METRIC_ID_MASTER_OBD_RX,
                          (s_obdResponses - lastObdCount) / dt, SRC_DERIVED);
            publishMetric(METRIC_ID_MASTER_SSM_RX,
                          (ssm2Responses() - lastSsmCount) / dt, SRC_DERIVED);
        }
        lastRxCount  = s_canFramesRx;
        lastObdCount = s_obdResponses;
        lastSsmCount = ssm2Responses();
        lastRateMs   = nowMs;
        publishMetric(METRIC_ID_MASTER_CAN_IDS, (float)s_censusUsed, SRC_DERIVED);

        quietPortTick();                 // the supply, and whether a quiet port may be asked
        sleepCheck();
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

/**
 * @brief The bus guard, the controller's mode, and bus-off recovery.
 *
 * Woken by the driver's alerts the moment a bus error happens, so an error
 * is judged against what we were doing at that instant rather than
 * sampled a quarter-second later - by which time the OBD-II poller has
 * nearly always sent something, and every error on the bus would look like
 * ours. Never returns.
 */
static void busGuardTask(void *) {
    uint32_t lastErrCount = 0, lastTec = 0, winStart = 0, winErrs = 0, lastSwitch = 0, lastTecWrites = 0;
    uint32_t lastDropped = 0;                 /**< Queue-full + FIFO-overrun drops.   */
    uint32_t lastRepin = 0;                   /**< Last listen-only pin (ms).         */
    bool     repinLogged = false;
    uint32_t rxWinStart = 0, rxWinErrs = 0;   /**< Receive-side errors, per window. */
    uint32_t boTimes[BO_STORM_MAX] = {};      /**< Timestamps of recent bus-offs.   */
    uint8_t  boCount = 0;
    uint32_t boLastMs = 0;
    bool     wasPassive = false, wasSettling = false;
    bool     ctrlRunning = false;             /**< Last status read said RUNNING. */
    /** Last status read said bus-off or recovering: the driver will not be
     *  uninstalled then (twai_driver_uninstall wants STOPPED or BUS_OFF, and a
     *  recovery in progress must finish), so no mode switch is asked for. */
    bool     ctrlOffBus = false;
    for (;;) {
        if (s_boStormReset) {
            s_boStormReset = false;
            boCount = 0;
            boLastMs = 0;
        }
        // Both guards off: the owner's choice stands - a storm latch or a
        // backoff from before the switch ends now, as a guard-imposed
        // listen-only does below.
        if (!Cfg.guardEnabled && !Cfg.rxGuardEnabled && (s_busOffStorm || s_boBackoffMs)) {
            s_busOffStorm = false;
            s_boBackoffMs = 0;
            s_boBackoffStep = 0;
            boCount = 0;
        }
        // Reset backoff/storm history after 60 s of clean normal operation.
        if (boCount > 0 && ctrlRunning && !s_twaiSilentNow && millis() - boLastMs >= 60000) {
            boCount = 0;
            s_boBackoffStep = 0;
        }
        // Mode follows the settings. Turning the guard off also ends a
        // listen-only it imposed: the user has taken responsibility.
        if (!Cfg.guardEnabled && s_guardSilent) {
            s_guardSilent = false;
            s_guardTrips  = 0;
            log_i("bus guard: turned off - leaving listen-only");
        }
        // The receive-error guard has its own switch, so it releases on its own.
        if (!Cfg.rxGuardEnabled && s_rxGuardSilent) {
            s_rxGuardSilent = false;
            log_i("receive-error guard: turned off - leaving listen-only");
        }
        // The settle wait, logged once each way: it explains a quiet start.
        const bool settling = (diagBusAlive() || s_quietUpMs) && txSettleLeft();
        if (settling && !wasSettling)
            log_i("bus up - listening only for %u s while it settles", Cfg.startDelayS);
        else if (!settling && wasSettling && (diagBusAlive() || s_quietUpMs)) {
            log_i("bus settled - requests allowed");
            evLog(EV_SETTLE_END, (uint16_t)Cfg.startDelayS);
        }
        wasSettling = settling;
        const bool wantSilent = Cfg.diagMode == DIAG_MODE_SILENT || s_guardSilent ||
                                s_rxGuardSilent || s_busOffStorm || txSettleLeft() || !s_rateProven;
        // Towards listen-only the switch is immediate: every moment in normal
        // mode after a guard trip is another moment of error flags on the
        // car's traffic, and the likeliest trip is right after the settle
        // wait, in the first normal-mode contact with a marginal link. Back
        // towards normal, and while a controller will not install, at most
        // every 2 s so nothing is retried in a tight loop. Never while the
        // controller is recovering from bus-off: the driver cannot be replaced
        // mid-recovery.
        if (wantSilent != s_twaiSilentNow && !s_twaiReinstall && !ctrlOffBus &&
            ((wantSilent && ctrlRunning) || millis() - lastSwitch > 2000)) {
            lastSwitch = millis();
            s_twaiWantSilent = wantSilent;
            s_twaiReinstall  = true;         // carried out by the RX task
        }

        /*
         * Wait for an alert under the driver lock: uninstalling the driver
         * deletes the semaphore this call blocks on, so a reinstall must
         * never happen while we are inside it. The RX task outranks this
         * one and gets the lock the moment it is released.
         *
         * Bus-off self-healing is done here too: a shorted or derailed bus
         * must not brick the node.
         */
        uint32_t alerts = 0;
        twai_status_info_t st = {};
        bool haveStatus = false, wentBusOff = false, deadAbort = false;
        // The mode the status below belongs to, read under the same lock the
        // RX task holds to reinstall: s_twaiSilentNow itself can change the
        // moment the lock is released, and a listen-only REC (frozen at 128 by
        // listenOnlyErratumFix) judged as a normal-mode one looks like a storm.
        bool stSilent = false;
        uint8_t ecc = 0;                     // the latest error's kind (see errKindAdd)
        uint32_t tecWrites = 0;              // our TEC writes, as of this status
        xSemaphoreTake(s_twaiCtl, portMAX_DELAY);
        if (twai_read_alerts(&alerts, pdMS_TO_TICKS(20)) != ESP_ERR_INVALID_STATE) {
            // Under the register lock, which every TEC write of ours holds: the
            // status and the count of those writes then belong together, so a
            // write can never slip between them and pass for an error of ours.
            xSemaphoreTake(s_twaiReg, portMAX_DELAY);
            if (twai_get_status_info(&st) == ESP_OK) {
                haveStatus = true;
                twaiCounters(st);            // the driver's are 0 in listen-only
                s_tecSeen = st.tx_error_counter;
                s_recSeen = st.rx_error_counter;
                stSilent = s_twaiSilentNow;
                tecWrites = s_tecWrites;
                ecc = (uint8_t)(TWAI.error_code_capture_reg.val & 0xFF);
                // Listen-only must stay error-passive (listenOnlyErratumFix):
                // should TEC wind down after all, it is pinned again long
                // before it reaches 128.
                if (stSilent && st.state == TWAI_STATE_RUNNING && !s_twaiReinstall &&
                    st.tx_error_counter < TEC_LISTEN_LOW && millis() - lastRepin >= 50) {
                    lastRepin = millis();
                    if (!repinLogged) {
                        repinLogged = true;
                        log_w("listen-only: TEC wound down to %u (REC %u) - pinned again",
                              (unsigned)st.tx_error_counter, (unsigned)st.rx_error_counter);
                    }
                    listenOnlyErratumFix();
                    s_lomRepins = s_lomRepins + 1;
                    twaiCounters(st);
                    s_tecSeen = st.tx_error_counter;
                    tecWrites = s_tecWrites;
                } else if (s_passiveTopUpReq && Cfg.txPassive && !stSilent &&
                           st.state == TWAI_STATE_RUNNING && !s_twaiReinstall && st.msgs_to_tx == 0) {
                    s_passiveTopUpReq = false;
                    if (st.tx_error_counter < TEC_PASSIVE_LOW) {
                        tecSet(TEC_PASSIVE);
                        twaiCounters(st);
                        s_tecSeen = st.tx_error_counter;
                        tecWrites = s_tecWrites;
                    }
                }
                // A frame of ours that nobody is there to acknowledge: the car
                // went off under a request (TX_LIVE_MS). The controller would
                // retransmit it back to back until the settle wait took it off
                // the bus 2 s later - or for ever with start_delay_s 0. Dropped:
                // the queue behind it, then the frame itself (no retransmission
                // after the attempt on the wire; the driver counts it as failed).
                if (!stSilent && st.state == TWAI_STATE_RUNNING && st.msgs_to_tx > 0 &&
                    !heardWithin(TX_LIVE_MS)) {
                    twai_clear_transmit_queue();
                    twai_ll_set_cmd_abort_tx(&TWAI);
                    deadAbort = true;
                }
                if (!s_twaiReinstall && !s_twaiShutdown &&
                    (st.state == TWAI_STATE_BUS_OFF || st.state == TWAI_STATE_STOPPED)) {
                    if (st.state == TWAI_STATE_BUS_OFF) {
                        wentBusOff = true;
                        twai_initiate_recovery();
                    } else if (wantSilent && !s_twaiSilentNow) {
                        // Recovered, but listen-only is wanted now (a bus-off
                        // latch, a guard trip, SILENT chosen meanwhile).
                        // Restarted as it was, it would be back on the bus in
                        // normal mode - TX pad attached - until the switch:
                        // replace it now, while it is stopped.
                        lastSwitch = millis();
                        s_twaiWantSilent = true;
                        s_twaiReinstall  = true;
                    } else {
                        // Refresh the post-bus-off backoff start so the full
                        // backoff runs after returning to RUNNING.
                        if (s_boBackoffMs) s_boBackoffAt = millis();
                        twaiGoLive(s_twaiSilentNow);   // recovery finished: counters at 0
                    }
                }
            }
            xSemaphoreGive(s_twaiReg);
        }
        xSemaphoreGive(s_twaiCtl);
        if (!haveStatus) {                   // driver being reinstalled
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (deadAbort) {
            static uint32_t loggedSession = 0;
            if (loggedSession != s_busSession) {
                loggedSession = s_busSession;
                log_w("bus quiet with a frame of ours unacknowledged - aborted it, not retransmitting");
            }
        }
        ctrlRunning = st.state == TWAI_STATE_RUNNING;
        ctrlOffBus  = st.state == TWAI_STATE_BUS_OFF || st.state == TWAI_STATE_RECOVERING;
        radioObserve(diagBusAlive());
        // Frames dropped for a full queue or FIFO: the master was deaf to them,
        // and the ones it kept were late.
        const uint32_t dropped = st.rx_missed_count + st.rx_overrun_count;
        if (dropped != lastDropped) {
            if (dropped > lastDropped) rawRecLost(dropped - lastDropped);   // (a reinstall resets them)
            lastDropped = dropped;
            masterBusStall();
        }

        const uint32_t delta = st.bus_error_count - lastErrCount;
        lastErrCount = st.bus_error_count;
        // The transmit error counter only rises for errors in frames this
        // controller was sending: that is ours beyond doubt. Our own TEC
        // writes raise it too (a top-up, the start after listen-only); a pass
        // that saw one of those cannot tell, so it blames nothing.
        const bool tecRose = tecWrites == lastTecWrites && st.tx_error_counter > lastTec;
        lastTecWrites = tecWrites;
        lastTec = st.tx_error_counter;
        if (delta >= 10000) {
            // Reinstall reset bus_error_count; drop any stale ISR ECC captures.
            s_eccTail = s_eccHead;
        } else if (delta) {
            const uint8_t tec8 = (uint8_t)(st.tx_error_counter > 255 ? 255 : st.tx_error_counter);
            const uint8_t rec8 = (uint8_t)(st.rx_error_counter > 255 ? 255 : st.rx_error_counter);
            uint32_t taken = 0;
            uint8_t runCode = 0;
            uint32_t runCnt = 0;
            while (taken < delta && s_eccTail != s_eccHead) {
                const uint8_t c = s_eccRing[s_eccTail & (ECC_RING_SZ - 1)];
                s_eccTail = s_eccTail + 1;
                taken++;
                if (runCnt && c != runCode) {
                    errKindAdd(runCode, stSilent, runCnt);
                    rawRecErrors(runCnt, runCode, stSilent, tecRose, tec8, rec8);
                    runCnt = 0;
                }
                runCode = c;
                runCnt++;
            }
            if (runCnt) {
                errKindAdd(runCode, stSilent, runCnt);
                rawRecErrors(runCnt, runCode, stSilent, tecRose, tec8, rec8);
            }
            if (taken < delta) {
                const uint32_t rem = delta - taken;
                errKindAdd(ecc, stSilent, rem);
                rawRecErrors(rem, ecc, stSilent, tecRose, tec8, rec8);
            }
            radioNoteErrors(delta);
            if (tecRose) {
                s_errWhileTx += delta;
                const uint32_t now = millis();
                if (now - winStart > Cfg.guardWindowS * 1000UL) { winStart = now; winErrs = 0; }
                winErrs += delta;
                if (Cfg.guardEnabled && winErrs >= Cfg.guardErrs && diagGuardOk()) {
                    char why[64];
                    snprintf(why, sizeof(why), "%u bus errors during our frames in %u s",
                             (unsigned)winErrs, (unsigned)Cfg.guardWindowS);
                    winErrs = 0;
                    guardTrip(why);
                }
            } else {
                s_errIdle += delta;
                /*
                 * Receive-side errors while we are a normal-mode node: every one
                 * we detected, we also flagged, and the flag destroyed the frame
                 * for the module it was meant for. REC alone misses a moderate
                 * marginal link - a good frame winds it down faster than a
                 * flagged one winds it up - so the rate is watched as well: this
                 * many in the guard window and we are corrupting the car's
                 * traffic, whatever REC says. (Not counted in listen-only, where
                 * an error we see is one we cannot signal.)
                 */
                // (Not while error-passive: our flags are recessive then and
                // cannot destroy anyone's frame - passive mode's whole point.)
                if (ctrlRunning && !stSilent && st.tx_error_counter < 128) {
                    const uint32_t now = millis();
                    if (now - rxWinStart > Cfg.guardWindowS * 1000UL) { rxWinStart = now; rxWinErrs = 0; }
                    rxWinErrs += delta;
                    if (Cfg.rxGuardEnabled && !s_rxGuardSilent && rxWinErrs >= Cfg.rxGuardErrs) {
                        s_rxGuardSilent = true;
                        evLog(EV_RX_TRIP, (uint16_t)st.rx_error_counter,
                              (uint16_t)min(rxWinErrs, (uint32_t)0xFFFF));
                        log_e("receive-error guard: %u receive errors in %u s - our controller "
                              "is corrupting other nodes' frames; switching to listen-only "
                              "(resume from the portal)", (unsigned)rxWinErrs,
                              (unsigned)Cfg.guardWindowS);
                        rxWinErrs = 0;
                    }
                }
            }
        }

        /*
         * Receive-error guard. Our controller's receive-error counter climbing
         * into the error-warning region means it is detecting - and, as a
         * normal-mode node, error-flagging - a sustained stream of faults in
         * frames it only receives. Every one of those error flags destroys the
         * frame in flight for EVERY module, which is exactly how the transmission
         * ECU loses the engine ECU's broadcasts (P1718). So drop to listen-only,
         * where the controller cannot signal an error at all. Independent of the
         * transmit-side bus guard and of whether it is on, because a marginal
         * link corrupts the car's own traffic whether or not we are polling. REC
         * winds back down on every good frame, so this only fires on a real
         * storm, not the odd stray error. Opt out with rx_guard.
         */
        if (Cfg.rxGuardEnabled && !s_rxGuardSilent && !stSilent && st.tx_error_counter < 128 &&
            ctrlRunning && st.rx_error_counter >= Cfg.rxGuardRec) {
            s_rxGuardSilent = true;
            evLog(EV_RX_TRIP, (uint16_t)st.rx_error_counter,
                  (uint16_t)min(rxWinErrs, (uint32_t)0xFFFF));
            log_e("receive-error guard: REC %u - our controller is corrupting other "
                  "nodes' frames; switching to listen-only (resume from the portal)",
                  (unsigned)st.rx_error_counter);
            rxWinErrs = 0;
        }

        const bool passive = st.state == TWAI_STATE_RUNNING && !stSilent && !Cfg.txPassive &&
                             st.tx_error_counter >= 128;
        if (passive && !wasPassive)
            log_w("TWAI error-passive (TEC %u, REC %u)", (unsigned)st.tx_error_counter,
                  (unsigned)st.rx_error_counter);
        wasPassive = passive;

        // Bus-off means our own frames failed over and over, so it is a
        // guard trip as well - recovering and carrying on would just put the
        // same errors back on the car's bus.
        if (wentBusOff) {
            log_w("TWAI bus-off - recovering");
            const uint32_t now = millis();
            boLastMs = now;
            if (boCount < BO_STORM_MAX) {
                boTimes[boCount++] = now;
            } else {
                for (uint8_t k = 1; k < BO_STORM_MAX; k++) boTimes[k - 1] = boTimes[k];
                boTimes[BO_STORM_MAX - 1] = now;
            }
            // The breaker and the backoff are guard behaviour: with both
            // guards off nothing here stops or slows the requests.
            const bool guarded = Cfg.guardEnabled || Cfg.rxGuardEnabled;
            const bool storm = guarded && boCount >= BO_STORM_MAX && (now - boTimes[0]) <= BO_STORM_WIN_MS;
            if (!guarded) {
                evLog(EV_BUS_OFF, (uint16_t)st.tx_error_counter, 0);
            } else if (storm && !s_busOffStorm) {
                // Circuit-breaker: hundreds of consecutive bus-offs are not
                // carried on with while a guard is on.
                s_busOffStorm = true;
                evLog(EV_BUS_OFF, (uint16_t)st.tx_error_counter, 2);
                log_e("bus-off storm: %u bus-offs in %u s - pausing TX and switching to "
                      "listen-only (resume from the portal)",
                      (unsigned)BO_STORM_MAX, (unsigned)(BO_STORM_WIN_MS / 1000));
            } else {
                // Exponential TX backoff after any bus-off: 500 ms -> 2 s -> 5 s.
                static const uint32_t BO_BACKOFF_MS[] = { 500, 2000, 5000 };
                const uint8_t step = s_boBackoffStep < 2 ? s_boBackoffStep : 2;
                s_boBackoffMs = 0;
                s_boBackoffAt = now;
                s_boBackoffMs = BO_BACKOFF_MS[step];
                if (s_boBackoffStep < 2) s_boBackoffStep++;
                if (Cfg.guardEnabled) {
                    evLog(EV_BUS_OFF, (uint16_t)st.tx_error_counter, 0);
                    if (!s_guardSilent && guardPauseLeft() == 0) guardTrip("controller went bus-off");
                } else if (Cfg.rxGuardEnabled && !s_rxGuardSilent) {
                    /*
                     * Bus-off is the protocol itself throwing us off: our frames
                     * failed 32 times over, each failure an active error flag on
                     * the bus. With the transmit guard off, recovering and carrying
                     * on as before would just do it all again, so the receive-error
                     * guard's latch holds the controller listen-only until Resume.
                     */
                    s_rxGuardSilent = true;
                    evLog(EV_BUS_OFF, (uint16_t)st.tx_error_counter, 1);
                    log_e("bus-off with the bus guard off - switching to listen-only for this "
                          "session (resume from the portal)");
                } else {
                    evLog(EV_BUS_OFF, (uint16_t)st.tx_error_counter, 0);
                }
            }
        }
    }
}

/* ═════════════════════════════ deep sleep ════════════════════════════════
 *
 * The OBD port is permanently live, so an idle master is a slow drain on the
 * battery — the kind that is only noticed after a fortnight parked.
 *
 * Bus silence is a better "ignition off" signal than any voltage threshold:
 * when the car sleeps, its modules stop transmitting, and a quiet bus is
 * unambiguous in a way that 12.4 V versus 12.6 V is not.
 *
 * Waking is the elegant half. A CAN line idles recessive (high) and is pulled
 * low by the first dominant bit of any transmission, so an ext0 wake on the
 * receive pin going low means the master comes back the instant *anything*
 * speaks — no polling, no timer, no missed start.
 */

/**
 * @brief Take the controller off the bus for good: a sleep or a restart
 *        follows. The RX task removes the driver - uninstalling it from here
 *        would free the queue that task is blocked on (within 200 ms it notices
 *        the request) - and the TX pad is left a recessive GPIO.
 */
static void canShutdown() {
    s_twaiShutdown = true;               // diagGuardOk() refuses from now on
    for (int i = 0; i < 50 && !s_twaiDown; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (!s_twaiDown) {                   // RX task stuck: do it anyway
        xSemaphoreTake(s_twaiCtl, pdMS_TO_TICKS(500));
        xSemaphoreTake(s_twaiReg, pdMS_TO_TICKS(500));
        txPadRecessive();
        twai_stop();
        twai_driver_uninstall();
    }
    txPadRecessive();
}

/**
 * @brief Enter deep sleep, arming a wake on the first CAN activity.
 *
 * Does not return: the chip resets on wake, which is why configuration lives
 * on the filesystem rather than in RAM.
 */
static void enterDeepSleep() {
    // A wake is a reset: a new firmware still on trial would be rolled back.
    // One that got this far with its portal up is working - kept first.
    fwUpdateTick(!Cfg.portalOn || Portal.running(), true);
    log_i("bus quiet for %u s - sleeping, will wake on CAN activity",
          Cfg.sleepIdleS);
    Cfg.serviceSave();               // never lose a pending save to sleep
    evLog(EV_SLEEP);
    evSaveNow();                     // and the evidence log
    Serial.flush();

    // Leave the bus and the radio cleanly rather than mid-transfer.
    canShutdown();
    rawRecFlush();                   // a raw recording's last frames, now that no more come
    rawRecBeforeSleep();             // a held black box: to the flash now, the bus quiet
    elmStop();
    esp_now_deinit();
    WiFi.mode(WIFI_OFF);

    // Hold the CAN TX line recessive for the whole sleep, so nothing on our side
    // drives the bus dominant while the chip is down.
    txRecessiveForSleep();

    // Wake when the receive pin is pulled low, i.e. the moment a dominant bit
    // appears. The pin must be RTC-capable for ext0 to watch it while asleep.
    esp_sleep_enable_ext0_wakeup((gpio_num_t)s_rxPin, 0);
    // A quiet port asked by the supply (obd_wake 1): no traffic will wake us
    // when the car starts, so a look at the supply every VBAT_WAKE_S.
    if (Cfg.obdWake == 1 && Cfg.vbatPin >= 0) {
        log_i("and every %u s to look at the supply", (unsigned)VBAT_WAKE_S);
        Serial.flush();
        esp_sleep_enable_timer_wakeup((uint64_t)VBAT_WAKE_S * 1000000ULL);
    }
    esp_deep_sleep_start();
}

/**
 * @brief Decide whether it is time to sleep, and say so before doing it.
 *
 * Held awake while someone is connected to the portal — configuring a device
 * that disappears mid-edit would be its own kind of bug — but only for so
 * long: a phone that remembers the AP and re-joins it every time the car is
 * in the garage must not be able to keep the master awake for a fortnight.
 */
static void sleepCheck() {
    if (!Cfg.sleepEnabled) return;
    if (fwUpdateBusy()) return;          // a firmware upload in progress finishes first
    if (s_quietUpMs) return;             // asking a quiet port: the car is on (obd_wake)

    const uint32_t idleMs = (uint32_t)Cfg.sleepIdleS * 1000UL;
    // The frame's time first, the clock second. The receive task stamps frames
    // on the other core: read the other way round, a frame stamped in between
    // is newer than "now", the difference wraps to 49 days of quiet, and the
    // master slept on a busy bus (sleep_busy_bus_race).
    const uint32_t last = s_lastCanMs;
    const uint32_t now  = millis();
    const uint32_t quietFor = now - last;               // last 0: nothing heard since boot
    if (last == 0 && now < idleMs) return;               // still early after boot
    if (quietFor < idleMs) return;

    const uint32_t holdMax = max((uint32_t)(idleMs * 3), (uint32_t)300000);
    if (((Portal.running() && WiFi.softAPgetStationNum() > 0) || elmClientConnected() || airApiBusy()) &&
        quietFor < holdMax) {
        static uint32_t nagged = 0;
        if (millis() - nagged > 30000) {
            nagged = millis();
            log_i("bus quiet but a client is connected - staying awake "
                  "(at most %u s more)", (unsigned)((holdMax - quietFor) / 1000));
        }
        return;
    }
    enterDeepSleep();
}

/** @brief Report why we woke, so a sleep cycle is visible in the log. */
static void logWakeCause() {
    switch (esp_sleep_get_wakeup_cause()) {
        case ESP_SLEEP_WAKEUP_EXT0:
            log_i("woke on CAN activity");
            break;
        case ESP_SLEEP_WAKEUP_TIMER:
            log_i("woke to look at the supply");
            break;
        case ESP_SLEEP_WAKEUP_UNDEFINED:
            break;                       // ordinary power-on, nothing to say
        default:
            log_i("woke from sleep (cause %d)", (int)esp_sleep_get_wakeup_cause());
            break;
    }
}

/* ═════════════════ read-only window for the portal ══════════════════════
 *
 * The counters, census and metric store stay file-static so nothing outside
 * can write to them. The portal only needs to display them, which these
 * snapshots provide without handing out the underlying storage.
 */

/* ═══════════════════ what the controller says went wrong ════════════════
 *
 * The TWAI error-code-capture register holds the type, direction and frame
 * segment of the latest bus error. Sampled whenever the error count has moved
 * (busGuardTask, under the driver lock) and tallied per mode, it tells what the
 * controller objects to, which a bare count cannot: a bit error while sending
 * in the ACK slot points at the transceiver or its supply, stuff or form errors
 * while receiving at the link or the bit timing. Portal Bus tab, serial log.
 */
struct ErrKindSlot { uint8_t code; bool silent; uint32_t samples, errors; };
static constexpr size_t ERRKIND_MAX = 12;
static ErrKindSlot s_errKinds[ERRKIND_MAX] = {};
static portMUX_TYPE s_errKindMux = portMUX_INITIALIZER_UNLOCKED;

static void errKindAdd(uint8_t code, bool silent, uint32_t errors) {
    portENTER_CRITICAL(&s_errKindMux);
    ErrKindSlot *hit = nullptr, *least = &s_errKinds[0];
    for (auto &k : s_errKinds) {
        if (k.samples && k.code == code && k.silent == silent) { hit = &k; break; }
        if (k.samples < least->samples) least = &k;
    }
    if (!hit) { hit = least; *hit = {code, silent, 0, 0}; }   // the rarest makes room
    hit->samples++;
    hit->errors += errors;
    s_errByMode[silent ? 1 : 0] += errors;
    portEXIT_CRITICAL(&s_errKindMux);
}

size_t masterErrorKinds(ErrKindView *out, size_t max) {
    ErrKindSlot copy[ERRKIND_MAX];
    portENTER_CRITICAL(&s_errKindMux);
    memcpy(copy, s_errKinds, sizeof(copy));
    portEXIT_CRITICAL(&s_errKindMux);
    size_t n = 0;
    for (const auto &k : copy) if (k.samples) n++;
    std::sort(copy, copy + ERRKIND_MAX, [](const ErrKindSlot &a, const ErrKindSlot &b) {
        return a.errors > b.errors;
    });
    n = min(n, max);
    for (size_t i = 0; i < n; i++) out[i] = {copy[i].code, copy[i].silent, copy[i].samples, copy[i].errors};
    return n;
}

void errKindText(uint8_t code, char *buf, size_t len) {
    if (code == 0) {
        snprintf(buf, len, "cleared/unavailable (0x00)");
        return;
    }
    static const char *TYPE[] = {"bit error", "form error", "stuff error", "error"};
    const char *seg;
    switch (code & 0x1F) {
        case 0x03: seg = "start of frame"; break;
        case 0x02: case 0x06: case 0x07: case 0x0F: case 0x0E: seg = "identifier"; break;
        case 0x04: case 0x05: case 0x0C: case 0x0D: case 0x09: seg = "control bits"; break;
        case 0x0B: seg = "length code"; break;
        case 0x0A: seg = "data field"; break;
        case 0x08: seg = "CRC sequence"; break;
        case 0x18: seg = "CRC delimiter"; break;
        case 0x19: seg = "ACK slot"; break;
        case 0x1B: seg = "ACK delimiter"; break;
        case 0x1A: seg = "end of frame"; break;
        case 0x12: seg = "intermission"; break;
        case 0x11: seg = "active error flag"; break;
        case 0x16: seg = "passive error flag"; break;
        case 0x13: seg = "dominant bits after an error flag"; break;
        case 0x17: seg = "error delimiter"; break;
        case 0x1C: seg = "overload flag"; break;
        default:   seg = "segment ?"; break;
    }
    snprintf(buf, len, "%s %s in %s", TYPE[code >> 6], (code & 0x20) ? "receiving" : "sending", seg);
}

/** Radio transmit power and ESP-NOW PHY rate, from the settings. */
static uint8_t s_radioDbmApplied   = 0;
static uint8_t s_espnowRateApplied = 0;
static void applyRadioPower() {
    s_radioDbmApplied = Cfg.radioDbm;
    esp_wifi_set_max_tx_power((int8_t)(Cfg.radioDbm * 4));
    if (s_espnowRateApplied != Cfg.espnowRate) {
        s_espnowRateApplied = Cfg.espnowRate;
        const wifi_interface_t ifx = Portal.running() ? WIFI_IF_AP : WIFI_IF_STA;
        esp_wifi_config_espnow_rate(ifx, Cfg.espnowRate == 1 ? WIFI_PHY_RATE_1M_L : WIFI_PHY_RATE_6M);
    }
}

void masterGetStats(MasterStats &out) {
    Ssm2Status ss;
    ssm2GetStatus(ss);
    out.canRx   = s_canFramesRx;
    out.obdRx   = s_obdResponses;
    out.espTx      = s_espnowFrames;
    out.espFail    = s_espnowFailed;
    out.espMetrics = s_espnowMetrics;
    const uint32_t lastCan = s_lastCanMs;               // before the clock: see sleepCheck()
    out.lastCanAgeMs = lastCan ? millis() - lastCan : 0xFFFFFFFF;
    out.night   = s_night;
    twai_status_info_t st = {};
    out.busOff = (twai_get_status_info(&st) == ESP_OK) &&
                 (st.state == TWAI_STATE_BUS_OFF);
    out.busAlive   = diagBusAlive();
    out.ssmActive  = ss.active;
    out.obdActive  = s_obdActive;
    out.ssmAnswers = s_ssmAnswers;
    out.obdAnswers = s_obdAnswers;
    out.obdSupported = s_pidSupportKnown ? s_pidSupportCount : 0;
    out.obdLatUs     = s_obdLatAvgUs;
    out.obdLatMaxUs  = s_obdLatMaxUs;
    out.obdLate      = s_obdLate;
    out.obdMulti     = s_multiPidUnsupported || !Cfg.obdMulti || Cfg.obdOrder ? 1 : s_multiPidConfirmed ? s_multiPidMax : 0;
    out.obdPhysical  = s_obdPhysical;
    // Listen-only the user chose or the guard imposed - not the settle wait,
    // nor the moment after it while the controller switches back to normal.
    out.silent     = Cfg.diagMode == DIAG_MODE_SILENT || s_guardSilent || s_rxGuardSilent ||
                     s_busOffStorm || (s_twaiSilentNow && !txSettleLeft(3000));
    out.settleMs   = txSettleLeft();
    out.errWhileTx = s_errWhileTx;
    out.errIdle    = s_errIdle;
    out.lomTecRead = s_lomTecRead;
    out.lomRepins  = s_lomRepins;
    out.guardTrips = s_guardTrips;
    out.guardSilent = s_guardSilent || s_rxGuardSilent || s_busOffStorm;
    out.rxGuardSilent = s_rxGuardSilent;
    out.busOffStorm = s_busOffStorm;
    out.busOffBackoffMs = boBackoffLeft();
    out.guardPauseMs = guardPauseLeft();
    out.busBitsRx  = s_busBitsRx;
    out.canTx      = s_canTxCount;
    out.bitrate    = s_rateKbps;
    out.stackMinFree = 0;
    out.stackMinTask = "";
    for (const auto &t : s_tasks) {
        if (!t.h) continue;
        const uint32_t freeB = (uint32_t)uxTaskGetStackHighWaterMark(t.h);   // bytes on ESP-IDF
        if (!out.stackMinTask[0] || freeB < out.stackMinFree) { out.stackMinFree = freeB; out.stackMinTask = t.name; }
    }
    out.tec = out.rec = 0;
    out.busErrors = out.arbLost = out.txFailed = out.rxMissed = out.rxOverrun = 0;
    if (twai_get_status_info(&st) == ESP_OK) {
        out.tec       = s_tecSeen;       // the controller's, not the driver's 0 in listen-only
        out.rec       = s_recSeen;
        out.busErrors = st.bus_error_count;
        out.arbLost   = st.arb_lost_count;
        out.txFailed  = st.tx_failed_count;
        out.rxMissed  = st.rx_missed_count;
        out.rxOverrun = st.rx_overrun_count;
    }
    for (int m = 0; m < 2; m++) {
        out.rxByMode[m]  = s_rxByMode[m];
        out.errByMode[m] = s_errByMode[m];
        out.missed[m] = out.expected[m] = 0;
    }
    const uint8_t n = s_censusUsed;
    for (uint8_t i = 0; i < n; i++) {
        const CanIdCount &c = censusAt(i);
        if (!idPeriodic(c) || idOnRequest(c)) continue;
        for (int m = 0; m < 2; m++) { out.missed[m] += c.missed[m]; out.expected[m] += c.expected[m]; }
    }
    out.errNearRadio    = s_errNearRadio;
    out.errRadioChecked = s_errRadioChecked;
    portENTER_CRITICAL(&s_radioMux);
    const uint64_t hot = s_radioHotUs, seen = s_radioSeenUs;
    portEXIT_CRITICAL(&s_radioMux);
    out.radioHotPermille = seen ? (uint16_t)std::min<uint64_t>(1000, hot * 1000 / seen) : 0;
}

size_t masterMissedIds(MissView *out, size_t max) {
    size_t w = 0;
    const uint8_t n = s_censusUsed;
    for (uint8_t i = 0; i < n; i++) {
        const CanIdCount &c = censusAt(i);
        if (!idPeriodic(c) || idOnRequest(c) || !(c.expected[0] + c.expected[1])) continue;
        MissView v = {c.id, c.extd, (c.periodUs + 500) / 1000, {c.missed[0], c.missed[1]},
                      {c.expected[0], c.expected[1]}};
        // Insertion into the top max, most missed first (then the busiest).
        const auto more = [](const MissView &a, const MissView &b) {
            const uint32_t ma = a.missed[0] + a.missed[1], mb = b.missed[0] + b.missed[1];
            return ma != mb ? ma > mb : a.expected[0] + a.expected[1] > b.expected[0] + b.expected[1];
        };
        size_t at = w;
        while (at > 0 && more(v, out[at - 1])) at--;
        if (at >= max) continue;
        for (size_t k = (w < max ? w : max - 1); k > at; k--) out[k] = out[k - 1];
        out[at] = v;
        if (w < max) w++;
    }
    return w;
}

size_t masterCensusCount() { return s_censusUsed; }

bool masterCensusRow(size_t index, CensusView &out, uint8_t *edges) {
    if (index >= s_censusUsed) return false;
    const CanIdCount &c = censusAt(index);
    out.id = c.id; out.count = c.count; out.dlc = c.dlc; out.extd = c.extd;
    out.periodMs = (idPeriodic(c) && !idOnRequest(c))
        ? (uint16_t)std::min<uint32_t>(65535u, (c.periodUs + 500u) / 1000u)
        : 0;
    memcpy(out.data, &c.data, 8);
    memcpy(out.changed, &c.changed, 8);
    const uint32_t heard = c.lastMs;       // the frame's time first, then the clock
    out.ageMs = millis() - heard;
    if (edges) memcpy(edges, c.edges, 64);   // bytes: a torn copy is off by one flip at most
    return true;
}

size_t masterCensusOrder(uint8_t *order, size_t max) {
    // By identifier: rows that stay put are what you can map against, and on
    // CAN the lower ID is also the higher priority, the order a DBC lists them.
    const uint8_t n = s_censusUsed;
    size_t w = 0;
    for (uint8_t i = 0; i < n && w < max; i++) {
        const uint32_t id = censusAt(i).id;
        size_t at = w;
        while (at > 0 && censusAt(order[at - 1]).id > id) { order[at] = order[at - 1]; at--; }
        order[at] = i;
        w++;
    }
    return w;
}

bool masterCensusEdges(uint32_t id, bool extd, uint8_t out[64]) {
    const int row = censusFind(id, extd);
    if (row < 0) return false;
    memcpy(out, censusAt((size_t)row).edges, 64);   // bytes: a torn copy is off by one flip at most
    return true;
}

bool masterIdHeardOnBus(uint32_t id, bool extd) {
    return censusFind(id, extd) >= 0;
}

void masterHeard7xx(uint8_t map[32]) {
    memset(map, 0, 32);
    const uint8_t n = s_censusUsed;
    for (uint8_t i = 0; i < n; i++) {
        const CanIdCount &c = censusAt(i);
        if (c.extd || c.id < 0x700 || c.id > 0x7FF) continue;
        map[(c.id - 0x700) >> 3] |= (uint8_t)(1u << (c.id & 7));
    }
}

size_t masterGetMetrics(MetricViewM *out, size_t max) {
    const uint32_t now = millis();
    size_t w = 0;
    portENTER_CRITICAL(&s_metricMux);
    for (size_t i = 0; i < s_metricsUsed && w < max; i++) {
        const MasterMetric &m = s_metrics[i];
        out[w].id     = m.id;
        out[w].value  = m.value;
        out[w].ageMs  = ageAt(now, m.lastUpdateMs);
        out[w].source = m.source;
        w++;
    }
    portEXIT_CRITICAL(&s_metricMux);
    return w;
}

bool masterMetricAt(size_t slot, MetricViewM &out) {
    if (slot >= MAX_MASTER_METRICS) return false;
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_metricMux);
    const MasterMetric &m = s_metrics[slot];
    const bool used = m.used;
    if (used) {
        out.id     = m.id;
        out.value  = m.value;
        out.ageMs  = ageAt(now, m.lastUpdateMs);
        out.source = m.source;
    }
    portEXIT_CRITICAL(&s_metricMux);
    return used;
}

size_t masterMetricSlots() { return s_metricsUsed; }

size_t masterEventLog(EvView *out, size_t max) {
    // Straight from the ring, oldest first: this used to go through a second
    // copy of it kept only for the purpose.
    portENTER_CRITICAL(&s_evMux);
    const uint8_t n = s_evCount;
    const uint8_t start = (uint8_t)((s_evHead + EV_MAX - n) % EV_MAX);
    size_t w = 0;
    for (uint8_t i = 0; i < n && w < max; i++, w++) {
        const EvRecord &r = s_ev[(start + i) % EV_MAX];
        out[w].ms = r.ms; out[w].type = r.type; out[w].act = r.act; out[w].a = r.a; out[w].b = r.b;
    }
    portEXIT_CRITICAL(&s_evMux);
    return w;
}

void masterVerifyCarryTest(uint16_t *marks, const uint8_t *from, size_t n, size_t cap) {
    std::vector<VerifyState> v(cap);
    for (size_t i = 0; i < cap; i++) { v[i] = {}; v[i].agree = marks[i]; v[i].rcStamp = marks[i] * 7u; }
    verifyCarry(v.data(), from, n, cap);
    for (size_t i = 0; i < cap; i++) marks[i] = v[i].rcStamp == v[i].agree * 7u ? v[i].agree : 0xFFFF;
}

const char *masterEventName(uint8_t type) { return evName(type); }

void masterEventLogClear() {
    portENTER_CRITICAL(&s_evMux);
    s_evHead = 0;
    s_evCount = 0;
    s_evBusOffRun = 0;
    s_evUrgent = true;
    s_evDirty = true;                // loop() writes the empty log
    portEXIT_CRITICAL(&s_evMux);
}

int masterCanTxPin() { return s_txPin; }
int masterCanRxPin() { return s_rxPin; }
int masterSlntState() {
    if (s_slntPin < 0) return -1;
    return s_slntHigh ? 1 : 0;
}

void masterBeforeRestart() {
    Cfg.serviceSave();               // a save another task asked for
    evSaveNow();                     // and the evidence log's last few seconds
    driveLogFlush();                 // and the drive's rows still in memory
    // Off the bus for the restart, the TX pad latched recessive until the new
    // firmware's setup() drives it itself (txRecessiveBoot releases the latch).
    // In between it would be an unconfigured pad, and a transceiver input
    // left floating can read dominant - while the car is on, since that is
    // when the portal is used. The latch is the RTC pad hold, which a software
    // restart leaves in place. Opt out with tx_hold, as for sleep.
    canShutdown();
    rawRecFlush();                   // a raw recording's last frames
    rawRecBeforeSleep();             // a held black box: PSRAM does not outlast the restart
    elmStop();
    if (Cfg.txRecessiveHold) {
        gpio_hold_en((gpio_num_t)s_txPin);
        slntHold();                  // the CAN Pal's transmitter off through it too
    }
}

void masterPlannedRestart(void (*answer)()) {
    /*
     * The page first. What a restart waits for can be long: a black box held
     * is saved now (PSRAM does not outlast the restart) - up to ~5 MB, about a
     * minute of flash writes. Answered after it, the page's 8 s wait ran out
     * and it said "Failed" for a restart that still came, and a second press
     * restarted the master again (`restart_answers_first`).
     */
    if (answer) answer();
    delay(200);                      // the answer on its way out
    masterBeforeRestart();
    ESP.restart();
}

void masterResetCensus() {
    // Done by the RX task: clearing the table under it while it appends a new
    // identifier would leave a half-written row behind the new count.
    s_censusResetReq = true;
}

void masterResetSignalVerify() {
    Cfg.lock();
    for (auto &s : Cfg.signals)
        if (s.mode == SIG_VERIFIED || s.mode == SIG_REJECTED) s.mode = SIG_AUTO;
    s_verifyClearReq = true;           // counters too, not just the modes
    Cfg.generation++;                  // the RX task re-copies the table
    Cfg.unlock();
    Cfg.requestSave();
}

/* ═══════════════════════════════ bring-up ════════════════════════════════ */

/**
 * @brief Install and start the TWAI driver.
 *
 * Runs in listen-only mode when the diagnostic mode is SILENT, while the bus
 * settles, and after a guard trip. Listen-only is incapable of disturbing the
 * vehicle bus only because of listenOnlyErratumFix() and the TX pad being taken
 * from the controller: on this silicon the mode alone still sends error flags.
 */
static void setupTwai(bool silent) {
    silent = silent || !s_rateProven;      // a bitrate not yet heard at: listen only
    s_rateFrames = 0;
    s_rateInstallMs = millis();
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
        (gpio_num_t)s_txPin, (gpio_num_t)s_rxPin,
        /*
         * SILENT MODE is simply neither transmitter enabled.
         *
         * Listen-only cannot ACK, so the controller is electrically incapable
         * of disturbing the bus - and because it never spends bus time asking
         * questions, values arrive as fast as the car broadcasts them rather
         * than as fast as we can poll.
         */
        silent ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL
    );
    // About 215 ms of this car's 1,190 frames a second (64 was 54 ms): the
    // receive task can wait that long behind a settings save (the car,
    // 2026-12-03: 3 % of frames dropped at a full queue; rx_never_waits_on_settings).
    // 256 x 13 bytes: under 4 KB, so from the internal heap even with PSRAM.
    g.rx_queue_len = 256;
    g.tx_queue_len = 16;          // an ISO-TP request is up to 15 frames
    // What the bus guard wakes on (busGuardTask).
    g.alerts_enabled = TWAI_ALERT_BUS_ERROR | TWAI_ALERT_BUS_OFF |
                       TWAI_ALERT_BUS_RECOVERED | TWAI_ALERT_ERR_PASS |
                       TWAI_ALERT_ABOVE_ERR_WARN;

    /* Bitrate is a boot-time decision because it configures the peripheral's
     * timing registers; the portal marks it as needing a reboot for exactly
     * this reason. */
    twai_timing_config_t t;
    switch (s_rateKbps) {
        case 125:  t = TWAI_TIMING_CONFIG_125KBITS();  break;
        case 250:  t = TWAI_TIMING_CONFIG_250KBITS();  break;
        case 1000: t = TWAI_TIMING_CONFIG_1MBITS();    break;
        default:   t = TWAI_TIMING_CONFIG_500KBITS();  break;
    }
    /*
     * Sample point and sampling. The ESP-IDF presets sample once, at 80 % of
     * the bit (SJW 3). Vehicle buses are specified at 87.5 % (SAE J1939 /
     * J2284), and a node that samples early or once on a stub with ringing
     * reads errors nobody else sees - and in normal mode it flags every one,
     * destroying the frame for the whole car. The default (canTiming 2) is the
     * timing the Arduino-CAN library programs on the ESP32, which works on
     * cars where the ESP-IDF preset produced bus errors (arduino-esp32 #9191):
     * 16 time quanta, 14 before the sample (87.5 %), SJW 2, and triple
     * sampling - three samples per bit, decided by majority, so a spike or a
     * ringing edge is outvoted instead of read as a bit. canTiming 0 keeps
     * the ESP-IDF preset (with the older 87.5 % switch, canSample875).
     */
    const bool late = s_rateKbps != 1000 && (Cfg.canTiming >= 1 || Cfg.canSample875);
    if (late) {
        t.brp   = 80000 / (16 * s_rateKbps);        // APB 80 MHz: 500k -> 10
        t.tseg_1 = 13;
        t.tseg_2 = 2;
        t.sjw    = 2;
    }
    t.triple_sampling = Cfg.canTiming == 2 && s_rateKbps != 1000;
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();

    // The TX pad latched recessive for the install: twai_driver_install()
    // routes it to the controller before it resets the peripheral, and after
    // a restart - which resets only the CPUs - that is still the last run's
    // controller, clocked and in whatever state it was left. twaiGoLive()
    // releases the latch with the pad a recessive GPIO. (A failed install
    // leaves it latched: there is no controller to give it to.)
    txPadRecessive();
    if (Cfg.txRecessiveHold) gpio_hold_en((gpio_num_t)s_txPin);
    s_eccTail = s_eccHead;
    if (twai_driver_install(&g, &t, &f) != ESP_OK) {
        log_e("TWAI init failed — check CAN_TX/RX_GPIO wiring");
        return;
    }
    // The TX pad is off the controller while it starts (twaiGoLive).
    if (!twaiGoLive(silent)) {
        twai_driver_uninstall();
        log_e("TWAI init failed — check CAN_TX/RX_GPIO wiring");
        return;
    }
    s_twaiSilentNow = silent;
    log_i("TWAI up (%s mode) at %u kbit/s, sample point %s%s%s",
          silent ? "SILENT/listen-only" : "NORMAL", (unsigned)s_rateKbps,
          late ? "87.5%" : "80%", t.triple_sampling ? ", triple sampling" : "",
          !silent && Cfg.txPassive ? ", errors let pass (no error frames)" : "");
}

/**
 * @brief Bring up Wi-Fi and register the broadcast peer.
 * @note Broadcast frames cannot be encrypted in ESP-NOW, so the peer is
 *       added unencrypted by necessity, not by oversight.
 */
static void setupEspNow() {
    /*
     * The peer must be registered on the interface that actually exists.
     *
     * When the portal is up the radio is already in AP mode on the telemetry
     * channel, and registering the broadcast peer against WIFI_IF_STA then
     * refers to an interface that has been torn down - every send fails with
     * no hint as to why, and both displays go dark. So the interface is chosen
     * from whichever mode is running, and the AP's channel is left alone
     * because the portal already pinned it.
     */
    const bool viaAp = Portal.running();
    if (!viaAp) {
        WiFi.mode(WIFI_STA);
        WiFi.disconnect(false, true);
        esp_wifi_set_channel(Cfg.wifiChannel, WIFI_SECOND_CHAN_NONE);
    }
    const wifi_interface_t ifx = viaAp ? WIFI_IF_AP : WIFI_IF_STA;
    esp_wifi_config_espnow_rate(ifx, Cfg.espnowRate == 1 ? WIFI_PHY_RATE_1M_L : WIFI_PHY_RATE_6M);
    s_espnowRateApplied = Cfg.espnowRate;

    if (esp_now_init() != ESP_OK) {
        log_e("esp_now_init failed");
        return;
    }
    esp_now_peer_info_t peer = {};
    const uint8_t bcast[6] = TELEMETRY_BROADCAST_ADDR;
    memcpy(peer.peer_addr, bcast, 6);
    peer.channel = Cfg.wifiChannel;
    peer.ifidx   = ifx;
    peer.encrypt = false;        // broadcast frames cannot be encrypted
    esp_now_add_peer(&peer);
    esp_now_register_send_cb(onEspNowSent);   // when each packet has gone (radio timing)
    esp_now_register_recv_cb(onEspNowHeard);  // the node at home, asking (AirApi.h)
    /*
     * Print our own MAC. The slaves can filter on it (network.master_mac in
     * their layout) so a second CAN node, or someone else's project on the
     * same channel, cannot inject frames into your gauges. Copying it by hand
     * is the only way to set that filter, so it has to be printed somewhere.
     */
    log_i("ESP-NOW broadcasting on channel %u (%u Mbps) via %s, this master is %s",
          Cfg.wifiChannel, (unsigned)(Cfg.espnowRate == 1 ? 1 : 6), viaAp ? "AP" : "STA",
          viaAp ? WiFi.softAPmacAddress().c_str()
                : WiFi.macAddress().c_str());
}

/**
 * @brief Bring up the CAN interface, the radio, and the worker tasks.
 *
 * CAN work is pinned to core 1 and radio work to core 0, so a busy bus cannot
 * delay a broadcast and vice versa.
 */
/*
 * Arduino's loop task runs the portal - and so every settings save: the web
 * server, the whole configuration as a JSON document and LittleFS, one on top
 * of the other. 12 KB instead of the core's 8 KB. It is created before
 * setup(), so it comes out of what the learner sizes itself to, not out of
 * the reserve the learner keeps for Wi-Fi and the portal.
 */
SET_LOOP_TASK_STACK_SIZE(12 * 1024);

void setup() {
    s_tasks[5].h = xTaskGetCurrentTaskHandle();     // setup() runs on the loop task
    Serial.setTxBufferSize(2048);
    Serial.begin(115200);
    log_i("CAN Telemetry Master v%s (proto v%d)", FIRMWARE_VERSION,
          TELEMETRY_PROTO_VERSION);

    // Put the CAN TX line into its recessive idle the instant we run, before the
    // driver or anything else can leave it low - on the pin of the last boot.
    s_txPin = (int8_t)canTxPinAtBoot();
    txRecessiveBoot();

    logWakeCause();

    s_busMutex = xSemaphoreCreateMutex();
    s_obdSem   = xSemaphoreCreateBinary();
    s_bcastWake = xSemaphoreCreateBinary();
    s_twaiCtl  = xSemaphoreCreateMutex();
    s_twaiReg  = xSemaphoreCreateMutex();
    s_evSaveMutex = xSemaphoreCreateMutex();

    // Configuration first: TWAI mode, bitrate and the ESP-NOW channel are all
    // decided from it during the bring-up that follows.
    Cfg.begin();
    s_txHoldOnReset = Cfg.txRecessiveHold;
    canPinsFromConfig();             // can_tx / can_rx (GPIO 5 and 4 unless moved)
    rateFromConfig();                // bitrate_kbps, or (0) the one to listen at first
    slntBoot();                      // the CAN Pal silent until the controller is live
    // Woken by the timer to look at the supply (obd_wake 1): with the engine
    // still off, straight back to sleep - before Wi-Fi, the portal or the CAN
    // controller start, the TX pad and SLNT latched as the sleep left them.
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER && Cfg.obdWake == 1 && Cfg.vbatPin >= 0) {
        const float v = vbatReadNow();
        if (!(v >= Cfg.vbatRunV)) {
            log_i("supply %.1f V: the engine is off - sleeping again for %u s", v, (unsigned)VBAT_WAKE_S);
            Serial.flush();
            txRecessiveForSleep();
            esp_sleep_enable_ext0_wakeup((gpio_num_t)s_rxPin, 0);
            esp_sleep_enable_timer_wakeup((uint64_t)VBAT_WAKE_S * 1000000ULL);
            esp_deep_sleep_start();
        }
        log_i("supply %.1f V: the engine runs - starting", v);
    }
    analogReadResolution(12);

    // The evidence log lives beside the config on the filesystem, so it survives
    // a firmware update. Load the history, then stamp this boot with why we reset
    // - a brown-out at cranking reads very differently from a clean power-on.
    evLoad();
    const esp_reset_reason_t rr = esp_reset_reason();
    evLog(EV_BOOT, (uint16_t)rr, MasterConfig::CFG_VERSION);
    log_i("boot: reset reason %d", (int)rr);
    {
        char chain[64];
        vehicleChain(chain, sizeof chain);
        log_i("boot: firmware for %s (%s)", vehicle().name, chain);
    }
    {
        MemStats ms;
        memStats(ms);
        if (ms.psTotal) log_i("boot: PSRAM %u KB (%u free), internal heap %u KB free", (unsigned)(ms.psTotal / 1024),
                              (unsigned)(ms.psFree / 1024), (unsigned)(ms.intFree / 1024));
        else log_i("boot: no PSRAM on this module - internal heap only (%u KB free)", (unsigned)(ms.intFree / 1024));
    }
    fwBootReport();                  // which firmware, and whether the last update was rolled back
    fwCrashRead();                   // the last crash kept in flash: before the bus is up (it reads the flash)

    // Listen-only to begin with while there is a settle wait: it runs from
    // the bus's first frame, and busGuardTask switches to normal after it.
    // Must install on Core 1 so ESP-IDF allocates the TWAI interrupt on Core 1,
    // matching tecWrite()'s s_resetMux critical section and twaiRxTask.
    const bool bootSilent = Cfg.diagMode == DIAG_MODE_SILENT || settleLeft();
#if defined(ESP_PLATFORM)
    if (xPortGetCoreID() != 1) {
        struct TwaiBootArg { bool silent; SemaphoreHandle_t done; } arg = {
            bootSilent, xSemaphoreCreateBinary()
        };
        xTaskCreatePinnedToCore(
            [](void *p) {
                TwaiBootArg *a = static_cast<TwaiBootArg *>(p);
                setupTwai(a->silent);
                xSemaphoreGive(a->done);
                vTaskDelete(nullptr);
            },
            "twai_boot", 4096, &arg, 10, nullptr, 1);
        xSemaphoreTake(arg.done, portMAX_DELAY);
        vSemaphoreDelete(arg.done);
    } else
#endif
    {
        setupTwai(bootSilent);
    }
    // Portal first: it decides the radio mode and channel, and setupEspNow
    // registers its peer against whichever interface that leaves running.
    Portal.begin();
    setupEspNow();
    applyRadioPower();

    // CAN work pinned to core 1; Wi-Fi stack lives on core 0.
    xTaskCreatePinnedToCore(twaiRxTask,      "twai_rx",   6144, nullptr, 10, &s_tasks[0].h, 1);
    xTaskCreatePinnedToCore(obdPollTask,     "obd_poll",  4096, nullptr,  5, &s_tasks[1].h, 1);
    xTaskCreatePinnedToCore(broadcastTask,   "broadcast", 6144, nullptr,  8, &s_tasks[2].h, 0);
    xTaskCreatePinnedToCore(housekeepingTask,"housekeep", 4096, nullptr,  3, &s_tasks[3].h, 0);
    // 4 KB, not 3: its error paths format log lines several calls deep, and a
    // stack overflow is a panic - a restart in the middle of a drive.
    xTaskCreatePinnedToCore(busGuardTask,    "busguard",  4096, nullptr,  9, &s_tasks[4].h, 1);
    ssm2Begin();
    codesBegin();
    compBegin();                             // the queue the computers' answers come by
    // The raw recorder first: a recording on the log partition keeps the
    // drive logs off it (they would format it).
    rawRecBegin();
    driveLogBegin();
    elmBegin();
    obdChipBegin();                  // a car without CAN, through an ELM327-type chip (chip_on)
    phoneLinkBegin();                // the phone in the car takes the recorder's stream (phone_link)
    // Last: the learner sizes its tables to the heap free now, keeping 95 KB
    // for Wi-Fi, the portal and its saves. Anything started after it would
    // take its share out of that reserve - the trouble codes and the drive
    // log did, 13 KB, and saves failed and the master restarted on the car.
    learnerBegin();
}

/**
 * @brief The way back into a portal that was switched off (portal_on false):
 *        the BOOT button held for 3 s switches it on again and restarts.
 *
 * Nothing else reaches the settings then - there is no serial console, and
 * the configuration survives a reflash by design. Acts only while the portal
 * is off, so a master that has it on is not touched.
 */
static void portalRescueCheck() {
    static uint32_t downSince = 0;
    static bool pinReady = false;
    if (Cfg.portalOn) { downSince = 0; return; }
    if (!pinReady) {
        gpio_set_direction((gpio_num_t)BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
        gpio_pullup_en((gpio_num_t)BOOT_BUTTON_GPIO);
        pinReady = true;
    }
    if (gpio_get_level((gpio_num_t)BOOT_BUTTON_GPIO) != 0) { downSince = 0; return; }
    const uint32_t now = millis();
    if (!downSince) { downSince = now | 1; return; }
    if (now - downSince < 3000) return;
    log_w("BOOT held 3 s: the portal is switched back on - restarting");
    Cfg.lock();
    Cfg.portalOn = true;
    Cfg.unlock();
    Cfg.save();
    masterBeforeRestart();
    ESP.restart();
    downSince = 0;                   // (only the simulator comes back here)
}

/**
 * @brief 5 s serial heartbeat, portal service, deferred saves.
 *
 * Worth watching during bring-up: `CAN rx` climbing proves the wiring and
 * bitrate are right, and `SSM`/`OBD` climbing proves the ECU is answering.
 */
/**
 * @brief Each task's least stack left, once a minute: what a stack could be
 *        cut to is read off the car, not guessed.
 *
 * A function of its own, never inlined: loop()'s frame lies under every
 * portal page and every save, and must not grow by this list.
 */
static void __attribute__((noinline)) stackHeartbeat() {
    static uint8_t beat = 11;
    if (++beat < 12) return;
    beat = 0;
    Serial.printf("[stack] least left of size:");
    for (const auto &t : s_tasks)
        if (t.h)
            Serial.printf(" %s %u/%u", t.name, (unsigned)uxTaskGetStackHighWaterMark(t.h), (unsigned)t.size);
    Serial.printf("\n");
}

/**
 * @brief Is this the moment for a save the master asked for itself?
 *
 * The settings are some nine blocks of flash, an erase each: a third of a second
 * in which nothing is heard, the displays' values stand still, and the learner
 * may ask for three in a row. Standing, that goes unnoticed, so on the move it
 * waits for the next stop - AUTOSAVE_MAX_MS at the most, and never where nobody
 * knows the speed. A save from the portal, a restart and a sleep do not wait.
 */
static constexpr uint32_t AUTOSAVE_MAX_MS = 120000;
static bool autoSaveDue() {
    const uint32_t waits = Cfg.saveWaitsMs();
    if (!waits) return false;
    float v; uint32_t age; uint8_t src;
    const bool moving = metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 1.0f;
    return !moving || waits >= AUTOSAVE_MAX_MS;
}

void loop() {
    static uint32_t last = 0;
    if (millis() - last >= 5000) {
        const uint32_t nowMs = millis();
        const float dt = last ? (nowMs - last) / 1000.0f : 0.0f;
        static uint32_t lastFrames = 0, lastMetrics = 0;
        const float fps = dt ? (s_espnowFrames  - lastFrames)  / dt : 0.0f;
        const float mps = dt ? (s_espnowMetrics - lastMetrics) / dt : 0.0f;
        lastFrames = s_espnowFrames; lastMetrics = s_espnowMetrics;
        last = nowMs;
        Ssm2Status ss;
        ssm2GetStatus(ss);
        /*
         * Frames AND metrics per second. The broadcaster only sends channels
         * whose value moved, so the frame rate is a function of how much the
         * car is doing, not of how healthy the link is - metrics/s is the one
         * to watch.
         */
        MemStats ms;
        memStats(ms);
        char psTxt[56] = "";
        if (ms.psTotal)
            snprintf(psTxt, sizeof psTxt, " | PSRAM: %u KB free of %u (lowest %u)", (unsigned)(ms.psFree / 1024),
                     (unsigned)(ms.psTotal / 1024), (unsigned)(ms.psMin / 1024));
        LearnerLoad ll;
        learnerLoad(ll);
        Serial.printf("[stats] CAN rx: %u | OBD resp: %u | SSM2: %u ok/%u err "
                      "(%.0f/s, %u addr) | ESP-NOW: %.0f frame/s, %.0f metric/s "
                      "(%u sent, %u fail) | night: %d | heap: %u (lowest %u, largest block %u)%s"
                      " | learner: %u%% busy, %u dropped, %u rests\n",
                      s_canFramesRx, s_obdResponses, ss.responses, ss.errors,
                      ss.exchPerSec, ss.batch, fps, mps,
                      s_espnowFrames, s_espnowFailed,
                      (int)s_night, ESP.getFreeHeap(), ESP.getMinFreeHeap(), ESP.getMaxAllocHeap(), psTxt,
                      (unsigned)ll.busyPct, (unsigned)ll.dropped, (unsigned)ll.rests);
        static const char *MODES[] = {"AUTO", "SSM2", "OBD-II", "BOTH", "SILENT"};
        char settleTxt[48] = "";
        const uint32_t settle = txSettleLeft();
        if (settle && diagBusAlive())
            snprintf(settleTxt, sizeof(settleTxt), " | bus settling, requests in %u s",
                     (unsigned)((settle + 999) / 1000));
        Serial.printf("[diag ] mode %s%s | SSM2 %s%s | OBD-II %s\n",
                      MODES[Cfg.diagMode > 4 ? 0 : Cfg.diagMode], settleTxt,
                      ss.active ? "active" : (s_ssmAnswers == 2 ? "no answer" : "idle"),
                      ss.initOk ? (String(", ECU ") + ss.ecuId + " (" + ss.supported +
                                   "/" + ss.total + " params)").c_str() : "",
                      s_obdActive ? "active" : (s_obdAnswers == 2 ? "no answer" : "idle"));
        censusPrint();
        {
            // What the controller says the errors are (see errKindAdd).
            ErrKindView ek[2];
            const size_t nk = masterErrorKinds(ek, 2);
            for (size_t i = 0; i < nk; i++) {
                char txt[64];
                errKindText(ek[i].code, txt, sizeof(txt));
                Serial.printf("[errs ] %s, %s: %u errors\n", txt,
                              ek[i].silent ? "listen-only" : "normal mode", (unsigned)ek[i].errors);
            }
            // Where they come from: frames missed per mode, and the radio.
            MasterStats ls;
            masterGetStats(ls);
            Serial.printf("[ctrl ] TEC %u REC %u | errors: %u during our frames, %u otherwise | "
                          "tx failed %u, arbitration lost %u | listen-only pin: TEC %u, "
                          "pinned again %u | least stack left %u B (%s)\n",
                          (unsigned)ls.tec, (unsigned)ls.rec, (unsigned)ls.errWhileTx,
                          (unsigned)ls.errIdle, (unsigned)ls.txFailed, (unsigned)ls.arbLost,
                          (unsigned)ls.lomTecRead, (unsigned)ls.lomRepins,
                          (unsigned)ls.stackMinFree, ls.stackMinTask);
            stackHeartbeat();
            static bool stackWarned = false;
            if (!stackWarned && ls.stackMinTask[0] && ls.stackMinFree < 512) {
                stackWarned = true;
                log_w("stack: %s has had only %u bytes left - an overflow would restart the master",
                      ls.stackMinTask, (unsigned)ls.stackMinFree);
            }
            s_txHoldOnReset = Cfg.txRecessiveHold;
            if (ls.expected[0] || ls.expected[1] || ls.errRadioChecked)
                Serial.printf("[link ] missed %u of %u normal, %u of %u listen-only | "
                              "errors near the radio %u of %u (radio busy %u.%u%%)\n",
                              (unsigned)ls.missed[0], (unsigned)ls.expected[0],
                              (unsigned)ls.missed[1], (unsigned)ls.expected[1],
                              (unsigned)ls.errNearRadio, (unsigned)ls.errRadioChecked,
                              ls.radioHotPermille / 10, ls.radioHotPermille % 10);
        }
    }
    Portal.loop();
    fwUpdateTick(!Cfg.portalOn || Portal.running());
    if (Cfg.radioDbm != s_radioDbmApplied || Cfg.espnowRate != s_espnowRateApplied)
        applyRadioPower();
    // A save or the evidence log written now would hold the CAN interrupt off
    // for a block erase - frames a raw recording would lose. They wait for the
    // recording to end (a sleep or a restart writes them first). A save asked
    // for from the portal is done at once all the same.
    if (!rawRecActive()) {
        if (autoSaveDue()) Cfg.serviceSave();
        evService();
    }
    portalRescueCheck();
    const bool toAir = airApiLoop();             // the node at home, reading (nobody unless allowed)
    if (Portal.running() && WiFi.softAPgetStationNum() > 0) {
        for (int k = 0; k < 3; k++) Portal.loop();
        delay(1);
    } else {
        delay(toAir ? 2 : 20);
    }
}

/** @} */  // end of master group
