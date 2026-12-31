/**
 * @file RawRec.cpp
 * @brief The raw bus recorder and the black box - see RawRec.h for what they
 *        record and how.
 *
 * Producers (the receive task, every task that transmits, the evidence log)
 * encode a record into a ring in internal RAM under a spinlock - a few
 * microseconds, no I/O, never blocking. Records are placed so none crosses a
 * 256-byte page and each 4 KB sector of the stream starts with a sync record,
 * which forgets the index table: any sector can be read on its own. The
 * recorder's task takes whole pages from there - with PSRAM into the black
 * box, a ring of the stream's last minutes; without, straight to the
 * partition - and while a recording runs writes them to the pre-erased
 * partition, one page a call, so the flash never holds the CAN interrupt off
 * for longer than a page program.
 */
#include "RawRec.h"

#include <LittleFS.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>

#include "DriveLog.h"
#include "Learner.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Mem.h"
#include "PhoneLink.h"

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif

static constexpr const char *LABEL    = "logs";
static constexpr char        MAGIC[8] = {'C', 'A', 'N', 'R', 'E', 'C', '1', '\0'};
static constexpr uint16_t    VERSION  = 3;   /**< 3: a sync forgets the indices. 2: E6, E7, DLC 9-15. */
static constexpr uint32_t    PAGE     = RAWREC_PAGE;
static constexpr uint32_t    SECTOR   = RAWREC_SECTOR;
static constexpr uint32_t    DATA_OFF = SECTOR;          /**< The header has sector 0.      */
static constexpr uint32_t    STOP_OFF = 64;              /**< Header byte: 0x00 once stopped. */
static constexpr uint32_t    ERASE_STEP = 64 * 1024;     /**< One block erase at a time.    */
/** The internal RAM between the encoder and the rest: about two seconds of
 *  this car's bus (6 KB/s), where the recorder's task takes a page every
 *  ~40 ms. Internal on purpose (memIntMalloc): written by the receive task in
 *  microseconds, and there while the flash is being written. */
static constexpr uint32_t    RING     = 12 * 1024;
static constexpr uint8_t     MAX_IDX  = 0xE0;            /**< Indices 0..0xDF.              */
static constexpr size_t      SYNC_LEN = 16;
static constexpr size_t      FRAME_MAX = 26;             /**< The longest frame record.     */
static constexpr uint32_t    WRITE_MS = 20;              /**< The task's pace.              */

/* The black box (PSRAM). */
static constexpr uint32_t BB_MIN      = 512 * 1024;      /**< Less PSRAM than this: none.    */
static constexpr uint32_t BB_MAX      = 6 * 1024 * 1024; /**< About 12 minutes of this car.  */
static constexpr uint32_t BB_LEAVE    = 1024 * 1024;     /**< PSRAM left to ESP-IDF and the
                                                              JSON documents (as the learner). */
static constexpr uint32_t BB_POST_MS  = 60000;           /**< An event: the minute after it. */
static constexpr uint32_t BB_STILL_MS = 5000;            /**< Standing this long: a save runs. */
static constexpr uint32_t BB_MARGIN   = 4 * SECTOR;      /**< Kept clear of the oldest sector
                                                              being overwritten (downloads,
                                                              a recording's start).          */
static constexpr int      FLASH_STEP  = 8;               /**< Pages to the partition a step
                                                              while a black box feeds it.    */
static constexpr const char *BB_DIR   = "/bb";
static constexpr const char *BB_PATH  = "/bb/blackbox.rec";
static constexpr const char *BB_TMP   = "/bb/blackbox.tmp";

enum : uint8_t { T_FULL = 0xE0, T_SYNC, T_SESSION, T_LOST, T_EVENT, T_STOP, T_ERRORS, T_DEAF, T_PAD = 0xFF };
enum : uint8_t { LOST_BUFFER = 1, LOST_CONTROLLER = 2 };
enum : uint8_t { H_NONE = 0, H_WINDOW, H_HELD, H_SAVING };

/** An ID's last frame as recorded: what its next one is coded against. */
struct Ref { uint32_t id; uint8_t ext, tx, dlc; Payload d; };   ///< tx: an index of the master's own frames

static const esp_partition_t *s_part = nullptr;
static volatile RawRecState s_state = RR_NONE;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;   /**< The encoder and the rings. */
static SemaphoreHandle_t s_wmx = nullptr;                    /**< The flash, and moving pages. */
static uint8_t *s_ring = nullptr;
static Ref     *s_ids  = nullptr;
static uint8_t  s_nIds = 0;
/*
 * Positions in the stream (bytes since it began, as laid out in pages).
 * s_pos: the next byte the encoder places; s_mpos: the first still in the
 * internal ring (pages before it went on to the black box, or without one to
 * the partition). A recording writes the stream from s_fpos on, up to s_fend,
 * at partition data offset (position + s_fdelta).
 */
static uint64_t s_pos  = 0;
static uint32_t s_ringAt = 0;  /**< s_pos in the ring: s_pos % RING, kept beside it. */
static uint64_t s_mpos = 0;
static uint64_t s_fpos = 0;
static uint64_t s_fend = 0;    /**< 0: no recording to write; UINT64_MAX while one runs. */
static int64_t  s_fdelta = 0;
static uint32_t s_cap  = 0;    /**< Data offsets the partition has.                  */
static uint64_t s_lastUs = 0;  /**< The previous record's time, as a reader adds it up. */
static uint16_t s_session = 0;
static uint32_t s_frames = 0, s_txFrames = 0, s_lost = 0, s_sinceSync = 0;
static uint32_t s_lostBuf = 0, s_lostCtrl = 0;   /**< Lost, not yet in the recording. */
/** Moments the master was deaf to the bus since the last record (masterBusBlind():
 *  a flash write, reset mode, a reinstall), and when the first was. Their own
 *  lock: masterBusBlind() is called from anywhere, and takes nothing else. */
static portMUX_TYPE s_deafMux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_deafN = 0;
static uint64_t s_deafUs = 0;
static volatile bool    s_armReq = false;
static bool             s_armHistory = false;
static volatile uint8_t s_erasePct = 0;
static char     s_note[64] = "";
static uint32_t s_armMs = 0;
static uint32_t s_rateMs = 0, s_rate = 0;
static uint64_t s_ratePos = 0;
/** The recording filled the partition and carries on in the black box: from
 *  s_fpos on, up to where it was stopped (s_stopPos). */
static bool     s_overflow = false;
static uint64_t s_stopPos  = UINT64_MAX;
static uint32_t s_dlFlash = 0;             /**< rawRecSize(): bytes on the partition...  */
static uint64_t s_dlTailLo = 0, s_dlTailHi = 0;   /**< ...then these from the black box.  */

/* The black box. */
static uint8_t *s_bb = nullptr;            /**< PSRAM, s_bbSize bytes (whole sectors).   */
static uint32_t s_bbSize = 0;
static uint64_t s_bbBase = 0;              /**< Where it began this boot (a session record). */
static volatile bool    s_bbFrozen = false;   /**< Held: the encoder places nothing.     */
static volatile uint8_t s_hold = H_NONE;
static uint64_t s_holdLo = 0, s_holdHi = 0;   /**< What a held black box holds.          */
static uint64_t s_holdHiUs = 0;
static uint32_t s_holdUntil = 0, s_holdMs = 0;
static uint8_t  s_holdWhy = 0;
static uint8_t  s_autoDone = 0;            /**< Automatic reasons used this drive.       */
static uint64_t s_savePos = 0;             /**< Saving: the next position to the file.   */
static File     s_saveFile;
static uint32_t s_stillSince = 0;
static bool     s_bbTidied = false;        /**< A save cut short by a power loss kept.   */
static bool     s_bbPlace = false;         /**< Saved, waiting to take the old one's place. */
static uint32_t s_bbPlaceMs = 0;           /**< When that was last tried.                */
static char     s_bbNote[80] = "";
static uint64_t s_dlLo = 0, s_dlHi = 0;    /**< rawRecBbSize(): the download's stream.   */
static bool     s_dlHeld = false;

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static size_t uleb(uint8_t *p, uint64_t v) {
    size_t n = 0;
    do {
        const uint8_t b = v & 0x7F;
        v >>= 7;
        p[n++] = (uint8_t)(b | (v ? 0x80 : 0));
    } while (v);
    return n;
}
static uint64_t nowUs() { return (uint64_t)esp_timer_get_time(); }
/** Tens of microseconds from @p a to @p b, 0 if it is earlier. In 32 bits where
 *  they fit (71 minutes): the chip divides 64 bits in software, and every frame
 *  recorded asked for two such divisions, and the ring for two more. */
static inline uint64_t tensSince(uint64_t a, uint64_t b) {
    if (b <= a) return 0;
    const uint64_t d = b - a;
    return d <= 0xFFFFFFFFu ? (uint32_t)d / 10u : d / 10u;
}

/** The encoder places records: a recording runs, or a black box rolls. */
static inline bool encoding() {
    return s_ring && (s_state == RR_RECORDING || (s_bb && !s_bbFrozen));
}

/* ─────────────────────────── the encoder (under s_mux) ─────────────────── */

static uint8_t s_idHash[256] = {};   /**< Open-addressed 1-based index into s_ids; 0 = empty. */

static inline uint8_t idHashSlot(uint32_t id, bool ext, bool tx) {
    return (uint8_t)(((id ^ (ext ? 0x9E37u : 0u) ^ (tx ? 0x517Cu : 0u)) * 0x9E3779B1u) >> 24);
}

static inline void resetIdsLocked() {
    s_nIds = 0;
    memset(s_idHash, 0, sizeof(s_idHash));
}

/** The stream goes on (or starts again) at @p pos, with nothing in the ring. */
static void streamFrom(uint64_t pos) {
    s_pos = s_mpos = s_fpos = pos;
    s_ringAt = (uint32_t)(pos % RING);
}
static uint32_t ringFree() { return RING - (uint32_t)(s_pos - s_mpos); }
static inline void ringStep(uint32_t n) {
    s_pos += n;
    s_ringAt += n;
    if (s_ringAt >= RING) s_ringAt -= RING;
}
static void ringPut(const uint8_t *p, size_t n) {
    if (!n) return;
    const uint32_t at = s_ringAt;
    const size_t k1 = n < RING - at ? n : RING - at;
    memcpy(s_ring + at, p, k1);
    if (k1 < n) memcpy(s_ring, p + k1, n - k1);
    ringStep((uint32_t)n);
}
static void ringPad(uint32_t n) {
    if (!n) return;
    const uint32_t at = s_ringAt;
    const uint32_t k1 = n < RING - at ? n : RING - at;
    memset(s_ring + at, T_PAD, k1);
    if (k1 < n) memset(s_ring, T_PAD, n - k1);
    ringStep(n);
}
static void ringTakePage(uint64_t from, uint8_t dst[PAGE]) {
    const uint32_t at = (uint32_t)(from % RING);
    const uint32_t k1 = PAGE < RING - at ? PAGE : RING - at;
    memcpy(dst, s_ring + at, k1);
    if (k1 < PAGE) memcpy(dst + k1, s_ring, PAGE - k1);
}
/** The page in hand padded out, so what is in it can go on now. */
static void padLocked() {
    const uint32_t in = (uint32_t)(s_pos % PAGE);
    if (s_ring && in && ringFree() >= PAGE - in) ringPad(PAGE - in);
}

/** Without a black box, out of room on the partition: the page in hand is
 *  padded for the writer, and nothing more is placed. */
static void fullLocked() {
    if (s_state != RR_RECORDING) return;
    padLocked();
    s_state = RR_FULL;
    strlcpy(s_note, "the recording filled the partition", sizeof s_note);
}

/** The partition has no room for @p need more bytes (without a black box the
 *  encoder stops there; with one, the recording goes on in it). */
static bool overCapLocked(uint32_t need) {
    return !s_bb && s_state == RR_RECORDING && (int64_t)(s_pos + need) + s_fdelta > (int64_t)s_cap;
}

/** A sync record at a sector's start, which forgets the indices. */
static void syncLocked(uint64_t tUs) {
    uint8_t sb[SYNC_LEN];
    sb[0] = T_SYNC;
    put64(sb + 1, tUs);
    put32(sb + 9, s_sinceSync);
    put16(sb + 13, s_session);
    sb[15] = masterListenOnly() ? 1 : 0;
    ringPut(sb, SYNC_LEN);
    s_lastUs = tUs;
    resetIdsLocked();
}

/**
 * @brief Place one record: on the next page if it does not fit in this one,
 *        behind a sync record if that page starts a sector.
 * @param tag   The record's first byte.
 * @param tUs   When it happened.
 * @param timed The record carries dt (all but sync and session records).
 * @return false when it was not placed: no room in the ring, or the partition
 *         full (the recording then ends).
 */
static bool placeLocked(uint8_t tag, uint64_t tUs, const uint8_t *body, size_t blen, bool timed) {
    if (!encoding()) return false;
    uint8_t head[12];
    head[0] = tag;
    uint64_t base = s_lastUs;
    uint64_t dt = timed ? tensSince(base, tUs) : 0;
    size_t hn = timed ? 1 + uleb(head + 1, dt) : 1;
    uint32_t pad = 0;
    const uint32_t in = (uint32_t)(s_pos % PAGE);
    if (in && in + hn + blen > PAGE) pad = PAGE - in;
    const uint64_t at = s_pos + pad;
    const bool sync = at % SECTOR == 0 && tag != T_SYNC && tag != T_SESSION;
    if (sync && timed) { base = tUs; dt = 0; hn = 1 + uleb(head + 1, 0); }   // the sync says when
    const uint32_t need = pad + (sync ? SYNC_LEN : 0) + (uint32_t)(hn + blen);
    if (overCapLocked(need)) { fullLocked(); return false; }
    if (need > ringFree()) return false;
    ringPad(pad);
    if (sync) syncLocked(tUs);
    ringPut(head, hn);
    ringPut(body, blen);
    if (timed) s_lastUs = base + dt * 10;
    return true;
}

/**
 * A frame record is coded against the index table, which a sync forgets: if
 * one of up to FRAME_MAX bytes would start a sector, the sync goes first, so
 * the frame is coded after it. (Placed a few bytes early at most - the rest
 * of a page may always be padding.) @return false: no room.
 */
static bool syncAheadLocked(uint64_t tUs) {
    const uint32_t in = (uint32_t)(s_pos % PAGE);
    uint32_t pad = 0;
    if (in && in + 11 + FRAME_MAX > PAGE) pad = PAGE - in;
    if ((s_pos + pad) % SECTOR) return true;
    if (overCapLocked(pad + SYNC_LEN + FRAME_MAX)) { fullLocked(); return false; }
    if (pad + SYNC_LEN > ringFree()) return false;
    ringPad(pad);
    syncLocked(tUs);
    return true;
}

/** Frames lost and not yet said so: said before the next record. */
static bool lostLocked(uint64_t tUs) {
    for (uint8_t why = LOST_BUFFER; why <= LOST_CONTROLLER; why++) {
        uint32_t &n = why == LOST_BUFFER ? s_lostBuf : s_lostCtrl;
        while (n) {
            const uint16_t part = n > 0xFFFF ? 0xFFFF : (uint16_t)n;
            uint8_t b[3];
            put16(b, part);
            b[2] = why;
            if (!placeLocked(T_LOST, tUs, b, 3, true)) return false;
            n -= part;
        }
    }
    return true;
}

/** The deaf moments since the last record, as one record at the first one. */
static void deafLocked() {
    if (!s_deafN) return;                       // none, for nearly every frame: no lock to see it
    uint32_t n;
    uint64_t at;
    portENTER_CRITICAL(&s_deafMux);
    n = s_deafN;
    at = s_deafUs;
    s_deafN = 0;
    portEXIT_CRITICAL(&s_deafMux);
    if (!n) return;
    if (at < s_lastUs) at = s_lastUs;           // never before the record ahead of it
    uint8_t b[2];
    put16(b, n > 0xFFFF ? 0xFFFF : (uint16_t)n);
    placeLocked(T_DEAF, at, b, 2, true);
}

static int findLocked(uint32_t id, bool ext, bool tx) {
    uint8_t h = idHashSlot(id, ext, tx);
    for (size_t p = 0; p < sizeof(s_idHash); p++, h++) {
        const uint8_t e = s_idHash[h];
        if (!e) return -1;
        const Ref &r = s_ids[e - 1];
        if (r.id == id && r.ext == (uint8_t)ext && r.tx == (uint8_t)tx) return (int)(e - 1);
    }
    return -1;
}

static void insertIdHashLocked(uint8_t idx) {
    const Ref &r = s_ids[idx];
    uint8_t h = idHashSlot(r.id, r.ext != 0, r.tx != 0);
    for (size_t p = 0; p < sizeof(s_idHash); p++, h++) {
        if (!s_idHash[h]) {
            s_idHash[h] = (uint8_t)(idx + 1);
            return;
        }
    }
}

/** One frame, the bus's or ours. */
static void frameLocked(const twai_message_t &m, const Payload &data, uint64_t tUs, bool ours) {
    if (!encoding()) return;
    bool room = lostLocked(tUs);
    if (room) {
        deafLocked();
        room = syncAheadLocked(tUs);
    }
    if (!room) {
        if (encoding()) { s_lostBuf++; s_lost++; }
        return;
    }
    // The DLC as it was on the wire: 9-15 is legal there and carries 8 bytes.
    const uint8_t dlc = m.data_length_code > 15 ? 15 : m.data_length_code;
    const uint8_t nb  = dlc > 8 ? 8 : dlc;
    const bool remote = m.rtr;
    int idx = remote ? -1 : findLocked(m.identifier, m.extd, ours);
    uint8_t b[20];
    bool ok;
    if (idx >= 0 && s_ids[idx].dlc == dlc) {
        // As the bytes that changed since its last frame.
        Ref &r = s_ids[idx];
        uint8_t mask = 0;
        size_t n = 1;
        uint32_t diff = data.lo ^ r.d.lo, word = data.lo;
        for (uint8_t bit = 1; diff; bit <<= 1, diff >>= 8, word >>= 8)
            if (diff & 0xFF) { mask |= bit; b[n++] = (uint8_t)word; }
        diff = data.hi ^ r.d.hi;
        word = data.hi;
        for (uint8_t bit = 16; diff; bit <<= 1, diff >>= 8, word >>= 8)
            if (diff & 0xFF) { mask |= bit; b[n++] = (uint8_t)word; }
        b[0] = mask;
        ok = placeLocked((uint8_t)idx, tUs, b, n, true);
        if (ok) r.d = data;
    } else {
        // In full: a new ID or length (it becomes the reference), a remote
        // frame, or an ID past the table. The master's own frames get indices
        // of their own: their delta records are its frames too.
        const bool define = !remote && (idx >= 0 || s_nIds < MAX_IDX);
        if (define && idx < 0) idx = s_nIds;
        size_t n = 0;
        b[n++] = (uint8_t)((m.extd ? 1 : 0) | (m.rtr ? 2 : 0) | (ours ? 4 : 0) | (define ? 8 : 0));
        if (define) b[n++] = (uint8_t)idx;
        if (m.extd) { put32(b + n, m.identifier); n += 4; }
        else        { put16(b + n, (uint16_t)m.identifier); n += 2; }
        b[n++] = dlc;
        if (!remote) { memcpy(b + n, m.data, nb); n += nb; }
        ok = placeLocked(T_FULL, tUs, b, n, true);
        if (ok && define) {
            const bool isNew = (idx == s_nIds);
            Ref &r = s_ids[idx];
            r.id = m.identifier; r.ext = m.extd; r.tx = ours; r.dlc = dlc;
            r.d = data;
            if (isNew) {
                s_nIds++;
                insertIdHashLocked((uint8_t)idx);
            }
        }
    }
    if (ok) {
        s_frames++;
        s_sinceSync++;
        if (ours) s_txFrames++;
    } else if (encoding()) {
        s_lostBuf++;
        s_lost++;
    }
}

/** A session begins: arming, a boot or a wake, a black box rolling again.
 *  Every index is forgotten. */
static void sessionLocked(uint64_t tUs) {
    resetIdsLocked();
    s_session++;
    uint8_t b[11];
    put64(b, tUs);
    put16(b + 8, s_session);
    b[10] = (uint8_t)esp_reset_reason();
    if (placeLocked(T_SESSION, tUs, b, sizeof b, false)) s_lastUs = tUs;
}

/* ─────────────────────────────── the black box ─────────────────────────── */

/** The oldest place a reader can start in the black box: where it began, or
 *  a sync - clear of the page the mover may be overwriting. */
static uint64_t bbLoLocked() {
    const uint64_t keep = s_mpos + PAGE > s_bbSize ? s_mpos + PAGE - s_bbSize : 0;
    if (keep <= s_bbBase) return s_bbBase;
    return (keep + SECTOR - 1) / SECTOR * SECTOR;
}

/** Copy @p n stream bytes from position @p pos out of the black box. */
static void bbCopy(uint64_t pos, uint8_t *dst, size_t n) {
    while (n) {
        const uint32_t at = (uint32_t)(pos % s_bbSize);
        const size_t k = n < s_bbSize - at ? n : s_bbSize - at;
        memcpy(dst, s_bb + at, k);
        dst += k; pos += k; n -= k;
    }
}

/** The time of the sync or session record at @p pos; false if it is neither.
 *  (The boot's session record can say 0: the clock starts at the boot.) */
static bool bbTimeAt(uint64_t pos, uint64_t &t) {
    uint8_t b[9];
    bbCopy(pos, b, sizeof b);
    if (b[0] != T_SYNC && b[0] != T_SESSION) return false;
    t = 0;
    for (int i = 8; i >= 1; i--) t = t << 8 | b[i];
    return true;
}

/** A recording still has pages to take from the black box. */
static bool flashWantsLocked() { return s_fpos < s_fend; }

/**
 * @brief Pages out of the internal ring into the black box, @p max at most.
 *        Stops (the ring then fills and frames are lost - said in the stream)
 *        only before overwriting a page a recording has not written yet, or a
 *        held one.
 */
static void movePages(int max) {
    for (int n = 0; n < max; n++) {
        uint8_t page[PAGE];
        portENTER_CRITICAL(&s_mux);
        bool go = s_bb && s_ring && s_pos - s_mpos >= PAGE;
        const uint64_t at = s_mpos;
        if (go && flashWantsLocked() && at + PAGE > s_fpos + s_bbSize) go = false;
        if (go && s_hold != H_NONE && at + PAGE > s_holdLo + s_bbSize) {
            if (s_hold == H_WINDOW) s_holdLo = (s_holdLo / SECTOR + 1) * SECTOR;   // keeps the ring's length, ending at its close
            else go = false;                                                     // held: until it is saved
        }
        if (go) ringTakePage(at, page);
        portEXIT_CRITICAL(&s_mux);
        if (!go) return;
        memcpy(s_bb + at % s_bbSize, page, PAGE);
        portENTER_CRITICAL(&s_mux);
        s_mpos = at + PAGE;
        portEXIT_CRITICAL(&s_mux);
    }
}

/** An event's minute after it is over (or @p now): what it holds stops rolling. */
static void holdFreeze(bool now) {
    if (s_hold != H_WINDOW || (!now && (int32_t)(millis() - s_holdUntil) < 0)) return;
    portENTER_CRITICAL(&s_mux);
    s_bbFrozen = true;               // nothing more is placed: what is in hand goes in whole
    padLocked();
    portEXIT_CRITICAL(&s_mux);
    movePages(1 << 30);
    portENTER_CRITICAL(&s_mux);
    s_holdHi = s_mpos;
    s_holdHiUs = nowUs();
    s_hold = H_HELD;
    portEXIT_CRITICAL(&s_mux);
    log_i("rawrec: black box held - %u KB, saved when the car next stands still or sleeps",
          (unsigned)((s_holdHi - s_holdLo) / 1024));
}

/** Rolling again: a session record marks where the stream went on. */
static void bbRollAgain() {
    portENTER_CRITICAL(&s_mux);
    s_hold = H_NONE;
    s_bbFrozen = false;
    sessionLocked(nowUs());
    portEXIT_CRITICAL(&s_mux);
}

/** The header of a recording, its stop byte still open: @p size is the space
 *  its records had. */
static void headerBytes(uint8_t (&h)[STOP_OFF + 1], uint32_t size) {
    memset(h, 0xFF, sizeof h);
    memcpy(h, MAGIC, 8);
    put16(h + 8, VERSION);
    put16(h + 10, PAGE);
    put32(h + 12, DATA_OFF);
    put32(h + 16, size);
    put32(h + 20, masterBitrateKbps());
    put32(h + 24, millis());
    memset(h + 28, 0, 32);
    strlcpy((char *)h + 28, FIRMWARE_VERSION, 32);
}

/** Give up a save: the file goes, the black box rolls again. */
static void saveAbort(const char *why) {
    if (s_saveFile) s_saveFile.close();
    driveLogAuxOwe(0);
    driveLogAuxRemove(BB_TMP);
    snprintf(s_bbNote, sizeof s_bbNote, "not saved: %s", why);
    log_w("rawrec: black box %s", s_bbNote);
    bbRollAgain();
}

/**
 * blackbox.tmp into blackbox.rec's place. Neither moves while the portal
 * downloads the old one - esp_littlefs will not unlink an open file, nor
 * rename onto or from one - so a save that finished meanwhile stayed
 * blackbox.tmp, and the next boot threw it away as a leftover
 * (`blackbox_saved_while_downloading`): false then, and it is tried again.
 */
static bool bbPlace() {
    s_bbPlaceMs = millis();
    if (!driveLogAuxSize(BB_TMP)) { s_bbPlace = false; return true; }   // nothing to place
    // LittleFS renames over a file; the removal first is for a layer that will not.
    if (driveLogAuxRename(BB_TMP, BB_PATH) ||
        (driveLogAuxRemove(BB_PATH) && driveLogAuxRename(BB_TMP, BB_PATH))) {
        s_bbPlace = false;
        return true;
    }
    return false;
}

/** A saved file whole: its header's size is its own (written at the save's
 *  start; a power cut leaves a shorter file). */
static bool bbFileComplete(const char *path, size_t size) {
    File f = driveLogAuxOpen(path);
    uint8_t h[20];
    const bool got = f && f.read(h, sizeof h) == sizeof h;
    if (f) f.close();
    return got && !memcmp(h, MAGIC, 8) && get32(h + 16) == size;
}

/**
 * @brief Write the held black box to /bb/blackbox.rec, a sector at a time
 *        (or all of it with @p all). The partition's erases hold the CAN
 *        interrupt off - which is why this waits for the car to stand still
 *        or the bus to have gone quiet. Under s_wmx.
 */
static void saveStep(bool all) {
    if (s_hold == H_HELD) {
        if (!driveLogAuxReady()) {
            snprintf(s_bbNote, sizeof s_bbNote, "held in PSRAM - the logs partition %s",
                     rawRecOwnsPartition() ? "holds a raw recording" : "is not there");
            return;
        }
        // An earlier one still waiting for its place gives way to this one, which
        // replaces both; the old one goes now if no download has it open (else
        // this one takes its place at the end, when it can).
        if (s_bbPlace && !bbPlace()) { driveLogAuxRemove(BB_TMP); s_bbPlace = false; }
        driveLogAuxRemove(BB_PATH);
        driveLogAuxRemove(BB_TMP);
        const uint32_t bytes = DATA_OFF + (uint32_t)(s_holdHi - s_holdLo);
        s_saveFile = driveLogAuxCreate(BB_TMP, bytes);
        if (!s_saveFile) { saveAbort("no room on the logs partition"); return; }
        uint8_t h[STOP_OFF + 1];
        headerBytes(h, bytes);               // the space it had: the file, as a partition
        h[STOP_OFF] = 0x00;                  // complete
        bool ok;
        {
            const FlashWrite writing;
            ok = s_saveFile.write(h, sizeof h) == sizeof h;
            uint8_t ff[64];
            memset(ff, 0xFF, sizeof ff);
            for (uint32_t at = sizeof h; ok && at < DATA_OFF; at += sizeof ff) {
                const size_t k = DATA_OFF - at < sizeof ff ? DATA_OFF - at : sizeof ff;
                ok = s_saveFile.write(ff, k) == k;
            }
        }
        if (!ok) { saveAbort("a write failed"); return; }
        s_savePos = s_holdLo;
        driveLogAuxOwe((size_t)(s_holdHi - s_savePos));   // the drive log leaves it free
        s_hold = H_SAVING;
        log_i("rawrec: saving the black box (%u KB)", (unsigned)(bytes / 1024));
        if (!all) return;
    }
    while (s_hold == H_SAVING) {
        const uint64_t left = s_holdHi - s_savePos;
        if (!left) {
            s_saveFile.close();
            driveLogAuxOwe(0);
            s_bbPlace = true;
            const bool placed = bbPlace();
            static const char *const WHY[] = {"kept from the portal", "the check-engine light came on",
                                              "a new trouble code", "", "a bus-off"};
            snprintf(s_bbNote, sizeof s_bbNote, "saved %u KB at %lu s: %s%s",
                     (unsigned)((DATA_OFF + s_holdHi - s_holdLo) / 1024),
                     (unsigned long)(millis() / 1000), s_holdWhy < 5 ? WHY[s_holdWhy] : "",
                     placed ? "" : " (in the old one's place once its download ends)");
            log_i("rawrec: black box %s", s_bbNote);
            bbRollAgain();
            return;
        }
        const size_t k = left < SECTOR ? (size_t)left : SECTOR;
        // Straight from PSRAM (held: nothing overwrites it), split where the ring wraps.
        const uint32_t at = (uint32_t)(s_savePos % s_bbSize);
        const size_t k1 = k < s_bbSize - at ? k : s_bbSize - at;
        bool ok;
        {
            const FlashWrite writing;        // it may erase: the CAN interrupt held off
            ok = s_saveFile.write(s_bb + at, k1) == k1;
            if (ok && k1 < k) ok = s_saveFile.write(s_bb, k - k1) == k - k1;
        }
        if (!ok) { saveAbort("a write failed (the logs partition full?)"); return; }
        s_savePos += k;
        driveLogAuxOwe((size_t)(s_holdHi - s_savePos));
        if (!all) return;
        vTaskDelay(1);
    }
}

/** Standing still for BB_STILL_MS (by the road speed): a save may run. */
static bool standing() {
    float v; uint32_t age; uint8_t src;
    const bool still = metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v <= 2.0f;
    if (!still) { s_stillSince = 0; return false; }
    const uint32_t now = millis();
    if (!s_stillSince) s_stillSince = now ? now : 1;
    return now - s_stillSince >= BB_STILL_MS;
}

/* ─────────────────────────── the flash side ────────────────────────────── */

/**
 * @brief Write @p max pages of the recording at most: from the black box, or
 *        without one from the ring. One page a flash call. Under s_wmx.
 * @return false when a write failed (the recording stops).
 */
static bool writePages(int max) {
    for (int n = 0; n < max; n++) {
        uint8_t page[PAGE];
        bool ready = false, full = false;
        portENTER_CRITICAL(&s_mux);
        const uint64_t from = s_fpos;
        if (from < s_fend) {
            if ((int64_t)from + s_fdelta + PAGE > (int64_t)s_cap) {
                full = true;
            } else if (s_bb) {
                if (from + PAGE <= s_mpos) { bbCopy(from, page, PAGE); ready = true; }
            } else if (s_ring && s_pos - from >= PAGE) {
                ringTakePage(from, page);
                ready = true;
            }
        }
        if (full) {
            s_fend = from;
            if (s_state == RR_RECORDING) {
                s_state = RR_FULL;
                s_overflow = s_bb != nullptr;
            }
        }
        portEXIT_CRITICAL(&s_mux);
        if (full) {
            if (s_overflow)
                strlcpy(s_note, "the partition is full - the recording goes on in the black box", sizeof s_note);
            else
                strlcpy(s_note, "the recording filled the partition", sizeof s_note);
            log_i("rawrec: %s", s_note);
            return true;
        }
        if (!ready) return true;
        if (esp_partition_write(s_part, DATA_OFF + (uint32_t)((int64_t)from + s_fdelta), page, PAGE) != ESP_OK) {
            portENTER_CRITICAL(&s_mux);
            if (s_state == RR_RECORDING || s_state == RR_FULL) s_state = RR_STOPPED;
            s_fend = from;
            portEXIT_CRITICAL(&s_mux);
            strlcpy(s_note, "stopped: a flash write failed", sizeof s_note);
            log_e("rawrec: %s at %u", s_note, (unsigned)((int64_t)from + s_fdelta));
            return false;
        }
        portENTER_CRITICAL(&s_mux);
        s_fpos = from + PAGE;
        if (!s_bb) s_mpos = s_fpos;          // without a black box the ring is the recording's
        portEXIT_CRITICAL(&s_mux);
    }
    return true;
}

static void freeBuffers() {
    portENTER_CRITICAL(&s_mux);
    uint8_t *r = s_ring;
    Ref *ids = s_ids;
    s_ring = nullptr;
    s_ids = nullptr;
    portEXIT_CRITICAL(&s_mux);
    memFree(r);
    memFree(ids);
}

static bool allocBuffers() {
    if (s_ring) return true;
    uint8_t *r = (uint8_t *)memIntMalloc(RING);
    Ref *ids = (Ref *)memIntMalloc(sizeof(Ref) * MAX_IDX);
    if (!r || !ids) { memFree(r); memFree(ids); return false; }
    portENTER_CRITICAL(&s_mux);
    s_ring = r;
    s_ids = ids;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

/** Erase the partition, write the header and start recording. The task's. */
static void doArm() {
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (s_hold == H_SAVING) saveAbort("a recording was armed");   // the erase takes its file anyway
    xSemaphoreGive(s_wmx);
    const uint32_t size = s_part->size;
    for (uint32_t off = 0; off < size; off += ERASE_STEP) {
        masterBusStall();                    // an erase holds the CAN interrupt off
        const uint32_t n = size - off < ERASE_STEP ? size - off : ERASE_STEP;
        if (esp_partition_erase_range(s_part, off, n) != ESP_OK) {
            strlcpy(s_note, "the erase failed - try again", sizeof s_note);
            log_e("rawrec: erase failed at %u", (unsigned)off);
            s_state = RR_STOPPED;
            s_armReq = false;
            return;
        }
        s_erasePct = (uint8_t)((uint64_t)(off + n) * 100 / size);
        if (s_bb) {                          // the black box keeps up meanwhile
            xSemaphoreTake(s_wmx, portMAX_DELAY);
            movePages(1 << 30);
            xSemaphoreGive(s_wmx);
        }
        vTaskDelay(1);                       // the receive task drains what came meanwhile
    }
    uint8_t h[STOP_OFF + 1];
    headerBytes(h, size);
    if (esp_partition_write(s_part, 0, h, STOP_OFF) != ESP_OK) {     // the stop byte stays erased
        strlcpy(s_note, "the header would not write - try again", sizeof s_note);
        s_state = RR_STOPPED;
        s_armReq = false;
        return;
    }
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (s_bb) movePages(1 << 30);
    portENTER_CRITICAL(&s_mux);
    s_cap = (size - DATA_OFF) / PAGE * PAGE;
    s_lostBuf = s_lostCtrl = 0;
    s_note[0] = '\0';
    s_overflow = false;
    s_stopPos = UINT64_MAX;
    if (s_bb) {
        // A held black box goes into the recording with the rest.
        s_hold = H_NONE;
        s_bbFrozen = false;
        /*
         * The recording starts at a sync, so the stream's sectors are the
         * partition's (each starts with a sync, as a reader checks): with the
         * history, the black box's oldest one clear of the mover; without, the
         * one starting the sector in hand - up to 4 KB, half a second, from
         * before the arming. (Where this boot began mid-sector - it went on
         * with a recording - a session record starts it, off the sectors.)
         */
        uint64_t start = UINT64_MAX;
        if (s_armHistory) {
            uint64_t lo = bbLoLocked();
            lo = lo == s_bbBase ? (lo + SECTOR - 1) / SECTOR * SECTOR
                                : (lo + BB_MARGIN + SECTOR - 1) / SECTOR * SECTOR;
            if (lo <= s_pos) start = lo;
        }
        if (start == UINT64_MAX) {
            const uint64_t sec = s_pos / SECTOR * SECTOR;
            start = sec >= s_bbBase ? sec : s_bbBase;
        }
        s_fpos = start;
        s_fdelta = -(int64_t)start;
    } else {
        streamFrom(0);
        s_fdelta = 0;
        s_session = 0;
    }
    s_fend = UINT64_MAX;
    s_state = RR_RECORDING;
    sessionLocked(nowUs());
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_wmx);
    s_armMs = millis();
    s_armReq = false;
    log_i("rawrec: armed - %u KB for the recording%s", (unsigned)(s_cap / 1024),
          s_bb && s_armHistory ? ", the black box's minutes first" : "");
}

static void recTask(void *) {
    masterWatchStack("rawrec", s_bb ? 6144 : 4096);
    for (;;) {
        if (s_armReq) doArm();
        xSemaphoreTake(s_wmx, portMAX_DELAY);
        if (s_bb && !s_bbTidied && driveLogAuxReady()) {
            /*
             * blackbox.tmp is always newer than blackbox.rec: a save a power
             * cut ended (what got there is kept, where there is no other), or
             * a finished one that could not take the old one's place yet - the
             * old one was being downloaded (`blackbox_tidy_at_boot`; it used to
             * be thrown away). Cut short beside a whole older one, it goes.
             */
            s_bbTidied = true;
            const size_t t = driveLogAuxSize(BB_TMP);
            if (t > DATA_OFF && (bbFileComplete(BB_TMP, t) || !driveLogAuxSize(BB_PATH))) bbPlace();
            else driveLogAuxRemove(BB_TMP);
        }
        // A save that finished while the old one was being downloaded: its
        // place, once a second, until the download lets go.
        if (s_bbPlace && s_hold != H_SAVING && millis() - s_bbPlaceMs >= 1000) bbPlace();
        const RawRecState st = s_state;
        if (s_bb) {
            // A phone that takes the stream (PhoneLink.h) has the event itself, and
            // more after it: the black box stops for it once the phone is done.
            if (!phoneLinkRecording()) holdFreeze(false);
            movePages(64);
            if ((s_hold == H_HELD || s_hold == H_SAVING) && standing()) saveStep(false);
            else if (s_hold != H_HELD && s_hold != H_SAVING) s_stillSince = 0;
        } else if (st != RR_RECORDING && s_ring) {
            portENTER_CRITICAL(&s_mux);
            padLocked();                     // finished: the page in hand goes too
            portEXIT_CRITICAL(&s_mux);
        }
        if (s_ring) writePages(s_bb ? FLASH_STEP : 1 << 30);
        // Finished and written out, without a black box: the buffers go back to the heap.
        if (!s_bb && s_ring && st != RR_RECORDING && st != RR_ERASING && !s_armReq && s_pos == s_fpos) freeBuffers();
        xSemaphoreGive(s_wmx);
        vTaskDelay(pdMS_TO_TICKS(WRITE_MS));
    }
}

/** First page that starts with 0xFF (written pages always start with a record). */
static uint32_t findEnd() {
    uint32_t lo = 0, hi = s_cap / PAGE;      // pages [0, lo) written, [hi, ..) not
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        uint8_t b = 0xFF;
        esp_partition_read(s_part, DATA_OFF + mid * PAGE, &b, 1);
        if (b != T_PAD) lo = mid + 1; else hi = mid;
    }
    return lo * PAGE;
}

/**
 * The last session number in the recording. A sync starts a page (and every
 * sector of the stream - the partition's too, but in a recording armed
 * without the black box's minutes), and a session begun later starts a page
 * of its own (a boot or a wake goes on at the next page): the first records
 * of the last sector's pages have it.
 */
static uint16_t lastSession(uint32_t end) {
    if (!end) return 0;
    const uint32_t sec = (end - 1) / SECTOR * SECTOR;
    uint16_t s = 0;
    for (uint32_t pg = sec; pg < end; pg += PAGE) {
        uint8_t b[SYNC_LEN];
        if (esp_partition_read(s_part, DATA_OFF + pg, b, sizeof b) != ESP_OK) break;
        if (b[0] == T_SYNC)         s = (uint16_t)(b[13] | b[14] << 8);
        else if (b[0] == T_SESSION) s = (uint16_t)(b[9] | b[10] << 8);
    }
    return s;
}

/* ──────────────────────────────── the API ──────────────────────────────── */

void rawRecBegin() {
    static TaskHandle_t task = nullptr;
    if (!s_wmx) s_wmx = xSemaphoreCreateMutex();
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, LABEL);
    if (!s_part) {
        s_state = RR_NONE;
    } else {
        s_cap = (s_part->size - DATA_OFF) / PAGE * PAGE;
        uint8_t h[STOP_OFF + 1];
        const bool ours = esp_partition_read(s_part, 0, h, sizeof h) == ESP_OK && !memcmp(h, MAGIC, 8);
        if (!ours) {
            s_state = RR_OFF;
        } else {
            const uint32_t end = findEnd();
            streamFrom(end);
            s_fdelta = 0;
            s_session = lastSession(end);
            if (h[STOP_OFF] == 0x00) {
                s_state = RR_STOPPED;
            } else if (end + PAGE > s_cap) {
                s_state = RR_FULL;
                strlcpy(s_note, "the recording filled the partition", sizeof s_note);
            } else if (!allocBuffers()) {
                s_state = RR_STOPPED;
                strlcpy(s_note, "stopped: no memory for the recorder", sizeof s_note);
            } else {
                portENTER_CRITICAL(&s_mux);
                s_fend = UINT64_MAX;
                s_state = RR_RECORDING;
                sessionLocked(nowUs());
                portEXIT_CRITICAL(&s_mux);
                log_i("rawrec: recording on, session %u, %u of %u KB used",
                      (unsigned)s_session, (unsigned)(end / 1024), (unsigned)(s_cap / 1024));
            }
        }
    }
    /*
     * The black box: sized from the PSRAM free now, leaving the learner its
     * maximum (learnerBegin() comes last) and BB_LEAVE to the rest; the ring
     * in internal RAM is there for good with it. Before the learner sizes
     * its tables, as every buffer started here.
     */
    if (Cfg.bbOn && memPsram()) {
        MemStats ms;
        memStats(ms);
        const size_t keep = BB_LEAVE + learnerPsramNeed() + MEM_PS_SMALL;
        size_t want = ms.psFree > keep ? ms.psFree - keep : 0;
        if (want > BB_MAX) want = BB_MAX;
        want = want / SECTOR * SECTOR;
        if (want >= BB_MIN && allocBuffers()) {
            s_bb = (uint8_t *)memPsMalloc(want);
            if (s_bb) s_bbSize = (uint32_t)want;
        }
        if (s_bb) {
            portENTER_CRITICAL(&s_mux);
            if (s_state != RR_RECORDING) {
                // A stream of its own from 0; a recording on the partition (stopped
                // or full) keeps its length there: nothing of it to write.
                const int64_t onFlash = (int64_t)s_fpos + s_fdelta;
                streamFrom(0);
                s_fend = 0;
                s_fdelta = onFlash;
            }
            s_bbBase = s_pos;
            if (s_state != RR_RECORDING) sessionLocked(nowUs());   // a recording made one already
            portEXIT_CRITICAL(&s_mux);
            log_i("rawrec: black box %u KB in PSRAM", (unsigned)(s_bbSize / 1024));
        } else {
            log_w("rawrec: no black box - %u KB of PSRAM free, %u needed besides the learner's",
                  (unsigned)(ms.psFree / 1024), (unsigned)((BB_MIN + keep) / 1024));
        }
    }
    // Before the learner sizes its tables (setup() calls this first), so the
    // stack comes out of the heap, not out of the reserve the learner keeps.
    // With a black box it saves through LittleFS too: 6 KB, as the drive log's.
    if (!task) xTaskCreatePinnedToCore(recTask, "rawrec", s_bb ? 6144 : 4096, nullptr, 5, &task, 0);
}

bool rawRecOwnsPartition() {
    const RawRecState s = s_state;
    return s == RR_ERASING || s == RR_RECORDING || s == RR_FULL || s == RR_STOPPED;
}

bool rawRecActive() {
    const RawRecState s = s_state;
    return s == RR_ERASING || s == RR_RECORDING;
}

void rawRecRx(const twai_message_t &m, const Payload &data, uint64_t tUs) {
    if (!encoding()) return;
    portENTER_CRITICAL(&s_mux);
    frameLocked(m, data, tUs, false);
    portEXIT_CRITICAL(&s_mux);
}

void rawRecTx(const twai_message_t &m) {
    if (!encoding()) return;
    const uint64_t t = nowUs();
    const Payload data = payloadOf(m.data, m.data_length_code);
    portENTER_CRITICAL(&s_mux);
    frameLocked(m, data, t, true);
    portEXIT_CRITICAL(&s_mux);
}

void rawRecLost(uint32_t n) {
    if (!encoding() || !n) return;
    portENTER_CRITICAL(&s_mux);
    s_lostCtrl += n;
    s_lost += n;
    portEXIT_CRITICAL(&s_mux);
}

void rawRecErrors(uint32_t n, uint8_t ecc, bool listenOnly, bool ours, uint8_t tec, uint8_t rec) {
    if (!encoding() || !n) return;
    const uint64_t t = nowUs();
    uint8_t body[6];
    put16(body, n > 0xFFFF ? 0xFFFF : (uint16_t)n);
    body[2] = ecc;
    body[3] = (uint8_t)((listenOnly ? 1 : 0) | (ours ? 2 : 0));
    body[4] = tec;
    body[5] = rec;
    portENTER_CRITICAL(&s_mux);
    deafLocked();
    placeLocked(T_ERRORS, t, body, sizeof body, true);
    portEXIT_CRITICAL(&s_mux);
}

void rawRecDeaf() {
    if (!encoding()) return;
    const uint64_t t = nowUs();
    portENTER_CRITICAL(&s_deafMux);
    if (!s_deafN) s_deafUs = t;
    s_deafN = s_deafN + 1;
    portEXIT_CRITICAL(&s_deafMux);
}

void rawRecEvent(uint8_t type, uint16_t a, uint16_t b) {
    if (!encoding()) return;
    const uint64_t t = nowUs();
    uint8_t body[5] = {type, (uint8_t)a, (uint8_t)(a >> 8), (uint8_t)b, (uint8_t)(b >> 8)};
    portENTER_CRITICAL(&s_mux);
    placeLocked(T_EVENT, t, body, sizeof body, true);
    portEXIT_CRITICAL(&s_mux);
}

bool rawRecArm(char *why, size_t cap, bool history) {
    if (!s_part) { snprintf(why, cap, "this master's partition table has no log space (a USB upload of this firmware adds it)"); return false; }
    if (s_state == RR_ERASING || s_armReq) { snprintf(why, cap, "the erase is already running"); return false; }
    float v; uint32_t age; uint8_t src;
    if (metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > 2.0f) {
        snprintf(why, cap, "not while moving: the erase leaves the master deaf to the bus for up to a minute");
        return false;
    }
    if (s_state == RR_RECORDING || s_state == RR_FULL) rawRecStop();
    if (!allocBuffers()) { snprintf(why, cap, "not enough memory for the recorder"); return false; }
    // A black box being saved lets go of its file first: the erase takes the
    // partition, and the drive logs' file system goes before it.
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (s_hold == H_SAVING) saveAbort("a recording was armed");
    xSemaphoreGive(s_wmx);
    // The partition is the recorder's from here: the drive logs let go of it
    // before the first erase.
    s_erasePct = 0;
    s_armHistory = history;
    s_state = RR_ERASING;
    driveLogRelease();
    s_note[0] = '\0';
    s_armReq = true;
    log_i("rawrec: erasing the log partition for a recording");
    return true;
}

void rawRecStop() {
    const RawRecState st = s_state;
    if (st != RR_RECORDING && !(st == RR_FULL && s_overflow && s_stopPos == UINT64_MAX)) return;
    portENTER_CRITICAL(&s_mux);
    // Placed by hand: the encoder may be placing nothing (no black box, full).
    const bool wasOn = s_state == RR_RECORDING;
    if (wasOn || s_bb) placeLocked(T_STOP, nowUs(), nullptr, 0, true);
    padLocked();
    s_stopPos = s_pos;
    if (wasOn) s_fend = s_pos;
    s_state = RR_STOPPED;
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (s_bb) movePages(1 << 30);
    writePages(1 << 30);
    const uint8_t zero = 0;
    esp_partition_write(s_part, STOP_OFF, &zero, 1);   // 0xFF -> 0x00: no erase needed
    xSemaphoreGive(s_wmx);
    strlcpy(s_note, "stopped", sizeof s_note);
    log_i("rawrec: stopped at %u KB", (unsigned)(((int64_t)s_fpos + s_fdelta) / 1024));
}

bool rawRecRelease(char *why, size_t cap) {
    if (!s_part) { snprintf(why, cap, "no log space on this partition table"); return false; }
    if (s_state == RR_ERASING || s_armReq) { snprintf(why, cap, "wait for the erase to finish"); return false; }
    if (!rawRecOwnsPartition()) { snprintf(why, cap, "the drive logs have it already"); return false; }
    rawRecStop();
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (!s_bb) freeBuffers();                // the black box keeps its ring
    portENTER_CRITICAL(&s_mux);
    s_fend = 0;
    s_overflow = false;
    portEXIT_CRITICAL(&s_mux);
    // The header and LittleFS's two superblocks go: the drive logs format it.
    masterBusStall();
    esp_partition_erase_range(s_part, 0, 2 * SECTOR);
    s_state = RR_OFF;
    xSemaphoreGive(s_wmx);
    s_note[0] = '\0';
    driveLogReclaim();
    log_i("rawrec: the log partition is the drive logs' again");
    return true;
}

void rawRecFlush() {
    if (!s_wmx || !s_ring) return;
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    portENTER_CRITICAL(&s_mux);
    padLocked();
    portEXIT_CRITICAL(&s_mux);
    if (s_bb) movePages(1 << 30);
    writePages(1 << 30);
    xSemaphoreGive(s_wmx);
}

void rawRecStatus(RawRecStatus &out) {
    out = {};
    portENTER_CRITICAL(&s_mux);
    out.state    = s_state;
    // On the partition, and on its way there.
    const uint64_t upTo = s_pos < s_fend ? s_pos : s_fend;
    const int64_t  used = (int64_t)s_fpos + s_fdelta + (upTo > s_fpos ? (int64_t)(upTo - s_fpos) : 0);
    out.used     = used > 0 ? (uint32_t)used : 0;
    out.cap      = s_cap;
    out.frames   = s_frames;
    out.txFrames = s_txFrames;
    out.lost     = s_lost;
    out.session  = s_session;
    if (s_bb) {
        out.bbOn   = true;
        out.bbSize = s_bbSize;
        const bool held = s_hold == H_HELD || s_hold == H_SAVING;
        const uint64_t lo = held ? s_holdLo : bbLoLocked(), hi = held ? s_holdHi : s_mpos;
        out.bbBytes = hi > lo ? (uint32_t)(hi - lo) : 0;
        uint64_t t0 = 0;
        const uint64_t t1 = held ? s_holdHiUs : nowUs();
        out.bbSpanMs = hi > lo && bbTimeAt(lo, t0) && t1 > t0 ? (uint32_t)((t1 - t0) / 1000) : 0;
        out.bbState = s_hold == H_WINDOW ? BB_WINDOW : s_hold == H_HELD ? BB_HELD
                    : s_hold == H_SAVING ? BB_SAVING : BB_ROLLING;
        out.bbWhy = s_holdWhy;
        out.bbHeldAgoMs = s_hold != H_NONE ? millis() - s_holdMs : 0;
        if (s_hold == H_SAVING && s_holdHi > s_holdLo)
            out.bbSavePct = (uint8_t)((s_savePos - s_holdLo) * 100 / (s_holdHi - s_holdLo));
        if (s_overflow) {
            const uint64_t tlo = s_fpos > bbLoLocked() ? s_fpos : bbLoLocked();
            const uint64_t thi = s_mpos < s_stopPos ? s_mpos : s_stopPos;
            out.tailBytes = thi > tlo ? (uint32_t)(thi - tlo) : 0;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    out.erasePct = s_erasePct;
    // The rate over the last stretch of ten seconds or more with the bus up.
    const uint32_t now = millis();
    const uint64_t pos = s_pos;
    if (encoding() && diagBusAlive()) {
        if (!s_rateMs) { s_rateMs = now; s_ratePos = pos; }
        else if (now - s_rateMs >= 10000) {
            s_rate = (uint32_t)((pos - s_ratePos) * 1000 / (now - s_rateMs));
            s_rateMs = now;
            s_ratePos = pos;
        }
    } else {
        s_rateMs = 0;
    }
    out.rate = s_rate;
    strlcpy(out.note, s_note, sizeof out.note);
    if (s_bb) {
        out.bbSavedBytes = (uint32_t)driveLogAuxSize(BB_PATH);
        strlcpy(out.bbNote, s_bbNote, sizeof out.bbNote);
    }
}

uint32_t rawRecSize() {
    if (!rawRecOwnsPartition() || s_state == RR_ERASING) return 0;
    portENTER_CRITICAL(&s_mux);
    const int64_t flash = (int64_t)s_fpos + s_fdelta;
    s_dlFlash = flash > 0 ? (uint32_t)flash : 0;
    s_dlTailLo = s_dlTailHi = 0;
    if (s_bb && s_overflow) {
        // Where the partition ended, if the black box still has it: one stream.
        const uint64_t lo = s_fpos > bbLoLocked() ? s_fpos : bbLoLocked() + BB_MARGIN;
        const uint64_t hi = s_mpos < s_stopPos ? s_mpos : s_stopPos;
        if (hi > lo) { s_dlTailLo = lo; s_dlTailHi = hi; }
    }
    portEXIT_CRITICAL(&s_mux);
    return DATA_OFF + s_dlFlash + (uint32_t)(s_dlTailHi - s_dlTailLo);
}

bool rawRecRead(uint32_t offset, uint8_t *buf, size_t n) {
    if (!s_part) return false;
    const uint32_t flashEnd = DATA_OFF + s_dlFlash;
    if (offset < flashEnd) {
        const size_t k = n < flashEnd - offset ? n : flashEnd - offset;
        if (esp_partition_read(s_part, offset, buf, k) != ESP_OK) return false;
        offset += k; buf += k; n -= k;
        if (!n) return true;
    }
    const uint64_t pos = s_dlTailLo + (offset - flashEnd);
    if (!s_bb || pos + n > s_dlTailHi) return false;
    bool ok;
    portENTER_CRITICAL(&s_mux);
    ok = pos >= bbLoLocked();                // not overwritten meanwhile
    if (ok) bbCopy(pos, buf, n);
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

void rawRecTrigger(uint8_t why) {
    if (!s_bb) return;
    if (why != BBW_MANUAL && (!(Cfg.bbEvents & why) || (s_autoDone & why))) return;
    portENTER_CRITICAL(&s_mux);
    const bool recording = s_state == RR_RECORDING || s_state == RR_ERASING;
    const bool start = !recording && s_hold == H_NONE && !s_bbFrozen;
    const uint8_t body[5] = {(uint8_t)(0x80 | why), 0, 0, 0, 0};
    placeLocked(T_EVENT, nowUs(), body, sizeof body, true);    // marked in the stream either way
    if (start) {
        s_hold = H_WINDOW;
        s_holdLo = bbLoLocked();
        s_holdUntil = millis() + BB_POST_MS;
        s_holdMs = millis();
        s_holdWhy = why;
    }
    portEXIT_CRITICAL(&s_mux);
    if (why != BBW_MANUAL && (start || recording)) s_autoDone |= why;   // once a drive
    if (start) log_i("rawrec: black box event %u - the minute after it, then held", (unsigned)why);
}

void rawRecBbResume() {
    if (!s_bb || !s_wmx) return;
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (s_hold == H_SAVING) saveAbort("resumed from the portal");
    else if (s_hold != H_NONE) { s_bbNote[0] = '\0'; bbRollAgain(); }
    xSemaphoreGive(s_wmx);
}

void rawRecBeforeSleep() {
    if (!s_bb || !s_wmx) return;
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    holdFreeze(true);
    if (s_hold == H_HELD || s_hold == H_SAVING) saveStep(true);
    xSemaphoreGive(s_wmx);
}

uint32_t rawRecBbSize() {
    if (!s_bb || !s_wmx) return 0;
    xSemaphoreTake(s_wmx, portMAX_DELAY);
    if (!s_bbFrozen) {
        portENTER_CRITICAL(&s_mux);
        padLocked();
        portEXIT_CRITICAL(&s_mux);
        movePages(1 << 30);
    }
    portENTER_CRITICAL(&s_mux);
    s_dlHeld = s_hold == H_HELD || s_hold == H_SAVING;
    if (s_dlHeld) {
        s_dlLo = s_holdLo;
        s_dlHi = s_holdHi;
    } else {
        // Rolling: from a sync clear of the oldest, which may go meanwhile.
        s_dlHi = s_mpos;
        s_dlLo = bbLoLocked();
        if (s_dlLo != s_bbBase && s_dlLo + BB_MARGIN < s_dlHi) s_dlLo += BB_MARGIN;
    }
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_wmx);
    return s_dlHi > s_dlLo ? DATA_OFF + (uint32_t)(s_dlHi - s_dlLo) : 0;
}

void rawRecLive(RawRecLive &out) {
    out = {};
    portENTER_CRITICAL(&s_mux);
    out.frames = s_frames;
    out.lost = s_lost;
    if (s_bb) {
        out.on = true;
        out.still = s_bbFrozen;
        out.lo = bbLoLocked();
        out.hi = s_mpos;
    }
    portEXIT_CRITICAL(&s_mux);
}

bool rawRecLiveRead(uint64_t pos, uint8_t *page) {
    if (!s_bb) return false;
    bool ok;
    portENTER_CRITICAL(&s_mux);
    ok = pos >= bbLoLocked() && pos + PAGE <= s_mpos;
    if (ok) bbCopy(pos, page, PAGE);
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

bool rawRecBbRead(uint32_t offset, uint8_t *buf, size_t n) {
    if (!s_bb) return false;
    while (n && offset < DATA_OFF) {
        uint8_t h[STOP_OFF + 1];
        headerBytes(h, DATA_OFF + (uint32_t)(s_dlHi - s_dlLo));
        h[STOP_OFF] = 0x00;                  // a whole file, not a recording going on
        *buf++ = offset < sizeof h ? h[offset] : 0xFF;
        offset++;
        n--;
    }
    if (!n) return true;
    const uint64_t pos = s_dlLo + (offset - DATA_OFF);
    if (pos + n > s_dlHi) return false;
    bool ok;
    portENTER_CRITICAL(&s_mux);
    ok = s_dlHeld ? s_hold == H_HELD || s_hold == H_SAVING : pos >= bbLoLocked();
    if (ok) bbCopy(pos, buf, n);
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

const char *rawRecBbSavedPath() { return BB_PATH; }
