/**
 * @file LastSecond.h
 * @brief The samples of the last second: their mean and their slope, kept as
 *        they come and go.
 */
#pragma once

#include <stdint.h>

/**
 * @brief The samples of the last second and their sums, for a mean and a
 *        least-squares slope (the G-meter's and the attitude indicator's).
 *
 * Both used to be added up afresh at every broadcast, in doubles, which this
 * chip has no instructions for: more than half of all the broadcaster's work.
 * The sums are kept instead, as samples come and go, and in integers - a
 * sample in 2^-30 of its unit, its time in milliseconds from the newest one's
 * - so that what went in comes off exactly and nothing drifts. (A steady
 * speed's slope is now 0 and not some 1e-16 of rounding, another at each
 * pass, that was sent to the displays as a change: `last_second`.)
 *
 * One copy of its code for the three there are: run fifty times a second, it
 * is fetched from the flash each time anew.
 */
class LastSecond {
public:
    struct Sample { uint32_t t; float v; };
    /** @param room Where @p n samples go. */
    constexpr LastSecond(Sample *room, int n) : _s(room), _n(n) {}

    int count() const { return _k; }
    /** When the oldest one was taken; the newest one ever. */
    uint32_t oldest() const { return _s[_tail].t; }
    uint32_t newest() const { return _at; }

    void clear() { _k = _tail = 0; _t1 = _tt = 0; _x = _tx = 0; }

    /** A sample taken at @p stamp - not again if it is the last one.
     *  @return true when the samples are others than before. */
    bool __attribute__((noinline)) update(uint32_t now, uint32_t stamp, float v) {
        const bool gone = expire(now);
        if (stamp == _at) return gone;
        if (_k == _n) drop();
        const int32_t by = _k ? (int32_t)(stamp - _at) : 0;  // times count from the newest one's
        _tx -= by * _x;
        _tt += by * (_k * by - 2 * _t1);
        _t1 -= _k * by;
        _at = stamp;
        int i = _tail + _k;
        if (i >= _n) i -= _n;
        _s[i].t = stamp;
        _s[i].v = v;
        _k++;
        _x += fixed(v);
        expire(now);                                         // it may be a second old itself
        return true;
    }

    /** Out with what is more than a second old at @p now. @return true if any was. */
    bool __attribute__((noinline)) expire(uint32_t now) {
        const int had = _k;
        while (_k && now - _s[_tail].t > 1000) drop();
        return _k != had;
    }

    float __attribute__((noinline)) mean() const { return (float)_x * (1.0f / ONE) / (float)_k; }

    /** Units a second; @p ok false when the samples are all of one moment. */
    double __attribute__((noinline)) slope(bool &ok) const {
        const int64_t den = (int64_t)_k * _tt - (int64_t)_t1 * _t1;
        ok = den > 0;
        return ok ? (double)(_k * _tx - _t1 * _x) * (1000.0 / ONE) / (double)den : 0.0;
    }

private:
    static constexpr float ONE = 1073741824.0f;              // 2^30
    /** Exact for a float of 0.008 and up, and to 1e-9 below. */
    static int64_t __attribute__((noinline)) fixed(float v) {
        return (int64_t)((v < -1000.0f ? -1000.0f : v > 1000.0f ? 1000.0f : v) * ONE);
    }
    /** The oldest one goes. */
    void __attribute__((noinline)) drop() {
        const int32_t t = (int32_t)(_s[_tail].t - _at);
        const int64_t x = fixed(_s[_tail].v);
        _x  -= x;
        _tx -= t * x;
        _t1 -= t;
        _tt -= t * t;
        if (++_tail == _n) _tail = 0;
        _k--;
    }

    Sample  *_s;
    int      _n;
    int      _k = 0, _tail = 0;
    uint32_t _at = 0;                     /**< The newest one's stamp, kept when it has gone. */
    int32_t  _t1 = 0, _tt = 0;            /**< Sums of time and of its square...    */
    int64_t  _x = 0, _tx = 0;             /**< ...of the samples, and of time x sample. */
};
