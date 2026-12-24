/**
 * @file MsClock.h
 * @brief millis() from micros(), for one task that keeps asking.
 */
#pragma once

#include <stdint.h>

/**
 * @brief The same as (uint32_t)(us / 1000), without the division.
 *
 * This chip divides 64 bits in software, a call into the ROM; the receive task
 * wants it for every frame, and the next frame comes a millisecond after the
 * last - that much more fits 32 bits.
 */
class MsClock {
public:
    uint32_t at(uint64_t us) {
        const uint64_t more = us - _us;
        if (more >= 0x80000000u) {                // the first time, or after half an hour
            const uint64_t ms = us / 1000;
            _ms = (uint32_t)ms;
            _us = ms * 1000;
        } else if (more >= 1000) {
            const uint32_t ms = (uint32_t)more / 1000;
            _ms += ms;
            _us += ms * 1000;
        }
        return _ms;
    }

private:
    uint64_t _us = 0;                 /**< Whole milliseconds, in microseconds... */
    uint32_t _ms = 0;                 /**< ...and in milliseconds.                */
};
