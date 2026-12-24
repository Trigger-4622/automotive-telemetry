/**
 * @file FastDraw.cpp
 * @brief Leaves out of a frame what cannot show in it - see FastDraw.h.
 */
#include "FastDraw.h"

#include <src/draw/sw/lv_draw_sw.h>
#include <src/misc/lv_gc.h>

#include "HardwareConfig.h"

static void (*s_arc)(lv_draw_ctx_t *, const lv_draw_arc_dsc_t *, const lv_point_t *, uint16_t, uint16_t, uint16_t);
static void (*s_rect)(lv_draw_ctx_t *, const lv_draw_rect_dsc_t *, const lv_area_t *);
static void (*s_line)(lv_draw_ctx_t *, const lv_draw_line_dsc_t *, const lv_point_t *, const lv_point_t *);
/** A meter's tick about to be drawn: where it lies (x2 < x1: no tick). */
static lv_area_t s_tick = {0, 0, -1, -1};

/* ───────────────────────────── rings and arcs ──────────────────────────────
 *
 * A dial's ring is a few pixels at either end of each row. LVGL draws the
 * whole rows: a mask as long as the row is filled, cut by the outer circle, by
 * the hole, by the arc's angles, and then gone through to blend the few
 * pixels left of it. Here only those are looked at. The smoothed edges come
 * from LVGL's own tables of its circles and the angles' from its own mask, and
 * they are mixed in its order with its rounding: the same picture, to the bit.
 */

typedef _lv_draw_mask_radius_circle_dsc_t Circle;

struct Ring {
    const Circle *in, *out;                    /**< The hole and the outside.               */
    const lv_draw_mask_angle_param_t *angle;   /**< Null: all the way round.                */
    int        cx, cy;                         /**< The middle: the pixel right and below.  */
    bool       twice;                          /**< LVGL cuts a full arc's outside twice.   */
    lv_opa_t   pre, post;                      /**< An arc's opacity is in its mask, a border's on top. */
    lv_color_t color;
};

/** LVGL's mask_mix(). */
static inline lv_opa_t mix(lv_opa_t act, lv_opa_t was) {
    if (was >= LV_OPA_MAX) return act;
    if (was <= LV_OPA_MIN) return 0;
    return (lv_opa_t)LV_UDIV255(act * was);
}
/** ...and what its fill makes of a mask's value. */
static inline void put(lv_color_t *px, const Ring &g, lv_opa_t m) {
    if (g.post < LV_OPA_MAX) m = m == LV_OPA_COVER ? g.post : (lv_opa_t)(((uint32_t)m * g.post) >> 8);
    if (m == LV_OPA_COVER) *px = g.color;
    else if (m) *px = lv_color_mix(g.color, *px, m);
}

/** Where the stretch @p x1..@p x2 of row @p y lies to the arc's two ends:
 *  1 all within them, -1 none, 0 look closer. */
static int withinAngles(const Ring &g, int x1, int x2, int y) {
    const int a0 = g.angle->cfg.start_angle, a1 = g.angle->cfg.end_angle;
    const int32_t dy = y - g.cy, p1 = x1 - g.cx, p2 = x2 - g.cx, margin = 3 * 32768;
    int side[2];
    for (int e = 0; e < 2; e++) {
        const int32_t s = lv_trigo_sin((int16_t)(e ? a1 : a0)), c = lv_trigo_cos((int16_t)(e ? a1 : a0));
        const int32_t q1 = c * dy - s * p1, q2 = c * dy - s * p2;
        if (q1 > margin && q2 > margin) side[e] = 1;             // past that angle, clockwise
        else if (q1 < -margin && q2 < -margin) side[e] = -1;
        else return 0;
    }
    const bool past = side[0] > 0, before = side[1] < 0;
    return ((a1 - a0 + 360) % 360 <= 180 ? past && before : past || before) ? 1 : -1;
}

static void drawRing(lv_draw_ctx_t *ctx, const Ring &g) {
    const lv_area_t *clip = ctx->clip_area;
    const int ro = g.out->radius, ri = g.in->radius;
    const int y1 = LV_MAX(clip->y1, g.cy - ro), y2 = LV_MIN(clip->y2, g.cy + ro - 1);
    const int stride = lv_area_get_width(ctx->buf_area);
    lv_color_t *line = (lv_color_t *)ctx->buf + stride * (y1 - ctx->buf_area->y1) - ctx->buf_area->x1;
    lv_opa_t mask[LV_MAX(LCD_WIDTH, LCD_HEIGHT) + 8];
    for (int y = y1; y <= y2; y++, line += stride) {
        // k steps from the middle outwards, either way: the hole's edge from
        // k0 (hn pixels of it smoothed), the outside's from ox (on of them).
        const int row = y < g.cy ? g.cy - y - 1 : y - g.cy;
        const int ox = g.out->x_start_on_y[row], o0 = g.out->opa_start_on_y[row];
        const int on = g.out->opa_start_on_y[row + 1] - o0;
        const lv_opa_t *oa = g.out->cir_opa + o0;
        int k0 = 0, hn = 0;
        const lv_opa_t *ha = nullptr;
        if (row < ri) {
            const int h0 = g.in->opa_start_on_y[row];
            k0 = g.in->x_start_on_y[row];
            hn = g.in->opa_start_on_y[row + 1] - h0;
            ha = g.in->cir_opa + h0;
        }
        auto at = [&](int k) {
            lv_opa_t m = g.pre;
            if (k < k0 + hn) m = mix((lv_opa_t)(255 - ha[hn - 1 - (k - k0)]), m);
            if (k >= ox) {
                const lv_opa_t o = oa[on - 1 - (k - ox)];
                m = mix(o, m);
                if (g.twice) m = mix(o, m);
            }
            return m;
        };
        for (int right = 0; right < 2; right++) {
            const int a = LV_MAX(k0, right ? clip->x1 - g.cx : g.cx - 1 - clip->x2);
            const int b = LV_MIN(ox + on - 1, right ? clip->x2 - g.cx : g.cx - 1 - clip->x1);
            if (a > b) continue;
            const int step = right ? 1 : -1;
            lv_color_t *px = line + (right ? g.cx + a : g.cx - 1 - a);
            if (g.angle) {
                const int xa = right ? g.cx + a : g.cx - 1 - b, n = b - a + 1;
                const int in = withinAngles(g, xa, xa + n - 1, y);
                if (in < 0) continue;
                if (!in) {
                    for (int k = a; k <= b; k++) mask[right ? k - a : b - k] = at(k);
                    if (g.angle->dsc.cb(mask, (lv_coord_t)xa, (lv_coord_t)y, (lv_coord_t)n, (void *)g.angle) ==
                        LV_DRAW_MASK_RES_TRANSP) continue;
                    lv_color_t *q = line + xa;
                    for (int i = 0; i < n; i++) put(q + i, g, mask[i]);
                    continue;
                }
            }
            int k = a;
            const int solid = LV_MAX(k0 + hn, a), last = LV_MIN(ox - 1, b);      // nothing smoothed between
            for (; k < solid && k <= b; k++, px += step) put(px, g, at(k));
            if (g.pre == LV_OPA_COVER && g.post >= LV_OPA_MAX) for (; k <= last; k++, px += step) *px = g.color;
            for (; k <= b; k++, px += step) put(px, g, at(k));
        }
    }
}

/** LVGL is drawing an arc: its masks are up, and the rectangle it now draws is
 *  a quarter of it. @return false for what is not a plain ring: an arc's round
 *  ends, one without a hole. */
static bool ringOfMasks(lv_draw_ctx_t *ctx, const lv_draw_rect_dsc_t *dsc) {
    const _lv_draw_mask_saved_t *m = LV_GC_ROOT(_lv_draw_mask_list);
    const lv_draw_mask_radius_param_t *in = (const lv_draw_mask_radius_param_t *)m[0].param;
    if (!in || in->dsc.type != LV_DRAW_MASK_TYPE_RADIUS || !in->cfg.outer || !in->circle) return false;
    const lv_draw_mask_radius_param_t *out = (const lv_draw_mask_radius_param_t *)m[1].param;
    if (!out || out->dsc.type != LV_DRAW_MASK_TYPE_RADIUS || out->cfg.outer || !out->circle) return false;
    const lv_draw_mask_angle_param_t *angle = (const lv_draw_mask_angle_param_t *)m[2].param;
    if (angle && (angle->dsc.type != LV_DRAW_MASK_TYPE_ANGLE || m[3].param)) return false;
    if (dsc->bg_img_src || dsc->blend_mode != LV_BLEND_MODE_NORMAL || out->circle->radius < 4) return false;
    Ring g;
    g.in = in->circle;
    g.out = out->circle;
    g.angle = angle;
    g.cx = out->cfg.rect.x1 + out->circle->radius;
    g.cy = out->cfg.rect.y1 + out->circle->radius;
    g.twice = !angle;
    g.pre = dsc->bg_opa >= LV_OPA_MAX ? (lv_opa_t)LV_OPA_COVER : dsc->bg_opa;
    g.post = LV_OPA_COVER;
    g.color = dsc->bg_color;
    drawRing(ctx, g);
    return true;
}

static bool s_inArc = false;

/** The farthest a stretch of coordinates gets from @p c. */
static inline int32_t farthest(int32_t a, int32_t b, int32_t c) {
    const int32_t p = c - a, q = b - c;          // a <= b: one of them is >= 0
    return p > q ? p : q;
}
/** The nearest it comes to @p c. */
static inline int32_t nearest(int32_t a, int32_t b, int32_t c) {
    return c < a ? a - c : c > b ? c - b : 0;
}

/** An arc: none of it shows in an area inside its hole or outside its circle. */
static void drawArc(lv_draw_ctx_t *ctx, const lv_draw_arc_dsc_t *dsc, const lv_point_t *c, uint16_t radius,
                    uint16_t a0, uint16_t a1) {
    const lv_area_t *clip = ctx->clip_area;
    const int32_t nx = nearest(clip->x1, clip->x2, c->x), ny = nearest(clip->y1, clip->y2, c->y);
    const int32_t out = radius + 2, hole = (int32_t)radius - dsc->width - 2;      // less the smoothed edges
    if (nx * nx + ny * ny > out * out) return;
    const int32_t fx = farthest(clip->x1, clip->x2, c->x), fy = farthest(clip->y1, clip->y2, c->y);
    if (hole > 0 && fx * fx + fy * fy < hole * hole) return;
    // Under a mask of somebody else's LVGL goes its own way.
    s_inArc = !lv_draw_mask_is_any(nullptr);
    s_arc(ctx, dsc, c, radius, a0, a1);
    s_inArc = false;
}

/** @p n pixels from @p s to @p d: two at a time where both lie on the same
 *  half of a word (the C library's memcpy goes byte by byte where not). */
static inline void copyPx(lv_color_t *d, const lv_color_t *s, int n) {
    if ((((uintptr_t)d ^ (uintptr_t)s) & 2) == 0) {
        if (((uintptr_t)d & 2) && n > 0) { *d++ = *s++; n--; }
        uint32_t *d32 = (uint32_t *)d;
        const uint32_t *s32 = (const uint32_t *)s;
        for (; n >= 8; n -= 8, d32 += 4, s32 += 4) {
            d32[0] = s32[0]; d32[1] = s32[1]; d32[2] = s32[2]; d32[3] = s32[3];
        }
        d = (lv_color_t *)d32;
        s = (const lv_color_t *)s32;
    }
    for (; n >= 4; n -= 4, d += 4, s += 4) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; }
    while (n-- > 0) *d++ = *s++;
}

/**
 * A page's background picture, compiled into the firmware: a dial's face, or
 * a woven tile. Its rows are copied, over the colour that would have been
 * filled under them for nothing. (LVGL opens a picture as if it were a file,
 * and opened each of a page's 64 tiles for every number that changed.)
 * @return false for a picture that shows what is under it, or that LVGL must
 *         turn, tint or read.
 */
static bool drawPicture(lv_draw_ctx_t *ctx, const lv_draw_rect_dsc_t *dsc, const lv_area_t *box) {
    const lv_img_dsc_t *img = (const lv_img_dsc_t *)dsc->bg_img_src;
    if (lv_img_src_get_type(img) != LV_IMG_SRC_VARIABLE || img->header.cf != LV_IMG_CF_TRUE_COLOR ||
        ((uintptr_t)img->data & 1) || dsc->radius || dsc->bg_img_opa < LV_OPA_MAX ||
        dsc->bg_img_recolor_opa > LV_OPA_MIN || dsc->blend_mode != LV_BLEND_MODE_NORMAL ||
        lv_draw_mask_is_any(nullptr)) return false;
    lv_area_t a;
    if (!_lv_area_intersect(&a, box, ctx->clip_area)) return true;
    const int iw = img->header.w, ih = img->header.h;
    int x0 = box->x1, y0 = box->y1;
    if (!dsc->bg_img_tiled) {                        // once, in the middle: all of the area must be on it
        x0 += lv_area_get_width(box) / 2 - iw / 2;
        y0 += lv_area_get_height(box) / 2 - ih / 2;
        if (a.x1 < x0 || a.y1 < y0 || a.x2 >= x0 + iw || a.y2 >= y0 + ih) return false;
    }
    const int stride = lv_area_get_width(ctx->buf_area);
    lv_color_t *line = (lv_color_t *)ctx->buf + stride * (a.y1 - ctx->buf_area->y1) + (a.x1 - ctx->buf_area->x1);
    const int sx0 = (a.x1 - x0) % iw;
    for (int y = a.y1; y <= a.y2; y++, line += stride) {
        const lv_color_t *src = (const lv_color_t *)img->data + (y - y0) % ih * iw;
        lv_color_t *d = line;
        for (int left = lv_area_get_width(&a), sx = sx0; left > 0; sx = 0) {
            const int n = LV_MIN(iw - sx, left);
            copyPx(d, src + sx, n);
            d += n;
            left -= n;
        }
    }
    return true;
}

/** A box: its picture copied; inside its border nothing of that to draw, and
 *  a round one's is a ring. */
static void drawRect(lv_draw_ctx_t *ctx, const lv_draw_rect_dsc_t *dsc, const lv_area_t *box) {
    if (s_inArc) {
        if (!ringOfMasks(ctx, dsc)) s_rect(ctx, dsc, box);
        return;
    }
    lv_draw_rect_dsc_t rest;
    if (dsc->bg_img_src && drawPicture(ctx, dsc, box)) {
        if (!dsc->border_width && !dsc->shadow_width && !dsc->outline_width) return;
        rest = *dsc;
        rest.bg_opa = LV_OPA_TRANSP;
        rest.bg_img_src = nullptr;
        dsc = &rest;
    }
    const int w = lv_area_get_width(box), h = lv_area_get_height(box), bw = dsc->border_width;
    if (dsc->radius > 0 && bw > 0 && dsc->border_opa > LV_OPA_MIN && !dsc->border_post &&
        dsc->border_side == LV_BORDER_SIDE_FULL && w > 2 * bw + 2 && h > 2 * bw + 2) {
        const int half = LV_MIN(w, h) >> 1, r = LV_MIN(dsc->radius, half);
        const lv_area_t in = {(lv_coord_t)(box->x1 + bw), (lv_coord_t)(box->y1 + bw), (lv_coord_t)(box->x2 - bw),
                              (lv_coord_t)(box->y2 - bw)};
        const lv_area_t well = {(lv_coord_t)(in.x1 + 1), (lv_coord_t)(in.y1 + 1), (lv_coord_t)(in.x2 - 1),
                                (lv_coord_t)(in.y2 - 1)};
        const bool inside = _lv_area_is_in(ctx->clip_area, &well, (lv_coord_t)LV_MAX(r - bw, 0));
        const bool ring = !inside && w == h && !(w & 1) && r == half && r - bw >= 4 &&
                          dsc->blend_mode == LV_BLEND_MODE_NORMAL && !lv_draw_mask_is_any(nullptr);
        if (inside || ring) {
            if (dsc->bg_opa > LV_OPA_MIN || dsc->bg_img_src || dsc->shadow_width || dsc->outline_width) {
                lv_draw_rect_dsc_t d = *dsc;
                d.border_post = 1;                   // all but the border (it still shapes the background)
                s_rect(ctx, &d, box);
            }
            if (ring && _lv_area_is_on(ctx->clip_area, box)) {
                lv_draw_mask_radius_param_t mo, mi;
                lv_draw_mask_radius_init(&mo, box, (lv_coord_t)r, false);
                lv_draw_mask_radius_init(&mi, &in, (lv_coord_t)(r - bw), true);
                Ring g;
                g.in = mi.circle;
                g.out = mo.circle;
                g.angle = nullptr;
                g.cx = box->x1 + r;
                g.cy = box->y1 + r;
                g.twice = false;
                g.pre = LV_OPA_COVER;
                g.post = dsc->border_opa;
                g.color = dsc->border_color;
                drawRing(ctx, g);
                lv_draw_mask_free_param(&mi);
                lv_draw_mask_free_param(&mo);
            }
            return;
        }
    }
    s_rect(ctx, dsc, box);
}

/** A line: a meter's tick only where it lies, not from the centre outwards. */
static void drawLine(lv_draw_ctx_t *ctx, const lv_draw_line_dsc_t *dsc, const lv_point_t *a, const lv_point_t *b) {
    if (s_tick.x2 < s_tick.x1) { s_line(ctx, dsc, a, b); return; }
    const lv_area_t *clip = ctx->clip_area;
    lv_area_t part;
    if (_lv_area_intersect(&part, clip, &s_tick)) {
        ctx->clip_area = &part;
        s_line(ctx, dsc, a, b);
        ctx->clip_area = clip;
    }
    s_tick.x2 = s_tick.x1 - 1;
}

static void ctxInit(lv_disp_drv_t *drv, lv_draw_ctx_t *ctx) {
    lv_draw_sw_init_ctx(drv, ctx);
    s_arc = ctx->draw_arc;
    s_rect = ctx->draw_rect;
    s_line = ctx->draw_line;
    ctx->draw_arc = drawArc;
    ctx->draw_rect = drawRect;
    ctx->draw_line = drawLine;
}

void fastDrawInstall(lv_disp_drv_t *drv) { drv->draw_ctx_init = ctxInit; }

/*
 * LVGL keeps the circles it has worked out (LV_CIRCLE_CACHE_SIZE of them) for
 * one frame, and works them out again for the next: a big dial's five, some
 * 12,000 instructions each. The same page draws the same circles: they are
 * kept until another one comes up. (--wrap in platformio.ini and run.py.)
 */
extern "C" void __real__lv_draw_mask_cleanup(void);
extern "C" void __wrap__lv_draw_mask_cleanup(void) {
    static const lv_obj_t *page = nullptr;
    const lv_disp_t *d = lv_disp_get_default();
    if (d && d->act_scr == page && !d->prev_scr) return;
    page = d ? d->act_scr : nullptr;
    __real__lv_draw_mask_cleanup();
}

void fastDrawStill(lv_obj_t *o) {
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    for (uint32_t i = 0, n = lv_obj_get_child_cnt(o); i < n; i++) fastDrawStill(lv_obj_get_child(o, (int32_t)i));
}

/* ──────────────────────────────── figures ──────────────────────────────── */

/** lv_label.c's own: a label whose text has no dots put in its place. */
static constexpr uint32_t NO_DOTS = 0xFFFFFFFFu;

/** A line of text as LVGL writes it: its letters, and what each one covers. */
struct TextLine {
    static constexpr int MAX = 24;
    struct { uint32_t letter; lv_coord_t x; lv_area_t box; } at[MAX];
    int n, width;
};

/** @return false for more than it holds, or more than one line. */
static bool layLine(const char *txt, const lv_font_t *font, int space, TextLine &t) {
    const int base = font->line_height - font->base_line;
    uint32_t i = 0;
    int x = 0;
    t.n = 0;
    while (txt[i]) {
        uint32_t letter, next;
        _lv_txt_encoded_letter_next_2(txt, &letter, &next, &i);
        if (t.n == TextLine::MAX || letter == '\n' || letter == '\r') return false;
        lv_font_glyph_dsc_t g;
        lv_font_get_glyph_dsc(font, &g, letter, next);
        auto &a = t.at[t.n++];
        a.letter = letter;
        a.x = (lv_coord_t)x;
        a.box.x1 = (lv_coord_t)(x + g.ofs_x);
        a.box.x2 = (lv_coord_t)(a.box.x1 + g.box_w - 1);
        a.box.y1 = (lv_coord_t)(base - g.box_h - g.ofs_y);
        a.box.y2 = (lv_coord_t)(a.box.y1 + g.box_h - 1);
        if (g.adv_w > 0) x += g.adv_w + space;
    }
    t.width = x > 0 ? x - space : 0;
    return true;
}

void fastDrawText(lv_obj_t *obj, const char *txt) {
    lv_label_t *l = (lv_label_t *)obj;
    const lv_font_t *font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
    const int space = lv_obj_get_style_text_letter_space(obj, LV_PART_MAIN);
    const bool grows = lv_obj_get_style_width(obj, LV_PART_MAIN) == LV_SIZE_CONTENT;
    lv_area_t box;
    lv_obj_get_content_coords(obj, &box);
    const int w = lv_area_get_width(&box);
    TextLine was, now;
    // As wide as its text, a label takes another place with another width; and
    // text that wraps, scrolls or ends in dots is LVGL's business.
    if (!l->text || l->static_txt || l->recolor || l->dot_end != NO_DOTS ||
        l->long_mode == LV_LABEL_LONG_SCROLL || l->long_mode == LV_LABEL_LONG_SCROLL_CIRCULAR ||
        !layLine(l->text, font, space, was) || !layLine(txt, font, space, now) ||
        (grows ? was.width != now.width : LV_MAX(was.width, now.width) > w)) {
        lv_label_set_text(obj, txt);
        return;
    }
    const lv_text_align_t align = lv_obj_get_style_text_align(obj, LV_PART_MAIN);
    auto from = [&](const TextLine &t) {
        return grows ? 0 : align == LV_TEXT_ALIGN_CENTER ? (w - t.width) / 2 : align == LV_TEXT_ALIGN_RIGHT ? w - t.width : 0;
    };
    const int xa = from(was), xb = from(now), least = LV_MIN(was.n, now.n);
    auto same = [&](int a, int b) { return was.at[a].letter == now.at[b].letter && xa + was.at[a].x == xb + now.at[b].x; };
    int i = 0, j = 0;                                // as many the same from the left, from the right
    while (i < least && same(i, i)) i++;
    while (j < least - i && same(was.n - 1 - j, now.n - 1 - j)) j++;
    lv_area_t ch = {LV_COORD_MAX, LV_COORD_MAX, LV_COORD_MIN, LV_COORD_MIN};
    auto add = [&](const TextLine &t, int x) {
        for (int k = i; k < t.n - j; k++) {
            const lv_area_t &b = t.at[k].box;
            if (b.x2 < b.x1) continue;               // a blank
            ch.x1 = LV_MIN(ch.x1, (lv_coord_t)(x + b.x1));
            ch.x2 = LV_MAX(ch.x2, (lv_coord_t)(x + b.x2));
            ch.y1 = LV_MIN(ch.y1, b.y1);
            ch.y2 = LV_MAX(ch.y2, b.y2);
        }
    };
    add(was, xa);
    add(now, xb);
    // The label's size stays: the text alone, and nothing to lay out.
    const size_t n = strlen(txt) + 1;
    if (strlen(l->text) + 1 != n) {
        char *t = (char *)lv_mem_realloc(l->text, n);
        if (!t) return;
        l->text = t;
    }
    memcpy(l->text, txt, n);
#if LV_LABEL_LONG_TXT_HINT
    l->hint.line_start = -1;
#endif
    if (ch.x1 > ch.x2) return;
    lv_area_move(&ch, box.x1, box.y1);
    lv_obj_invalidate_area(obj, &ch);
}

/* ─────────────────────────────── lv_meter ──────────────────────────────── */

static void meterPartCb(lv_event_t *e) {
    lv_obj_draw_part_dsc_t *d = lv_event_get_draw_part_dsc(e);
    if (d->class_p != &lv_meter_class || d->type != LV_METER_DRAW_PART_TICK) return;
    const lv_meter_scale_t *sc = (const lv_meter_scale_t *)d->sub_part_ptr;
    const lv_area_t *clip = d->draw_ctx->clip_area;
    // LVGL draws every tick from the centre to well outside the dial and masks
    // away all but its few pixels: p2 says which way it points and how far out.
    const int32_t cx = d->p1->x, cy = d->p1->y, dx = d->p2->x - cx, dy = d->p2->y - cy;
    static int32_t r = 0;                            // the same for all of a scale's ticks
    if (d->id == 0) {
        lv_area_t box;
        lv_obj_get_content_coords(lv_event_get_target(e), &box);
        r = LV_MIN(lv_area_get_width(&box), lv_area_get_height(&box)) / 2;
    }
    const int32_t reach = r + LV_MAX(LV_DPI_DEF, r);
    const bool major = d->text != nullptr;
    const int32_t in = r - (major ? sc->tick_major_length : sc->tick_length) - 2, out = r + 2;
    const int32_t x0 = cx + dx * in / reach, y0 = cy + dy * in / reach;
    const int32_t x1 = cx + dx * out / reach, y1 = cy + dy * out / reach, w = d->line_dsc->width + 2;
    s_tick.x1 = (lv_coord_t)(LV_MIN(x0, x1) - w);
    s_tick.x2 = (lv_coord_t)(LV_MAX(x0, x1) + w);
    s_tick.y1 = (lv_coord_t)(LV_MIN(y0, y1) - w);
    s_tick.y2 = (lv_coord_t)(LV_MAX(y0, y1) + w);
    if (!major || !d->label_dsc) return;
    // Its number, no wider than twice a line's height each way: measured and
    // written only where it can show.
    const int32_t rt = r - sc->tick_major_length - sc->label_gap, h = lv_font_get_line_height(d->label_dsc->font);
    const int32_t tx = cx + dx * rt / reach, ty = cy + dy * rt / reach;
    if (tx + 3 * h < clip->x1 || tx - 3 * h > clip->x2 || ty + h < clip->y1 || ty - h > clip->y2)
        d->text = (char *)"";
}

void fastDrawMeter(lv_obj_t *meter) { lv_obj_add_event_cb(meter, meterPartCb, LV_EVENT_DRAW_PART_BEGIN, nullptr); }

int fastDrawNeedleDeg(const lv_meter_indicator_t *needle, int32_t value) {
    const lv_meter_scale_t *s = needle->scale;
    return (int)lv_map(value, s->min, s->max, s->rotation, s->rotation + s->angle_range);
}

bool fastDrawArcMoves(const lv_obj_t *obj, int32_t value) {
    const lv_arc_t *a = (const lv_arc_t *)obj;
    const int32_t to = a->bg_angle_end < a->bg_angle_start ? a->bg_angle_end + 360 : a->bg_angle_end;
    const int32_t deg = lv_map(value, a->min_value, a->max_value, a->bg_angle_start, to);
    return (deg > 360 ? deg - 360 : deg) != a->indic_angle_end;
}

bool fastDrawBarMoves(const lv_obj_t *obj, int32_t value) {
    const lv_bar_t *b = (const lv_bar_t *)obj;
    const int32_t w = lv_area_get_width(&obj->coords), h = lv_area_get_height(&obj->coords);
    const int32_t len = LV_MAX(w, h), range = b->max_value - b->min_value;
    return len <= 0 ||                              // not laid out yet: no pixels to tell by
           len * (value - b->min_value) / range != len * (b->cur_value - b->min_value) / range;
}
