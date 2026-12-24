#pragma once
/**
 * @file Texts.h
 * @brief Small text helpers: bounded text, JSON, times as Home Assistant
 *        reads them. Header only, plain C++.
 */
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/** Text built into a buffer that is never written past; ok() says whether it all fitted. */
class TextOut {
public:
    TextOut(char *buf, size_t cap) : _b(buf), _cap(cap) { if (cap) buf[0] = '\0'; }
    TextOut &add(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        if (_n >= _cap) { _ok = false; return *this; }
        va_list ap;
        va_start(ap, fmt);
        const int w = vsnprintf(_b + _n, _cap - _n, fmt, ap);
        va_end(ap);
        if (w < 0 || (size_t)w >= _cap - _n) { _ok = false; _n = _cap ? _cap - 1 : 0; _b[_n] = '\0'; }
        else _n += (size_t)w;
        return *this;
    }
    /** @p s as a JSON string, its quotes with it. */
    TextOut &quoted(const char *s) {
        add("\"");
        for (; s && *s; s++) {
            const uint8_t c = (uint8_t)*s;
            if (c == '"' || c == '\\') add("\\%c", c);
            else if (c < 0x20)         add("\\u%04x", c);
            else                       add("%c", c);
        }
        return add("\"");
    }
    const char *text() const { return _b; }
    size_t size() const { return _n; }
    bool ok() const { return _ok; }

private:
    char *_b;
    size_t _cap, _n = 0;
    bool _ok = true;
};

/** A number as text: @p decimals of them, never "-0" nor "nan". @return false when it is no number. */
inline bool numberText(float v, uint8_t decimals, char *out, size_t cap, bool trim = false) {
    if (!isfinite(v)) return false;
    snprintf(out, cap, "%.*f", (int)decimals, (double)v);
    if (trim && strchr(out, '.')) {
        char *e = out + strlen(out);
        while (e > out && e[-1] == '0') *--e = '\0';
        if (e > out && e[-1] == '.') *--e = '\0';
    }
    if (out[0] == '-' && strspn(out + 1, "0.") == strlen(out + 1)) memmove(out, out + 1, strlen(out));
    return true;
}

/** Unix time as "2026-12-24T09:15:00+00:00". @return false when it is not known. */
inline bool timeText(int64_t at, char *out, size_t cap) {
    if (at < 1600000000) return false;
    const time_t t = (time_t)at;
    struct tm tmv;
    gmtime_r(&t, &tmv);
    return strftime(out, cap, "%Y-%m-%dT%H:%M:%S+00:00", &tmv) > 0;
}

/** FNV-1a: whether a text is the one last sent, without keeping it. */
inline uint32_t textHash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h ? h : 1;
}
