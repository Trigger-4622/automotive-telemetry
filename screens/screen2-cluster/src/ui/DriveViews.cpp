/**
 * @file DriveViews.cpp
 * @brief The G-meter, the performance timers, the parking screen, the car
 *        seen from above and the attitude indicator - see DriveViews.h.
 */
#include "DriveViews.h"

#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <src/draw/sw/lv_draw_sw.h>

#include "FastDraw.h"
#include "NumText.h"
#include "Palette.h"

/** @brief A label, aligned in @p parent. */
static lv_obj_t *label(lv_obj_t *parent, const char *txt, const lv_font_t *font,
                       uint32_t color, lv_align_t align, int x, int y) {
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_align(l, align, x, y);
    return l;
}

/** @brief Landscape screen header (matches UIBuilder::ds header band). */
static void wideHeader(lv_obj_t *parent, const char *txt) {
    if (!txt || !txt[0]) return;
    lv_obj_t *h = label(parent, txt, uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, 14, 10);
    lv_obj_set_style_text_letter_space(h, 1, 0);
}

/** @brief A plain shape: no scrolling, no clicks, no padding. */
static lv_obj_t *shape(lv_obj_t *parent, int w, int h) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/**
 * @brief Draw a landscape motorsport/GT panel card and optional even horizontal
 *        hairline dividers without allocating local styles or divider objects.
 *
 * @c user_data packs `(rows & 0xFF)` (1 = no dividers, N > 1 = N-1 dividers).
 */
static void panelCardDrawCb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const int rows = (int)((uintptr_t)lv_event_get_user_data(e) & 0xFF);

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = uiThemeRadius();
    d.bg_color = lv_color_hex(uiCard());
    if (!uiThemeFlat() && uiCardLow() != uiCard()) {
        d.bg_grad.stops_count = 2;
        d.bg_grad.dir = LV_GRAD_DIR_VER;
        d.bg_grad.stops[0].color = lv_color_hex(uiCard());
        d.bg_grad.stops[0].frac = 0;
        d.bg_grad.stops[1].color = lv_color_hex(uiCardLow());
        d.bg_grad.stops[1].frac = 255;
    }
    d.bg_opa = LV_OPA_COVER;
    d.border_width = uiThemeBorderW();
    d.border_color = lv_color_hex(uiLineSoft());
    d.border_opa = LV_OPA_COVER;
    lv_draw_rect(ctx, &d, &box);

    if (rows > 1) {
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.bg_color = lv_color_hex(uiLineSoft());
        r.bg_opa = LV_OPA_COVER;
        const int h = box.y2 - box.y1 + 1;
        for (int k = 1; k < rows; k++) {
            const lv_coord_t y = (lv_coord_t)(box.y1 + (h * k) / rows);
            lv_area_t ln = { (lv_coord_t)(box.x1 + 12), y, (lv_coord_t)(box.x2 - 12), y };
            lv_draw_rect(ctx, &r, &ln);
        }
    }
}

static lv_obj_t *panelCard(lv_obj_t *parent, int x, int y, int w, int h, int rows = 1) {
    lv_obj_t *o = shape(parent, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_add_event_cb(o, panelCardDrawCb, LV_EVENT_DRAW_MAIN, (void *)(uintptr_t)rows);
    return o;
}

/** @brief Set a label's text only when it changed. */
static void setText(lv_obj_t *l, char *last, size_t cap, const char *txt) {
    if (!l || !strcmp(last, txt)) return;
    strlcpy(last, txt, cap);
    fastDrawText(l, txt);
}

/* ═══════════════════════════════ G-meter ═════════════════════════════════ */

void gmeterBuild(GMeterView &v, lv_obj_t *parent, int w, int h, float maxG,
                 const char *title) {
    v.maxG = maxG > 0.1f ? maxG : 1.0f;
    const bool wide = w > h * 1.4f;
    v.r  = wide ? 96 : (int)(w * 0.36f);
    v.cx = wide ? 128 : w / 2;
    v.cy = wide ? 145 : h / 2 + 4;

    if (wide) wideHeader(parent, (title && title[0]) ? title : "G-METER");

    // Instrument disc bed inside the outer rim.
    lv_obj_t *bed = shape(parent, 2 * v.r, 2 * v.r);
    lv_obj_set_pos(bed, v.cx - v.r, v.cy - v.r);
    lv_obj_set_style_radius(bed, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bed, lv_color_hex(uiPanel()), 0);
    lv_obj_set_style_bg_opa(bed, LV_OPA_80, 0);
    lv_obj_set_style_border_width(bed, 2, 0);
    lv_obj_set_style_border_color(bed, lv_color_hex(uiLine()), 0);
    lv_obj_set_style_border_opa(bed, LV_OPA_COVER, 0);

    lv_obj_t *inner = shape(parent, v.r, v.r);
    lv_obj_set_pos(inner, v.cx - v.r / 2, v.cy - v.r / 2);
    lv_obj_set_style_radius(inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(inner, 1, 0);
    lv_obj_set_style_border_color(inner, lv_color_hex(uiLineSoft()), 0);
    lv_obj_set_style_border_opa(inner, LV_OPA_COVER, 0);

    lv_obj_t *hx = shape(parent, 2 * v.r - 4, 1), *vx = shape(parent, 1, 2 * v.r - 4);
    lv_obj_t *cross[2] = { hx, vx };
    for (lv_obj_t *o : cross) {
        lv_obj_set_style_bg_color(o, lv_color_hex(uiLineSoft()), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    lv_obj_set_pos(hx, v.cx - v.r + 2, v.cy);
    lv_obj_set_pos(vx, v.cx, v.cy - v.r + 2);

    char t[16];
    snprintf(t, sizeof t, "%.1f", v.maxG);
    label(parent, t, wide ? uiThemeFont(14, false) : &lv_font_montserrat_12, uiDim(), LV_ALIGN_TOP_LEFT, v.cx + 4, v.cy - v.r + 4);
    snprintf(t, sizeof t, "%.2g", v.maxG / 2);
    label(parent, t, wide ? uiThemeFont(14, false) : &lv_font_montserrat_12, uiDim(), LV_ALIGN_TOP_LEFT, v.cx + 4, v.cy - v.r / 2 + 2);
    if (!wide) label(parent, "G", &lv_font_montserrat_14, UI_ACCENT, LV_ALIGN_TOP_MID, 0, 18);

    if (wide) {
        panelCard(parent, 250, 38, 218, 214, 3);
        const int x = 266;
        lv_obj_t *c1 = label(parent, "LATERAL", uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 46);
        lv_obj_set_style_text_letter_space(c1, 1, 0);
        v.lat = label(parent, "--", uiThemeFont(40, false), uiText(), LV_ALIGN_TOP_LEFT, x, 62);
        lv_obj_t *c2 = label(parent, "LONGITUDINAL", uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 118);
        lv_obj_set_style_text_letter_space(c2, 1, 0);
        v.lon = label(parent, "--", uiThemeFont(40, false), uiText(), LV_ALIGN_TOP_LEFT, x, 134);
        lv_obj_t *c3 = label(parent, "SESSION PEAK", uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 190);
        lv_obj_set_style_text_letter_space(c3, 1, 0);
        v.peak = label(parent, "--", uiThemeFont(24, false), uiAccent(), LV_ALIGN_TOP_LEFT, x, 208);
    } else {
        v.lat  = label(parent, "--", &lv_font_montserrat_14, UI_TEXT_DIM, LV_ALIGN_TOP_RIGHT,
                       -(w / 2 + 10), v.cy + v.r / 2 + 6);
        v.lon  = label(parent, "--", &lv_font_montserrat_14, UI_TEXT_DIM, LV_ALIGN_TOP_LEFT,
                       w / 2 + 10, v.cy + v.r / 2 + 6);
        v.peak = label(parent, "", &lv_font_montserrat_12, UI_MUTED, LV_ALIGN_TOP_MID, 0,
                       v.cy + v.r / 2 + 26);
    }

    v.dot = shape(parent, 16, 16);
    lv_obj_set_style_radius(v.dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(v.dot, lv_color_hex(uiAccent()), 0);
    lv_obj_set_style_bg_opa(v.dot, LV_OPA_COVER, 0);
    lv_obj_set_pos(v.dot, v.cx - 8, v.cy - 8);
    lv_obj_add_flag(v.dot, LV_OBJ_FLAG_HIDDEN);
    v.lastShown = false;
}

void gmeterUpdate(GMeterView &v, float latG, bool latOk, float lonG, bool lonOk) {
    if (!v.dot) return;
    const bool show = latOk || lonOk;
    if (show != v.lastShown) {
        v.lastShown = show;
        if (show) lv_obj_clear_flag(v.dot, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(v.dot, LV_OBJ_FLAG_HIDDEN);
    }
    const float x = latOk ? latG : 0, y = lonOk ? lonG : 0;
    float dx = -x / v.maxG * v.r, dy = -y / v.maxG * v.r;
    const float d = sqrtf(dx * dx + dy * dy);
    if (d > v.r) { dx *= v.r / d; dy *= v.r / d; }
    const int16_t px = (int16_t)lroundf(v.cx + dx - 8), py = (int16_t)lroundf(v.cy + dy - 8);
    if (show && (px != v.lastX || py != v.lastY)) {
        v.lastX = px; v.lastY = py;
        lv_obj_set_pos(v.dot, px, py);
    }

    char t[20];
    if (latOk) (NumLine(t, sizeof t) << (x > 0.005f ? "L " : x < -0.005f ? "R " : "")).num(fabsf(x), 2);
    else       strcpy(t, "--");
    setText(v.lat, v.lastLat, sizeof v.lastLat, t);
    if (lonOk) (NumLine(t, sizeof t) << (y > 0.005f ? "ACC " : y < -0.005f ? "BRK " : "")).num(fabsf(y), 2);
    else       strcpy(t, "--");
    setText(v.lon, v.lastLon, sizeof v.lastLon, t);
    const float g = sqrtf(x * x + y * y);
    if (show && g > v.peakG) v.peakG = g;
    NumLine peak(t, sizeof t);
    if (v.peakG > 0.05f) (peak << "MAX ").num(v.peakG, 2) << " g";
    setText(v.peak, v.lastPeak, sizeof v.lastPeak, t);
}

/* ═══════════════════════════ performance timers ══════════════════════════ */

static const char *const RUN_NAME[PerfTimer::RUNS] = { "0-100", "80-120", "1/4 MI" };

void perfBuild(PerfView &v, lv_obj_t *parent, int w, int h, const char *title) {
    const bool wide = w > h * 1.4f;
    if (wide) {
        wideHeader(parent, (title && title[0]) ? title : "PERFORMANCE");
        panelCard(parent, 12, 38, w - 24, 186, 3);
    } else {
        label(parent, "PERFORMANCE", &lv_font_montserrat_12, UI_ACCENT, LV_ALIGN_TOP_MID, 0, 24);
    }
    const int x = wide ? 28 : 34, top = wide ? 46 : 50, pitch = wide ? 62 : 46;
    for (int r = 0; r < PerfTimer::RUNS; r++) {
        const int y = top + r * pitch;
        lv_obj_t *nm = label(parent, RUN_NAME[r], wide ? uiThemeFont(18, false) : &lv_font_montserrat_14,
                             uiMuted(), LV_ALIGN_TOP_LEFT, x, y + (wide ? 4 : 2));
        if (wide) lv_obj_set_style_text_letter_space(nm, 1, 0);
        v.best[r] = label(parent, "", wide ? uiThemeFont(14, false) : &lv_font_montserrat_12,
                          uiDim(), LV_ALIGN_TOP_LEFT, x, y + (wide ? 28 : 21));
        v.val[r]  = label(parent, "--", wide ? uiThemeFont(40, false) : &lv_font_montserrat_28,
                          uiText(), LV_ALIGN_TOP_RIGHT, -x, y + (wide ? 0 : 0));
        v.lastColor[r] = uiText();
    }
    v.trap = label(parent, "", wide ? uiThemeFont(14, false) : &lv_font_montserrat_12,
                   uiDim(), LV_ALIGN_TOP_RIGHT, -x, top + 2 * pitch + (wide ? 37 : 31));
    v.status = label(parent, "", wide ? uiThemeFont(16, false) : &lv_font_montserrat_14,
                     uiMuted(), LV_ALIGN_TOP_MID, 0, wide ? 230 : top + 3 * pitch + 2);
}

void perfUpdate(PerfView &v, const PerfTimer &p, uint32_t masterNow, bool speedKnown) {
    if (!v.status) return;
    bool any = false;
    for (int r = 0; r < PerfTimer::RUNS; r++) {
        const PerfTimer::Run run = (PerfTimer::Run)r;
        char t[16], b[32];
        uint32_t color = uiText();
        if (p.running(run)) {
            any = true;
            numText(t, sizeof t, p.elapsed(run, masterNow), 1);
            color = uiAccent();
        } else if (!isnan(p.last(run).secs)) {
            NumLine(t, sizeof t).num(p.last(run).secs, 2) << "s";
        } else {
            strcpy(t, "--");
        }
        setText(v.val[r], v.lastVal[r], sizeof v.lastVal[r], t);
        if (color != v.lastColor[r]) {
            v.lastColor[r] = color;
            lv_obj_set_style_text_color(v.val[r], lv_color_hex(color), 0);
        }
        const PerfTimer::Result &best = p.best(run), &last = p.last(run);
        b[0] = '\0';
        if (!isnan(best.secs)) (NumLine(b, sizeof b) << "BEST ").num(best.secs, 2);
        setText(v.best[r], v.lastBest[r], sizeof v.lastBest[r], b);
        if (run == PerfTimer::QUARTER) {
            char tr[20] = "";
            if (!isnan(last.trapKmh) && !p.running(run)) {
                if (v.mph) snprintf(tr, sizeof tr, "AT %.0f MPH", last.trapKmh * 0.6213712f);
                else       snprintf(tr, sizeof tr, "AT %.0f KM/H", last.trapKmh);
            }
            setText(v.trap, v.lastTrap, sizeof v.lastTrap, tr);
        }
    }
    const char *s = !speedKnown ? "NO SPEED"
                  : any         ? "TIMING"
                  : p.ready()   ? "READY - GO"
                                : "STOP TO START A RUN";
    setText(v.status, v.lastStatus, sizeof v.lastStatus, s);
    const uint32_t c = !speedKnown ? uiDim() : any ? uiAccent() : p.ready() ? uiOk() : uiMuted();
    if (c != v.lastStatusColor) {
        v.lastStatusColor = c;
        lv_obj_set_style_text_color(v.status, lv_color_hex(c), 0);
    }
}

/* ═══════════════════════ the attitude indicator ═══════════════════════ */

static constexpr float HZ_DEG = 0.017453293f;   /**< Radians a degree. */

static void hzLine(lv_draw_ctx_t *ctx, const lv_point_t &a, const lv_point_t &b, int w,
                   uint32_t rgb, lv_opa_t opa = LV_OPA_COVER) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(rgb);
    d.width = (lv_coord_t)w;
    d.opa = opa;
    d.round_start = d.round_end = 1;
    lv_draw_line(ctx, &d, &a, &b);
}

static void hzTri(lv_draw_ctx_t *ctx, const lv_point_t *p, uint32_t rgb, lv_opa_t opa = LV_OPA_COVER) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(rgb);
    d.bg_opa = opa;
    lv_draw_polygon(ctx, &d, p, 3);
}

/** A point of the dial, rounded once (its corner is on whole pixels). */
static lv_point_t hzPt(float x, float y) { return {(lv_coord_t)lroundf(x), (lv_coord_t)lroundf(y)}; }

/**
 * Sky and ground, each pixel of the dial once: row by row from one side of the
 * horizon to the other, out to the middle of the rim. Neither edge is smoothed
 * - the horizon's white line lies over the one, the rim over the other. (As
 * rectangles and a polygon under a round mask, the dial was painted three
 * times over; half of what a frame of it cost.)
 * @param c     The dial's centre, on the screen.
 * @param a, b  The horizon's ends, left and right.
 */
static void hzField(lv_draw_ctx_t *ctx, const lv_point_t &c, int r, const lv_point_t &a, const lv_point_t &b,
                    lv_opa_t opa) {
    const lv_area_t *clip = ctx->clip_area;
    const int lim = 2 * r - 3, lim2 = lim * lim;            // twice the radius: pixels have middles
    const int y1 = LV_MAX(clip->y1, c.y - r + 1), y2 = LV_MIN(clip->y2, c.y + r - 2);
    lv_area_t row;
    lv_draw_sw_blend_dsc_t d;
    memset(&d, 0, sizeof d);
    d.blend_area = &row;
    d.opa = opa;
    const lv_color_t sky = lv_color_hex(UI_SKY), ground = lv_color_hex(UI_GROUND);
    // The horizon's x at a row's middle, in 1/65536 px; level, it has none.
    const int dy = b.y - a.y, dx = b.x - a.x;
    const int64_t slope = dy ? (int64_t)dx * 65536 / dy : 0;
    int half = 0;                                            // the row's half width: 2 * half + 1 <= lim there
    auto paint = [&](int x1, int x2, bool up) {
        if (x1 > x2) return;
        row.x1 = (lv_coord_t)x1;
        row.x2 = (lv_coord_t)x2;
        if (up || opa < LV_OPA_MAX) { d.color = sky; lv_draw_sw_blend(ctx, &d); }   // dimmed: the ground over the sky
        if (!up) { d.color = ground; lv_draw_sw_blend(ctx, &d); }
    };
    for (int y = y1; y <= y2; y++) {
        const int py = 2 * (y - c.y) + 1, room = lim2 - py * py;
        if (room < 1) continue;
        while ((2 * half + 3) * (2 * half + 3) <= room) half++;
        while (half && (2 * half + 1) * (2 * half + 1) > room) half--;
        const int x1 = c.x - half - 1, x2 = c.x + half;
        row.y1 = row.y2 = (lv_coord_t)y;
        if (!dy) { paint(x1, x2, y < a.y); continue; }
        const int64_t at = (int64_t)a.x * 65536 + slope * (2 * (y - a.y) + 1) / 2;
        const int xb = at < -(1 << 24) ? x1 : at > (1 << 28) ? x2 + 1 : (int)(at >> 16);
        const int cut = xb < x1 ? x1 : xb > x2 + 1 ? x2 + 1 : xb;    // the first pixel right of the horizon
        // Falling to the right (dy > 0): below it, on its left, is the ground.
        paint(x1, cut - 1, dy < 0);
        paint(cut, x2, dy > 0);
    }
}

/** Where the attitude puts everything of the dial that moves. */
static void hzWork(HorizonDraw &h) {
    const float R = h.r, cx = R, cy = R;                     // the dial's corner is 0, 0
    const float roll = h.ok ? h.roll : 0, pitch = h.ok ? h.pitch : 0;
    const float ux = cosf(roll * HZ_DEG), uy = -sinf(roll * HZ_DEG);
    const float nx = uy, ny = -ux;                           // u along the horizon, n to the sky
    const float hx = cx - nx * pitch * h.ppd, hy = cy - ny * pitch * h.ppd;
    const float L = 3 * R;
    h.line[0] = hzPt(hx - ux * L, hy - uy * L);
    h.line[1] = hzPt(hx + ux * L, hy + uy * L);

    // The pitch ladder: 5-degree steps, the tens longer and numbered.
    const lv_font_t *small = uiThemeFont(12, true);
    const lv_coord_t th = lv_font_get_line_height(small);
    h.rungs = 0;
    for (int k = -30; k <= 30 && h.rungs < 12; k += 5) {
        if (!k) continue;
        const float mx = hx + nx * k * h.ppd, my = hy + ny * k * h.ppd;
        if ((mx - cx) * (mx - cx) + (my - cy) * (my - cy) > 0.62f * R * 0.62f * R) continue;
        const bool ten = k % 10 == 0;
        const float half = (ten ? 0.22f : 0.11f) * R;
        HorizonDraw::Rung &g = h.rung[h.rungs++];
        g.deg = (int8_t)k;
        g.a = hzPt(mx - ux * half, my - uy * half);
        g.b = hzPt(mx + ux * half, my + uy * half);
        if (!ten) continue;
        char t[12];
        snprintf(t, sizeof t, "%d", k < 0 ? -k : k);
        const float w = lv_txt_get_width(t, (uint32_t)strlen(t), small, 0, LV_TEXT_FLAG_NONE);
        const float off = half + 0.09f * R;
        for (int e = 0; e < 2; e++) {
            const float x = e ? mx + ux * off : mx - ux * off, y = e ? my + uy * off : my - uy * off;
            const lv_point_t p = hzPt(x - w / 2.0f, y - th / 2.0f), q = hzPt(x + w / 2.0f, y + th / 2.0f);
            g.num[e] = {p.x, p.y, q.x, q.y};
        }
    }
    // The pointer that turns with the horizon, pointing up at the bank scale.
    h.pointer[0] = hzPt(cx + nx * 0.82f * R, cy + ny * 0.82f * R);
    h.pointer[1] = hzPt(cx + nx * 0.72f * R - ux * 0.06f * R, cy + ny * 0.72f * R - uy * 0.06f * R);
    h.pointer[2] = hzPt(cx + nx * 0.72f * R + ux * 0.06f * R, cy + ny * 0.72f * R + uy * 0.06f * R);
}

/** The bank scale, fixed at the top: 10 20 30 45 60 each way, and its zero. */
static void hzScale(HorizonDraw &h) {
    static const int16_t BANK[10] = {-60, -45, -30, -20, -10, 10, 20, 30, 45, 60};
    const float R = h.r, cx = R, cy = R;
    for (int i = 0; i < 10; i++) {
        const int b = BANK[i];
        const float sx = sinf(b * HZ_DEG), sy = -cosf(b * HZ_DEG);
        const float r1 = 0.84f * R, r2 = (b % 30 == 0 ? 0.97f : 0.92f) * R;
        h.bank[i][0] = hzPt(cx + sx * r1, cy + sy * r1);
        h.bank[i][1] = hzPt(cx + sx * r2, cy + sy * r2);
    }
    h.zero[0] = hzPt(cx, cy - 0.845f * R);
    h.zero[1] = hzPt(cx - 0.06f * R, cy - 0.97f * R);
    h.zero[2] = hzPt(cx + 0.06f * R, cy - 0.97f * R);
}

/**
 * The dial, drawn straight into the display buffer: sky and ground, the
 * horizon line, the pitch ladder, the bank scale and pointer, then the fixed
 * aircraft symbol and the rim. Screen coordinates are y down.
 * A bank to the right (right side low) turns the horizon anticlockwise, as an
 * aircraft's does; nose up moves it down the dial.
 */
static void horizonDrawCb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const HorizonDraw &h = *(const HorizonDraw *)lv_event_get_user_data(e);
    lv_area_t o;
    lv_obj_get_coords(obj, &o);
    const int r = h.r;
    const float R = h.r;
    const lv_point_t c = {(lv_coord_t)(o.x1 + r), (lv_coord_t)(o.y1 + r)};
    const lv_opa_t dim = h.ok ? LV_OPA_COVER : LV_OPA_40;
    auto at = [&](const lv_point_t &p) { return lv_point_t{(lv_coord_t)(o.x1 + p.x), (lv_coord_t)(o.y1 + p.y)}; };
    auto line = [&](const lv_point_t &a, const lv_point_t &b, int w, uint32_t rgb, lv_opa_t opa) {
        const lv_point_t p = at(a), q = at(b);
        hzLine(ctx, p, q, w, rgb, opa);
    };
    auto tri = [&](const lv_point_t *t, uint32_t rgb, lv_opa_t opa) {
        const lv_point_t p[3] = {at(t[0]), at(t[1]), at(t[2])};
        hzTri(ctx, p, rgb, opa);
    };

    const lv_area_t dial = {(lv_coord_t)(c.x - r), (lv_coord_t)(c.y - r), (lv_coord_t)(c.x + r - 1), (lv_coord_t)(c.y + r - 1)};
    if (!h.ok) {                                             // dimmed: over the background, not over what was
        lv_draw_rect_dsc_t bg;
        lv_draw_rect_dsc_init(&bg);
        bg.bg_color = lv_color_hex(uiBg());
        bg.radius = LV_RADIUS_CIRCLE;
        lv_draw_rect(ctx, &bg, &dial);
    }
    const lv_point_t ha = at(h.line[0]), hb = at(h.line[1]);
    hzField(ctx, c, r, ha, hb, dim);
    {   // The horizon's line runs past the dial: cut off at its edge.
        lv_draw_mask_radius_param_t mp;
        lv_draw_mask_radius_init(&mp, &dial, LV_RADIUS_CIRCLE, false);
        const int16_t id = lv_draw_mask_add(&mp, nullptr);
        hzLine(ctx, ha, hb, 2, UI_TEXT, dim);
        lv_draw_mask_remove_id(id);
        lv_draw_mask_free_param(&mp);
    }

    lv_draw_label_dsc_t ld;
    lv_draw_label_dsc_init(&ld);
    ld.font = uiThemeFont(12, true);
    ld.color = lv_color_hex(UI_TEXT);
    for (int i = 0; i < h.rungs; i++) {
        const HorizonDraw::Rung &g = h.rung[i];
        const bool ten = g.deg % 10 == 0;
        line(g.a, g.b, ten ? 2 : 1, UI_TEXT, dim);
        if (!ten) continue;
        char t[8];
        snprintf(t, sizeof t, "%d", abs(g.deg));
        for (const lv_area_t &n : g.num) {
            lv_area_t a = n;
            lv_area_move(&a, o.x1, o.y1);
            if (_lv_area_is_on(ctx->clip_area, &a)) lv_draw_label(ctx, &ld, &a, t, nullptr);
        }
    }

    for (const lv_point_t (&b)[2] : h.bank) line(b[0], b[1], 2, UI_TEXT, LV_OPA_COVER);
    lv_draw_arc_dsc_t ad;
    lv_draw_arc_dsc_init(&ad);
    ad.color = lv_color_hex(UI_TEXT);
    ad.width = 2;
    ad.opa = LV_OPA_80;
    if (ctx->clip_area->y1 <= c.y) lv_draw_arc(ctx, &ad, &c, (uint16_t)(0.84f * R + 1), 210, 330);
    tri(h.zero, UI_TEXT, LV_OPA_COVER);                      // zero, pointing down
    tri(h.pointer, uiAccent(), dim);

    // The car: the fixed aircraft symbol, outlined so it reads on sky and ground.
    const lv_area_t mark = {(lv_coord_t)(c.x - r / 2 - 4), (lv_coord_t)(c.y - 8), (lv_coord_t)(c.x + r / 2 + 4),
                            (lv_coord_t)(c.y + r / 10 + 8)};
    if (_lv_area_is_on(ctx->clip_area, &mark)) {
        const lv_coord_t far = (lv_coord_t)lroundf(0.46f * R), near = (lv_coord_t)lroundf(0.15f * R),
                         down = (lv_coord_t)lroundf(0.08f * R);
        for (int pass = 0; pass < 2; pass++) {
            const int w = pass ? 4 : 8;
            const uint32_t col = pass ? uiAccent() : uiBg();
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                const lv_point_t a = {(lv_coord_t)(c.x + sgn * far), c.y}, b = {(lv_coord_t)(c.x + sgn * near), c.y},
                                 d = {b.x, (lv_coord_t)(c.y + down)};
                hzLine(ctx, a, b, w, col);
                hzLine(ctx, b, d, w, col);
            }
            lv_draw_rect_dsc_t dot;
            lv_draw_rect_dsc_init(&dot);
            dot.radius = LV_RADIUS_CIRCLE;
            dot.bg_color = lv_color_hex(col);
            const int dr = pass ? 3 : 5;
            const lv_area_t da = {(lv_coord_t)(c.x - dr), (lv_coord_t)(c.y - dr), (lv_coord_t)(c.x + dr), (lv_coord_t)(c.y + dr)};
            lv_draw_rect(ctx, &dot, &da);
        }
    }

    ad.color = lv_color_hex(uiLine());                       // the rim
    ad.width = 3;
    ad.opa = LV_OPA_COVER;
    lv_draw_arc(ctx, &ad, &c, (uint16_t)r, 0, 360);
}

/** @brief A readout's caption and value, centred on x. */
static void hzReadout(lv_obj_t *parent, const char *cap, int x, int y, bool wide,
                      lv_obj_t **val, lv_obj_t **sub) {
    lv_obj_t *c = label(parent, cap, uiThemeFont(wide ? 14 : 12, false), uiMuted(), LV_ALIGN_TOP_MID, x, y);
    lv_obj_set_style_text_letter_space(c, 1, 0);
    // The side columns are 122 px wide on the cluster: "+10.5%" fits at 32 px.
    *val = label(parent, "--", uiThemeFont(wide ? 32 : 20, false), uiText(), LV_ALIGN_TOP_MID, x, y + (wide ? 18 : 13));
    *sub = label(parent, "", uiThemeFont(wide ? 16 : 12, false), uiAccent(), LV_ALIGN_TOP_MID, x, y + (wide ? 58 : 36));
    if (!wide) {
        // Over the instrument: a dark pill keeps the figures legible on sky or ground.
        lv_obj_t *objs[3] = {c, *val, *sub};
        for (lv_obj_t *o : objs) {
            lv_obj_set_style_bg_color(o, lv_color_hex(uiBg()), 0);
            lv_obj_set_style_bg_opa(o, LV_OPA_60, 0);
            lv_obj_set_style_pad_hor(o, 4, 0);
            lv_obj_set_style_radius(o, 4, 0);
        }
    }
}

void horizonBuild(HorizonView &v, lv_obj_t *parent, int w, int h, float rangeDeg, const char *title) {
    const bool wide = w > h * 1.4f;
    const int r = wide ? (h - 36) / 2 : w / 2 - 2;
    const int cx = w / 2, cy = wide ? h / 2 + 6 : h / 2;
    if (wide) wideHeader(parent, (title && title[0]) ? title : "ATTITUDE");

    v.draw = new HorizonDraw();                                 // for good, as the screen
    v.draw->r = (int16_t)r;
    v.draw->ppd = r / (rangeDeg > 2 ? rangeDeg : 20.0f);
    hzScale(*v.draw);
    hzWork(*v.draw);
    v.face = shape(parent, 2 * r, 2 * r);
    lv_obj_set_pos(v.face, cx - r, cy - r);
    lv_obj_add_event_cb(v.face, horizonDrawCb, LV_EVENT_DRAW_MAIN, v.draw);

    if (wide) {
        const int side = (w - 2 * r) / 4;                          // the middle of each side
        hzReadout(parent, "SLOPE", side - w / 2, 70, true, &v.grade, &v.gradeSub);
        hzReadout(parent, "BANK", w / 2 - side, 70, true, &v.bank, &v.bankSub);
    } else {
        hzReadout(parent, "SLOPE", -(int)(0.34f * r), cy + (int)(0.40f * r), false, &v.grade, &v.gradeSub);
        hzReadout(parent, "BANK", (int)(0.34f * r), cy + (int)(0.40f * r), false, &v.bank, &v.bankSub);
    }
}

void horizonUpdate(HorizonView &v, float pitchDeg, bool pitchOk, float rollDeg, bool rollOk,
                   float gradePct, bool gradeOk) {
    if (!v.draw) return;
    const bool ok = pitchOk || rollOk;
    const int16_t p = pitchOk ? (int16_t)lroundf(pitchDeg * 10) : 0;
    const int16_t rr = rollOk ? (int16_t)lroundf(rollDeg * 10) : 0;
    if (p != v.lastP || rr != v.lastR || (int8_t)ok != v.lastOk) {
        v.lastP = p; v.lastR = rr; v.lastOk = (int8_t)ok;
        v.draw->pitch = p / 10.0f;
        v.draw->roll = rr / 10.0f;
        v.draw->ok = ok;
        hzWork(*v.draw);
        lv_obj_invalidate(v.face);
    }
    char t[24];
    if (gradeOk || pitchOk) {
        const float g = gradeOk ? gradePct : tanf(pitchDeg * HZ_DEG) * 100;
        const bool flat = fabsf(g) < 0.05f;
        NumLine(t, sizeof t).num(flat ? 0 : g, 1, !flat) << "%";
        setText(v.grade, v.lastGrade, sizeof v.lastGrade, t);
        NumLine sub(t, sizeof t);
        if (pitchOk && fabsf(pitchDeg) < 0.05f) sub << "LEVEL";
        else if (pitchOk) (sub << (pitchDeg > 0 ? "UP " : "DOWN ")).num(fabsf(pitchDeg), 1) << "\xC2\xB0";
        setText(v.gradeSub, v.lastGSub, sizeof v.lastGSub, t);
    } else {
        setText(v.grade, v.lastGrade, sizeof v.lastGrade, "--");
        setText(v.gradeSub, v.lastGSub, sizeof v.lastGSub, "");
    }
    if (rollOk) {
        NumLine(t, sizeof t).num(fabsf(rollDeg), 1) << "\xC2\xB0";
        setText(v.bank, v.lastBank, sizeof v.lastBank, t);
        setText(v.bankSub, v.lastBSub, sizeof v.lastBSub,
              fabsf(rollDeg) < 0.05f ? "LEVEL" : rollDeg > 0 ? "RIGHT LOW" : "LEFT LOW");
    } else {
        setText(v.bank, v.lastBank, sizeof v.lastBank, "--");
        setText(v.bankSub, v.lastBSub, sizeof v.lastBSub, "");
    }
}

/* ═══════════════════════════════ the CVT ═══════════════════════════════ */

/** @brief One of the converter's three boxes: a label with a background. */
static lv_obj_t *cvtBox(lv_obj_t *parent, const char *txt, int x, int y, bool wide) {
    lv_obj_t *b = label(parent, txt, uiThemeFont(wide ? 16 : 12, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(uiPanel()), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b, 4, 0);
    lv_obj_set_style_pad_hor(b, wide ? 10 : 5, 0);
    lv_obj_set_style_pad_ver(b, wide ? 4 : 2, 0);
    return b;
}

void cvtBuild(CvtView &v, lv_obj_t *parent, int w, int h, const char *title) {
    const bool wide = w > h * 1.4f;
    if (wide) {
        wideHeader(parent, (title && title[0]) ? title : "CVT");
        // Left: the gear, its step and arrows, the mode under them.
        v.gear   = label(parent, "--", uiThemeFont(96, true), uiText(), LV_ALIGN_TOP_LEFT, 28, 44);
        v.step   = label(parent, "", uiThemeFont(44, true), uiAccent(), LV_ALIGN_TOP_LEFT, 112, 84);
        v.arrows = label(parent, "", uiThemeFont(20, false), uiText(), LV_ALIGN_TOP_LEFT, 170, 78);
        lv_obj_set_style_text_line_space(v.arrows, -2, 0);
        v.mode   = label(parent, "CVT", uiThemeFont(18, false), uiAccent(), LV_ALIGN_TOP_LEFT, 30, 162);
        lv_obj_set_style_text_letter_space(v.mode, 1, 0);
        // Right: the ratio on its bar, the converter, the fluid.
        v.ratio  = label(parent, "--", uiThemeFont(32, true), uiText(), LV_ALIGN_TOP_LEFT, 246, 40);
        v.bar    = lv_bar_create(parent);
        lv_obj_set_size(v.bar, 210, 12);
        lv_obj_set_pos(v.bar, 248, 86);
        label(parent, "LOW", uiThemeFont(12, false), uiMuted(), LV_ALIGN_TOP_LEFT, 248, 102);
        label(parent, "OD", uiThemeFont(12, false), uiMuted(), LV_ALIGN_TOP_LEFT, 440, 102);
        static const char *const TC[3] = {"OPEN", "SLIP", "LOCK"};
        for (int i = 0; i < 3; i++) v.tc[i] = cvtBox(parent, TC[i], 248 + i * 72, 132, true);
        v.atf  = label(parent, "CVTF --", uiThemeFont(24, false), uiText(), LV_ALIGN_TOP_LEFT, 248, 180);
        v.slip = label(parent, "", uiThemeFont(16, false), uiMuted(), LV_ALIGN_TOP_LEFT, 248, 214);
    } else {
        // Everything above y 182: a lamp strip kept up (a race layout) sits under it.
        v.mode   = label(parent, "CVT", uiThemeFont(14, false), uiAccent(), LV_ALIGN_TOP_MID, 0, 26);
        lv_obj_set_style_text_letter_space(v.mode, 1, 0);
        v.gear   = label(parent, "--", uiThemeFont(48, true), uiText(), LV_ALIGN_TOP_MID, -16, 44);
        v.step   = label(parent, "", uiThemeFont(28, true), uiAccent(), LV_ALIGN_TOP_MID, 26, 60);
        v.arrows = label(parent, "", uiThemeFont(14, false), uiText(), LV_ALIGN_TOP_MID, 56, 54);
        lv_obj_set_style_text_line_space(v.arrows, -2, 0);
        v.bar    = lv_bar_create(parent);
        lv_obj_set_size(v.bar, 150, 10);
        lv_obj_align(v.bar, LV_ALIGN_TOP_MID, 0, 104);
        label(parent, "LOW", uiThemeFont(12, false), uiMuted(), LV_ALIGN_TOP_MID, -62, 118);
        label(parent, "OD", uiThemeFont(12, false), uiMuted(), LV_ALIGN_TOP_MID, 66, 118);
        v.ratio  = label(parent, "--", uiThemeFont(14, false), uiText(), LV_ALIGN_TOP_MID, 0, 118);
        static const char *const TC[3] = {"OPEN", "SLIP", "LOCK"};
        for (int i = 0; i < 3; i++) {
            v.tc[i] = cvtBox(parent, TC[i], 0, 0, false);
            lv_obj_align(v.tc[i], LV_ALIGN_TOP_MID, (i - 1) * 50, 140);
        }
        v.atf  = label(parent, "CVTF --", uiThemeFont(14, false), uiText(), LV_ALIGN_TOP_MID, -38, 164);
        v.slip = label(parent, "", uiThemeFont(12, false), uiMuted(), LV_ALIGN_TOP_MID, 46, 166);
    }
    lv_bar_set_range(v.bar, 0, 1000);
    lv_obj_set_style_bg_color(v.bar, lv_color_hex(uiPanel()), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(v.bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(v.bar, lv_color_hex(uiAccent()), LV_PART_INDICATOR);
    lv_obj_set_style_radius(v.bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(v.bar, 3, LV_PART_INDICATOR);
    lv_obj_clear_flag(v.bar, LV_OBJ_FLAG_CLICKABLE);
    lv_bar_set_value(v.bar, 0, LV_ANIM_OFF);
}

void cvtUpdate(CvtView &v, const CvtState &s) {
    if (!v.gear) return;
    static const char *const MODES[5] = {"AUTO", "MANUAL", "NEUTRAL IDLE", "ENGINE OFF", "KEY ON"};
    const char *mode = s.mode >= 0 && s.mode < 5 ? MODES[s.mode] : s.lever == 'M' ? "MANUAL" : "CVT";
    setText(v.mode, v.lastMode, sizeof v.lastMode, mode);

    char t[24];
    if (s.lever) { t[0] = s.lever; t[1] = '\0'; }
    else if (s.gear) snprintf(t, sizeof t, "%d", (int)s.gear);
    else strlcpy(t, "--", sizeof t);
    setText(v.gear, v.lastGear, sizeof v.lastGear, t);
    // The step beside the letter: in D the CVT's virtual gear (1-4: 6 is the
    // neutral idle control, 7 R, 8 P), in M its manual one.
    if (s.gear >= 1 && ((s.lever == 'D' && s.gear <= 4) || (s.lever == 'M' && s.gear <= 9)))
        snprintf(t, sizeof t, "%d", (int)s.gear);
    else t[0] = '\0';
    setText(v.step, v.lastStep, sizeof v.lastStep, t);
    const char *ar = "";
    if (s.lever == 'M' && s.arrows > 0)
        ar = s.arrows == 3 ? LV_SYMBOL_UP "\n" LV_SYMBOL_DOWN : s.arrows == 1 ? LV_SYMBOL_UP "\n " : " \n" LV_SYMBOL_DOWN;
    setText(v.arrows, v.lastArrows, sizeof v.lastArrows, ar);

    if (!isnan(s.ratio) && s.ratio > 0.1f) {
        NumLine(t, sizeof t).num(s.ratio, 2) << " : 1";
        float f = (CVT_RATIO_LOW - s.ratio) / (CVT_RATIO_LOW - CVT_RATIO_OD);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        const int16_t b = (int16_t)lroundf(f * 1000);
        if (b != v.lastBar) {
            v.lastBar = b;
            if (fastDrawBarMoves(v.bar, b)) lv_bar_set_value(v.bar, b, LV_ANIM_OFF);
        }
    } else {
        strlcpy(t, "--", sizeof t);
        if (v.lastBar != 0) { v.lastBar = 0; lv_bar_set_value(v.bar, 0, LV_ANIM_OFF); }
    }
    setText(v.ratio, v.lastRatio, sizeof v.lastRatio, t);

    const int8_t tc = s.tc >= 0 && s.tc <= 2 ? s.tc : -1;
    if (tc != v.lastTc) {
        v.lastTc = tc;
        for (int i = 0; i < 3; i++) {
            const bool on = i == tc;
            lv_obj_set_style_bg_color(v.tc[i], lv_color_hex(on ? uiAccent() : uiPanel()), 0);
            lv_obj_set_style_text_color(v.tc[i], lv_color_hex(on ? uiBg() : uiMuted()), 0);
        }
    }

    uint32_t rgb = uiText();
    if (!isnan(s.atf)) {
        (NumLine(t, sizeof t) << "CVTF ").num(s.atf, 0) << "\xC2\xB0" "C";
        rgb = s.atf >= CVT_ATF_CRIT ? uiCrit() : s.atf >= CVT_ATF_WARN ? uiWarn() : uiText();
    } else {
        strlcpy(t, "CVTF --", sizeof t);
    }
    setText(v.atf, v.lastAtf, sizeof v.lastAtf, t);
    if (rgb != v.lastAtfRgb) { v.lastAtfRgb = rgb; lv_obj_set_style_text_color(v.atf, lv_color_hex(rgb), 0); }
    NumLine slip(t, sizeof t);
    if (!isnan(s.slip)) (slip << "SLIP ").num(s.slip, 0) << " rpm";
    setText(v.slip, v.lastSlip, sizeof v.lastSlip, t);
}

/* ═══════════════════════════ the car from above ══════════════════════════ */

/* The Legacy BM's measures [m]: the wheelbase is the layout's. */
static constexpr float CAR_W = 1.78f, CAR_LEN = 4.735f, CAR_RO = 1.035f, CAR_TRACK = 1.53f;
static constexpr int   CAR_PTS = 2 * 6 + 2 * CAR_PATH_PTS;         /**< Points of side + path lines. */
static constexpr float DEG = 0.017453293f;                         /**< To radians.                  */
static constexpr float CAR_FRONT = CAR_LEN - CAR_RO;               /**< Front bumper [m].            */

static int carX(const CarView &v, float x) { return (int)lroundf(v.cx + x * v.ppm); }
static int carY(const CarView &v, float y) { return (int)lroundf(v.axleY - y * v.ppm); }

/**
 * @brief Where the steering takes the car: the single-track model. Its road
 *        wheels at @p road degrees, every point of it turns about one centre
 *        on the rear axle's line.
 */
struct Track {
    bool  curved;
    float R;                                          /**< Of the rear axle's middle [m]. */
    Track(float wb, float road) {
        const float t = tanf(road * DEG);
        curved = fabsf(t) > 1e-4f;
        R = curved ? wb / t : 0;
    }
};
/** @brief How far round that is after @p sArc metres. Worked out once for all
 *         the points that far along: there is no FPU on the round board. */
struct TrackStep {
    float s, sn, cs;
    TrackStep(const Track &tr, float sArc) : s(sArc), sn(0), cs(1) {
        if (!tr.curved) return;
        const float phi = sArc / tr.R, q = phi * phi;
        if (q > 0.7f) { cs = cosf(phi); sn = sinf(phi); return; }
        // The first terms of either: to the last bit or two of a float up to
        // 0.84 rad (the path reaches 0.6), at a third of the library's cost.
        sn = phi * (1 - q * (1 / 6.0f) * (1 - q * (1 / 20.0f) * (1 - q * (1 / 42.0f) * (1 - q * (1 / 72.0f)))));
        cs = 1 - q * 0.5f * (1 - q * (1 / 12.0f) * (1 - q * (1 / 30.0f) * (1 - q * (1 / 56.0f) * (1 - q * (1 / 90.0f)))));
    }
};
/** @brief The point at @p x0, @p y0 of the car, a step further on. */
static void trackPoint(const Track &tr, const TrackStep &st, float x0, float y0, float &x, float &y) {
    x = x0;
    y = y0 + st.s;
    if (!tr.curved) return;
    const float cxm = -tr.R, dx = x0 - cxm, dy = y0;
    x = cxm + dx * st.cs - dy * st.sn;
    y = dx * st.sn + dy * st.cs;
}

/**
 * @brief What of the canvas the steering moves, in the parent's coordinates:
 *        the front wheels, the path's centre guide and its rungs. Worked out
 *        when the angle changes, not in every piece of every frame.
 */
struct CarMoving {
    lv_point_t wheel[2][2];
    lv_point_t guide[6][2];
    lv_point_t rung[4][2];
    uint8_t    guides, rungs;                         /**< How many are drawn.    */
    lv_area_t  box;                                   /**< Round guide and rungs; x2 < x1: none. */
};
/** @brief A car's memory: its lines' points (LVGL keeps the address) and what
 *         the canvas is drawn from. */
struct CarPtsAndSnap {
    lv_point_t pts[CAR_PTS];                          /**< First: CarView::pts.   */
    CarMoving  mv;
    CarView    snap;
};

static void boxAdd(lv_area_t &b, const lv_point_t &p) {
    if (b.x2 < b.x1) { b.x1 = b.x2 = p.x; b.y1 = b.y2 = p.y; return; }
    if (p.x < b.x1) b.x1 = p.x;
    if (p.x > b.x2) b.x2 = p.x;
    if (p.y < b.y1) b.y1 = p.y;
    if (p.y > b.y2) b.y2 = p.y;
}

/** The gear and the steering angle in the bay's corners. */
static void hudGearBox(const CarView &v, lv_area_t &a) {
    a.x1 = (lv_coord_t)(v.bayCard ? v.bayX + 10 : 18);
    a.y1 = (lv_coord_t)(v.bayCard ? v.bayY + 8 : 99);
    a.x2 = (lv_coord_t)(a.x1 + 24);
    a.y2 = (lv_coord_t)(a.y1 + 22);
}
static void hudAngleBox(const CarView &v, lv_area_t &a) {
    if (v.bayCard) {
        const int x2 = v.bayX + v.bayW - 1, y1 = v.bayY;
        a = {(lv_coord_t)(x2 - 74), (lv_coord_t)(y1 + 12), (lv_coord_t)(x2 - 10), (lv_coord_t)(y1 + 28)};
    } else {
        a = {160, 104, 222, 120};
    }
}

/** Everything of the car's own shape, its mirrors and turned wheels included. */
static void carShell(const CarView &v, lv_area_t &a) {
    a = {(lv_coord_t)(carX(v, -CAR_W / 2 - 0.36f) - 3), (lv_coord_t)(carY(v, CAR_FRONT) - 3),
         (lv_coord_t)(carX(v, CAR_W / 2 + 0.36f) + 3), (lv_coord_t)(carY(v, -CAR_RO) + 6)};
}

/** The front wheels and the path's guide and rungs, as @p v stands now. */
static void carMoving(const CarView &v, CarMoving &m) {
    memset(&m, 0, sizeof m);
    m.box = {0, 0, -1, -1};
    const float wb = v.g.wheelbase;
    const float road = (v.lastAngleOk ? (float)v.lastDeg : 0.0f) / v.g.ratio;
    auto pt = [&](float x, float y) { return lv_point_t{(lv_coord_t)carX(v, x), (lv_coord_t)carY(v, y)}; };

    const float sn = sinf(road * DEG) * 0.31f, cs = cosf(road * DEG) * 0.31f;
    for (int k = 0; k < 2; k++) {
        const float wx = (k ? 1.0f : -1.0f) * (CAR_W / 2 - 0.03f);
        m.wheel[k][0] = pt(wx + sn, wb - cs);
        m.wheel[k][1] = pt(wx - sn, wb + cs);
    }
    if (!v.lastDir) return;
    const float y0 = v.lastDir < 0 ? -CAR_RO : CAR_FRONT;
    const float room = (v.lastDir < 0 ? v.bottom - carY(v, y0) : carY(v, y0) - v.top) / v.ppm;
    const float len = room < v.g.pathM ? (room > 0 ? room : 0) : v.g.pathM;
    const Track tr(wb, road);
    if (len > 0.25f) {
        for (int seg = 0; seg < 6; seg++) {
            float x, y;
            trackPoint(tr, TrackStep(tr, v.lastDir * len * (seg / 6.0f)), 0, y0, x, y);
            m.guide[seg][0] = pt(x, y);
            trackPoint(tr, TrackStep(tr, v.lastDir * len * ((seg + 0.55f) / 6.0f)), 0, y0, x, y);
            m.guide[seg][1] = pt(x, y);
            boxAdd(m.box, m.guide[seg][0]);
            boxAdd(m.box, m.guide[seg][1]);
        }
        m.guides = 6;
    }
    // Distance cross-rungs at 0.45 m, 0.90 m, 1.35 m, 2.00 m.
    static const float RUNGS[4] = { 0.45f, 0.90f, 1.35f, 2.00f };
    for (int r = 0; r < 4 && !(RUNGS[r] > len - 0.06f); r++) {
        const TrackStep st(tr, v.lastDir * RUNGS[r]);
        float x, y;
        trackPoint(tr, st, -CAR_W / 2 + 0.08f, y0, x, y);
        m.rung[r][0] = pt(x, y);
        trackPoint(tr, st,  CAR_W / 2 - 0.08f, y0, x, y);
        m.rung[r][1] = pt(x, y);
        boxAdd(m.box, m.rung[r][0]);
        boxAdd(m.box, m.rung[r][1]);
        m.rungs = (uint8_t)(r + 1);
    }
}

/**
 * @brief Custom vector renderer for the top-down Subaru Legacy B4 (BM) sedan:
 *        bay card & radar rings, trajectory distance ladder, light cones & tail
 *        lights, steerable wheels, open-door swing wedges, open boot/bonnet
 *        panels, sculpted sedan chassis, wing mirrors, hood creases, trapezoid
 *        windshield + roof + rear window + A/B/C pillars, and live HUD badges.
 */
static void carCanvasDrawCb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const CarPtsAndSnap *buf = static_cast<const CarPtsAndSnap *>(lv_event_get_user_data(e));
    if (!buf) return;
    const CarView &v = buf->snap;
    const CarMoving &m = buf->mv;

    lv_obj_t *parent = lv_obj_get_parent(obj);
    lv_area_t pbox;
    lv_obj_get_coords(parent, &pbox);
    lv_area_t cbox;
    lv_obj_get_coords(obj, &cbox);

    auto sx = [&](float xm) -> lv_coord_t { return (lv_coord_t)(pbox.x1 + carX(v, xm)); };
    auto sy = [&](float ym) -> lv_coord_t { return (lv_coord_t)(pbox.y1 + carY(v, ym)); };
    auto at = [&](const lv_point_t &p) {
        return lv_point_t{(lv_coord_t)(pbox.x1 + p.x), (lv_coord_t)(pbox.y1 + p.y)};
    };

    // 1. Optional landscape bay card.
    if (v.bayCard) {
        lv_draw_rect_dsc_t card;
        lv_draw_rect_dsc_init(&card);
        card.radius = uiThemeRadius();
        card.bg_color = lv_color_hex(uiCard());
        if (!uiThemeFlat() && uiCardLow() != uiCard()) {
            card.bg_grad.stops_count = 2;
            card.bg_grad.dir = LV_GRAD_DIR_VER;
            card.bg_grad.stops[0].color = lv_color_hex(uiCard());
            card.bg_grad.stops[0].frac = 0;
            card.bg_grad.stops[1].color = lv_color_hex(uiCardLow());
            card.bg_grad.stops[1].frac = 255;
        }
        card.bg_opa = LV_OPA_COVER;
        card.border_width = uiThemeBorderW();
        card.border_color = lv_color_hex(uiLineSoft());
        card.border_opa = LV_OPA_COVER;
        lv_draw_rect(ctx, &card, &cbox);
    }

    // 2. Subtle front & rear radar proximity arcs.
    {
        lv_draw_arc_dsc_t ad;
        lv_draw_arc_dsc_init(&ad);
        ad.width = 1;
        ad.color = lv_color_hex(uiLineSoft());
        ad.opa = LV_OPA_70;
        const lv_point_t fc = { sx(0), sy(CAR_FRONT - 0.85f) };
        const lv_point_t rc = { sx(0), sy(-CAR_RO + 0.85f) };
        const uint16_t r1 = (uint16_t)lroundf(1.35f * v.ppm), r2 = (uint16_t)lroundf(1.85f * v.ppm);
        if (sy(CAR_FRONT) - (int)(0.55f * v.ppm) > pbox.y1 + v.top + 2)
            lv_draw_arc(ctx, &ad, &fc, r1, 246, 294);
        if (sy(CAR_FRONT) - (int)(1.05f * v.ppm) > pbox.y1 + v.top + 2)
            lv_draw_arc(ctx, &ad, &fc, r2, 250, 290);
        if (sy(-CAR_RO) + (int)(0.55f * v.ppm) < pbox.y1 + v.bottom - 2)
            lv_draw_arc(ctx, &ad, &rc, r1, 66, 114);
        if (sy(-CAR_RO) + (int)(1.05f * v.ppm) < pbox.y1 + v.bottom - 2)
            lv_draw_arc(ctx, &ad, &rc, r2, 70, 110);
    }

    const float wb = v.g.wheelbase;
    const uint8_t lamps = v.lastLamps == 0xFF ? 0 : v.lastLamps;
    const bool lightsOn = (lamps & 4) != 0, highOn = (lamps & 8) != 0;
    const bool turnL = (lamps & 1) != 0, turnR = (lamps & 2) != 0;

    // 3. Dynamic trajectory distance rungs & centre guide when path is active.
    if (v.lastDir != 0) {
        const uint32_t pcol = v.pathRgb ? v.pathRgb : UI_ACCENT;
        lv_draw_line_dsc_t cl;                                   // centre guide track
        lv_draw_line_dsc_init(&cl);
        cl.width = 1;
        cl.color = lv_color_hex(pcol);
        cl.opa = LV_OPA_30;
        for (int seg = 0; seg < m.guides; seg++) {
            const lv_point_t pA = at(m.guide[seg][0]), pB = at(m.guide[seg][1]);
            lv_draw_line(ctx, &cl, &pA, &pB);
        }
        for (int r = 0; r < m.rungs; r++) {
            lv_draw_line_dsc_t rl;
            lv_draw_line_dsc_init(&rl);
            rl.width = (r == 0 && v.lastDir < 0) ? 2 : 1;
            rl.color = lv_color_hex((r == 0 && v.lastDir < 0) ? UI_WARN : pcol);
            rl.opa = (r == 0) ? LV_OPA_60 : (r == 1 ? LV_OPA_40 : LV_OPA_20);
            const lv_point_t pL = at(m.rung[r][0]), pR = at(m.rung[r][1]);
            lv_draw_line(ctx, &rl, &pL, &pR);
        }
    }

    // 4. Headlamp forward light cones & red tail lamps.
    if (lightsOn || highOn) {
        const float beamLen = highOn ? 1.10f : 0.72f;
        const lv_coord_t minY = (lv_coord_t)(pbox.y1 + v.top);
        lv_draw_rect_dsc_t bd;
        lv_draw_rect_dsc_init(&bd);
        bd.bg_color = lv_color_hex(highOn ? UI_LAMP_BLUE : UI_LAMP_GREEN);
        bd.bg_opa = highOn ? LV_OPA_30 : LV_OPA_20;
        for (int k = 0; k < 2; k++) {
            const float sgn = k ? 1.0f : -1.0f;
            const float cx0 = sgn * (CAR_W / 2 - 0.30f);
            lv_coord_t yFar = sy(CAR_FRONT + beamLen);
            if (yFar < minY) yFar = minY;
            const lv_coord_t yNear = sy(CAR_FRONT - 0.04f);
            if (yFar < yNear - 3) {
                lv_point_t cone[4] = {
                    { sx(cx0 - 0.16f), yNear },
                    { sx(cx0 + 0.16f), yNear },
                    { sx(cx0 + 0.36f), yFar  },
                    { sx(cx0 - 0.36f), yFar  },
                };
                lv_draw_polygon(ctx, &bd, cone, 4);
            }
        }
        // Tail-light strips on rear corners.
        lv_draw_rect_dsc_t td;
        lv_draw_rect_dsc_init(&td);
        td.radius = 1;
        td.bg_color = lv_color_hex(UI_CRIT);
        td.bg_opa = LV_OPA_80;
        const int tw = (int)lroundf(0.16f * v.ppm);
        for (int k = 0; k < 2; k++) {
            const lv_coord_t tx = sx((k ? 1.0f : -1.0f) * (CAR_W / 2 - 0.28f));
            const lv_coord_t ty = sy(-CAR_RO + 0.07f);
            lv_area_t ta = { (lv_coord_t)(tx - tw), (lv_coord_t)(ty - 1),
                             (lv_coord_t)(tx + tw), (lv_coord_t)(ty + 2) };
            lv_draw_rect(ctx, &td, &ta);
        }
    }

    // 5. Open-door amber swing wedges & open boot/bonnet lid panels.
    {
        lv_draw_rect_dsc_t wd;
        lv_draw_rect_dsc_init(&wd);
        wd.bg_color = lv_color_hex(UI_WARN);
        wd.bg_opa = LV_OPA_20;
        for (int i = 0; i < 4; i++) {
            if (v.lastSide[i] != 1) continue;
            const float sgn = (i & 1) ? 1.0f : -1.0f;
            const float y1 = (i < 2 ? 0.80f : 0.42f) * wb, y2 = (i < 2 ? 0.42f : 0.08f) * wb;
            const float len = y1 - y2, x = sgn * CAR_W / 2;
            lv_point_t tri[3] = {
                { sx(x), sy(y1) },
                { sx(x + sgn * len * 0.82f), sy(y1 - len * 0.57f) },
                { sx(x), sy(y2) },
            };
            lv_draw_polygon(ctx, &wd, tri, 3);
        }
        for (int i = 4; i < 6; i++) {
            if (v.lastSide[i] != 1) continue;
            const bool boot = i == 4;
            const float yBase = boot ? -CAR_RO + 0.06f : CAR_FRONT - 0.06f;
            const float yOpen = boot ? -CAR_RO - 0.40f : CAR_FRONT + 0.40f;
            lv_point_t lid[4] = {
                { sx(-CAR_W / 2 + 0.24f), sy(yBase) },
                { sx( CAR_W / 2 - 0.24f), sy(yBase) },
                { sx( CAR_W / 2 - 0.28f), sy(yOpen) },
                { sx(-CAR_W / 2 + 0.28f), sy(yOpen) },
            };
            lv_draw_polygon(ctx, &wd, lid, 4);
        }
    }

    // 6. Chassis drop shadow + sculpted Legacy B4 sedan body shell: some forty
    // points, passed over in a piece of the frame beside the car.
    lv_area_t shell;
    carShell(v, shell);
    lv_area_move(&shell, pbox.x1, pbox.y1);
    if (_lv_area_is_on(ctx->clip_area, &shell)) {
        const lv_coord_t bx1 = sx(-CAR_W / 2), bx2 = sx(CAR_W / 2);
        const lv_coord_t by1 = sy(CAR_FRONT),  by2 = sy(-CAR_RO);
        const lv_coord_t rad = (lv_coord_t)lroundf(0.42f * v.ppm);

        lv_draw_rect_dsc_t sh;
        lv_draw_rect_dsc_init(&sh);
        sh.radius = rad + 2;
        sh.bg_color = lv_color_hex(UI_BG_NIGHT);
        sh.bg_opa = LV_OPA_50;
        lv_area_t sha = { (lv_coord_t)(bx1 - 2), (lv_coord_t)(by1 + 2),
                          (lv_coord_t)(bx2 + 2), (lv_coord_t)(by2 + 4) };
        lv_draw_rect(ctx, &sh, &sha);

        lv_draw_rect_dsc_t bd;
        lv_draw_rect_dsc_init(&bd);
        bd.radius = rad;
        bd.bg_color = lv_color_hex(UI_CARD);
        bd.bg_grad.stops_count = 2;
        bd.bg_grad.dir = LV_GRAD_DIR_VER;
        bd.bg_grad.stops[0].color = lv_color_hex(UI_CARD);
        bd.bg_grad.stops[0].frac = 0;
        bd.bg_grad.stops[1].color = lv_color_hex(UI_PANEL);
        bd.bg_grad.stops[1].frac = 255;
        bd.bg_opa = LV_OPA_COVER;
        bd.border_width = 2;
        bd.border_color = lv_color_hex(UI_MUTED);
        bd.border_opa = LV_OPA_90;
        lv_area_t ba = { bx1, by1, bx2, by2 };
        lv_draw_rect(ctx, &bd, &ba);

        // Dark recessed wheel-arch cutouts + all four tires (front two steerable, rear fixed).
        {
            const int ww = (int)lroundf(0.22f * v.ppm) < 5 ? 5 : (int)lroundf(0.22f * v.ppm);
            lv_draw_rect_dsc_t well;
            lv_draw_rect_dsc_init(&well);
            well.radius = 2;
            well.bg_color = lv_color_hex(UI_BG_NIGHT);
            well.bg_opa = LV_OPA_90;
            const int wh = (int)lroundf(0.36f * v.ppm);
            for (int k = 0; k < 2; k++) {
                const lv_coord_t wx = sx((k ? 1.0f : -1.0f) * (CAR_W / 2 - 0.03f));
                lv_area_t fw = { (lv_coord_t)(wx - ww / 2 - 1), (lv_coord_t)(sy(wb) - wh),
                                 (lv_coord_t)(wx + ww / 2 + 1), (lv_coord_t)(sy(wb) + wh) };
                lv_area_t rw = { (lv_coord_t)(wx - ww / 2 - 1), (lv_coord_t)(sy(0) - wh),
                                 (lv_coord_t)(wx + ww / 2 + 1), (lv_coord_t)(sy(0) + wh) };
                lv_draw_rect(ctx, &well, &fw);
                lv_draw_rect(ctx, &well, &rw);
            }

            lv_draw_line_dsc_t wl;
            lv_draw_line_dsc_init(&wl);
            wl.width = ww;
            wl.round_start = 1;
            wl.round_end = 1;
            wl.opa = LV_OPA_COVER;

            for (int k = 0; k < 2; k++) {
                const float wx = (k ? 1.0f : -1.0f) * (CAR_W / 2 - 0.03f);
                wl.color = lv_color_hex(v.lastAngleOk ? UI_TEXT_DIM : UI_MUTED);
                const lv_point_t f0 = at(m.wheel[k][0]), f1 = at(m.wheel[k][1]);
                lv_draw_line(ctx, &wl, &f0, &f1);

                wl.color = lv_color_hex(UI_DIM);
                lv_point_t r0 = { sx(wx), sy(-0.30f) }, r1 = { sx(wx), sy(0.30f) };
                lv_draw_line(ctx, &wl, &r0, &r1);

                if (v.lastHandbrake == 1) {
                    lv_draw_rect_dsc_t hb;
                    lv_draw_rect_dsc_init(&hb);
                    hb.radius = LV_RADIUS_CIRCLE;
                    hb.bg_color = lv_color_hex(UI_CRIT);
                    hb.bg_opa = LV_OPA_COVER;
                    const lv_coord_t hx = sx(wx), hy = sy(0);
                    lv_area_t ha = { (lv_coord_t)(hx - 2), (lv_coord_t)(hy - 2),
                                     (lv_coord_t)(hx + 2), (lv_coord_t)(hy + 2) };
                    lv_draw_rect(ctx, &hb, &ha);
                }
            }
        }

        // Side wing mirrors (light up green when turn signal flashes).
        {
            lv_draw_line_dsc_t ml;
            lv_draw_line_dsc_init(&ml);
            ml.width = 3;
            ml.round_start = 1;
            ml.round_end = 1;
            ml.opa = LV_OPA_COVER;
            for (int k = 0; k < 2; k++) {
                const float sgn = k ? 1.0f : -1.0f;
                const bool blink = k ? turnR : turnL;
                ml.color = lv_color_hex(blink ? UI_LAMP_GREEN : UI_MUTED);
                lv_point_t m0 = { sx(sgn * (CAR_W / 2 - 0.04f)), sy(0.74f * wb) };
                lv_point_t m1 = { sx(sgn * (CAR_W / 2 + 0.15f)), sy(0.70f * wb) };
                lv_draw_line(ctx, &ml, &m0, &m1);
            }
        }

        // Inner beltline / fender contour.
        if (bx2 - bx1 > 20) {
            lv_draw_rect_dsc_t in;
            lv_draw_rect_dsc_init(&in);
            in.radius = rad > 3 ? rad - 3 : 2;
            in.bg_opa = LV_OPA_TRANSP;
            in.border_width = 1;
            in.border_color = lv_color_hex(UI_LINE_SOFT);
            in.border_opa = LV_OPA_80;
            lv_area_t ia = { (lv_coord_t)(bx1 + 4), (lv_coord_t)(by1 + 3),
                             (lv_coord_t)(bx2 - 4), (lv_coord_t)(by2 - 3) };
            lv_draw_rect(ctx, &in, &ia);
        }

        // Front grille bar & converging hood creases.
        lv_draw_rect_dsc_t gr;
        lv_draw_rect_dsc_init(&gr);
        gr.radius = 1;
        gr.bg_color = lv_color_hex(UI_LINE);
        gr.bg_opa = LV_OPA_COVER;
        lv_area_t ga = { sx(-0.32f), sy(CAR_FRONT - 0.08f),
                         sx( 0.32f), (lv_coord_t)(sy(CAR_FRONT - 0.08f) + 2) };
        lv_draw_rect(ctx, &gr, &ga);

        lv_draw_line_dsc_t hl;
        lv_draw_line_dsc_init(&hl);
        hl.width = 1;
        hl.color = lv_color_hex(UI_LINE);
        hl.opa = LV_OPA_80;
        for (int k = 0; k < 2; k++) {
            const float sgn = k ? 1.0f : -1.0f;
            lv_point_t h0 = { sx(sgn * (CAR_W / 2 - 0.20f)), sy(0.84f * wb) };
            lv_point_t h1 = { sx(sgn * 0.30f), sy(CAR_FRONT - 0.14f) };
            lv_draw_line(ctx, &hl, &h0, &h1);
        }

        // 7. 3-piece sedan glasshouse: raked windshield, roof panel, rear window, A/B/C pillars.
        lv_draw_rect_dsc_t gl;
        lv_draw_rect_dsc_init(&gl);
        gl.bg_color = lv_color_hex(UI_LINE_SOFT);
        gl.bg_opa = LV_OPA_COVER;

        const float wxOuter = CAR_W / 2 - 0.17f, wxInner = CAR_W / 2 - 0.28f;
        lv_point_t wind[4] = {
            { sx(-wxOuter), sy(0.84f * wb) },
            { sx( wxOuter), sy(0.84f * wb) },
            { sx( wxInner), sy(0.61f * wb) },
            { sx(-wxInner), sy(0.61f * wb) },
        };
        lv_draw_polygon(ctx, &gl, wind, 4);

        // Subtle cyan reflection highlight on windshield.
        lv_draw_line_dsc_t glint;
        lv_draw_line_dsc_init(&glint);
        glint.width = 1;
        glint.color = lv_color_hex(UI_ACCENT);
        glint.opa = LV_OPA_30;
        lv_point_t g0 = { sx(-wxOuter + 0.10f), sy(0.81f * wb) };
        lv_point_t g1 = { sx(-wxInner + 0.24f), sy(0.64f * wb) };
        lv_draw_line(ctx, &glint, &g0, &g1);

        // Roof panel.
        lv_draw_rect_dsc_t rf;
        lv_draw_rect_dsc_init(&rf);
        rf.radius = 4;
        rf.bg_color = lv_color_hex(UI_CARD_LOW);
        rf.bg_opa = LV_OPA_COVER;
        rf.border_width = 1;
        rf.border_color = lv_color_hex(UI_LINE);
        rf.border_opa = LV_OPA_90;
        lv_area_t ra = { sx(-wxInner), sy(0.60f * wb), sx(wxInner), sy(0.20f * wb) };
        lv_draw_rect(ctx, &rf, &ra);

        // Rear window.
        const float rxOuter = CAR_W / 2 - 0.19f;
        lv_point_t rearW[4] = {
            { sx(-wxInner), sy(0.19f * wb)  },
            { sx( wxInner), sy(0.19f * wb)  },
            { sx( rxOuter), sy(-0.04f * wb) },
            { sx(-rxOuter), sy(-0.04f * wb) },
        };
        lv_draw_polygon(ctx, &gl, rearW, 4);

        // A, B and C pillars connecting roof to beltline.
        for (int k = 0; k < 2; k++) {
            const float sgn = k ? 1.0f : -1.0f;
            lv_point_t a0 = { sx(sgn * wxOuter), sy(0.84f * wb) }, a1 = { sx(sgn * wxInner), sy(0.60f * wb) };
            lv_point_t b0 = { sx(sgn * (CAR_W / 2 - 0.14f)), sy(0.42f * wb) }, b1 = { sx(sgn * wxInner), sy(0.42f * wb) };
            lv_point_t c0 = { sx(sgn * rxOuter), sy(-0.04f * wb) }, c1 = { sx(sgn * wxInner), sy(0.20f * wb) };
            lv_draw_line(ctx, &hl, &a0, &a1);
            lv_draw_line(ctx, &hl, &b0, &b1);
            lv_draw_line(ctx, &hl, &c0, &c1);
        }

        // Rear trunk decklid shut-line.
        lv_point_t d0 = { sx(-CAR_W / 2 + 0.26f), sy(-CAR_RO + 0.13f) };
        lv_point_t d1 = { sx( CAR_W / 2 - 0.26f), sy(-CAR_RO + 0.13f) };
        lv_draw_line(ctx, &hl, &d0, &d1);
    }

    // 8. Subtle live Gear & Steering HUD badges inside the bay (car overview screen).
    if (v.showHud) {
        if (v.lastGear > 0) {
            lv_area_t gba;
            hudGearBox(v, gba);
            lv_area_move(&gba, pbox.x1, pbox.y1);
            const lv_coord_t gx = gba.x1, gy = gba.y1;
            lv_draw_rect_dsc_t gb;
            lv_draw_rect_dsc_init(&gb);
            gb.radius = 6;
            gb.bg_color = lv_color_hex(UI_PANEL);
            gb.bg_opa = LV_OPA_90;
            gb.border_width = 1;
            gb.border_color = lv_color_hex(v.lastGear == 'R' ? UI_WARN : UI_LINE);
            gb.border_opa = LV_OPA_COVER;
            lv_draw_rect(ctx, &gb, &gba);

            char gs[2] = { v.lastGear, '\0' };
            lv_draw_label_dsc_t ld;
            lv_draw_label_dsc_init(&ld);
            ld.font = &lv_font_montserrat_14;
            ld.color = lv_color_hex(v.lastGear == 'R' ? UI_WARN : UI_ACCENT);
            ld.align = LV_TEXT_ALIGN_CENTER;
            lv_area_t gla = { gx, (lv_coord_t)(gy + 3), (lv_coord_t)(gx + 24), (lv_coord_t)(gy + 21) };
            lv_draw_label(ctx, &ld, &gla, gs, nullptr);
        }
        if (v.lastAngleOk) {
            char as[16];
            const int adeg = v.lastDeg < 0 ? -v.lastDeg : v.lastDeg;
            snprintf(as, sizeof as, "%d\xC2\xB0%s", adeg,
                     adeg <= 5 ? "" : (v.lastDeg > 0 ? " L" : " R"));
            lv_draw_label_dsc_t ld;
            lv_draw_label_dsc_init(&ld);
            ld.font = &lv_font_montserrat_12;
            ld.color = lv_color_hex(UI_MUTED);
            ld.align = LV_TEXT_ALIGN_RIGHT;
            lv_area_t ala;
            hudAngleBox(v, ala);
            lv_area_move(&ala, pbox.x1, pbox.y1);
            lv_draw_label(ctx, &ld, &ala, as, nullptr);
        }
    }
}

/** Put line @p l through @p n points (parent coordinates): the object spans
 *  only them, so a change redraws only around it - and no change nothing. */
static void carLine(lv_obj_t *l, lv_point_t *p, const int (*xy)[2], int n) {
    int ox = xy[0][0], oy = xy[0][1];
    for (int i = 1; i < n; i++) { if (xy[i][0] < ox) ox = xy[i][0]; if (xy[i][1] < oy) oy = xy[i][1]; }
    ox -= 6; oy -= 6;
    bool same = lv_obj_get_style_x(l, 0) == ox && lv_obj_get_style_y(l, 0) == oy;
    for (int i = 0; i < n; i++) {
        const lv_point_t q = {(lv_coord_t)(xy[i][0] - ox), (lv_coord_t)(xy[i][1] - oy)};
        same = same && q.x == p[i].x && q.y == p[i].y;
        p[i] = q;
    }
    if (same) return;
    lv_obj_set_pos(l, ox, oy);
    lv_line_set_points(l, p, (uint16_t)n);
}

static lv_obj_t *carLineNew(lv_obj_t *parent, int width, uint32_t color) {
    lv_obj_t *l = lv_line_create(parent);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_line_width(l, width, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(color), 0);
    return l;
}

/** Show or hide - only when it is not so already: LVGL draws an object told to
 *  show whatever it was. */
static void showIf(lv_obj_t *o, bool on) {
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) != on) return;
    if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/** Side @p i (doors FL FR RL RR, boot, bonnet) shut flush on sill, or swung open. */
static void carSide(CarView &v, int i, bool open) {
    int xy[2][2];
    const float wb = v.g.wheelbase;
    if (i < 4) {
        const float sx = (i & 1) ? 1.0f : -1.0f;               // FL RL left, FR RR right
        const float y1 = (i < 2 ? 0.80f : 0.42f) * wb, y2 = (i < 2 ? 0.42f : 0.08f) * wb;
        const float len = y1 - y2;
        const float xShut = sx * (CAR_W / 2 - 0.03f), xHinge = sx * CAR_W / 2;
        if (open) {
            xy[0][0] = carX(v, xHinge);                     xy[0][1] = carY(v, y1);
            xy[1][0] = carX(v, xHinge + sx * len * 0.82f);  xy[1][1] = carY(v, y1 - len * 0.57f);
        } else {
            xy[0][0] = carX(v, xShut);                      xy[0][1] = carY(v, y1 - 0.03f);
            xy[1][0] = carX(v, xShut);                      xy[1][1] = carY(v, y2 + 0.03f);
        }
    } else {
        const bool boot = i == 4;
        const float y = boot ? (open ? -CAR_RO - 0.40f : -CAR_RO + 0.08f)
                             : (open ? CAR_FRONT + 0.40f : CAR_FRONT - 0.08f);
        xy[0][0] = carX(v, -CAR_W / 2 + 0.28f); xy[0][1] = carY(v, y);
        xy[1][0] = carX(v,  CAR_W / 2 - 0.28f); xy[1][1] = carY(v, y);
    }
    lv_obj_set_style_line_width(v.side[i], open ? 3 : 2, 0);
    if (i >= 4) lv_obj_set_style_line_opa(v.side[i], open ? LV_OPA_COVER : LV_OPA_30, 0);
    carLine(v.side[i], v.pts + 2 * i, xy, 2);
}

/** The corners' path: @p dir -1 back from the rear bumper, 1 ahead from the
 *  front one, the road wheels turned @p road degrees (+ left). */
static void carPath(CarView &v, float road, int dir) {
    const float wb = v.g.wheelbase, y0 = dir < 0 ? -CAR_RO : CAR_FRONT;
    const float room = (dir < 0 ? v.bottom - carY(v, y0) : carY(v, y0) - v.top) / v.ppm;
    const float len = room < v.g.pathM ? (room > 0 ? room : 0) : v.g.pathM;
    const Track tr(wb, road);
    int xy[2][CAR_PATH_PTS][2];
    for (int n = 0; n < CAR_PATH_PTS; n++) {
        const TrackStep st(tr, dir * len * n / (CAR_PATH_PTS - 1));
        for (int k = 0; k < 2; k++) {
            float x, y;
            trackPoint(tr, st, (k ? 1.0f : -1.0f) * CAR_W / 2, y0, x, y);
            xy[k][n][0] = carX(v, x);
            xy[k][n][1] = carY(v, y);
        }
    }
    for (int k = 0; k < 2; k++) carLine(v.path[k], v.pts + 12 + CAR_PATH_PTS * k, xy[k], CAR_PATH_PTS);
}

void carBuild(CarView &v, lv_obj_t *parent, int cx, int axleY, float ppm, int top, int bottom,
              const CarGeom &g) {
    v.g = g;
    if (!(v.g.ratio >= 5 && v.g.ratio <= 40)) v.g.ratio = 15.0f;
    if (!(v.g.wheelbase >= 1.5f && v.g.wheelbase <= 4.0f)) v.g.wheelbase = 2.75f;
    v.ppm = ppm; v.cx = cx; v.axleY = axleY; v.top = top; v.bottom = bottom;
    if (!v.pathRgb) v.pathRgb = UI_ACCENT;

    // Canvas spans the bay (explicit bounds: parent width is 0 before LVGL's first layout pass).
    const int cw = v.bayW > 0 ? v.bayW : 240;
    const int ch = v.bayH > 0 ? v.bayH : (bottom - top + 16);
    const int cx0 = v.bayW > 0 ? v.bayX : 0;
    const int cy0 = v.bayH > 0 ? v.bayY : (top > 8 ? top - 8 : 0);
    v.canvas = shape(parent, cw, ch);
    lv_obj_set_pos(v.canvas, cx0, cy0);

    // Invisible bounds box kept at exact chassis coordinates (used by parkUpdate & tests).
    v.body = shape(parent, (int)lroundf(CAR_W * ppm), (int)lroundf(CAR_LEN * ppm));
    lv_obj_set_pos(v.body, carX(v, -CAR_W / 2), carY(v, CAR_FRONT));

    CarPtsAndSnap *buf = new CarPtsAndSnap();                    // for good, as the screen
    v.pts = buf->pts;
    for (int i = 0; i < 6; i++) {
        v.side[i] = carLineNew(parent, 2, UI_LINE);
        carSide(v, i, false);
    }
    for (int i = 0; i < 4; i++) {                                  // indicators at the corners
        lv_obj_t *d = shape(parent, 7, 7);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(UI_LAMP_GREEN), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        const float x = (i & 1 ? 1.0f : -1.0f) * (CAR_W / 2 - 0.04f);
        const float y = i < 2 ? CAR_FRONT - 0.20f : -CAR_RO + 0.20f;
        lv_obj_set_pos(d, carX(v, x) - 3, carY(v, y) - 3);
        lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
        v.corner[i] = d;
    }
    for (int k = 0; k < 2; k++) {                                  // headlights
        const int hw = (int)lroundf(0.36f * ppm) < 6 ? 6 : (int)lroundf(0.36f * ppm);
        lv_obj_t *h = shape(parent, hw, 3);
        lv_obj_set_pos(h, carX(v, (k ? 1.0f : -1.0f) * (CAR_W / 2 - 0.30f)) - hw / 2,
                       carY(v, CAR_FRONT - 0.09f));
        lv_obj_set_style_radius(h, 1, 0);
        lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
        lv_obj_add_flag(h, LV_OBJ_FLAG_HIDDEN);
        v.head[k] = h;
    }
    for (int k = 0; k < 2; k++) {
        v.path[k] = carLineNew(parent, 3, UI_ACCENT);
        lv_obj_add_flag(v.path[k], LV_OBJ_FLAG_HIDDEN);
    }
    v.lastDeg = INT16_MIN;
    v.lastDir = 0;
    carMoving(v, buf->mv);
    buf->snap = v;
    lv_obj_add_event_cb(v.canvas, carCanvasDrawCb, LV_EVENT_DRAW_MAIN, buf);
}

/** Draw @p a (the parent's coordinates, @p grow wider all round) anew: a piece
 *  of the canvas, not the whole bay for a wheel that turned. */
static void carRedraw(const CarView &v, const lv_area_t &a, int grow) {
    if (a.x2 < a.x1 || !v.canvas) return;
    lv_area_t box, r;
    lv_obj_get_coords(lv_obj_get_parent(v.canvas), &box);
    r.x1 = (lv_coord_t)(box.x1 + a.x1 - grow);
    r.y1 = (lv_coord_t)(box.y1 + a.y1 - grow);
    r.x2 = (lv_coord_t)(box.x1 + a.x2 + grow);
    r.y2 = (lv_coord_t)(box.y1 + a.y2 + grow);
    lv_obj_invalidate_area(v.canvas, &r);
}

void carUpdate(CarView &v, const CarState &s) {
    if (!v.body || !v.pts) return;
    CarPtsAndSnap *buf = reinterpret_cast<CarPtsAndSnap *>(v.pts);
    bool whole = false, changed = false;             // the bay drawn anew, or pieces of it
    // Doors: where none is known on its own, "a door is open" lights them all.
    const bool singles = s.door[0] >= 0 || s.door[1] >= 0 || s.door[2] >= 0 || s.door[3] >= 0;
    for (int i = 0; i < 6; i++) {
        int8_t st = i < 4 ? s.door[i] : i == 4 ? s.boot : s.bonnet;
        bool amberShut = false;
        if (i < 4 && !singles && s.anyDoor >= 0) { amberShut = s.anyDoor == 1; st = 0; }
        const int8_t code = amberShut ? 2 : st;                  // 2: one of them, not known which
        if (code == v.lastSide[i]) continue;
        v.lastSide[i] = code;
        whole = true;
        carSide(v, i, code == 1);
        const uint32_t c = code == 1 || code == 2 ? UI_WARN : code == 0 ? UI_MUTED : UI_LINE;
        lv_obj_set_style_line_color(v.side[i], lv_color_hex(c), 0);
    }
    const uint8_t lamps = (uint8_t)((s.turnL ? 1 : 0) | (s.turnR ? 2 : 0) | (s.lights == 1 ? 4 : 0) |
                                    (s.highBeam == 1 ? 8 : 0));
    if (lamps != v.lastLamps) {
        const uint8_t was = v.lastLamps;
        v.lastLamps = lamps;
        changed = true;
        if (was == 0xFF || ((was ^ lamps) & 12)) whole = true;   // beams, tail lamps
        else for (int k = 0; k < 2; k++) {
            // An indicator's flash: the corners are objects of their own, the
            // mirror on its side is the canvas's.
            if (!((was ^ lamps) & (1 << k))) continue;
            const float sgn = k ? 1.0f : -1.0f, wb = v.g.wheelbase;
            lv_area_t a = {0, 0, -1, -1};
            boxAdd(a, {(lv_coord_t)carX(v, sgn * (CAR_W / 2 - 0.04f)), (lv_coord_t)carY(v, 0.74f * wb)});
            boxAdd(a, {(lv_coord_t)carX(v, sgn * (CAR_W / 2 + 0.15f)), (lv_coord_t)carY(v, 0.70f * wb)});
            carRedraw(v, a, 4);
        }
        showIf(v.corner[0], s.turnL); showIf(v.corner[2], s.turnL);
        showIf(v.corner[1], s.turnR); showIf(v.corner[3], s.turnR);
        for (lv_obj_t *h : v.head) {
            showIf(h, s.lights == 1 || s.highBeam == 1);
            lv_obj_set_style_bg_color(h, lv_color_hex(s.highBeam == 1 ? UI_LAMP_BLUE : UI_LAMP_GREEN), 0);
        }
    }
    if (s.handbrake != v.lastHandbrake) { v.lastHandbrake = s.handbrake; whole = true; }
    if (s.gear != v.lastGear) {
        v.lastGear = s.gear;
        changed = true;
        lv_area_t a;
        hudGearBox(v, a);
        if (v.showHud) carRedraw(v, a, 1);
    }

    const int8_t dir = s.angleOk && v.g.path ? (s.reverse ? -1 : 1) : 0;
    const int16_t deg = s.angleOk ? (int16_t)lroundf(s.angle > 3600 ? 3600 : s.angle < -3600 ? -3600 : s.angle) : 0;
    if (deg != v.lastDeg || dir != v.lastDir || s.angleOk != v.lastAngleOk) {
        const bool known = s.angleOk != v.lastAngleOk, turned = dir != v.lastDir;
        v.lastDeg = deg;
        v.lastDir = dir;
        v.lastAngleOk = s.angleOk;
        changed = true;
        for (lv_obj_t *p : v.path) showIf(p, dir != 0);
        if (dir) carPath(v, deg / v.g.ratio, dir);
        // Fifteen degrees of the steering wheel are one of the road wheels:
        // most of its steps move nothing by a whole pixel.
        CarMoving m;
        carMoving(v, m);
        for (int k = 0; k < 2; k++) {
            if (!known && !memcmp(m.wheel[k], buf->mv.wheel[k], sizeof m.wheel[k])) continue;
            lv_area_t a = {0, 0, -1, -1};
            for (const lv_point_t *w : {m.wheel[k], buf->mv.wheel[k]}) { boxAdd(a, w[0]); boxAdd(a, w[1]); }
            carRedraw(v, a, 5);
        }
        if (turned || memcmp(m.guide, buf->mv.guide, sizeof m.guide) || memcmp(m.rung, buf->mv.rung, sizeof m.rung)) {
            carRedraw(v, buf->mv.box, 3);
            carRedraw(v, m.box, 3);
        }
        if (v.showHud) {
            lv_area_t a;
            hudAngleBox(v, a);
            carRedraw(v, a, 0);
        }
        buf->mv = m;
    }
    if (whole || changed) buf->snap = v;
    if (whole && v.canvas) lv_obj_invalidate(v.canvas);
}

/* The "car" screen: round, the car in the middle with clear room above/below
   for status & lamp strip; landscape, a recessed car bay card on the left and
   a two-column GT status card on the right. */

void carScreenBuild(CarScreenView &v, lv_obj_t *parent, int w, int h, const CarGeom &g,
                    const char *title) {
    const bool wide = w > h * 1.4f;
    CarGeom gg = g;
    gg.pathM = 1.6f;
    v.car.showHud = true;
    if (wide) {
        wideHeader(parent, (title && title[0]) ? title : "VEHICLE");
        v.car.bayCard = true;
        v.car.bayX = 12; v.car.bayY = 38; v.car.bayW = 228; v.car.bayH = 214;
        const float ppm = 27.5f;
        const int cx = 126, mid = 145;
        const int axleY = (int)lroundf(mid + (CAR_LEN / 2 - CAR_RO) * ppm);
        carBuild(v.car, parent, cx, axleY, ppm, 44, 246, gg);

        // Right-side 5-row motorsport status panel: 1 card object + 2 labels total.
        panelCard(parent, 248, 38, 220, 214, 5);
        lv_obj_t *cap = label(parent, "DOORS\nBOOT\nBONNET\nLIGHTS\nHANDBRAKE", uiThemeFont(14, false),
                              uiMuted(), LV_ALIGN_TOP_LEFT, 264, 50);
        lv_obj_set_style_text_letter_space(cap, 1, 0);
        lv_obj_set_style_text_line_space(cap, 43 - (int)lv_font_get_line_height(uiThemeFont(14, false)), 0);

        const lv_font_t *vf = uiThemeFont(24, false);
        v.vals = label(parent, "", vf, uiTextDim(), LV_ALIGN_TOP_RIGHT, -24, 46);
        lv_obj_set_style_text_align(v.vals, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_text_line_space(v.vals, 43 - (int)lv_font_get_line_height(vf), 0);
        lv_label_set_recolor(v.vals, true);
    } else {
        // Round 240x240: status at y=25 (wide enough chord not to clip) and
        // bottom=180 (clean gap above the bottom warning-lamp pill at y=185).
        v.car.bayX = 0; v.car.bayY = 38; v.car.bayW = w; v.car.bayH = 148;
        const float ppm = 19.5f;
        const int cx = w / 2, mid = 110;
        const int axleY = (int)lroundf(mid + (CAR_LEN / 2 - CAR_RO) * ppm);
        carBuild(v.car, parent, cx, axleY, ppm, 42, 180, gg);
        v.status = label(parent, "", &lv_font_montserrat_14, UI_MUTED, LV_ALIGN_TOP_MID, 0, 25);
    }
}

static void setTextColor(lv_obj_t *l, uint32_t &last, uint32_t rgb) {
    if (last == rgb) return;
    last = rgb;
    lv_obj_set_style_text_color(l, lv_color_hex(rgb), 0);
}

void carScreenUpdate(CarScreenView &v, const CarState &s) {
    carUpdate(v.car, s);
    static const char *const DOOR[4] = {"FL", "FR", "RL", "RR"};
    char doors[24] = "";
    int open = 0, known = 0;
    for (int i = 0; i < 4; i++) {
        if (s.door[i] < 0) continue;
        known++;
        if (s.door[i] == 1) {
            if (open++) strlcat(doors, " ", sizeof doors);
            strlcat(doors, DOOR[i], sizeof doors);
        }
    }
    int8_t anyDoor = known ? (open ? 1 : 0) : s.anyDoor;
    if (!known && s.anyDoor == 1) strlcpy(doors, "OPEN", sizeof doors);
    if (v.status) {
        char t[40];
        uint32_t c = uiMuted();
        if (anyDoor == 1 || s.boot == 1 || s.bonnet == 1) {
            t[0] = '\0';
            if (anyDoor == 1) { strlcat(t, open > 1 ? "DOORS " : "DOOR ", sizeof t); strlcat(t, doors, sizeof t); }
            if (s.boot == 1)   strlcat(t, t[0] ? " + BOOT" : "BOOT OPEN", sizeof t);
            if (s.bonnet == 1) strlcat(t, t[0] ? " + BONNET" : "BONNET OPEN", sizeof t);
            c = uiWarn();
        } else if (anyDoor == 0 || s.boot == 0 || s.bonnet == 0) {
            strlcpy(t, s.handbrake == 1 ? "ALL SHUT \xE2\x80\xA2 HANDBRAKE" : "ALL SHUT", sizeof t);
            c = uiOk();
        } else {
            strlcpy(t, "NO DOOR DATA", sizeof t);
            c = uiDim();
        }
        // Step down to 12px on longer status strings so the round bezel never clips them.
        const uint8_t small = strlen(t) > 15 ? 1 : 0;
        if (small != v.lastFontSmall) {
            v.lastFontSmall = small;
            lv_obj_set_style_text_font(v.status, small ? &lv_font_montserrat_12 : &lv_font_montserrat_14, 0);
            lv_obj_align(v.status, LV_ALIGN_TOP_MID, 0, small ? 26 : 24);
        }
        setText(v.status, v.lastStatus, sizeof v.lastStatus, t);
        setTextColor(v.status, v.lastStatusRgb, c);
    }
    if (v.vals) {
        const int8_t st[5] = {anyDoor, s.boot, s.bonnet, s.lights, s.handbrake};
        char all[160] = "";
        for (int i = 0; i < 5; i++) {
            const char *t = st[i] < 0 ? "--" : (i == 0 && st[i] == 1) ? doors
                          : i == 3 ? (st[i] ? (s.highBeam == 1 ? "HIGH BEAM" : "ON") : "OFF")
                          : i == 4 ? (st[i] ? "ON" : "OFF") : (st[i] ? "OPEN" : "SHUT");
            const uint32_t c = st[i] < 0 ? uiDim()
                             : i < 3 ? (st[i] ? uiWarn() : uiOk())
                             : i == 3 ? (st[i] ? (s.highBeam == 1 ? UI_LAMP_BLUE : UI_LAMP_GREEN) : uiTextDim())
                             : (st[i] ? uiWarn() : uiTextDim());
            char line[40];
            snprintf(line, sizeof line, "%s#%06X %s#", i ? "\n" : "", (unsigned)c, t);
            strlcat(all, line, sizeof all);
        }
        setText(v.vals, v.lastVals, sizeof v.lastVals, all);
    }
}

/* ═════════════════════════════ parking screen ════════════════════════════ */

static const float SPOKE_AT[4] = { -90, 90, 180, 0 };

static void parkLine(ParkView &v, int i, float deg) {
    const float a = (SPOKE_AT[i] - deg) * 0.017453293f;
    const bool stripe = i == 3;
    const float r0 = stripe ? v.r - 16 : v.hub, r1 = stripe ? v.r + 2 : v.r - 4;
    const float s = sinf(a), c = cosf(a);
    const int x0 = (int)lroundf(v.cx + r0 * s), y0 = (int)lroundf(v.cy - r0 * c);
    const int x1 = (int)lroundf(v.cx + r1 * s), y1 = (int)lroundf(v.cy - r1 * c);
    const int pad = 6, ox = (x0 < x1 ? x0 : x1) - pad, oy = (y0 < y1 ? y0 : y1) - pad;
    lv_point_t *p = v.pts + 2 * i;
    p[0].x = (lv_coord_t)(x0 - ox); p[0].y = (lv_coord_t)(y0 - oy);
    p[1].x = (lv_coord_t)(x1 - ox); p[1].y = (lv_coord_t)(y1 - oy);
    lv_obj_set_pos(v.line[i], ox, oy);
    lv_line_set_points(v.line[i], p, 2);
}

void parkBuild(ParkView &v, lv_obj_t *parent, int w, int h, float steerMax, float straightDeg,
               bool pathView, const CarGeom &g, const char *title) {
    v.steerMax = steerMax >= 30 ? steerMax : 540;
    v.straight = straightDeg >= 0 ? straightDeg : 10;
    const bool wide = w > h * 1.4f;
    if (wide) wideHeader(parent, (title && title[0]) ? title : "PARKING");
    if (pathView) {
        v.pathView = true;
        if (wide) {
            v.car.bayCard = true;
            v.car.bayX = 12; v.car.bayY = 38; v.car.bayW = 240; v.car.bayH = 214;
            const float ppm = 25.0f;
            const int cx = 132, mid = 136;
            const int axleY = (int)lroundf(mid + (CAR_LEN / 2 - CAR_RO) * ppm);
            carBuild(v.car, parent, cx, axleY, ppm, 44, 246, g);
            v.rim = v.car.body;
            panelCard(parent, 260, 38, 208, 214, 1);
            const int x = 278;
            lv_obj_t *cp = label(parent, "STEERING", uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 60);
            lv_obj_set_style_text_letter_space(cp, 1, 0);
            v.value = label(parent, "--", uiThemeFont(64, true), uiText(), LV_ALIGN_TOP_LEFT, x, 80);
            v.word  = label(parent, "", uiThemeFont(22, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 152);
        } else {
            v.car.bayX = 0; v.car.bayY = 26; v.car.bayW = w; v.car.bayH = 188;
            const float ppm = 19.5f;
            const int cx = w / 2 + 22, mid = 108;
            const int axleY = (int)lroundf(mid + (CAR_LEN / 2 - CAR_RO) * ppm);
            carBuild(v.car, parent, cx, axleY, ppm, 32, 208, g);
            v.rim = v.car.body;
            v.value = label(parent, "--", &lv_font_montserrat_28, UI_TEXT, LV_ALIGN_TOP_LEFT, 16, h / 2 - 28);
            v.word  = label(parent, "", &lv_font_montserrat_12, UI_MUTED, LV_ALIGN_TOP_LEFT, 16, h / 2 + 6);
        }
        v.lastOk = true;
        parkUpdate(v, 0, false);
        return;
    }

    const int R = wide ? 98 : (int)(w * 0.45f);
    v.cx = wide ? 130 : w / 2;
    v.cy = wide ? 145 : h / 2 - 6;
    v.r  = wide ? (int)(R * 0.70f) : (int)(R * 0.69f);
    v.hub = wide ? 16 : 44;

    v.lock = lv_arc_create(parent);
    lv_obj_remove_style(v.lock, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(v.lock, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(v.lock, 2 * R, 2 * R);
    lv_obj_set_pos(v.lock, v.cx - R, v.cy - R);
    lv_arc_set_bg_angles(v.lock, 135, 45);
    lv_arc_set_mode(v.lock, LV_ARC_MODE_SYMMETRICAL);
    const int16_t lim = (int16_t)lroundf(v.steerMax);
    lv_arc_set_range(v.lock, -lim, lim);
    lv_arc_set_value(v.lock, 0);
    lv_obj_set_style_arc_width(v.lock, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(v.lock, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(v.lock, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
    lv_obj_set_style_arc_color(v.lock, lv_color_hex(uiAccent()), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(v.lock, false, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(v.lock, false, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(v.lock, 0, 0);
    lv_obj_set_style_bg_opa(v.lock, LV_OPA_TRANSP, 0);

    v.rim = shape(parent, 2 * v.r, 2 * v.r);
    lv_obj_set_pos(v.rim, v.cx - v.r, v.cy - v.r);
    lv_obj_set_style_radius(v.rim, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(v.rim, wide ? 12 : 10, 0);
    lv_obj_set_style_border_color(v.rim, lv_color_hex(uiLine()), 0);
    lv_obj_set_style_border_opa(v.rim, LV_OPA_COVER, 0);
    if (wide) {
        lv_obj_t *hub = shape(parent, 2 * v.hub, 2 * v.hub);
        lv_obj_set_pos(hub, v.cx - v.hub, v.cy - v.hub);
        lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(hub, lv_color_hex(uiLine()), 0);
        lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    }
    v.pts = (lv_point_t *)lv_mem_alloc(sizeof(lv_point_t) * 8);
    if (v.pts) memset(v.pts, 0, sizeof(lv_point_t) * 8);
    for (int i = 0; i < 4; i++) {
        lv_obj_t *l = lv_line_create(parent);
        lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_line_width(l, i == 3 ? 8 : (wide ? 10 : 8), 0);
        lv_obj_set_style_line_rounded(l, true, 0);
        lv_obj_set_style_line_color(l, lv_color_hex(i == 3 ? uiAccent() : uiLine()), 0);
        v.line[i] = l;
        if (v.pts) parkLine(v, i, 0);
    }

    if (wide) {
        panelCard(parent, 256, 38, 212, 214, 1);
        const int x = 274;
        lv_obj_t *cp = label(parent, "STEERING", uiThemeFont(14, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 54);
        lv_obj_set_style_text_letter_space(cp, 1, 0);
        v.value = label(parent, "--", uiThemeFont(64, true), uiText(), LV_ALIGN_TOP_LEFT, x, 74);
        v.word  = label(parent, "", uiThemeFont(22, false), uiMuted(), LV_ALIGN_TOP_LEFT, x, 146);
        char t[24];
        snprintf(t, sizeof t, "LOCK %d\xC2\xB0 EACH WAY", (int)lim);
        label(parent, t, uiThemeFont(14, false), uiDim(), LV_ALIGN_TOP_LEFT, x, 198);
    } else {
        v.value = label(parent, "--", &lv_font_montserrat_32, UI_TEXT, LV_ALIGN_CENTER, 0, v.cy - h / 2 - 2);
        v.word  = label(parent, "", &lv_font_montserrat_14, UI_MUTED, LV_ALIGN_TOP_MID, 0, v.cy + R - 18);
    }
    v.lastOk = true;
    parkUpdate(v, 0, false);
}

void parkUpdate(ParkView &v, float deg, bool ok, const CarState *car) {
    if (!v.rim) return;
    if (v.pathView) {
        CarState c = car ? *car : CarState();
        c.angleOk = ok;
        c.angle = deg;
        carUpdate(v.car, c);
    }
    if (ok != v.lastOk) {
        v.lastOk = ok;
        for (lv_obj_t *l : v.line) {
            if (!l) continue;
            if (ok) lv_obj_clear_flag(l, LV_OBJ_FLAG_HIDDEN);
            else    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
        }
        if (!ok) {
            if (v.lock) lv_arc_set_value(v.lock, 0);
            setText(v.value, v.lastValue, sizeof v.lastValue, "--");
            setText(v.word, v.lastWord, sizeof v.lastWord, "NO STEERING ANGLE");
            lv_obj_set_style_text_color(v.word, lv_color_hex(uiDim()), 0);
            lv_obj_set_style_text_color(v.value, lv_color_hex(uiText()), 0);
            v.lastDeg = INT16_MIN;
            v.lastSide = 2;
        }
    }
    if (!ok) return;
    if (!(deg > -3600 && deg < 3600)) deg = deg > 0 ? 3600 : -3600;   // and NaN
    const int16_t d = (int16_t)lroundf(deg);
    if (d != v.lastDeg) {
        v.lastDeg = d;
        if (v.pts) for (int i = 0; i < 4; i++) parkLine(v, i, (float)d);
        const float lim = v.steerMax;
        if (v.lock) lv_arc_set_value(v.lock, (int16_t)lroundf(-d > lim ? lim : -d < -lim ? -lim : -d));
        char t[12];
        snprintf(t, sizeof t, "%d\xC2\xB0", d < 0 ? -d : d);
        setText(v.value, v.lastValue, sizeof v.lastValue, t);
    }
    const int8_t side = fabsf(deg) <= v.straight ? 0 : deg > 0 ? 1 : -1;
    if (side != v.lastSide) {
        v.lastSide = side;
        const uint32_t c = side ? uiAccent() : uiOk();
        setText(v.word, v.lastWord, sizeof v.lastWord,
                side > 0 ? LV_SYMBOL_LEFT " LEFT" : side < 0 ? "RIGHT " LV_SYMBOL_RIGHT : "STRAIGHT");
        lv_obj_set_style_text_color(v.word, lv_color_hex(side ? uiTextDim() : uiOk()), 0);
        lv_obj_set_style_text_color(v.value, lv_color_hex(side ? uiText() : uiOk()), 0);
        if (v.line[3]) lv_obj_set_style_line_color(v.line[3], lv_color_hex(c), 0);
        if (v.lock) lv_obj_set_style_arc_color(v.lock, lv_color_hex(c), LV_PART_INDICATOR);
        v.car.pathRgb = c;
        for (lv_obj_t *p : v.car.path)
            if (p) lv_obj_set_style_line_color(p, lv_color_hex(c), 0);
        if (v.car.pts) {
            CarPtsAndSnap *buf = reinterpret_cast<CarPtsAndSnap *>(v.car.pts);
            buf->snap.pathRgb = c;
            carRedraw(v.car, buf->mv.box, 3);
        }
    }
}
