#pragma once
/**
 * @file MasterClock.h
 * @brief When a recorded drive was. The master knows no time of day: it counts
 *        milliseconds since it started, says them in every message, and writes
 *        them into a recording's header. A node that has the time and hears
 *        the master knows when that was - as long as it is the same start of
 *        the master's. Plain C++; saved with the log book (BookState).
 */
#include <stdint.h>

struct MasterClock {
    uint32_t phase = 0;       ///< The time of day in ms less the master's count, modulo 2^32: the same for all of one start.
    uint32_t before = 0;      ///< ...of the start before that one.
    uint8_t  starts = 0;      ///< So many of the two are known.
    static constexpr int32_t SAME_MS = 120000;     ///< Two clocks drift some seconds a day apart.
    static constexpr int64_t NEAR_S = 900;

    /** The master says @p masterMs, and it is @p epoch (0: not known). */
    void heard(uint32_t masterMs, int64_t epoch) {
        if (!epoch) return;
        const uint32_t p = (uint32_t)((uint64_t)epoch * 1000u) - masterMs;
        const int32_t moved = (int32_t)(p - phase);
        if (starts && (moved > SAME_MS || moved < -SAME_MS)) {
            before = phase;                        // it has started anew since
            starts = 2;
        } else if (!starts) {
            starts = 1;
        }
        phase = p;
    }
    /**
     * When a recording began, 0 = no telling.
     * @param startMs the master's count then, @param seconds how long it is
     * @param after it was not before this (the drive before it was over; 0 = no telling)
     * @param near an engine start heard at home (0 = none): of two starts the one that fits it,
     *             else the one that makes it the more recent
     */
    int64_t when(uint32_t startMs, uint32_t seconds, int64_t after, int64_t near, int64_t now) const {
        if (!now) return 0;
        int64_t best = 0;
        for (int i = 0; i < starts; i++) {
            const uint32_t ago = (uint32_t)((uint64_t)now * 1000u) - (i ? before : phase) - startMs;
            const int64_t t = now - ago / 1000;
            if (ago / 1000 + 120 < seconds || (after && t < after - 120)) continue;   // it would not be over yet, or came before the last
            const bool fits = near && away(t, near) < NEAR_S, fitted = near && best && away(best, near) < NEAR_S;
            if (!best || (fits != fitted ? fits : t > best)) best = t;
        }
        return best;
    }
private:
    static int64_t away(int64_t a, int64_t b) { return a > b ? a - b : b - a; }
};
