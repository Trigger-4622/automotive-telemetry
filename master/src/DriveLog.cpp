/**
 * @file DriveLog.cpp
 * @brief The drive logger - see DriveLog.h.
 */
#include "DriveLog.h"

#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <algorithm>
#include <string>
#include <vector>

#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Mem.h"
#include "RawRec.h"

static constexpr const char *DIR      = "/log";
static constexpr uint32_t BLOCK       = 4096;     /**< LittleFS's block: one erase each.          */
static constexpr size_t   BUF_BYTES   = BLOCK + 256;  /**< Rows held without PSRAM: a block of the
                                                       file, and the row that completes it.       */
static constexpr uint32_t FLUSH_MS    = 15000;    /**< A row waits at most this long...           */
static constexpr uint32_t HOLD_MS     = 60000;    /**< ...or with PSRAM this, for a standstill.   */
static constexpr uint32_t STEP_MS     = 200;      /**< Between two blocks written while standing. */
static constexpr size_t   RESERVE     = 128 * 1024;  /**< Never used: settings saves. */
static constexpr uint32_t FRESH_MS    = 1500;     /**< Older values log as NaN. */
static constexpr size_t   MAX_COLS    = 24;

/*
 * Where the logs live. The partition table gives them their own 8 MB ("logs",
 * the upper half of the 16 MB flash, which the stock 8 MB layout left blank);
 * the settings partition before it is where it always was, so nothing saved
 * moves. A master still on the older table has no "logs": the logs stay on
 * the settings partition as before - at most SHARED_MAX_KB of it, with RESERVE
 * always left free for settings saves.
 */
static constexpr const char *LOG_LABEL     = "logs";
static constexpr const char *LOG_MOUNT     = "/logfs";
static constexpr uint32_t    SHARED_MAX_KB = 1200;       /**< Of the settings partition.   */
static constexpr size_t      OWN_RESERVE   = 32 * 1024;  /**< LittleFS's working room.     */
static fs::LittleFSFS  s_logFs;
static fs::LittleFSFS *s_fs  = &LittleFS;  /**< The logs' file system (one of the two). */
static bool            s_own = false;      /**< On their own partition.                 */
/** A raw bus recording has the logs partition (RawRec.h): the logger is off,
 *  and nothing here touches a file system until it is given back. */
static volatile bool   s_off = false;

static size_t   reserve()  { return s_own ? OWN_RESERVE : RESERVE; }
/** What a black box's save still has to write (driveLogAuxOwe): a drive's own
 *  writes leave it free. They used to take the room the save had made at its
 *  start, and its last sectors did not fit - the whole save was thrown away
 *  (`blackbox_beside_drive_log`). */
static volatile size_t s_auxOwed = 0;
/** @brief The space the logs may take: log_max_kb, and on the settings
 *         partition never more than they could before. */
static uint32_t capBytes() {
    uint32_t kb = Cfg.logMaxKb;
    if (!s_own && kb > SHARED_MAX_KB) kb = SHARED_MAX_KB;
    return kb * 1024UL;
}

static SemaphoreHandle_t s_mx = nullptr;
/*
 * The rows not written yet: a ring, s_small, or MEM_PS_LOG of PSRAM where the
 * module has some. s_wr and s_fl are places in the drive's file - what it holds
 * with every row so far, and what of it is on the flash.
 *
 * Written a LittleFS block at a time, to the block's end exactly. An append to
 * a file whose last block is not full copies that block to a freshly erased one
 * first; written 4,096 bytes at a time wherever that fell, every write erased
 * two blocks - and an erase is 30 to 46 ms in which neither core runs and the
 * CAN controller's FIFO (five frames) overflows: 406 of them in 15 minutes of
 * the car's drive of 2026-12-04, some 45 frames each. With PSRAM the blocks
 * wait for the car to stand still, a minute at most.
 */
static uint8_t  s_small[BUF_BYTES];
static uint8_t *s_buf = s_small;
static size_t   s_cap = BUF_BYTES;
static uint32_t s_wr = 0, s_fl = 0;
static uint32_t s_blk = 0, s_blkAt = 0, s_blkEnd = BLOCK;   /**< The file's block s_fl is in: its
                                                 number, and where it begins and ends in the file. */
static bool     s_rec = false;              /**< A drive is open.               */
static char     s_path[24] = "", s_name[16] = "";
static std::vector<uint16_t> s_cols;
static uint8_t  s_hz = 10;
static uint32_t s_t0 = 0, s_rows = 0, s_lastFlush = 0, s_flushes = 0, s_next = 1;
static char     s_note[64] = "";
static bool     s_full = false;             /**< Out of room: wait for the next drive. */
/*
 * What the logs take, and the partition: counted once, then moved on by what is
 * written. Counting means opening every drive in the directory and walking
 * every used block of the partition. Done twice around every 4 KB written, it
 * kept the logger for 0.4 to 1.6 s each time - no rows meanwhile: 185 of the
 * 962 s of the car's drive of 2026-12-02 are missing from its log
 * (`drive_log_no_holes`).
 */
static uint32_t s_logB = 0, s_usedB = 0, s_totalB = 0, s_countedMs = 0;
static bool     s_spaceValid = false;

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/** @brief A log file's name: five digits and ".tlg", nothing else. */
static bool plainName(const char *n) {
    if (!n || strlen(n) != 9 || strcmp(n + 5, ".tlg")) return false;
    for (int i = 0; i < 5; i++) if (n[i] < '0' || n[i] > '9') return false;
    return true;
}

/** @brief Log files with their sizes, oldest (lowest number) first. */
struct Entry { char name[16]; uint32_t bytes; };
static std::vector<Entry> scanOn(fs::LittleFSFS &fsys) {
    std::vector<Entry> v;
    File d = fsys.open(DIR);
    if (!d || !d.isDirectory()) return v;
    for (File f = d.openNextFile(); f; f = d.openNextFile()) {
        const char *n = f.name();
        const char *slash = strrchr(n, '/');
        if (slash) n = slash + 1;
        if (!plainName(n)) continue;
        Entry e;
        strlcpy(e.name, n, sizeof e.name);
        e.bytes = (uint32_t)f.size();
        v.push_back(e);
    }
    std::sort(v.begin(), v.end(), [](const Entry &a, const Entry &b) { return strcmp(a.name, b.name) < 0; });
    return v;
}
static std::vector<Entry> scan() { return scanOn(*s_fs); }

static uint32_t logBytes(const std::vector<Entry> &v) {
    uint32_t n = 0;
    for (const auto &e : v) n += e.bytes;
    return n;
}

/** @brief Count the space for real; @p v: the drives, listed already. */
static void countSpace(const std::vector<Entry> &v) {
    s_logB = logBytes(v);
    s_usedB = (uint32_t)s_fs->usedBytes();
    if (!s_totalB) s_totalB = (uint32_t)s_fs->totalBytes();   // a walk of the partition as well
    s_countedMs  = millis();
    s_spaceValid = true;
}
static void refreshSpaceLocked() {
    if (s_off) { s_spaceValid = false; return; }
    countSpace(scan());
}

/** @brief @p more bytes fit going by the last count and what was written since,
 *         with two blocks to spare. Not while a black box is being saved beside
 *         the drives, nor on a count over a minute old of the partition the
 *         settings share: then it is counted. */
static bool fitsByCount(size_t more) {
    if (!s_spaceValid || s_auxOwed || (!s_own && millis() - s_countedMs >= 60000)) return false;
    return s_logB + more <= capBytes() && s_usedB + more + 2 * BLOCK + reserve() <= s_totalB;
}

/**
 * @brief Make room for @p more bytes: delete the oldest drives until the logs
 *        fit log_max_kb and the partition keeps its reserve.
 * @return false when even with every other file gone it would not fit.
 */
static bool makeRoom(size_t more, bool aux = false) {
    if (!aux && fitsByCount(more)) return true;
    const uint32_t cap = capBytes();
    // Drives that would not delete: esp_littlefs will not unlink a file that
    // is open - one being downloaded from the portal. Passed over, or the
    // loop would try the same one for ever.
    std::vector<std::string> stuck;
    for (;;) {
        std::vector<Entry> v = scan();
        countSpace(v);
        const bool capOk  = aux || s_logB + more <= cap;   // a file beside them is not a drive
        const bool diskOk = s_usedB + more + reserve() + (aux ? 0 : s_auxOwed) <= s_totalB;
        if (capOk && diskOk) return true;
        // The oldest that is not the drive being written.
        const Entry *victim = nullptr;
        for (const auto &e : v) {
            if (s_rec && !strcmp(e.name, s_name)) continue;
            if (std::find(stuck.begin(), stuck.end(), e.name) != stuck.end()) continue;
            victim = &e;
            break;
        }
        if (!victim) return false;
        char p[24];
        snprintf(p, sizeof p, "%s/%s", DIR, victim->name);
        const FlashWrite writing;
        if (!s_fs->remove(p)) {
            log_w("log: could not delete %s (open?) - trying the next", victim->name);
            stuck.push_back(victim->name);
            continue;
        }
        s_spaceValid = false;
        log_i("log: deleted %s to make room", victim->name);
    }
}

static uint32_t waiting() { return s_wr - s_fl; }
static size_t   rowBytes() { return 4 + 4 * s_cols.size(); }

/** @brief Into the ring; the caller has made sure it fits. */
static void put(const uint8_t *p, size_t n) {
    const size_t at = s_wr % s_cap, k = std::min(n, s_cap - at);
    memcpy(s_buf + at, p, k);
    memcpy(s_buf, p + k, n - k);
    s_wr += n;
}

/** @brief The drive stops here: @p what, and the rows waiting are dropped. */
static void stopLocked(const char *what) {
    s_full = true;
    s_fl = s_wr;
    strlcpy(s_note, what, sizeof s_note);
    log_w("log: %s", s_note);
}

/**
 * @brief Write the rows waiting up to the end of the file's block - or, with
 *        @p part, what there is of it. Under s_mx.
 *
 * A LittleFS file is a list of blocks, each but the first opening with
 * pointers to earlier ones: block n holds ctz(n) + 1 of them, four bytes each.
 * @return true if something was written.
 */
static bool writeLocked(bool part) {
    if (!s_rec || s_full) return false;
    const uint32_t to = std::min(s_wr, s_blkEnd);
    if (to == s_fl || (to < s_blkEnd && !part)) return false;
    const size_t n = to - s_fl;
    if (!makeRoom(n)) {
        char why[sizeof s_note];
        snprintf(why, sizeof why, "stopped: log space full (%u KB)", (unsigned)(capBytes() / 1024));
        stopLocked(why);
        return false;
    }
    size_t w = 0;
    {
        const FlashWrite writing;           // it holds the CAN interrupt off
        File f = s_fs->open(s_path, "a");
        const size_t at = s_fl % s_cap, k = std::min(n, s_cap - at);
        if (f) w = f.write(s_buf + at, k);
        if (w == k && k < n) w += f.write(s_buf, n - k);
        if (f) f.close();
    }
    if (w != n) {
        log_e("log: wrote %u of %u bytes", (unsigned)w, (unsigned)n);
        s_spaceValid = false;
        stopLocked("stopped: flash write failed");
        return false;
    }
    s_logB += n;
    if (s_fl == s_blkAt) s_usedB += BLOCK;   // a block begun; one part full is copied to another, its own freed
    s_fl = to;
    if (s_fl == s_blkEnd) {
        s_blkAt = s_blkEnd;
        s_blkEnd += BLOCK - 4 * (__builtin_ctz(++s_blk) + 1);
    }
    s_lastFlush = millis();
    s_flushes++;
    return true;
}

/** @brief Write every row waiting. Under s_mx. */
static void flushLocked() {
    while (writeLocked(true))
        if (waiting()) vTaskDelay(1);        // the rest of this core, between two erases
}

/** @brief The road speed says the car stands still. */
static bool standing() {
    float v; uint32_t age; uint8_t src;
    return metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v <= 1.0f;
}

/**
 * @brief After each row: write a block if this is the moment. Under s_mx.
 *
 * Without PSRAM as soon as one is full, as ever. With it once the car stands
 * still - the values an erase holds up are not missed there - and in any case
 * before the oldest row has waited HOLD_MS: what a crash or a power cut can
 * cost of the drive.
 */
static void writeWhenDue() {
    const bool     whole = s_wr >= s_blkEnd;
    const uint32_t now   = millis();
    const uint32_t oldMs = waiting() / rowBytes() * (1000u / (s_hz ? s_hz : 10));
    if (s_buf == s_small) {
        if (whole || now - s_lastFlush >= FLUSH_MS) writeLocked(true);
    } else if (oldMs >= HOLD_MS || waiting() + 2 * rowBytes() > s_cap) {
        writeLocked(true);
    } else if (whole && now - s_lastFlush >= STEP_MS && standing()) {
        writeLocked(false);
    }
}

static void closeLocked(const char *why) {
    if (!s_rec) return;
    flushLocked();
    log_i("log: %s closed, %u rows (%s)", s_name, (unsigned)s_rows, why);
    s_rec = false;
    s_full = false;
    s_name[0] = s_path[0] = '\0';
}

/** @brief A new file, its header in the RAM buffer. Under s_mx. */
static void startLocked(uint32_t session) {
    Cfg.lock();
    s_cols.assign(Cfg.logIds.begin(), Cfg.logIds.end());
    s_hz = Cfg.logHz;
    Cfg.unlock();
    if (s_cols.size() > MAX_COLS) s_cols.resize(MAX_COLS);
    if (s_cols.empty()) { snprintf(s_note, sizeof s_note, "nothing chosen to record"); return; }
    if (s_buf == s_small)
        if (uint8_t *big = (uint8_t *)memPsMalloc(MEM_PS_LOG)) { s_buf = big; s_cap = MEM_PS_LOG; }
    s_fs->mkdir(DIR);
    const std::vector<Entry> v = scan();
    for (const auto &e : v) s_next = max(s_next, (uint32_t)atoi(e.name) + 1);
    if (s_next > 99999) s_next = 1;
    snprintf(s_name, sizeof s_name, "%05u.tlg", (unsigned)s_next++);
    snprintf(s_path, sizeof s_path, "%s/%s", DIR, s_name);
    s_wr = s_fl = s_blk = s_blkAt = 0;
    s_blkEnd = BLOCK;
    uint8_t h[16 + 2 * MAX_COLS] = {'T', 'L', 'G', '1', 1, s_hz, (uint8_t)s_cols.size(), 0};
    put32(h + 8, session);
    put32(h + 12, millis());
    size_t hn = 16;
    for (uint16_t id : s_cols) { put16(h + hn, id); hn += 2; }
    put(h, hn);
    s_t0 = millis();
    s_rows = 0;
    s_rec = true;
    s_full = false;
    s_note[0] = '\0';
    s_lastFlush = millis();
    countSpace(v);
    log_i("log: recording %u values at %u Hz into %s", (unsigned)s_cols.size(), s_hz, s_name);
}

static bool colsChanged() {
    Cfg.lock();
    const bool ch = Cfg.logHz != s_hz || Cfg.logIds.size() != s_cols.size() ||
                    !std::equal(s_cols.begin(), s_cols.end(), Cfg.logIds.begin());
    Cfg.unlock();
    return ch;
}

/**
 * @brief Move the drives the older firmware left on the settings partition to
 *        the logs' own: each copied, its size checked, then deleted there.
 *
 * Once, at the start, before anything is recorded (s_small is the copy buffer).
 * Every write is announced like the logger's own. A copy that falls short is
 * removed and the original kept; one already there whole (a move cut short by
 * a power cut) only has its original deleted.
 */
static void moveOldLogsLocked() {
    if (!s_own) return;
    const std::vector<Entry> old = scanOn(LittleFS);
    if (old.empty()) return;
    s_logFs.mkdir(DIR);
    unsigned moved = 0;
    for (const auto &e : old) {
        char p[24];
        snprintf(p, sizeof p, "%s/%s", DIR, e.name);
        File have = s_logFs.open(p, "r");
        const bool already = have && have.size() == e.bytes;
        if (have) have.close();
        if (!already) {
            File src = LittleFS.open(p, "r");
            File dst = s_logFs.open(p, "w");
            size_t copied = 0;
            bool ok = src && dst;
            while (ok && copied < e.bytes) {
                const size_t n = src.read(s_small, BLOCK);
                if (!n) break;
                masterBusStall();               // a flash write holds the CAN interrupt off
                ok = dst.write(s_small, n) == n;
                copied += n;
            }
            if (src) src.close();
            if (dst) dst.close();
            if (!ok || copied != e.bytes) {
                masterBusStall();
                s_logFs.remove(p);
                log_e("log: could not move %s to the logs partition (%u of %u bytes) - left where it was",
                      e.name, (unsigned)copied, (unsigned)e.bytes);
                return;
            }
        }
        masterBusStall();
        LittleFS.remove(p);
        moved++;
    }
    s_spaceValid = false;
    log_i("log: %u drive(s) moved off the settings partition to the logs partition", moved);
}

static void logTask(void *) {
    masterWatchStack("drivelog");
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_off) { moveOldLogsLocked(); refreshSpaceLocked(); }
    xSemaphoreGive(s_mx);
    uint32_t session = 0;
    bool wasAlive = false;
    float vals[MAX_COLS];
    uint32_t ages[MAX_COLS];
    // Rows on a clock of their own: a write within a period no longer moves
    // the ones after it.
    uint32_t due = millis();
    for (;;) {
        const uint8_t hz = s_rec ? s_hz : Cfg.logHz;
        due += 1000 / (hz ? hz : 10);
        int32_t left = (int32_t)(due - millis());
        if (left < -1000) due = millis();         // held up for long (a download): no burst to catch up
        vTaskDelay(pdMS_TO_TICKS(left > 0 ? left : 1));
        const bool alive = diagBusAlive();
        if (alive && !wasAlive) session++;
        wasAlive = alive;

        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (s_off) {
            xSemaphoreGive(s_mx);
            continue;
        }
        if (!Cfg.logOn || !alive) {
            closeLocked(!Cfg.logOn ? "switched off" : "the car went off");
        } else {
            if (s_rec && colsChanged()) closeLocked("new choice of values");
            if (!s_rec) startLocked(session);
            // The car going off: the last values are still "fresh" for a
            // moment, but nothing new is on the bus - no rows of stale data.
            if (s_rec && !s_full && masterHeardWithin(500)) {
                const size_t ncol = s_cols.size();
                uint8_t row[4 + 4 * MAX_COLS];
                put32(row, millis() - s_t0);
                metricLookupBatch(s_cols.data(), vals, ages, ncol);
                const uint32_t maxAge = max((uint32_t)FRESH_MS, (uint32_t)Cfg.metricTtlMs);
                for (size_t i = 0; i < ncol; i++) {
                    const float v = ages[i] <= maxAge ? vals[i] : NAN;
                    memcpy(row + 4 + 4 * i, &v, 4);
                }
                put(row, 4 + 4 * ncol);
                s_rows++;
                writeWhenDue();
            }
        }
        xSemaphoreGive(s_mx);
    }
}

/* ──────────────────────────────── the API ──────────────────────────────── */

/**
 * @brief Mount the logs' own partition, if the partition table has one.
 *
 * In setup(), before the learner sizes its tables: the mount's buffers come
 * out of the heap here, not out of the reserve it keeps. Three tries before a
 * format, as for the settings - a mount can fail once while the supply sags.
 * A partition never formatted (the first boot after the new table went on) is
 * formatted then; one that is not in the table is never formatted - the core
 * formats only a partition it found and could not mount.
 */
static void mountOwn() {
    if (rawRecOwnsPartition()) {
        // A raw recording: mounted, LittleFS would find no file system there
        // and format it - the recording gone.
        s_off = true;
        s_own = true;
        log_i("log: drive logs off - a raw bus recording has the logs partition");
        return;
    }
    bool ok = false;
    for (int i = 0; i < 3 && !ok; i++) ok = s_logFs.begin(false, LOG_MOUNT, 4, LOG_LABEL);
    if (!ok) {
        masterBusStall();
        ok = s_logFs.begin(true, LOG_MOUNT, 4, LOG_LABEL);
    }
    if (ok) {
        s_fs = &s_logFs;
        s_own = true;
        s_totalB = (uint32_t)s_logFs.totalBytes();
        log_i("log: drive logs on their own partition (%u KB)", (unsigned)(s_totalB / 1024));
    } else {
        log_w("log: no \"%s\" partition (the older partition table) - drive logs stay on the "
              "settings partition, at most %u KB", LOG_LABEL, (unsigned)SHARED_MAX_KB);
    }
}

void driveLogBegin() {
    s_mx = xSemaphoreCreateMutex();
    mountOwn();
    xTaskCreatePinnedToCore(logTask, "drivelog", 6144, nullptr, 2, nullptr, 0);
}

File driveLogOpen(const char *path) { return s_off ? File() : s_fs->open(path, "r"); }

size_t driveLogList(LogFileInfo *out, size_t max) {
    if (!s_mx || s_off) return 0;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    std::vector<Entry> v = scan();
    size_t n = 0;
    for (const auto &e : v) {
        if (n >= max) break;
        LogFileInfo &o = out[n++];
        o = {};
        strlcpy(o.name, e.name, sizeof o.name);
        o.bytes = e.bytes;
        o.recording = s_rec && !strcmp(e.name, s_name);
        uint32_t bytes = e.bytes + (o.recording ? waiting() : 0);
        // The header says how long a row is; the last row says how long it ran.
        char p[24];
        snprintf(p, sizeof p, "%s/%s", DIR, e.name);
        File f = s_fs->open(p, "r");
        uint8_t h[16];
        if (f && f.read(h, 16) == 16 && !memcmp(h, "TLG1", 4)) {
            o.hz = h[5]; o.cols = h[6];
            const uint32_t head = 16 + 2u * o.cols, row = 4 + 4u * o.cols;
            o.rows = bytes > head ? (bytes - head) / row : 0;
            o.seconds = o.hz ? (float)o.rows / o.hz : 0;
            if (o.recording) o.seconds = (millis() - s_t0) / 1000.0f;
        }
        if (f) f.close();
    }
    // The drive just begun may have nothing on the flash yet.
    if (s_rec && !s_fl && n < max) {
        LogFileInfo &o = out[n++];
        o = {};
        strlcpy(o.name, s_name, sizeof o.name);
        o.recording = true;
        o.hz = s_hz;
        o.cols = (uint8_t)s_cols.size();
        o.rows = s_rows;
        o.seconds = (millis() - s_t0) / 1000.0f;
    }
    xSemaphoreGive(s_mx);
    return n;
}

bool driveLogPath(const char *name, char *path, size_t cap) {
    if (s_off || !plainName(name)) return false;
    snprintf(path, cap, "%s/%s", DIR, name);
    return s_fs->exists(path);
}

void driveLogFlush() {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_off) flushLocked();
    xSemaphoreGive(s_mx);
}

bool driveLogDelete(const char *name) {
    if (!s_mx || s_off || !plainName(name)) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    const bool open = s_rec && !strcmp(name, s_name);
    if (open) {
        s_fl = s_wr;                         // its rows go with it
        closeLocked("deleted");
    }
    char p[24];
    bool ok = driveLogPath(name, p, sizeof p);
    if (ok) {
        const FlashWrite writing;
        ok = s_fs->remove(p);
    }
    refreshSpaceLocked();
    xSemaphoreGive(s_mx);
    return ok || open;
}

void driveLogDeleteAll() {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_off) { xSemaphoreGive(s_mx); return; }
    s_fl = s_wr;                             // rows not written yet go as well
    closeLocked("deleted");
    for (const auto &e : scan()) {
        char p[24];
        snprintf(p, sizeof p, "%s/%s", DIR, e.name);
        const FlashWrite writing;
        s_fs->remove(p);
    }
    refreshSpaceLocked();
    xSemaphoreGive(s_mx);
}

void driveLogStatus(DriveLogStatus &out) {
    out = {};
    out.on = Cfg.logOn;
    out.capKb = capBytes() / 1024;
    out.own = s_own;
    if (s_off) {
        out.capKb = 0;
        strlcpy(out.note, "off: a raw bus recording has the log space (Bus tab)", sizeof out.note);
        return;
    }
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    out.recording = s_rec && !s_full;
    strlcpy(out.file, s_name, sizeof out.file);
    out.rows = s_rows;
    if (!s_spaceValid || (!s_own && millis() - s_countedMs >= 5000)) refreshSpaceLocked();
    out.partKb = s_totalB / 1024;
    out.usedKb = (s_logB + 1023) / 1024;
    out.freeKb = s_totalB > s_usedB ? (s_totalB - s_usedB) / 1024 : 0;
    out.flushes = s_flushes;
    strlcpy(out.note, s_note, sizeof out.note);
    xSemaphoreGive(s_mx);
}

void driveLogRelease() {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_off) {
        closeLocked("a raw recording takes the log space");
        if (s_fs == &s_logFs) s_logFs.end();
        s_off = true;
        s_spaceValid = false;
        log_i("log: drive logs off - the logs partition goes to a raw bus recording");
    }
    xSemaphoreGive(s_mx);
}

void driveLogReclaim() {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_off) {
        masterBusStall();                    // the format writes the flash
        if (s_logFs.begin(true, LOG_MOUNT, 4, LOG_LABEL)) {
            s_fs = &s_logFs;
            s_own = true;
            s_off = false;
            s_full = false;
            s_note[0] = '\0';
            refreshSpaceLocked();
            log_i("log: the logs partition is the drive logs' again (%u KB)", (unsigned)(s_totalB / 1024));
        } else {
            log_e("log: the logs partition would not format - drive logs stay off");
        }
    }
    xSemaphoreGive(s_mx);
}

/* ─────────────────────────── files beside the logs ─────────────────────── */

bool driveLogAuxReady() { return s_mx && s_own && !s_off && s_fs == &s_logFs; }

File driveLogAuxCreate(const char *path, size_t bytes) {
    if (!driveLogAuxReady()) return File();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    File f;
    if (!s_off && makeRoom(bytes, true)) {
        const FlashWrite writing;
        char dir[24];
        strlcpy(dir, path, sizeof dir);
        char *slash = strrchr(dir, '/');
        if (slash && slash != dir) { *slash = '\0'; s_fs->mkdir(dir); }
        f = s_fs->open(path, "w");
    }
    s_spaceValid = false;
    xSemaphoreGive(s_mx);
    return f;
}

void driveLogAuxOwe(size_t bytes) { s_auxOwed = bytes; }

bool driveLogAuxRemove(const char *path) {
    if (!driveLogAuxReady() || !s_fs->exists(path)) return false;
    const FlashWrite writing;
    s_spaceValid = false;
    return s_fs->remove(path);
}

bool driveLogAuxRename(const char *from, const char *to) {
    if (!driveLogAuxReady() || !s_fs->exists(from)) return false;
    const FlashWrite writing;
    s_spaceValid = false;
    return s_fs->rename(from, to);
}

size_t driveLogAuxSize(const char *path) {
    if (!driveLogAuxReady() || !s_fs->exists(path)) return 0;
    File f = s_fs->open(path, "r");
    const size_t n = f ? f.size() : 0;
    if (f) f.close();
    return n;
}

File driveLogAuxOpen(const char *path) {
    return driveLogAuxReady() ? s_fs->open(path, "r") : File();
}
