/**
 * @file HealthViews.cpp
 * @brief The pages about the car's health - see HealthViews.h.
 */
#include "HealthViews.h"

#include <ctype.h>
#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "CarBook.h"
#include "MasterPacket.h"
#include "NumText.h"
#include "Palette.h"
#include "SelfTests.h"

void (*healthSays)(const char *, int, int) = nullptr;

/** The most parts a page has: the engine map's; and one more number, for where they all lie. */
static constexpr int PARTS = 48;
/** How often a page looks for what changed [ms]. */
static constexpr uint32_t LOOK_MS = 200;

static constexpr const char *DEG = "\xC2\xB0";

static const lv_font_t *font(int px) { return uiThemeFont(px, false); }
static const lv_font_t *digits(int px) { return uiThemeFont(px, true); }
static int lineOf(const lv_font_t *f) { return lv_font_get_line_height(f); }
static int widthOf(const char *t, const lv_font_t *f, int space = 0) {
    return lv_txt_get_width(t, (uint32_t)strlen(t), f, (lv_coord_t)space, LV_TEXT_FLAG_EXPAND);
}

/** @p a towards @p b, @p t of the way. */
static uint32_t blend(uint32_t a, uint32_t b, float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    uint32_t out = 0;
    for (int s = 16; s >= 0; s -= 8) {
        const int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        out |= (uint32_t)(x + (int)lroundf((float)(y - x) * t)) << s;
    }
    return out;
}

/* ═════════════════════════════════ the pen ═════════════════════════════════ */

/**
 * @brief Draws a page, or tells which of its parts would look different.
 *
 * A page is described part by part. While LVGL draws an area, the parts that
 * touch it are drawn. In between, the same description goes into a number a
 * part - its texts, colours and places - and a part whose number is another
 * than before is drawn again: whatever is described cannot be left standing.
 */
class Pen {
public:
    /** Drawing: @p x, @p y is the page's corner. */
    Pen(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y) : _ctx(ctx), _x(x), _y(y) {}
    /** Looking for what changed since @p prints. */
    Pen(lv_obj_t *obj, uint32_t *prints) : _obj(obj), _prints(prints) {}
    ~Pen() {
        close();
        // Laid out another way: what stood elsewhere before must go.
        if (_obj && _prints[PARTS] != _shape) {
            _prints[PARTS] = _shape;
            lv_obj_invalidate(_obj);
        }
    }

    /** @brief What follows lies in this box. @return Whether it is wanted. */
    bool part(int x, int y, int w, int h) {
        const lv_area_t a = area(x, y, w, h);
        if (!_obj) return _lv_area_is_on(&a, _ctx->clip_area);
        close();
        _n++;
        _box = a;
        _sum = 2166136261u;
        for (int v : {x, y, w, h}) _shape = (_shape ^ (uint32_t)v) * 16777619u;
        return true;
    }

    /** @brief One line of text in a box @p w wide, its top at @p y. */
    void text(int x, int y, int w, lv_text_align_t align, const lv_font_t *f, uint32_t rgb, const char *t,
              int space = 0) {
        if (!t[0]) return;
        if (_obj) {
            fold(x); fold(y); fold(w); fold(align); fold(rgb); fold(space);
            fold((uint32_t)(uintptr_t)f);
            for (const char *p = t; *p; p++) fold((uint8_t)*p);
            if (healthSays) healthSays(t, widthOf(t, f, space), w);
            return;
        }
        const lv_area_t a = area(x, y, w, lineOf(f));
        if (!_lv_area_is_on(&a, _ctx->clip_area)) return;
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d);
        d.font = f;
        d.color = lv_color_hex(rgb);
        d.align = align;
        d.letter_space = (lv_coord_t)space;
        d.flag = LV_TEXT_FLAG_EXPAND;            // one line, whatever its width
        lv_draw_label(_ctx, &d, &a, t, nullptr);
    }
    /** @brief ...its middle at @p yc. */
    void mid(int x, int yc, int w, lv_text_align_t align, const lv_font_t *f, uint32_t rgb, const char *t,
             int space = 0) {
        text(x, yc - lineOf(f) / 2, w, align, f, rgb, t, space);
    }

    void box(int x, int y, int w, int h, uint32_t rgb, int radius = 0, int border = 0, uint32_t borderRgb = 0,
             lv_opa_t opa = LV_OPA_COVER) {
        if (w <= 0 || h <= 0) return;
        if (_obj) {
            fold(x); fold(y); fold(w); fold(h); fold(rgb); fold(radius); fold(border); fold(borderRgb); fold(opa);
            return;
        }
        const lv_area_t a = area(x, y, w, h);
        if (!_lv_area_is_on(&a, _ctx->clip_area)) return;
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = (lv_coord_t)radius;
        d.bg_color = lv_color_hex(rgb);
        d.bg_opa = opa;
        d.border_width = (lv_coord_t)border;
        d.border_color = lv_color_hex(borderRgb);
        d.border_opa = LV_OPA_COVER;
        lv_draw_rect(_ctx, &d, &a);
    }
    void disc(int cx, int cy, int r, uint32_t rgb) { box(cx - r, cy - r, 2 * r, 2 * r, rgb, LV_RADIUS_CIRCLE); }
    void ring(int cx, int cy, int r, int width, uint32_t rgb) {
        box(cx - r, cy - r, 2 * r, 2 * r, 0, LV_RADIUS_CIRCLE, width, rgb, LV_OPA_TRANSP);
    }

    void line(int x0, int y0, int x1, int y1, int width, uint32_t rgb, bool round = true) {
        if (_obj) { fold(x0); fold(y0); fold(x1); fold(y1); fold(width); fold(rgb); return; }
        const int m = width / 2 + 1;
        const lv_area_t a = area(LV_MIN(x0, x1) - m, LV_MIN(y0, y1) - m, LV_ABS(x1 - x0) + 2 * m + 1,
                                 LV_ABS(y1 - y0) + 2 * m + 1);
        if (!_lv_area_is_on(&a, _ctx->clip_area)) return;
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.color = lv_color_hex(rgb);
        d.width = (lv_coord_t)width;
        d.round_start = d.round_end = round;
        const lv_point_t p = {(lv_coord_t)(x0 + _x), (lv_coord_t)(y0 + _y)};
        const lv_point_t q = {(lv_coord_t)(x1 + _x), (lv_coord_t)(y1 + _y)};
        lv_draw_line(_ctx, &d, &p, &q);
    }

private:
    lv_area_t area(int x, int y, int w, int h) const {
        return {(lv_coord_t)(x + _x), (lv_coord_t)(y + _y), (lv_coord_t)(x + _x + w - 1), (lv_coord_t)(y + _y + h - 1)};
    }
    void fold(uint32_t v) { _sum = (_sum ^ v) * 16777619u; }
    void close() {
        if (!_obj || _n < 0 || _n >= PARTS || _prints[_n] == _sum) return;
        _prints[_n] = _sum;
        lv_area_t a;                             // the box lies on the page, the page on the screen
        lv_obj_get_coords(_obj, &a);
        lv_area_move(&_box, a.x1, a.y1);
        lv_obj_invalidate_area(_obj, &_box);
    }

    lv_draw_ctx_t *_ctx = nullptr;
    lv_coord_t _x = 0, _y = 0;
    lv_obj_t *_obj = nullptr;
    uint32_t *_prints = nullptr;
    int       _n = -1;
    lv_area_t _box = {};
    uint32_t  _sum = 0, _shape = 2166136261u;
};

/** @brief A page: what it shows, and how it is drawn. */
struct HealthFace {
    int      w = 0, h = 0;
    bool     wide = false, miles = false, fahrenheit = false;
    char     title[28] = "";
    uint32_t print[PARTS + 1] = {};

    virtual ~HealthFace() {}
    /** Take what there is to show from the book and the store. */
    virtual void look(uint32_t now) = 0;
    /** Describe the page: from what look() took, and nothing else - it is
     *  drawn in pieces, at any time after. */
    virtual void paint(Pen &p) const = 0;
    virtual bool tap() { return false; }

    /** The heading; on the wide panel @p more follows it on the same line. */
    void heading(Pen &p, const char *more, uint32_t rgb) const {
        if (wide) {
            const lv_font_t *f = font(14);
            const int tw = title[0] ? widthOf(title, f, 1) + 16 : 0;
            if (p.part(14, 8, 320, 20)) {
                p.text(14, 10, 320, LV_TEXT_ALIGN_LEFT, f, uiMuted(), title, 1);
                p.text(14 + tw, 10, 320 - tw, LV_TEXT_ALIGN_LEFT, f, rgb, more, 1);
            }
        } else {
            if (p.part(50, 20, 140, 34)) {
                p.text(50, 20, 140, LV_TEXT_ALIGN_CENTER, font(14), uiAccent(), title);
                p.text(50, 38, 140, LV_TEXT_ALIGN_CENTER, font(12), rgb, more);
            }
        }
    }
    const char *far() const { return miles ? "mi" : "km"; }
    float dist(float km) const { return miles ? km * 0.621371f : km; }
};

static void upper(char *out, size_t n, const char *in) {
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) out[i] = (char)toupper((unsigned char)in[i]);
    out[i] = 0;
}

/* ══════════════════════════════ the engine map ═════════════════════════════ */

struct MapFace : HealthFace {
    EngineMap m;
    int       at = -1;
    MapLayer  layer = MapLayer::Fuel;       /**< The one described...                    */
    MapLayer  next  = MapLayer::Fuel;       /**< ...and from the next look on.           */

    void look(uint32_t) override { m = Book.map(); at = Book.mapAt(); layer = next; }
    bool tap() override {
        next = next == MapLayer::Fuel ? MapLayer::Knock : next == MapLayer::Knock ? MapLayer::Misfires : MapLayer::Fuel;
        return true;
    }

    /** A cell's figure and how much it matters, 0 to 1. @return false: nothing seen there. */
    bool figure(const MapCell &c, char *out, size_t n, float &heat, uint32_t &hot) const {
        hot = uiWarn();
        switch (layer) {
            case MapLayer::Fuel: {
                if (c.secs < MAP_SHOW_S) return false;
                numText(out, n, c.corr, 0);
                const float a = fabsf(c.corr);
                heat = a < 4 ? 0 : 0.12f + (a - 4) / 9.0f;
                if (a >= 20) hot = uiCrit();
                return true;
            }
            case MapLayer::Knock:
                if (c.secs < MAP_SHOW_S && !c.knock) return false;
                numText(out, n, -c.knock / 100.0f, c.knock ? 1 : 0);
                heat = c.knock > -100 ? 0 : 0.12f + (-c.knock - 100) / 500.0f;
                return true;
            default:
                if (c.secs < MAP_SHOW_S && !c.misfires) return false;
                snprintf(out, n, "%u", (unsigned)c.misfires);
                heat = c.misfires ? 0.35f + c.misfires / 40.0f : 0;
                hot = uiCrit();
                return true;
        }
    }

    void paint(Pen &p) const override {
        static const char *const LAYER[] = {"FUEL CORRECTION %", "TIMING PULLED \xC2\xB0", "MISFIRES"};
        heading(p, LAYER[(int)layer], uiText());

        const int gx = wide ? 60 : 50, gy = wide ? 36 : 58, cw = wide ? 82 : 32, ch = wide ? 30 : 19;
        const int gap = wide ? 4 : 2;
        const lv_font_t *f = font(wide ? 18 : 12), *small = font(wide ? 14 : 12);
        char t[40];
        for (int row = 0; row < MAP_ROWS; row++) {
            for (int col = 0; col < MAP_COLS; col++) {
                const int r = MAP_ROWS - 1 - row, x = gx + col * cw, y = gy + row * ch, w = cw - gap, h = ch - gap;
                if (!p.part(x, y, w, h)) continue;
                const MapCell &c = m.cell[r][col];
                float heat = 0;
                uint32_t hot = 0;
                const bool seen = figure(c, t, sizeof t, heat, hot);
                const bool here = r * MAP_COLS + col == at;
                const uint32_t ground = blend(uiCard(), hot, heat);
                p.box(x, y, w, h, seen ? ground : uiPanel(), wide ? 4 : 3, here ? 2 : 1, here ? uiText() : uiLineSoft());
                // A misfire marks its cell on the other layers too.
                const int dots = layer == MapLayer::Misfires || !c.misfires ? 0 : wide ? (c.times > 2 ? 3 : c.times) : 1;
                const int dw = wide ? dots * 13 : 0;
                if (seen) {
                    const uint32_t ink = heat > 0.55f && hot != uiCrit() ? uiWarnText() : heat ? uiText() : uiTextDim();
                    p.mid(x + 2, y + h / 2, w - 4 - (dw ? dw + 4 : 0), LV_TEXT_ALIGN_CENTER, f, ink, t);
                }
                for (int k = 0; k < dots; k++) {
                    if (wide) {
                        const int dx = x + w - 11 - k * 13;
                        p.disc(dx, y + h / 2, 6, uiBg());
                        p.disc(dx, y + h / 2, 5, uiCrit());
                    } else {
                        p.disc(x + w - 4, y + 4, 3, uiCrit());
                    }
                }
            }
        }

        // The scales: a figure stands at the line where its band begins.
        if (p.part(wide ? 6 : 16, gy, gx - (wide ? 12 : 20), MAP_ROWS * ch)) {
            const int lx = wide ? 6 : 16, lw = gx - lx - (wide ? 8 : 5);
            for (int r = 1; r < MAP_ROWS; r++) {
                numText(t, sizeof t, r * m.step, 0);
                p.mid(lx, gy + (MAP_ROWS - r) * ch - gap / 2, lw, LV_TEXT_ALIGN_RIGHT, small, uiMuted(), t);
            }
            // (METRIC_ID_ENGINE_LOAD and its like are in per cent.)
            p.text(lx, gy + MAP_ROWS * ch - gap - lineOf(small), lw, LV_TEXT_ALIGN_RIGHT, small, uiDim(),
                   m.metric == METRIC_ID_TORQUE_NM || m.metric == METRIC_ID_TORQUE_REQ_NM ? "Nm" : "%");
        }
        const int sy = gy + MAP_ROWS * ch + (wide ? 1 : 0);
        if (p.part(gx, sy, MAP_COLS * cw, lineOf(small) + 2)) {
            for (int c = 1; c < MAP_COLS; c++) {
                NumLine o(t, sizeof t);
                const float rpm = MAP_RPM[c - 1];          // "1.5k" where four digits have no room
                if (wide) o.num(rpm, 0);
                else      o.num(rpm / 1000, fmodf(rpm, 1000) > 0 ? 1 : 0) << "k";
                const int tw = wide ? 48 : cw;
                p.text(gx + c * cw - gap / 2 - tw / 2, sy, tw, LV_TEXT_ALIGN_CENTER, small, uiMuted(), t);
            }
            if (wide) p.text(gx + MAP_COLS * cw - 44, sy, 40, LV_TEXT_ALIGN_RIGHT, small, uiDim(), "rpm");
        }

        const int ly = wide ? 240 : 188;
        if (wide) {
            if (p.part(14, ly, 456, 18)) {
                legend(p, 14, ly, 300, small);
                static const char *const NEXT[] = {"TAP: TIMING PULLED", "TAP: MISFIRES", "TAP: FUEL CORRECTION"};
                p.text(300, ly, 170, LV_TEXT_ALIGN_RIGHT, small, uiDim(), NEXT[(int)layer]);
            }
        } else if (p.part(44, ly, 152, 32)) {
            legend(p, 44, ly, 152, small);
        }
    }

    void legend(Pen &p, int x, int y, int w, const lv_font_t *f) const {
        char t[48];
        NumLine o(t, sizeof t);
        int cylinders = 0;
        for (int c = 0; c < 4; c++) cylinders += m.misfires[c] > 0;
        if (cylinders) {
            o << (wide ? "MISFIRES: " : "");
            for (int c = 0, k = 0; c < 4; c++) {
                if (!m.misfires[c]) continue;
                if (k++) o << ", ";
                o << (cylinders == 1 ? "CYL " : "C");
                o.num((float)(c + 1), 0) << (cylinders == 1 ? ": " : ":");
                o.num(m.misfires[c], 0);
            }
        } else {
            o << "NO MISFIRES";
        }
        char d[24];
        NumLine l(d, sizeof d);
        l << (wide ? "    IN " : "IN ");
        l.num(dist(m.km), m.km < 10 ? 1 : 0) << " " << far();
        if (wide) {
            if (cylinders) p.disc(x + 5, y + lineOf(f) / 2, 5, uiCrit());
            const int tx = x + (cylinders ? 16 : 0), tw = widthOf(t, f);
            p.text(tx, y, w - (tx - x), LV_TEXT_ALIGN_LEFT, f, cylinders ? uiText() : uiMuted(), t);
            p.text(tx + tw, y, w - (tx - x) - tw, LV_TEXT_ALIGN_LEFT, f, uiDim(), d);
        } else {
            const int tw = widthOf(t, f), dw = cylinders ? 12 : 0;
            if (cylinders) p.disc(x + (w - tw - dw) / 2 + 3, y + lineOf(f) / 2, 3, uiCrit());
            p.text(x + dw, y, w - dw, LV_TEXT_ALIGN_CENTER, f, cylinders ? uiText() : uiMuted(), t);
            p.text(x, y + 15, w, LV_TEXT_ALIGN_CENTER, f, uiDim(), d);
        }
    }
};

/* ═══════════════════════════════ the battery ═══════════════════════════════ */

struct BatteryFace : HealthFace {
    BatteryBook b;

    void look(uint32_t) override { b = Book.battery(); }

    void paint(Pen &p) const override {
        static const char *const MODE[] = {"HIGH", "EXTRA HIGH", "LOW", "MEDIUM"};
        char t[40];
        t[0] = 0;
        if (b.mode >= 0 && b.mode < 4) { NumLine o(t, sizeof t); o << (wide ? "ALTERNATOR " : "ALT. ") << MODE[b.mode]; }
        heading(p, t, uiMuted());

        // The big figure: the current, or without one the voltage.
        const bool amps = b.ampsOk, volts = !amps && b.voltsOk;
        const uint32_t in = uiOk(), out = uiWarn();
        const char *unit = amps ? "A" : volts ? "V" : "";
        uint32_t rgb = uiDim();
        const char *word = "NOT KNOWN YET";
        if (amps) {
            const long a = lroundf(b.amps);
            snprintf(t, sizeof t, "%+ld", a);
            if (!a) strlcpy(t, "0", sizeof t);
            rgb = a > 0 ? in : a < 0 ? out : uiText();
            word = a > 0 ? "GOING IN" : a < 0 ? "GOING OUT" : "NEITHER IN NOR OUT";
        } else if (volts) {
            numText(t, sizeof t, b.volts, 1);
            rgb = b.volts >= 13.0f ? in : b.volts >= 12.0f ? uiText() : out;
            word = b.volts >= 13.0f ? "CHARGING" : "NOT CHARGING";
        } else {
            strlcpy(t, "--", sizeof t);
        }
        const lv_font_t *big = digits(wide ? 96 : 48), *u = font(wide ? 32 : 20), *w1 = font(wide ? 18 : 12);
        const int bh = lineOf(big);
        if (wide) {
            if (p.part(14, 34, 246, 108)) {
                const int tw = widthOf(t, big), ty = 34 + (84 - bh) / 2;
                p.text(14, ty, 246, LV_TEXT_ALIGN_LEFT, big, rgb, t);
                p.text(14 + tw + 8, ty + bh - lineOf(u) - 4, 238 - tw, LV_TEXT_ALIGN_LEFT, u, uiMuted(), unit);
                p.text(16, 122, 238, LV_TEXT_ALIGN_LEFT, w1, uiTextDim(), word);
            }
        } else if (p.part(40, 54, 160, 66)) {
            const int tw = widthOf(t, big), uw = unit[0] ? widthOf(unit, u) + 5 : 0, x = 120 - (tw + uw) / 2;
            p.text(x, 54, tw, LV_TEXT_ALIGN_LEFT, big, rgb, t);
            p.text(x + tw + 5, 54 + bh - lineOf(u) - 5, uw, LV_TEXT_ALIGN_LEFT, u, uiMuted(), unit);
            p.text(40, 104, 160, LV_TEXT_ALIGN_CENTER, w1, uiTextDim(), word);
        }

        // Beside it the voltage and the temperature.
        char v[16] = "--", c[16] = "--";
        if (b.voltsOk) numText(v, sizeof v, b.volts, 1);
        if (b.tempOk) numText(c, sizeof c, fahrenheit ? b.temp * 1.8f + 32.0f : b.temp, 0);
        const char *deg = fahrenheit ? "\xC2\xB0" "F" : "\xC2\xB0" "C";
        if (wide) {
            if (!volts) figure(p, 262, 44, 104, v, "V", "VOLTAGE", b.voltsOk);      // (else it is the big one)
            figure(p, 372, 44, 100, c, deg, "TEMPERATURE", b.tempOk);
        } else if (p.part(46, 121, 148, 20)) {
            NumLine l(t, sizeof t);
            if (!volts) l << v << " V    ";
            l << c << " " << deg;
            p.text(46, 121, 148, LV_TEXT_ALIGN_CENTER, font(16), uiText(), t);
        }

        bars(p, in, out);
        const lv_font_t *f = font(wide ? 14 : 12);
        if (wide) {
            if (p.part(14, 240, 456, 18)) {
                NumLine l(t, sizeof t);
                const unsigned min = ((unsigned)b.bars * b.barS + 30) / 60;
                l << (b.byVolts ? "VOLTAGE" : "IN AND OUT") << (min < 2 ? " SINCE THE START" : ", LAST ");
                if (min >= 2) l.num((float)min, 0) << " MIN";
                p.text(14, 240, 230, LV_TEXT_ALIGN_LEFT, f, uiMuted(), t);
                cost(t, sizeof t);
                p.text(244, 240, 226, LV_TEXT_ALIGN_RIGHT, f, uiText(), t);
            }
        } else if (p.part(44, 194, 152, 18)) {
            cost(t, sizeof t);
            p.text(44, 194, 152, LV_TEXT_ALIGN_CENTER, f, uiText(), t);
        }
    }

    /** What standing had cost the battery: what went back in until it was full again. */
    void cost(char *out, size_t n) const {
        NumLine l(out, n);
        if (b.byVolts && !b.ampsOk) { l << (wide ? "NO BATTERY CURRENT IS READ" : "NO CURRENT READ"); return; }
        if (!b.known) return;
        if (b.full) (l << (wide ? "THE LAST STOP COST ABOUT " : "LAST STOP: ")).num(b.cost, 1) << " Ah";
        else if (b.net >= 0.05f) l.num(b.net, 1) << (wide ? " Ah PUT BACK SO FAR" : " Ah PUT BACK");
    }

    void figure(Pen &p, int x, int y, int w, const char *t, const char *unit, const char *name, bool ok) const {
        if (!p.part(x, y, w, 72)) return;
        const lv_font_t *f = font(44), *u = font(18);
        const int tw = widthOf(t, f);
        p.text(x, y, w, LV_TEXT_ALIGN_LEFT, f, ok ? uiText() : uiDim(), t);
        p.text(x + tw + 5, y + lineOf(f) - lineOf(u) - 2, w - tw - 5, LV_TEXT_ALIGN_LEFT, u, uiMuted(), unit);
        p.text(x, y + 50, w, LV_TEXT_ALIGN_LEFT, font(14), uiMuted(), name, 1);
    }

    void bars(Pen &p, uint32_t in, uint32_t out) const {
        const int x0 = wide ? 18 : 30, pitch = wide ? 7 : 3, y0 = wide ? 206 : 176;
        const int up = wide ? 46 : 30, down = wide ? 24 : 12;
        int top = 10, low = 10;
        for (int i = 0; i < b.bars; i++) { top = LV_MAX(top, b.bar[i]); low = LV_MAX(low, -b.bar[i]); }
        const float px = fminf((float)(up - 1) / top, low > 10 ? (float)(down - 1) / low : 1e9f);
        // Ten to a part: a new bar has a sixth of them drawn again.
        for (int from = 0; from < BATT_BARS; from += 10) {
            const int x = x0 + from * pitch;
            if (!p.part(x, y0 - up, 10 * pitch, up + down + 1)) continue;
            p.box(x, y0, 10 * pitch, 1, uiLine());
            for (int i = from; i < from + 10 && i < b.bars; i++) {
                const int v = b.bar[i], tall = LV_MAX((int)lroundf(fabsf((float)v) * px), v ? 1 : 0);
                if (!tall) continue;
                p.box(x0 + i * pitch, v > 0 ? y0 - tall : y0 + 1, pitch - (wide ? 2 : 1), LV_MIN(tall, v > 0 ? up : down),
                      v > 0 ? in : out);
            }
        }
    }
};

/* ═══════════════════════════ one tank against the next ════════════════════ */

struct FuelFace : HealthFace {
    static constexpr int COLS = 3;
    Tank tank[COLS];
    int  n = 1;

    void look(uint32_t) override {
        n = LV_MIN(Book.tanks(), COLS);
        for (int i = 0; i < n; i++) tank[i] = Book.tank(i);
    }

    void paint(Pen &p) const override {
        heading(p, "", uiMuted());
        const int cols = wide ? COLS : 2, x0 = wide ? 212 : 100, cw = wide ? 86 : 56;
        const int y0 = wide ? 34 : 42, rows = wide ? 72 : 76, rh = wide ? 42 : 30;
        const lv_font_t *small = font(wide ? 14 : 12);
        static const char *const HEAD[][2] = {{"THIS TANK", "THIS"}, {"LAST", "LAST"}, {"BEFORE", ""}};
        char t[24];
        for (int c = 0; c < cols; c++) {
            const int x = x0 + c * cw;
            if (!p.part(x, y0, cw, 34)) continue;
            p.text(x, y0, cw, LV_TEXT_ALIGN_CENTER, small, c ? uiMuted() : uiText(), HEAD[c][wide ? 0 : 1]);
            if (c < n) {
                NumLine l(t, sizeof t);
                l.num(dist(tank[c].km), 0) << " " << far();
                p.text(x, y0 + 17, cw, LV_TEXT_ALIGN_CENTER, small, uiDim(), t);
            }
        }
        static const char *const NAME[][2] = {{"MOST TIMING PULLED, \xC2\xB0", "KNOCK \xC2\xB0"}, {"MISFIRES", "MISFIRES"},
                                              {"FUEL USED, L/100 km", "L/100 km"}, {"FUEL CORRECTION, %", "CORR. %"}};
        const int shown = 4, lx = wide ? 14 : 24;
        for (int r = 0; r < shown; r++) {
            const int y = rows + r * rh;
            if (p.part(lx, y, (wide ? 466 : 216) - lx, rh)) {
                p.box(lx, y, (wide ? 466 : 216) - lx, 1, uiLineSoft());
                const char *name = NAME[r][wide ? 0 : 1];
                if (r == 2 && miles) name = wide ? "MILES PER US GALLON" : "MPG US";
                p.mid(lx, y + rh / 2 + 1, x0 - lx - 2, LV_TEXT_ALIGN_LEFT, small, uiMuted(), name);
            }
            for (int c = 0; c < cols; c++) {
                const int x = x0 + c * cw;
                if (!p.part(x, y + 1, cw, rh - 1)) continue;
                uint32_t rgb = uiText();
                strlcpy(t, c < n ? "--" : "", sizeof t);
                if (c < n) value(r, tank[c], t, sizeof t, rgb);
                p.mid(x, y + rh / 2 + 1, cw, LV_TEXT_ALIGN_CENTER, font(wide ? 32 : 20), rgb, t);
            }
        }
        if (wide && p.part(14, 242, 456, 16))
            p.text(14, 242, 456, LV_TEXT_ALIGN_LEFT, small, uiDim(), "A NEW COLUMN STARTS AT EVERY FILL-UP");
    }

    void value(int row, const Tank &k, char *out, size_t cap, uint32_t &rgb) const {
        switch (row) {
            case 0:
                if (k.km < 0.5f) break;
                numText(out, cap, -k.knock, k.knock <= -9.95f ? 0 : 1);
                if (k.knock <= -4) rgb = uiWarn();
                return;
            case 1:
                if (k.km < 0.5f) break;
                snprintf(out, cap, "%u", (unsigned)k.misfires);
                if (k.misfires) rgb = uiWarn();
                return;
            case 2: {
                const float v = k.per100();
                if (!isfinite(v)) break;
                numText(out, cap, miles ? 235.215f / v : v, 1);
                return;
            }
            default: {
                const float v = k.correction();
                if (!isfinite(v)) break;
                numText(out, cap, v, 1);
                if (fabsf(v) >= 15) rgb = uiWarn();
                return;
            }
        }
        rgb = uiDim();
    }
};

/* ══════════════════════════════ the self-tests ═════════════════════════════ */

struct TestsFace : HealthFace {
    TestsBook b;

    void look(uint32_t) override { b = Book.tests(); }

    void paint(Pen &p) const override {
        const uint32_t tests = b.bits;
        const bool known = tests != 0, codesOk = b.codes >= 0, milOn = b.mil, kmOk = b.clearedKm >= 0;
        const int codes = b.codes;
        const float km = b.clearedKm;
        const int there = selfTestsThere(tests), open = selfTestsOpen(tests);
        char t[48];
        if (known) snprintf(t, sizeof t, "%d OF %d DONE", there - open, there);
        else       strlcpy(t, "NOT REPORTED YET", sizeof t);
        heading(p, t, !known ? uiDim() : open ? uiWarn() : uiOk());

        const lv_font_t *f = font(wide ? 18 : 12);
        const int cols = 2, rows = (there + 1) / 2;
        const int rh = wide ? LV_MIN(34, 180 / LV_MAX(rows, 1)) : LV_MIN(25, 122 / LV_MAX(rows, 1));
        const int cx = wide ? 18 : 25, cw = wide ? 232 : 100, y0 = wide ? 40 : 60;
        for (int i = 0, k = 0; i < SELF_TESTS; i++) {
            const SelfTest &s = selfTest(i, tests);
            if (!(tests & s.there)) continue;
            const int x = cx + (k / LV_MAX(rows, 1) % cols) * cw, y = y0 + k % LV_MAX(rows, 1) * rh;
            k++;
            if (!p.part(x, y, cw - 2, rh)) continue;
            const bool todo = tests & s.open;
            const int my = y + rh / 2, r = wide ? 9 : 5;
            if (todo) {
                // Not yet: a ring of dashes.
                for (int a = 0; a < 360; a += 45) {
                    const int rx = x + r + lv_trigo_sin((int16_t)a) * r / 32767, ry = my - lv_trigo_cos((int16_t)a) * r / 32767;
                    p.disc(rx, ry, wide ? 2 : 1, uiWarn());
                }
            } else {
                p.line(x + r / 3, my + r / 6, x + r - r / 6, my + r * 3 / 4, wide ? 3 : 2, uiOk());
                p.line(x + r - r / 6, my + r * 3 / 4, x + 2 * r, my - r * 3 / 4, wide ? 3 : 2, uiOk());
            }
            char name[24];
            upper(name, sizeof name, wide ? s.name : s.brief);
            p.mid(x + 2 * r + (wide ? 14 : 6), my, cw - 2 * r - (wide ? 18 : 8), LV_TEXT_ALIGN_LEFT, f,
                  todo ? uiWarn() : uiText(), name);
        }

        char codeText[28], kmText[48];
        uint32_t rgb = uiText();
        if (milOn)                  { strlcpy(codeText, wide ? "CHECK ENGINE LIGHT ON" : "ENGINE LIGHT ON", sizeof codeText); rgb = uiCrit(); }
        else if (!codesOk)          { strlcpy(codeText, "CODES NOT READ YET", sizeof codeText); rgb = uiDim(); }
        else if (!codes)            { strlcpy(codeText, "NO TROUBLE CODES", sizeof codeText); }
        else                        { snprintf(codeText, sizeof codeText, "%d TROUBLE CODE%s", codes, codes == 1 ? "" : "S"); rgb = uiWarn(); }
        kmText[0] = 0;
        if (kmOk) {
            NumLine l(kmText, sizeof kmText);
            if (wide)            l.num(dist(km), 0) << " " << far() << " SINCE CODES WERE CLEARED";
            else if (km < 10000) (l << "CLEARED ").num(dist(km), 0) << " " << far() << " AGO";
            else                 l << "CLEARED LONG AGO";
        }
        if (wide) {
            if (p.part(14, 224, 456, 34)) {
                p.box(14, 226, 452, 1, uiLineSoft());
                p.text(18, 238, 200, LV_TEXT_ALIGN_LEFT, font(18), rgb, codeText);
                p.text(220, 240, 246, LV_TEXT_ALIGN_RIGHT, font(14), uiMuted(), kmText);
            }
        } else if (p.part(44, 184, 152, 32)) {
            p.text(44, 184, 152, LV_TEXT_ALIGN_CENTER, font(12), rgb, codeText);
            p.text(44, 200, 152, LV_TEXT_ALIGN_CENTER, font(12), uiMuted(), kmText);
        }
    }
};

/* ══════════════════════════════ the computers ══════════════════════════════ */

struct ComputersFace : HealthFace {
    struct Row { char name[COMPUTER_NAME]; int8_t state; uint16_t times, longest, ago; } c[COMPUTERS_MAX];
    int      n = 0, silent = -1;
    uint32_t silentS = 0;
    bool     on = false;
    uint16_t drives = 0;

    void look(uint32_t now) override {
        n = Book.computers();
        silent = Book.silent();
        silentS = silent >= 0 ? Book.silentS(silent, now) : 0;
        on = Book.computersOn();
        drives = Book.drives();
        for (int i = 0; i < n; i++) {
            const CarComputer &k = Book.computer(i);
            upper(c[i].name, sizeof c[i].name, k.name);
            c[i].state = k.silent ? 2 : k.talks || k.missing ? 1 : 0;
            const SilentLog *l = Book.silentLog(k.name);
            c[i].times = l ? l->times : 0;
            c[i].longest = l ? l->longestS : 0;
            c[i].ago = l ? (uint16_t)(drives - l->drive) : 0;
        }
    }

    void paint(Pen &p) const override {
        const int cx = wide ? 126 : 120, cy = wide ? 146 : 119, R = wide ? 76 : 74, dot = wide ? 9 : 8;
        const lv_font_t *f = font(wide ? 14 : 12);
        if (wide) heading(p, "", uiMuted());
        for (int i = 0; i < n; i++) {
            const int16_t deg = (int16_t)(360 * i / n);
            const int s = lv_trigo_sin(deg), k = lv_trigo_cos(deg);
            auto at = [&](int r, bool y) { return y ? cy - k * r / 32767 : cx + s * r / 32767; };
            const int x = at(R, false), y = at(R, true), r0 = 40, r1 = R - dot - 5;
            const int lh = lineOf(f), ly = k >= -300 ? y - dot - 5 - lh : y + dot + 5, lw = 84;
            // Two names side by side at the bottom: apart, as far as the glass has room.
            int lx = x - lw / 2;
            if (!wide && k < -20000 && s) {
                const int dy = ly + lh - cy, room = (int)sqrtf((float)LV_MAX(118 * 118 - dy * dy, 0)) - LV_ABS(x - cx) - widthOf(c[i].name, f) / 2;
                lx += LV_CLAMP(0, room, 9) * (s > 0 ? 1 : -1);
            }
            const int x1 = LV_MIN(LV_MIN(at(r0, false), x - dot), lx) - 2, x2 = LV_MAX(LV_MAX(at(r0, false), x + dot), lx + lw) + 2;
            const int y1 = LV_MIN(LV_MIN(at(r0, true), y - dot), ly) - 2, y2 = LV_MAX(LV_MAX(at(r0, true), y + dot), ly + lh) + 2;
            if (!p.part(x1, y1, x2 - x1 + 1, y2 - y1 + 1)) continue;
            const Row &c1 = c[i];
            const uint32_t rgb = c1.state == 2 ? uiCrit() : c1.state ? uiOk() : uiDim();
            if (c1.state == 2) {
                for (int d = r0; d + 4 <= r1; d += 9) p.line(at(d, false), at(d, true), at(d + 3, false), at(d + 3, true), 3, rgb);
                p.ring(x, y, dot, 3, rgb);
            } else {
                p.line(at(r0, false), at(r0, true), at(r1, false), at(r1, true), 2, c1.state ? blend(uiBg(), rgb, 0.7f) : uiLine());
                if (c1.state) p.disc(x, y, dot, rgb);
                else          p.ring(x, y, dot, 2, rgb);
            }
            p.text(lx, ly, lw, LV_TEXT_ALIGN_CENTER, f, c1.state == 2 ? uiCrit() : c1.state ? uiTextDim() : uiDim(), c1.name);
        }
        if (p.part(cx - 38, cy - 18, 76, 36)) {
            char t[24];
            const lv_font_t *g = font(wide ? 18 : 14);
            if (silent >= 0) {
                p.text(cx - 38, cy - 17, 76, LV_TEXT_ALIGN_CENTER, widthOf(c[silent].name, g) > 76 ? f : g, uiText(), c[silent].name);
                snprintf(t, sizeof t, silentS < 1000 ? "SILENT %u s" : "SILENT", (unsigned)silentS);
                p.text(cx - 38, cy + 2, 76, LV_TEXT_ALIGN_CENTER, f, uiCrit(), t);
            } else {
                p.text(cx - 38, cy - 17, 76, LV_TEXT_ALIGN_CENTER, g, on ? uiText() : uiDim(), on ? "ALL" : "CAR");
                p.text(cx - 38, cy + 2, 76, LV_TEXT_ALIGN_CENTER, f, on ? uiOk() : uiDim(), on ? "TALKING" : "OFF");
            }
        }
        if (wide) record(p);
    }

    /** What has been silent before: how often, how long at most, how long ago. */
    void record(Pen &p) const {
        const lv_font_t *f = font(14), *g = font(18);
        const int x = 262;
        if (p.part(x, 38, 206, 20)) p.text(x, 40, 206, LV_TEXT_ALIGN_LEFT, f, uiMuted(), "SILENT SO FAR", 1);
        int k = 0;
        char t[40];
        for (int i = 0; i < n && k < 6; i++) {
            if (!c[i].times) continue;
            const int y = 62 + k++ * 32;
            if (!p.part(x, y, 206, 32)) continue;
            p.box(x, y, 206, 1, uiLineSoft());
            p.text(x, y + 9, 90, LV_TEXT_ALIGN_LEFT, g, c[i].state == 2 ? uiCrit() : uiText(), c[i].name);
            snprintf(t, sizeof t, "%ux, %u s", (unsigned)c[i].times, (unsigned)c[i].longest);
            p.text(x + 92, y + 3, 114, LV_TEXT_ALIGN_RIGHT, f, uiText(), t);
            if (!c[i].ago) strlcpy(t, "THIS DRIVE", sizeof t);
            else           snprintf(t, sizeof t, c[i].ago == 1 ? "LAST DRIVE" : "%u DRIVES AGO", (unsigned)c[i].ago);
            p.text(x + 92, y + 17, 114, LV_TEXT_ALIGN_RIGHT, f, uiDim(), t);
        }
        if (!k && p.part(x, 62, 206, 32)) {
            p.box(x, 62, 206, 1, uiLineSoft());
            if (drives > 1) snprintf(t, sizeof t, "NOT ONCE IN %u DRIVES", (unsigned)drives);
            else            strlcpy(t, drives ? "NOT ONCE" : "NOTHING YET", sizeof t);
            p.text(x, 71, 206, LV_TEXT_ALIGN_LEFT, g, uiText(), t);
        }
    }
};

/* ═══════════════════════════════ building ══════════════════════════════════ */

static void faceDrawCb(lv_event_t *e) {
    const HealthFace *f = (const HealthFace *)lv_event_get_user_data(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    Pen p(lv_event_get_draw_ctx(e), a.x1, a.y1);
    f->paint(p);
}

static HealthFace *newFace(HealthPage page, MapLayer layer) {
    switch (page) {
        case HealthPage::Map:       { MapFace *f = new MapFace(); f->next = layer; return f; }
        case HealthPage::Battery:   return new BatteryFace();
        case HealthPage::Fuel:      return new FuelFace();
        case HealthPage::Tests:     return new TestsFace();
        default:                    return new ComputersFace();
    }
}

void healthBuild(HealthView &v, HealthPage page, lv_obj_t *parent, int w, int h, const char *title, MapLayer layer) {
    HealthFace *f = newFace(page, layer);
    f->w = w;
    f->h = h;
    f->wide = w > h * 1.4f;
    strlcpy(f->title, title ? title : "", sizeof f->title);
    f->look(millis());
    v.page = page;
    v.face = f;
    v.obj = lv_obj_create(parent);
    lv_obj_remove_style_all(v.obj);
    lv_obj_set_size(v.obj, w, h);
    lv_obj_set_pos(v.obj, 0, 0);
    lv_obj_clear_flag(v.obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(v.obj, faceDrawCb, LV_EVENT_DRAW_MAIN, f);
}

void healthUpdate(HealthView &v, uint32_t now, bool miles, bool fahrenheit) {
    if (!v.face || (v.lastMs && now - v.lastMs < LOOK_MS)) return;
    v.lastMs = now ? now : 1;
    v.face->miles = miles;
    v.face->fahrenheit = fahrenheit;
    v.face->look(now);
    Pen p(v.obj, v.face->print);
    v.face->paint(p);
}

bool healthTap(HealthView &v) {
    if (!v.face || !v.face->tap()) return false;
    v.lastMs = 0;                                  // shown at the next tick
    return true;
}
