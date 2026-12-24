#pragma once
/**
 * @file TelemetryListener.h
 * @brief What an ESP-NOW listener node keeps of the master's broadcasts: the
 *        latest value of every metric, each with when it came.
 *
 * Plain C++ - no Arduino - so nodes/test_host runs it on a PC. The master
 * sends a metric when it changes and at least every 300 ms, up to 28 to a
 * frame (MasterPacket.h, bursts); a value not heard for STALE_MS (1.5 s, as
 * the screens have it) is not known any more, though its last reading is kept
 * (a parked car's fuel level). A frame is taken only when its length matches
 * its count (telemetry_packet_valid), and a value only with its VALID flag.
 *
 * Not thread-safe: one task owns it. The ESP-NOW callback hands frames over
 * through EspNowFeed's queue, and the loop feeds them in here.
 */
#include <stddef.h>
#include <stdint.h>

#include "MasterPacket.h"

class TelemetryListener {
public:
    static constexpr size_t   MAX_METRICS = 192;   ///< Distinct metric ids kept: as many as the master has.
    static constexpr uint32_t STALE_MS    = 1500;  ///< Older than this: not known.

    /** One received frame. @return false when it is not a well-formed one. */
    bool ingest(const uint8_t *data, int len, uint32_t nowMs);

    /** One value that came another way than by radio: a recording's. */
    void set(uint16_t id, float value, uint32_t nowMs);

    /** The latest valid value of @p id, heard within @p maxAgeMs. */
    bool get(uint16_t id, float &value, uint32_t nowMs, uint32_t maxAgeMs = STALE_MS) const;
    /** The last valid value of @p id however old (and when it came). */
    bool last(uint16_t id, float &value, uint32_t *atMs = nullptr) const;
    /** Every value there is, by slot (0 .. size() - 1), in the order they were
     *  first heard. @return false when its last reading was not a valid one. */
    bool slot(size_t i, uint16_t &id, float &value, uint32_t &atMs) const;

    /** A frame came within @p ms of @p nowMs. */
    bool heardWithin(uint32_t nowMs, uint32_t ms) const {
        return _heard && nowMs - _lastFrameMs <= ms;   // the stamp first, then the clock
    }
    bool     heard()       const { return _heard; }
    uint32_t lastFrameMs() const { return _lastFrameMs; }
    uint32_t frames()      const { return _frames; }
    uint32_t badFrames()   const { return _bad; }
    uint32_t seqGaps()     const { return _gaps; }
    size_t   size()        const { return _n; }

private:
    struct Slot { uint16_t id; uint8_t flags; float value; uint32_t atMs; };
    const Slot *find(uint16_t id) const;
    void put(uint16_t id, float value, uint8_t flags, uint32_t nowMs);
    Slot     _slot[MAX_METRICS] = {};
    size_t   _n = 0;
    uint32_t _lastFrameMs = 0, _frames = 0, _bad = 0, _gaps = 0, _lastSeq = 0;
    bool     _heard = false, _haveSeq = false;
};
