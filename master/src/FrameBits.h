/**
 * @file FrameBits.h
 * @brief A CAN frame's payload as two 32-bit words, and the fields in it.
 *
 * The receive task decodes some 4,000 signals a second and the learner reads
 * up to 400 fields for every reading it is given. Done on 64-bit words each of
 * them was a memcpy() and three 64-bit shifts, and on this chip those are calls
 * into the ROM. A frame's payload is loaded once instead, and a field (32 bits
 * at most) is read from the two words with the core's own shifts.
 */
#pragma once

#include <stdint.h>

/** @brief Bytes 0-3 and bytes 4-7, the first the lowest (Intel order). */
struct Payload {
    uint32_t lo, hi;
};

/** @brief The bits a payload of @p dlc bytes has. */
static inline Payload payloadMask(uint8_t dlc) {
    Payload m;
    m.lo = dlc >= 4 ? 0xFFFFFFFFu : (1u << (8 * dlc)) - 1;
    m.hi = dlc >= 8 ? 0xFFFFFFFFu : dlc > 4 ? (1u << (8 * (dlc - 4))) - 1 : 0;
    return m;
}

/** @brief The eight bytes at @p d; those past @p dlc read as zero. Byte by
 *         byte: the driver's frame has them at an odd address. */
static inline Payload payloadOf(const uint8_t *d, uint8_t dlc) {
    Payload p;
    p.lo = d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
    p.hi = d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
    if (dlc < 8) {
        const Payload m = payloadMask(dlc);
        p.lo &= m.lo;
        p.hi &= m.hi;
    }
    return p;
}

/**
 * @brief One bit field, unscaled and unsigned.
 *
 * Intel (little-endian): @p start is its lowest bit, counted from byte 0's
 * bit 0. Motorola (big-endian): @p start is its highest bit in DBC numbering
 * (bit 7 of byte 0 is 7, bit 7 of byte 1 is 15), the rest following towards
 * the later bytes. A Motorola field that runs off the end reads as zero.
 *
 * @param len 1 to 32 bits; @p start 0 to 63.
 */
static inline uint32_t fieldOf(const Payload &p, uint8_t start, uint8_t len, bool bigEndian) {
    uint32_t lo = p.lo, hi = p.hi;
    int shift = start;
    if (bigEndian) {
        lo = __builtin_bswap32(p.hi);            // the word with byte 0 the highest
        hi = __builtin_bswap32(p.lo);
        shift = 64 - ((start & ~7) + 7 - (start & 7)) - len;
        if (shift < 0) return 0;
    }
    const uint32_t v = shift >= 32 ? hi >> (shift - 32)
                     : shift       ? (lo >> shift) | (hi << (32 - shift))
                                   : lo;
    return len >= 32 ? v : v & ((1u << len) - 1);
}

/** @brief A field's raw reading as a signed one: its top bit is the sign. */
static inline int32_t signedField(uint32_t raw, uint8_t len) {
    const uint8_t up = (uint8_t)(32 - len);
    return (int32_t)(raw << up) >> up;
}
