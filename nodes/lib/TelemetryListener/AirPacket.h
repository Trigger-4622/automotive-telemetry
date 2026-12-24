/**
 * @file AirPacket.h
 * @brief The master's web API over ESP-NOW: the same questions its portal page
 *        asks ("GET /api/logs"), the same answers, carried in ESP-NOW messages
 *        to a node at home that is too far off for the master's Wi-Fi.
 *
 * Identical in the master and in nodes/lib/TelemetryListener
 * (scripts/check_sync.py). Header only, plain C++.
 *
 * The node asks for a stretch of an answer (AirAsk); the master sends it in
 * pieces (AirPiece), each saying where it belongs and how much there is in
 * all. What did not arrive is asked for again: the master keeps no state but
 * the answer to the question being asked, so either side can stop at any
 * time. Reading only: there is no other kind of question.
 *
 * Places are counted in bytes, exactly the web answer's - but for a recorded
 * drive with "rows=1" ("/api/log?f=00012.tlg&rows=1") in rows of the file
 * (DriveLog.h), several to a piece, each packed against the one before it
 * (AirRows). Nothing is lost: the values come out bit for bit as recorded, at
 * less than a third of the bytes.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

constexpr size_t  AIR_MESSAGE = 250;             /**< ESP-NOW's largest.                    */
constexpr size_t  AIR_PATH    = 80;
constexpr uint8_t AIR_BURST   = 32;              /**< Pieces to one question at most.       */

enum AirType : uint8_t { AIR_ASK = 1, AIR_PIECE = 2 };

#pragma pack(push, 1)
struct AirHead {
    char     magic[3];        /**< "CA1"                                                   */
    uint8_t  type;
    uint16_t tag;             /**< Drawn anew for each question: while it is the same one,
                                   the answer stays the same too.                          */
};
/** Node to master. */
struct AirAsk {
    AirHead  head;
    uint8_t  pieces;          /**< So many at most.                                        */
    uint32_t at;              /**< From this byte (row) on...                              */
    uint32_t until;           /**< ...and before this one, 0 = to the end.                 */
    char     path[AIR_PATH];  /**< "/api/logs", as on the web; sent with its closing zero
                                   and no more.                                            */
};
/** Master to node. */
struct AirPiece {
    AirHead  head;
    uint16_t status;          /**< As on the web: 200, 404 no such thing, 503 not now.     */
    uint32_t at;              /**< Where this piece belongs.                               */
    uint32_t total;           /**< Bytes (rows) there are in all.                          */
    uint8_t  count;           /**< ...in this piece. 0: there is nothing from there on.    */
    uint8_t  more;            /**< 1: another follows on this question, 0: the last one.   */
    uint8_t  data[AIR_MESSAGE - 18];
};
#pragma pack(pop)
constexpr size_t AIR_ASK_HEAD   = sizeof(AirAsk) - AIR_PATH;
constexpr size_t AIR_PIECE_HEAD = sizeof(AirPiece) - sizeof(AirPiece::data);
constexpr size_t AIR_DATA       = sizeof(AirPiece::data);
static_assert(sizeof(AirPiece) == AIR_MESSAGE && AIR_PIECE_HEAD == 18, "one ESP-NOW message");

static inline void airHead(AirHead &h, uint8_t type, uint16_t tag) {
    memcpy(h.magic, "CA1", 3);
    h.type = type;
    h.tag = tag;
}
/** What it is, if it is one of ours and whole: AIR_ASK, AIR_PIECE or 0. */
static inline uint8_t airType(const uint8_t *d, int len) {
    if (!d || len < (int)sizeof(AirHead) || len > (int)AIR_MESSAGE || memcmp(d, "CA1", 3)) return 0;
    if (d[3] == AIR_ASK)
        return len > (int)AIR_ASK_HEAD + 1 && len <= (int)sizeof(AirAsk) && !d[len - 1] ? (uint8_t)AIR_ASK : (uint8_t)0;
    if (d[3] == AIR_PIECE) return len >= (int)AIR_PIECE_HEAD ? (uint8_t)AIR_PIECE : (uint8_t)0;
    return 0;
}

/**
 * Rows of a recorded drive, packed: each row is
 *   u8      how many of its values changed since the row before
 *   varint  zigzag: milliseconds since that row, less the period - of the
 *           first row in a piece, since the drive began
 *   for each value that changed: u8 (columns passed over since the last one
 *           that did << 4 | which bytes follow) and those bytes of old XOR
 *           new, high byte first; 0xF0 passes over fifteen columns.
 * The first row of a piece is packed against all zeros, so that every piece
 * reads on its own.
 */
class AirRows {
public:
    static constexpr size_t COLUMNS = 40;
    static constexpr size_t LONGEST = 1 + 5 + COLUMNS / 15 + COLUMNS * 5;   /**< One row, at the worst. */

    void begin(uint8_t columns, uint8_t hz) {
        _columns = columns <= COLUMNS ? columns : (uint8_t)COLUMNS;
        _period = 1000u / (hz ? hz : 10);
        _first = true;
        memset(_prev, 0, sizeof _prev);
        _prevMs = 0;
    }
    /** One more row (its values as in the file, 4 bytes each) onto @p to, which
     *  has @p room bytes left. @return the bytes it took, 0: it does not fit. */
    size_t pack(uint32_t ms, const uint8_t *values, uint8_t *to, size_t room) {
        uint8_t b[LONGEST];
        size_t n = 1, kept = 1;
        const uint32_t d = _first ? ms : ms - _prevMs - _period;
        uint32_t z = (d << 1) ^ (0u - (d >> 31));
        while (z >= 0x80) { b[n++] = (uint8_t)(z | 0x80); z >>= 7; }
        b[n++] = (uint8_t)z;
        kept = n;
        uint8_t changed = 0, gap = 0;
        for (uint8_t i = 0; i < _columns; i++) {
            const uint32_t x = le(values + 4 * i) ^ _prev[i];
            if (!x) {
                if (++gap == 15) { b[n++] = 0xF0; gap = 0; }
                continue;
            }
            uint8_t from = 0, end = 4, code = 0;
            while (!(uint8_t)(x >> (24 - 8 * from))) from++;
            while (!(uint8_t)(x >> (32 - 8 * end))) end--;
            while (FROM(code) != from || MANY(code) != end - from) code++;
            b[n++] = (uint8_t)(gap << 4 | code);
            for (uint8_t k = from; k < end; k++) b[n++] = (uint8_t)(x >> (24 - 8 * k));
            gap = 0;
            changed++;
            kept = n;                            // what is passed over after the last change is not said
        }
        b[0] = changed;
        if (kept > room) return 0;
        memcpy(to, b, kept);
        for (uint8_t i = 0; i < _columns; i++) _prev[i] = le(values + 4 * i);
        _prevMs = ms;
        _first = false;
        return kept;
    }
    /**
     * A piece's rows: @p row(ms, values) for each, the values as in the file.
     * @return false when it does not read; what came before it did, was given.
     */
    template <class F> static bool unpack(const uint8_t *d, size_t len, uint8_t rows, uint8_t columns, uint8_t hz, F row) {
        uint8_t v[4 * COLUMNS] = {0};
        const uint32_t period = 1000u / (hz ? hz : 10);
        uint32_t ms = 0;
        size_t p = 0;
        if (columns > COLUMNS) return false;
        for (uint8_t r = 0; r < rows; r++) {
            if (p + 2 > len) return false;
            uint8_t changed = d[p++];
            uint32_t z = 0;
            for (int shift = 0;; shift += 7) {
                if (p >= len || shift > 28) return false;
                z |= (uint32_t)(d[p] & 0x7F) << shift;
                if (!(d[p++] & 0x80)) break;
            }
            const uint32_t delta = (z >> 1) ^ (0u - (z & 1));
            ms = r ? ms + period + delta : delta;
            size_t col = 0;
            while (changed) {
                if (p >= len) return false;
                const uint8_t c = d[p++];
                col += c >> 4;
                if (c == 0xF0) continue;
                const uint8_t code = c & 0x0F;
                if (code > 9 || col >= columns || p + MANY(code) > len) return false;
                for (uint8_t k = 0; k < MANY(code); k++) v[4 * col + 3 - FROM(code) - k] ^= d[p++];
                col++;
                changed--;
            }
            row(ms, (const uint8_t *)v);
        }
        return p == len;
    }

private:
    /** Which of the four bytes, high byte first: from, how many - for the codes 0 to 9. */
    static uint8_t FROM(uint8_t code) { return (uint8_t)(code < 4 ? 0 : code < 7 ? 1 : code < 9 ? 2 : 3); }
    static uint8_t MANY(uint8_t code) { return (uint8_t)(code < 4 ? code + 1 : code < 7 ? code - 3 : code < 9 ? code - 6 : 1); }
    static uint32_t le(const uint8_t *p) {
        return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    }
    uint32_t _prev[COLUMNS] = {0};
    uint32_t _prevMs = 0, _period = 100;
    uint8_t  _columns = 0;
    bool     _first = true;
};
