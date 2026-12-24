/** @file Picture.cpp  See Picture.h. */
#include "Picture.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr float W = 640, ROAD_H = 330, STRIP_Y = 372, STRIP_H = 70, H = 480, PAD = 34;
/* Slow to fast, on the dark ground. */
constexpr int CLASSES = 5;
const char *const SHADE[CLASSES] = {"#1d5a6e", "#17849f", "#0fb3d0", "#00e5ff", "#c4f9ff"};

struct Pen {
    PictureSink *out;
    size_t n = 0;
    explicit Pen(PictureSink *o) : out(o) {}
    void put(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        char b[200];
        va_list ap;
        va_start(ap, fmt);
        int w = vsnprintf(b, sizeof b, fmt, ap);
        va_end(ap);
        if (w < 0) return;
        if ((size_t)w >= sizeof b) w = sizeof b - 1;
        n += (size_t)w;
        if (out) out->write(b, (size_t)w);
    }
};

/** 1, 2 or 5 times a power of ten: the largest not over @p v. */
float niceBelow(float v) {
    const float p = powf(10, floorf(log10f(v)));
    const float m = v / p;
    return (m >= 5 ? 5 : m >= 2 ? 2 : 1) * p;
}

void road(Pen &p, const Track &t) {
    /* Turned so that its longest way lies across the picture, the start on the left. */
    double mx = 0, my = 0, sxx = 0, syy = 0, sxy = 0;
    for (size_t i = 0; i < t.n; i++) { mx += t.px[i]; my += t.py[i]; }
    mx /= t.n;
    my /= t.n;
    for (size_t i = 0; i < t.n; i++) {
        const double x = t.px[i] - mx, y = t.py[i] - my;
        sxx += x * x; syy += y * y; sxy += x * y;
    }
    const float a = 0.5f * atan2f((float)(2 * sxy), (float)(sxx - syy));
    float c = cosf(a), s = sinf(a);
    auto across = [&](size_t i) { return (t.px[i] - (float)mx) * c + (t.py[i] - (float)my) * s; };
    auto up = [&](size_t i) { return (t.py[i] - (float)my) * c - (t.px[i] - (float)mx) * s; };
    if (across(0) > across(t.n - 1)) { c = -c; s = -s; }
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (size_t i = 0; i < t.n; i++) {
        const float x = across(i), y = up(i);
        x0 = fminf(x0, x); x1 = fmaxf(x1, x); y0 = fminf(y0, y); y1 = fmaxf(y1, y);
    }
    const float scale = fminf((W - 2 * PAD) / fmaxf(1, x1 - x0), (ROAD_H - 2 * PAD) / fmaxf(1, y1 - y0));
    const float ox = (W - (x1 - x0) * scale) / 2 - x0 * scale, oy = (ROAD_H + (y1 - y0) * scale) / 2 + y0 * scale;
    auto X = [&](size_t i) { return (double)(across(i) * scale + ox); };
    auto Y = [&](size_t i) { return (double)(oy - up(i) * scale); };
    uint8_t top = 1;
    for (size_t i = 0; i < t.n; i++) if (t.pv[i] > top) top = t.pv[i];
    auto shade = [&](size_t i) { const int k = t.pv[i] * CLASSES / (top + 1); return k < CLASSES ? k : CLASSES - 1; };
    p.put("<g fill=\"none\" stroke-width=\"5\" stroke-linecap=\"round\" stroke-linejoin=\"round\">");
    for (size_t i = 0; i + 1 < t.n;) {                 // one line for each run at like speed
        const int k = shade(i + 1);
        p.put("<path stroke=\"%s\" d=\"M%.1f %.1f", SHADE[k], X(i), Y(i));
        do {
            i++;
            p.put("L%.1f %.1f", X(i), Y(i));
        } while (i + 1 < t.n && shade(i + 1) == k);
        p.put("\"/>");
    }
    p.put("</g>");
    p.put("<circle cx=\"%.1f\" cy=\"%.1f\" r=\"8\" fill=\"#69f0ae\" stroke=\"#0e151b\" stroke-width=\"3\"/>", X(0), Y(0));
    p.put("<circle cx=\"%.1f\" cy=\"%.1f\" r=\"8\" fill=\"#ff5252\" stroke=\"#0e151b\" stroke-width=\"3\"/>", X(t.n - 1), Y(t.n - 1));
    /* How long a stretch of it is. */
    const float metres = niceBelow(160.0f / (scale / t.unit));
    const float px = metres * scale / t.unit;
    p.put("<path stroke=\"#9aa7b0\" stroke-width=\"2\" fill=\"none\" d=\"M%.0f 326v6h%.1fv-6\"/>", (double)(W - PAD - px), (double)px);
    if (metres >= 1000) p.put("<text x=\"%.1f\" y=\"322\" text-anchor=\"middle\">%.0f km</text>", (double)(W - PAD - px / 2), (double)(metres / 1000));
    else                p.put("<text x=\"%.1f\" y=\"322\" text-anchor=\"middle\">%.0f m</text>", (double)(W - PAD - px / 2), (double)metres);
    p.put("<circle cx=\"%.0f\" cy=\"326\" r=\"5\" fill=\"#69f0ae\"/><text x=\"%.0f\" y=\"331\">start</text>", (double)PAD, (double)(PAD + 10));
    p.put("<circle cx=\"%.0f\" cy=\"326\" r=\"5\" fill=\"#ff5252\"/><text x=\"%.0f\" y=\"331\">end</text>", (double)(PAD + 62), (double)(PAD + 72));
}

void strip(Pen &p, const Track &t, float y) {
    uint8_t top = 1;
    for (size_t i = 0; i < t.speeds; i++) if (t.v[i] > top) top = t.v[i];
    const float full = fmaxf(20, ceilf(top / 20.0f) * 20), w = W - 2 * PAD, base = y + STRIP_H;
    const float step = w / (float)(t.speeds > 1 ? t.speeds - 1 : 1);
    p.put("<path fill=\"#00e5ff\" fill-opacity=\".16\" d=\"M%.0f %.1f", (double)PAD, (double)base);
    for (size_t i = 0; i < t.speeds; i++) p.put("L%.1f %.1f", (double)(PAD + i * step), (double)(base - t.v[i] / full * STRIP_H));
    p.put("L%.0f %.1fZ\"/><path fill=\"none\" stroke=\"#00e5ff\" stroke-width=\"2\" d=\"", (double)(W - PAD), (double)base);
    for (size_t i = 0; i < t.speeds; i++)
        p.put("%s%.1f %.1f", i ? "L" : "M", (double)(PAD + i * step), (double)(base - t.v[i] / full * STRIP_H));
    p.put("\"/><path stroke=\"#2a3a44\" d=\"M%.0f %.1fh%.0f\"/>", (double)PAD, (double)base, (double)w);
    p.put("<text x=\"%.0f\" y=\"%.1f\">%.0f km/h</text>", (double)PAD, (double)(y - 5), (double)full);
    const float minutes = t.speeds * t.speedEvery / 60.0f;
    if (minutes >= 1) {
        const float every = fmaxf(1, niceBelow(fmaxf(1, minutes / 3)));
        for (float m = 0; m <= minutes + 0.01f; m += every)
            p.put("<text x=\"%.1f\" y=\"%.1f\" text-anchor=\"middle\">%.0f</text>", (double)(PAD + m / minutes * w), (double)(base + 18), (double)m);
        p.put("<text x=\"%.0f\" y=\"%.1f\" text-anchor=\"end\">min</text>", (double)(W - 4), (double)(base + 18));
    }
}
}  // namespace

size_t drawPicture(const Track &t, const Drive &d, PictureSink *out) {
    Pen p(out);
    const bool line = t.n >= 3 && t.turned > 50 && !(d.flags & Drive::BLIND), speeds = t.speeds >= 2;
    const float top = line ? 0 : ROAD_H - 10, height = H - top;
    p.put("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 %.0f %.0f %.0f\" font-family=\"Roboto,Arial,sans-serif\" font-size=\"14\" fill=\"#9aa7b0\">",
          (double)top, (double)W, (double)height);
    p.put("<rect y=\"%.0f\" width=\"%.0f\" height=\"%.0f\" fill=\"#0e151b\"/>", (double)top, (double)W, (double)height);
    if (line) road(p, t);
    if (speeds) strip(p, t, STRIP_Y);
    if (!line && !speeds) p.put("<text x=\"%.0f\" y=\"400\" text-anchor=\"middle\">No drive yet</text>", (double)(W / 2));
    p.put("</svg>");
    return p.n;
}
