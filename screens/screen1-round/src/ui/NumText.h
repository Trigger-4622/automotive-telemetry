/**
 * @file NumText.h
 * @brief Numbers as text, for figures that change thirty times a second.
 *
 * printf's "%.1f" works in doubles, which neither board's chip has (the round
 * one has no FPU at all): some 10,000 instructions a figure, 0.1 ms, for each
 * value on the page at every tick. Rounded to a whole number of its last digit
 * first, the rest is a handful of divisions. Within a hundredth of a digit of
 * the middle between two, where the rounding could come out the other way,
 * printf is asked: the text is always the one it would have written - but for
 * "-0", which is "0".
 */
#pragma once

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/** @brief The most a value may count in its last digit for the short way: a
 *         float tells two of them a hundredth apart up to there. */
static constexpr float NUM_TEXT_MAX = 131072.0f;

/** @brief 10^@p dec. */
inline float numTen(unsigned dec) {
    static const float TEN[7] = {1.0f, 10.0f, 100.0f, 1e3f, 1e4f, 1e5f, 1e6f};
    return TEN[dec < 7 ? dec : 6];
}

/**
 * @brief @p v with @p dec decimals.
 * @param plus Write a '+' before what is not below zero, as "%+.1f" does.
 * @return How many characters (0 where @p n is too small for the short way).
 */
inline int numText(char *out, size_t n, float v, unsigned dec, bool plus = false) {
    const float t = v * numTen(dec);
    if (dec <= 6 && fabsf(t) < NUM_TEXT_MAX && n >= 12) {     // (also false for NaN)
        const int32_t q = (int32_t)lroundf(t);
        if (fabsf(t - (float)q) < 0.49f) {
            uint32_t a = (uint32_t)(q < 0 ? -q : q);
            char rev[12];
            int k = 0;
            for (unsigned d = 0; d < dec; d++, a /= 10) rev[k++] = (char)('0' + a % 10);
            if (dec) rev[k++] = '.';
            do { rev[k++] = (char)('0' + a % 10); a /= 10; } while (a);
            int len = 0;
            if (q < 0) out[len++] = '-';
            else if (plus) out[len++] = '+';
            while (k) out[len++] = rev[--k];
            out[len] = '\0';
            return len;
        }
    }
    int len = snprintf(out, n, plus ? "%+.*f" : "%.*f", (int)dec, (double)v);
    if (n && out[0] == '-' && !out[1 + strspn(out + 1, "0.")]) {
        if (plus) out[0] = '+';
        else { memmove(out, out + 1, strlen(out)); len--; }
    }
    return len;
}

/**
 * @brief Whether a value would still read as it did: @p step holds the whole
 *        number of its last digit it was shown as. Moves it on where not.
 *
 * A figure on a gauge glides: most of its ticks change nothing one can read.
 */
inline bool numReadsSame(float v, unsigned dec, float &step) {
    const float t = v * numTen(dec);
    if (!(fabsf(t) < NUM_TEXT_MAX)) { step = NAN; return false; }
    if (fabsf(t - step) < 0.49f) return true;                 // never for a NaN
    const float q = roundf(t);
    step = fabsf(t - q) < 0.49f ? q : NAN;     // in the middle printf decides: ask again next time
    return false;
}

/** @brief A line of text put together piece by piece: words and figures. */
class NumLine {
public:
    NumLine(char *out, size_t cap) : _out(out), _cap(cap) { _out[0] = '\0'; }
    NumLine &operator<<(const char *words) {
        while (*words && _n + 1 < _cap) _out[_n++] = *words++;
        _out[_n] = '\0';
        return *this;
    }
    /** @brief @p v with @p dec decimals (see numText). */
    NumLine &num(float v, unsigned dec, bool plus = false) {
        char t[48];
        numText(t, sizeof t, v, dec, plus);
        return *this << t;
    }

private:
    char  *_out;
    size_t _cap, _n = 0;
};
