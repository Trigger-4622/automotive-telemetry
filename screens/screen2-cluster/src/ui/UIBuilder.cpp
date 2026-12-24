/**
 * @file UIBuilder.cpp
 * @ingroup ui
 * @brief Motorsport & GT dynamic gauge engine for the 480x272 ESP32-S3 cluster.
 */
#include "UIBuilder.h"

#include "ButtonManager.h"
#include "ConfigManager.h"
#include "DisplayManager.h"
#include "FastDraw.h"
#include "HardwareConfig.h"
#include "MasterPacket.h"
#include "NumText.h"
#include "Palette.h"
#include "PsramSupport.h"
#include "RaceFonts.h"
#include "TelemetryStore.h"
#include "Textures.h"
#include "TouchManager.h"

UIBuilder UI;

static size_t lvglFreeDevice() {
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    return mon.free_size;
}
size_t (*uiLvglFreeFn)() = lvglFreeDevice;

size_t UIBuilder::screenRoom(const char *type) {
    // Each kind at its heaviest on this board - its most cells, rows, traces,
    // points and ticks - as the harness measures it (`screen_room`), with a
    // quarter to spare.
    static const struct { const char *type; uint16_t bytes; } ROOM[] = {
        {"race_dash", 18432}, {"canvas", 18432}, {"dash", 14336}, {"cluster", 10240},
        {"bars", 10240}, {"quad", 16384}, {"chart", 9216}, {"text_list", 11264},
        {"gmeter", 6144}, {"perf", 6144}, {"park", 7168}, {"car", 8192}, {"horizon", 3072}, {"cvt", 4096},
        {"diag", 15360}, {"meter_gauge", 6144},
        {"engine_map", 1024}, {"battery", 1024}, {"fuel_test", 1024}, {"inspection", 1024}, {"computers", 1024},
    };
    for (const auto &r : ROOM)
        if (!strcmp(r.type, type)) return r.bytes;
    return UI_SCREEN_ROOM;
}

/* ═══════════════════════════════ helpers ═════════════════════════════════ */

static lv_color_t colorFromHex(const char *s, lv_color_t fallback) {
    if (!s || s[0] != '#' || strlen(s) < 7) return fallback;
    uint32_t rgb = strtoul(s + 1, nullptr, 16);
    return lv_color_hex(rgb);
}

static bool hasHexColor(const char *s) {
    return s && s[0] == '#' && strlen(s) >= 7;
}

static uint16_t parseMetricId(JsonVariantConst v) {
    if (v.is<const char *>())
        return (uint16_t)strtoul(v.as<const char *>(), nullptr, 0);
    return v.as<uint16_t>();
}

static lv_anim_path_cb_t easingFromName(const char *name) {
    if (!name)                        return lv_anim_path_ease_out;
    if (!strcmp(name, "linear"))      return lv_anim_path_linear;
    if (!strcmp(name, "ease_in"))     return lv_anim_path_ease_in;
    if (!strcmp(name, "ease_in_out")) return lv_anim_path_ease_in_out;
    if (!strcmp(name, "overshoot"))   return lv_anim_path_overshoot;
    if (!strcmp(name, "bounce"))      return lv_anim_path_bounce;
    return lv_anim_path_ease_out;
}

static const lv_font_t *fontForSize(int px, bool numericOnly = false) {
    return Themes.font(px, numericOnly);
}

static void formatValue(char *out, size_t n, float v, uint8_t decimals) {
    if (!isfinite(v)) { strlcpy(out, "--", n); return; }
    numText(out, n, v, decimals);
}

static float intUnitFor(float minV, float maxV, float limit) {
    const float span = maxV - minV, big = fmaxf(fabsf(minV), fabsf(maxV));
    float u = 1;
    while (span * u < 200.0f && big * u * 10.0f <= limit && u < 10000.0f) u *= 10.0f;
    return u;
}
static int32_t inUnits(float v, float unit) { return (int32_t)lroundf(v * unit); }
static lv_coord_t chartPoint(float v, float unit) {
    return (lv_coord_t)constrain(inUnits(v, unit), (int32_t)-32000, (int32_t)32000);
}

static lv_obj_t *makeLabel(lv_obj_t *parent, const char *txt,
                           const lv_font_t *font, lv_color_t color,
                           lv_align_t align, int x, int y) {
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_align(l, align, x, y);
    return l;
}

/**
 * @brief A plain box: no style of the theme's, which every property of it LVGL
 *        looked up went through (a page's root is asked some thirty of them for
 *        each area drawn), no scrolling, no clicks. Opaque, square, borderless
 *        until told otherwise.
 */
static lv_obj_t *makeBox(lv_obj_t *parent, int w, int h) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

/**
 * @brief The manual gate's shift arrows (UIBuilder::shiftArrows) as text.
 * @param a       Bit 0 up, bit 1 down; anything else none.
 * @param stacked Up over down (a blank keeps the other's line), else a row.
 */
static const char *arrowsText(int a, bool stacked) {
    switch (a) {
        case 3:  return stacked ? LV_SYMBOL_UP "\n" LV_SYMBOL_DOWN : LV_SYMBOL_UP LV_SYMBOL_DOWN;
        case 1:  return stacked ? LV_SYMBOL_UP "\n " : LV_SYMBOL_UP;
        case 2:  return stacked ? " \n" LV_SYMBOL_DOWN : LV_SYMBOL_DOWN;
        default: return "";
    }
}

static void animArcOpa(void *obj, int32_t v) {
    lv_obj_set_style_arc_opa((lv_obj_t *)obj, (lv_opa_t)v, LV_PART_INDICATOR);
}
static void animTextOpa(void *obj, int32_t v) {
    lv_obj_set_style_text_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}
static void animBorderOpa(void *obj, int32_t v) {
    lv_obj_set_style_border_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}
static void animBgOpa(void *obj, int32_t v) {
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}
static void animSetX(void *obj, int32_t v) {
    lv_obj_set_x((lv_obj_t *)obj, (lv_coord_t)v);
}
static void animSetY(void *obj, int32_t v) {
    lv_obj_set_y((lv_obj_t *)obj, (lv_coord_t)v);
}

static void meterTickLabelCb(lv_event_t *e) {
    auto *dsc = lv_event_get_draw_part_dsc(e);
    if (dsc->class_p != &lv_meter_class || dsc->type != LV_METER_DRAW_PART_TICK)
        return;
    if (!dsc->text || !dsc->text[0]) return;       // (left out: fastDrawMeter)
    const auto *b = static_cast<const GaugeBinding *>(lv_event_get_user_data(e));
    const float div = b->unit * (b->tickLabelDiv > 1.0f ? b->tickLabelDiv : 1.0f);
    if (div <= 1.0f) return;
    const float v = dsc->value / div;
    if (fabsf(v - roundf(v)) < 0.005f)
        snprintf(dsc->text, 16, "%d", (int)lroundf(v));
    else if (fabsf(v * 10.0f - roundf(v * 10.0f)) < 0.05f)
        snprintf(dsc->text, 16, "%.1f", v);
    else
        snprintf(dsc->text, 16, "%.2f", v);
}

static constexpr uint32_t LAMP_HIDDEN = 0xFFFFFFFFu;

static lv_obj_t *makeLamp(lv_obj_t *parent, uint8_t icon, int x, int y) {
    lv_obj_t *img = lv_img_create(parent);
    lv_img_set_src(img, Telltales::iconImage(icon));
    lv_obj_set_pos(img, x, y);
    lv_obj_set_style_img_recolor(img, lv_color_hex(UI_LAMP_OFF), 0);
    lv_obj_set_style_img_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

static void setLamp(lv_obj_t *img, uint32_t &cache, uint32_t rgb) {
    if (!img || cache == rgb) return;
    if (rgb == LAMP_HIDDEN) {
        lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
    } else {
        if (cache == LAMP_HIDDEN) lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_img_recolor(img, lv_color_hex(rgb), 0);
    }
    cache = rgb;
}

/** @brief Hide or show an object - only when it is not so already: LVGL draws
 *         an object told to show whatever it was. */
static void setHidden(lv_obj_t *o, bool hidden) {
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == hidden) return;
    if (hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else        lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/** @brief Write a label only where its text changed (@p cache holds the last). */
static void setLabelText(lv_obj_t *label, char *cache, size_t cacheLen,
                         const char *txt) {
    if (!label || strncmp(cache, txt, cacheLen) == 0) return;
    strlcpy(cache, txt, cacheLen);
    fastDrawText(label, txt);
}

static bool partOff(JsonVariant v) { return v.is<bool>() && !v.as<bool>(); }

/* ═══════════════════ landscape motorsport design system ═══════════════════ */

namespace ds {
constexpr int MARGIN  = 10;
constexpr int GUTTER  = 6;
constexpr int TOP     = 36;
constexpr int BOTTOM  = 254;
constexpr int FACE_D  = 236;
constexpr int METER_D = 228;
}

void UIBuilder::initStyles() {
    if (_stylesReady) return;
    _stylesReady = true;
    lv_style_init(&_stCard);
    lv_style_init(&_stAccentBar);
    lv_style_init(&_stRule);
    lv_style_init(&_stCaption);
    lv_style_init(&_stUnit);
    lv_style_init(&_stHeader);
    refreshThemeStyles();
}

void UIBuilder::refreshThemeStyles() {
    const ThemeDef &t = Themes.active();

    lv_style_set_radius(&_stCard, t.radius);
    lv_style_set_bg_color(&_stCard, lv_color_hex(t.surface));
    lv_style_set_bg_grad_color(&_stCard, lv_color_hex(t.flat ? t.surface : t.surfaceLow));
    lv_style_set_bg_grad_dir(&_stCard, t.flat ? LV_GRAD_DIR_NONE : LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&_stCard, LV_OPA_COVER);
    lv_style_set_border_width(&_stCard, t.borderWidth);
    lv_style_set_border_color(&_stCard, lv_color_hex(t.borderSoft));
    lv_style_set_border_opa(&_stCard, LV_OPA_COVER);

    lv_style_set_bg_color(&_stAccentBar, lv_color_hex(t.accent));
    lv_style_set_bg_opa(&_stAccentBar, t.accentBar ? LV_OPA_COVER : LV_OPA_TRANSP);
    lv_style_set_radius(&_stAccentBar, t.radius > 2 ? 2 : 0);

    lv_style_set_bg_color(&_stRule, lv_color_hex(t.borderSoft));
    lv_style_set_bg_opa(&_stRule, LV_OPA_COVER);

    lv_style_set_text_font(&_stCaption, Themes.font(14, false));
    lv_style_set_text_color(&_stCaption, lv_color_hex(t.muted));
    lv_style_set_text_letter_space(&_stCaption, 1);

    lv_style_set_text_font(&_stUnit, Themes.font(14, false));
    lv_style_set_text_color(&_stUnit, lv_color_hex(t.muted));

    lv_style_set_text_font(&_stHeader, Themes.font(16, false));
    lv_style_set_text_color(&_stHeader, lv_color_hex(t.muted));
    lv_style_set_text_letter_space(&_stHeader, 1);
}

static lv_obj_t *makeCardStyled(lv_obj_t *parent, lv_style_t *stCard,
                                lv_style_t *stStripe, int x, int y, int w, int h,
                                lv_obj_t **outStripe = nullptr) {
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_add_style(c, stCard, 0);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    if (stStripe) {
        lv_obj_t *bar = lv_obj_create(c);
        lv_obj_remove_style_all(bar);
        lv_obj_add_style(bar, stStripe, 0);
        lv_obj_set_pos(bar, 0, 0);
        lv_obj_set_size(bar, 3, h);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        if (outStripe) *outStripe = bar;
    }
    return c;
}

static lv_obj_t *makeRuleStyled(lv_obj_t *parent, lv_style_t *stRule,
                                int x, int y, int w) {
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_add_style(r, stRule, 0);
    lv_obj_set_pos(r, x, y);
    lv_obj_set_size(r, w, 1);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return r;
}

static lv_obj_t *makeCaptionStyled(lv_obj_t *parent, lv_style_t *stCap,
                                   const char *txt, lv_align_t align, int x, int y) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_add_style(l, stCap, 0);
    lv_label_set_text(l, txt);
    lv_obj_align(l, align, x, y);
    return l;
}

static String screenTitle(JsonObject cfg, const char *fallback = "") {
    const char *label = cfg["label"] | (const char *)nullptr;
    if (label && label[0]) return String(label);
    const char *id = cfg["id"] | (const char *)nullptr;
    if (!id || !id[0]) return String(fallback);
    String t(id);
    t.replace("_", " ");
    t.toUpperCase();
    return t;
}

static void addHeaderStyled(lv_obj_t *root, lv_style_t *stHdr, const char *title) {
    if (!title || !title[0]) return;
    lv_obj_t *l = lv_label_create(root);
    lv_obj_add_style(l, stHdr, 0);
    lv_label_set_text(l, title);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, ds::MARGIN + 2, 9);
}

/* ───────────── Custom-drawn Motorsport Shift Bar & RPM Strip ────────────── */

/** A segment of a shift bar that is not lit. */
static constexpr uint32_t SHIFT_DARK = 0xFFFFFFFFu;

/** @brief Segment @p i's colour, or SHIFT_DARK. */
static uint32_t shiftLight(const ShiftBarState &st, int i) {
    const ThemeDef &th = Themes.active();
    if (st.over) return st.flash ? th.shiftHi : SHIFT_DARK;
    const int n = st.segments;
    if (st.style == 2) {
        // GT3 / F1 mirror mode: outer edges light first, meeting in the middle!
        const int edge = i < n - 1 - i ? i : (n - 1 - i);
        if (edge >= st.lit) return SHIFT_DARK;
        const float band = (float)edge / fmaxf((float)((n + 1) / 2 - 1), 1.0f);
        return band < 0.5f ? th.shiftLo : (band < 0.8f ? th.shiftMid : th.shiftHi);
    }
    if (i >= st.lit) return SHIFT_DARK;
    const float band = (float)i / fmaxf((float)(n - 1), 1.0f);
    return band < 0.48f ? th.shiftLo : (band < 0.80f ? th.shiftMid : th.shiftHi);
}

/** @brief Where segments @p from to @p to lie. */
static lv_area_t shiftSegments(const ShiftBarState &st, int from, int to) {
    const lv_area_t &box = st.obj->coords;
    const int n = st.segments, gap = st.style == 1 ? 2 : 4;
    const int totalW = lv_area_get_width(&box), segW = (totalW - (n - 1) * gap) / n;
    const int x0 = box.x1 + (totalW - (n * segW + (n - 1) * gap)) / 2;
    return {(lv_coord_t)(x0 + from * (segW + gap)), box.y1,
            (lv_coord_t)(x0 + to * (segW + gap) + segW - 1), box.y2};
}

static void shiftBarDrawCb(lv_event_t *e) {
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const auto *st = static_cast<const ShiftBarState *>(lv_event_get_user_data(e));
    if (!st || !st->obj) return;

    const ThemeDef &th = Themes.active();
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius       = st->style == 1 ? 1 : 3;
    d.bg_opa       = LV_OPA_COVER;
    d.border_width = 1;
    d.border_opa   = LV_OPA_60;

    for (int i = 0; i < st->segments; i++) {
        const lv_area_t a = shiftSegments(*st, i, i);
        if (!_lv_area_is_on(&a, ctx->clip_area)) continue;
        const uint32_t col = shiftLight(*st, i);
        d.bg_color     = lv_color_hex(col != SHIFT_DARK ? col : th.shiftOff);
        d.border_color = lv_color_hex(col != SHIFT_DARK ? col : th.borderSoft);
        lv_draw_rect(ctx, &d, &a);
    }
}

/** The rev strip's bar: its height, and how far from the object's ends. */
static constexpr int STRIP_BAR_H = 7, STRIP_BAR_IN = 4;

/** @brief How much of the bar @p v fills, in pixels, from inside its border. */
static int stripFill(const RpmStripState &st, float v) {
    const int room = lv_area_get_width(&st.obj->coords) - 2 * STRIP_BAR_IN - 2;
    const float span = fmaxf(st.maxV - st.minV, 1.0f);
    return room > 0 ? (int)lroundf(constrain((v - st.minV) / span, 0.0f, 1.0f) * room) : -1;
}

static void rpmStripDrawCb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const auto *st = static_cast<const RpmStripState *>(lv_event_get_user_data(e));
    if (!st || !st->obj) return;

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    const ThemeDef &th = Themes.active();
    const int barX1 = box.x1 + STRIP_BAR_IN;
    const int barX2 = box.x2 - STRIP_BAR_IN;
    const int barW  = barX2 - barX1 + 1;
    const int barH  = STRIP_BAR_H;

    // 1. Track background
    lv_draw_rect_dsc_t tr;
    lv_draw_rect_dsc_init(&tr);
    tr.radius       = 1;
    tr.bg_color     = lv_color_hex(th.shiftOff);
    tr.bg_opa       = LV_OPA_COVER;
    tr.border_width = 1;
    tr.border_color = lv_color_hex(th.borderSoft);
    tr.border_opa   = LV_OPA_COVER;
    lv_area_t track = { (lv_coord_t)barX1, box.y1, (lv_coord_t)barX2, (lv_coord_t)(box.y1 + barH - 1) };
    lv_draw_rect(ctx, &tr, &track);

    const float span = fmaxf(st->maxV - st->minV, 1.0f);
    const float redF = constrain((st->redline - st->minV) / span, 0.0f, 1.0f);
    const int   redX = barX1 + (int)lroundf(redF * barW);

    // 2. Redline track zone
    if (redX < barX2) {
        lv_draw_rect_dsc_t rz;
        lv_draw_rect_dsc_init(&rz);
        rz.bg_color = lv_color_hex(th.crit);
        rz.bg_opa   = LV_OPA_40;
        lv_area_t ra = { (lv_coord_t)redX, (lv_coord_t)(box.y1 + 1),
                         (lv_coord_t)(barX2 - 1), (lv_coord_t)(box.y1 + barH - 2) };
        lv_draw_rect(ctx, &rz, &ra);
    }

    // 3. Live RPM fill bar
    const int fillW = stripFill(*st, st->shown);
    if (fillW > 0) {
        lv_draw_rect_dsc_t fl;
        lv_draw_rect_dsc_init(&fl);
        const bool inRed = st->shown >= st->redline;
        const uint32_t baseCol = st->hasCustomRgb ? st->customRgb : th.accent;
        fl.bg_color = lv_color_hex(inRed ? th.crit : baseCol);
        fl.bg_opa   = LV_OPA_COVER;
        lv_area_t fa = { (lv_coord_t)(barX1 + 1), (lv_coord_t)(box.y1 + 1),
                         (lv_coord_t)(barX1 + fillW), (lv_coord_t)(box.y1 + barH - 2) };
        lv_draw_rect(ctx, &fl, &fa);
    }
    if (ctx->clip_area->y2 <= box.y1 + barH) return;       // the fill moved: nothing under the bar

    // 4. Precision ruler ticks + numerals under the bar
    const float div   = st->tickDiv > 0.0f ? st->tickDiv : 1000.0f;
    const int   majors = constrain((int)lroundf(span / div), 2, 12);
    const int   sub    = majors <= 8 ? 2 : 1;
    const int   totalT = majors * sub;

    lv_draw_rect_dsc_t tk;
    lv_draw_rect_dsc_init(&tk);
    tk.bg_opa = LV_OPA_COVER;

    lv_draw_label_dsc_t lb;
    lv_draw_label_dsc_init(&lb);
    lb.font  = Themes.font(14, false);
    lb.align = LV_TEXT_ALIGN_CENTER;

    for (int i = 0; i <= totalT; i++) {
        const bool major = (i % sub) == 0;
        const float f    = (float)i / (float)totalT;
        const int   tx   = barX1 + (int)lroundf(f * (barW - 1));
        const float vRaw = st->minV + f * span;
        const bool  red  = vRaw >= st->redline - 1.0f;

        tk.bg_color = lv_color_hex(red ? th.crit : (major ? th.textDim : th.dim));
        lv_area_t ta = { (lv_coord_t)tx, (lv_coord_t)(box.y1 + barH + 1),
                         (lv_coord_t)tx, (lv_coord_t)(box.y1 + barH + (major ? 5 : 3)) };
        lv_draw_rect(ctx, &tk, &ta);

        if (major) {
            char num[12];
            const float shown = vRaw / div;
            if (fabsf(shown - roundf(shown)) < 0.05f)
                snprintf(num, sizeof(num), "%d", (int)lroundf(shown));
            else
                snprintf(num, sizeof(num), "%.1f", shown);
            lb.color = lv_color_hex(red ? th.crit : th.muted);
            lv_area_t la = { (lv_coord_t)(tx - 14), (lv_coord_t)(box.y1 + barH + 5),
                             (lv_coord_t)(tx + 14), box.y2 };
            lv_draw_label(ctx, &lb, &la, num, nullptr);
        }
    }
}

/* ─────────────────────────── Motorsport Dial ────────────────────────────── */

static void makeFace(lv_obj_t *parent, int cx, int cy, bool carbonTexture) {
    if (carbonTexture && Themes.active().id == "oem_cyan") {
        lv_obj_t *img = lv_img_create(parent);
        lv_img_set_src(img, &tex_dial_face);
        lv_obj_set_pos(img, cx - 124, cy - 124);
        lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_t *bed = lv_obj_create(parent);
        lv_obj_remove_style_all(bed);
        lv_obj_set_size(bed, ds::FACE_D, ds::FACE_D);
        lv_obj_set_pos(bed, cx - ds::FACE_D / 2, cy - ds::FACE_D / 2);
        lv_obj_set_style_radius(bed, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(bed, lv_color_hex(uiPanel()), 0);
        lv_obj_set_style_bg_opa(bed, LV_OPA_COVER, 0);
        lv_obj_clear_flag(bed, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *ring = lv_obj_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, ds::FACE_D + 4, ds::FACE_D + 4);
    lv_obj_set_pos(ring, cx - ds::FACE_D / 2 - 2, cy - ds::FACE_D / 2 - 2);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(uiLine()), 0);
    lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

static lv_obj_t *makeDial(lv_obj_t *parent, int cx, int cy, bool face) {
    if (face) makeFace(parent, cx, cy, face);
    lv_obj_t *m = lv_meter_create(parent);
    fastDrawMeter(m);
    lv_obj_set_size(m, ds::METER_D, ds::METER_D);
    lv_obj_set_pos(m, cx - ds::METER_D / 2, cy - ds::METER_D / 2);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_set_style_text_font(m, fontForSize(16, false), LV_PART_TICKS);
    lv_obj_set_style_text_color(m, lv_color_hex(uiTextDim()), LV_PART_TICKS);
    lv_obj_set_style_bg_color(m, lv_color_hex(uiLine()), LV_PART_INDICATOR);
    lv_obj_clear_flag(m, LV_OBJ_FLAG_CLICKABLE);
    return m;
}

static lv_meter_scale_t *dialScale(lv_obj_t *meter, float unit, float minV, float maxV,
                                   float majorEvery, int start, int range) {
    if (majorEvery <= 0) majorEvery = (maxV - minV) / 8.0f;
    int minorPerMajor = 4;
    auto count = [&] {
        const float n = roundf((maxV - minV) / (majorEvery / minorPerMajor)) + 1.0f;
        return n > 1000.0f ? 1000 : (int)n;
    };
    int n = count();
    while (n > 41 && minorPerMajor > 1) { minorPerMajor /= 2; n = count(); }
    n = constrain(n, 2, 41);
    lv_meter_scale_t *s = lv_meter_add_scale(meter);
    lv_meter_set_scale_ticks(meter, s, n, 2, 7, lv_color_hex(uiDim()));
    lv_meter_set_scale_major_ticks(meter, s, minorPerMajor, 3, 13,
                                   lv_color_hex(uiTextDim()), 11);
    lv_meter_set_scale_range(meter, s, inUnits(minV, unit), inUnits(maxV, unit), range, start);
    return s;
}

static void dialZone(lv_obj_t *meter, lv_meter_scale_t *s, float unit, float from,
                     float to, lv_color_t c) {
    if (to <= from) return;
    lv_meter_indicator_t *z = lv_meter_add_arc(meter, s, 6, c, 0);
    lv_meter_set_indicator_start_value(meter, z, inUnits(from, unit));
    lv_meter_set_indicator_end_value(meter, z, inUnits(to, unit));
}

static size_t collectLamps(const Telltales &lamps, bool forStrip,
                           int *slots, size_t cap, int &more) {
    int order[Telltales::MAX_LAMPS];
    size_t m = 0;
    int left = -1, right = -1;
    for (size_t i = 0; i < lamps.size(); i++) {
        const Lamp &l = lamps[i];
        if (forStrip ? !lamps.onStrip(i) : !l.on) continue;
        if (l.turn) {
            if (!forStrip) continue;
            if (l.icon == ICON_TURN_L && left  < 0) { left  = (int)i; continue; }
            if (l.icon == ICON_TURN_R && right < 0) { right = (int)i; continue; }
        }
        size_t k = m++;
        while (k > 0 && lamps.rank((size_t)order[k - 1]) > lamps.rank(i)) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = (int)i;
    }
    size_t n = 0;
    const size_t room = cap - (left >= 0) - (right >= 0);
    size_t mid = m;
    more = 0;
    if (mid > room) {
        mid  = (forStrip && room > 0) ? room - 1 : room;
        more = (int)(m - mid);
    }
    if (left >= 0) slots[n++] = left;
    for (size_t k = 0; k < mid; k++) slots[n++] = order[k];
    if (forStrip && more > 0) slots[n++] = -1;
    if (right >= 0) slots[n++] = right;
    return n;
}

/* ═══════════════════════════════ build ═══════════════════════════════════ */

void UIBuilder::begin() {
    // Re-sync Themes and Units against current in-memory Config.layout()
    // (scenarios in ui_tests.cpp may modify Config.layout() before UI.begin()).
    Themes.begin(Config.layout()["themes"].as<JsonVariantConst>());
    Themes.select(Config.themeDay());
    Units.configure(Config.unitsSpeed(), Config.unitsTemp(), Config.unitsPress());
    initStyles();

    _lamps.configure(Config.layout()["warnings"].as<JsonVariantConst>(),
                     Config.alertAckMs());

    JsonArray screens = Config.layout()["screens"].as<JsonArray>();
    const size_t nScr = max((size_t)screens.size(), (size_t)1);
    _screens.reserve(nScr);
    _dash.reserve(nScr);
    _races.reserve(nScr);
    // The screens that fit, in the layout's order: room for this kind of
    // screen at its biggest, for the strip and card built after them and a
    // margin - or this one and the rest are left out (`layout_too_big`: a layout too big for the heap made
    // the display reboot for ever).
    _screensLeftOut = 0;
    for (JsonObject cfg : screens) {
        if (_screensLeftOut ||
            uiLvglFreeFn() < screenRoom(cfg["type"] | "arc_gauge") + UI_AFTER_SCREENS + UI_HEAP_MARGIN) {
            _screensLeftOut++;
            continue;
        }
        buildScreen(cfg);
    }
    Config.setScreensLeftOut(_screensLeftOut);
    if (_screensLeftOut)
        log_w("layout: %u of its %u screens left out - no room for them in the display's memory "
              "(LVGL heap); take some out in the studio", (unsigned)_screensLeftOut, (unsigned)screens.size());

    if (_screens.empty()) {
        JsonDocument d;
        d["type"] = "diag";
        buildScreen(d.as<JsonObject>());
    }

    Book.begin();                                // what the pages asked for, from the flash
    addPageDots();
    parseWatchdog();
    buildTelltaleStrip();
    buildAlertCard();
    for (auto &sd : _screens) fastDrawStill(sd.scr);
    fastDrawStill(lv_layer_top());
    _gaugeAlarms = Config.gaugeAlarmColors();
    applyNight(false);
    if (!_screens[0].inSwipe) _active = swipeStep(0, 1);
    lv_scr_load(_screens[_active].scr);
    if (_screens[_active].race >= 0) runCanvasAnims(_races[_screens[_active].race]);
    _timer = lv_timer_create(uiTimerCb, UI_UPDATE_PERIOD_MS, this);
    log_i("UI built: %u screens, %u lamps, theme '%s', warnings %s",
          (unsigned)_screens.size(), (unsigned)_lamps.size(),
          Themes.active().id.c_str(), _lamps.enabled() ? "on" : "off");
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    log_i("LVGL heap: %u of %u bytes used, largest free block %u",
          (unsigned)(mon.total_size - mon.free_size), (unsigned)mon.total_size,
          (unsigned)mon.free_biggest_size);
    if (_screensLeftOut) {
        char t[40];
        snprintf(t, sizeof t, "%u SCREEN%s LEFT OUT: NO ROOM", (unsigned)_screensLeftOut,
                 _screensLeftOut == 1 ? "" : "S");
        showToast(t);
    }
}

void UIBuilder::buildScreen(JsonObject cfg) {
    const char *type = cfg["type"] | "arc_gauge";

    _screens.emplace_back();
    ScreenDef &sd = _screens.back();
    sd.allowPopup = cfg["show_popup"] | true;
    sd.inSwipe    = cfg["swipe"] | true;
    sd.showTelltales = cfg["show_telltales"] |
                       (strcmp(type, "diag") != 0 && strcmp(type, "race_dash") != 0);
    sd.scr = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(sd.scr, lv_color_hex(uiBg()), 0);
    makeRoot(sd, cfg);

    if      (!strcmp(type, "arc_gauge"))   buildArcGauge(sd, cfg);
    else if (!strcmp(type, "meter_gauge")) buildMeterGauge(sd, cfg);
    else if (!strcmp(type, "quad") ||
             !strcmp(type, "split"))       buildQuad(sd, cfg);
    else if (!strcmp(type, "text_list"))   buildTextList(sd, cfg);
    else if (!strcmp(type, "bars"))        buildBars(sd, cfg);
    else if (!strcmp(type, "cluster"))     buildCluster(sd, cfg);
    else if (!strcmp(type, "chart"))       buildChart(sd, cfg);
    else if (!strcmp(type, "dash"))        buildDash(sd, cfg);
    else if (!strcmp(type, "race_dash"))   buildRaceDash(sd, cfg);
    else if (!strcmp(type, "canvas"))      buildCanvas(sd, cfg);
    else if (!strcmp(type, "gmeter"))      buildGMeter(sd, cfg);
    else if (!strcmp(type, "perf"))        buildPerf(sd, cfg);
    else if (!strcmp(type, "park"))        buildPark(sd, cfg);
    else if (!strcmp(type, "car"))         buildCar(sd, cfg);
    else if (!strcmp(type, "horizon"))     buildHorizon(sd, cfg);
    else if (!strcmp(type, "cvt"))         buildCvt(sd, cfg);
    else if (!strcmp(type, "engine_map"))  buildEngineMap(sd, cfg);
    else if (!strcmp(type, "battery"))     buildBattery(sd, cfg);
    else if (!strcmp(type, "fuel_test"))   buildFuelTest(sd, cfg);
    else if (!strcmp(type, "inspection"))  buildInspection(sd, cfg);
    else if (!strcmp(type, "computers"))   buildComputers(sd, cfg);
    else if (!strcmp(type, "diag"))      { buildDiag(sd); _diagIndex = _screens.size() - 1; }
    else                                   buildArcGauge(sd, cfg);

    sd.linkIcon = makeLabel(sd.root, LV_SYMBOL_WIFI, &lv_font_montserrat_14,
                            lv_color_hex(UI_CRIT),
                            LV_ALIGN_TOP_MID, 0, strcmp(type, "race_dash") == 0 ? 22 : 9);
    lv_obj_add_flag(sd.linkIcon, LV_OBJ_FLAG_HIDDEN);

    const size_t rulesBefore = _auto.rules();
    _auto.add(cfg, _screens.size() - 1);
    if (!_screens.back().inSwipe && _auto.rules() == rulesBefore) {
        _screens.back().inSwipe = true;
        log_w("screen %u: \"swipe\": false needs a show_when rule - kept in the swipe order",
              (unsigned)(_screens.size() - 1));
    }
}

static constexpr uint32_t kSeriesColors[4] = {
    UI_ACCENT,
    UI_ZONE,
    UI_OK,
    UI_ACCENT_ALT
};

/** Pages with a dot each in the row at the bottom, 12 px apart (the owner's has 19). */
static constexpr size_t MAX_DOTS = 24;

static void pageDotsDrawCb(lv_event_t *e) {
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const uintptr_t packed = (uintptr_t)lv_event_get_user_data(e);
    const int active = (int)(packed & 0xFF), n = (int)((packed >> 8) & 0xFF);

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = 2;
    for (int j = 0; j < n; j++) {
        const int w  = (j == active) ? 10 : 5;
        const int h  = 4;
        const int cx = box.x1 + 5 + j * 12;
        d.bg_color = lv_color_hex(j == active ? uiAccent() : uiDim());
        lv_area_t a;
        a.x1 = cx - w / 2;
        a.x2 = a.x1 + w - 1;
        a.y2 = box.y2;
        a.y1 = a.y2 - h + 1;
        lv_draw_rect(ctx, &d, &a);
    }
}

void UIBuilder::addPageDots() {
    bool any = false;
    for (const auto &s : _screens) any |= s.inSwipe;
    size_t n = 0;
    for (const auto &s : _screens) n += !any || s.inSwipe;
    if (n < 2 || n > MAX_DOTS) return;

    for (size_t i = 0, pos = 0; i < _screens.size(); i++) {
        if (any && !_screens[i].inSwipe) continue;
        const size_t at = pos++;
        lv_obj_t *row = lv_obj_create(_screens[i].root);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, (lv_coord_t)((n - 1) * 12 + 12), 6);
        lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -6);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, pageDotsDrawCb, LV_EVENT_DRAW_MAIN,
                            (void *)(uintptr_t)(at | (n << 8)));
    }
}

lv_obj_t *UIBuilder::makeRoot(ScreenDef &sd, JsonObject cfg) {
    lv_obj_t *root = makeBox(sd.scr, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_center(root);
    sd.root = root;
    applyBackground(sd, root, cfg);
    return root;
}

void UIBuilder::applyBackground(ScreenDef &sd, lv_obj_t *root, JsonObject cfg) {
    lv_color_t base = lv_color_hex(uiBg());
    lv_obj_set_style_bg_color(root, base, 0);

    JsonObject grad = cfg["bg_grad"];
    if (!grad.isNull()) {
        sd.hasCustomBg = true;
        lv_obj_set_style_bg_color(root, colorFromHex(grad["from"] | "", base), 0);
        lv_obj_set_style_bg_grad_color(root,
            colorFromHex(grad["to"] | "", lv_color_hex(uiBgGrad())), 0);
        lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
    }

    const char *tex = cfg["texture"] | (const char *)nullptr;
    // Flat motorsport themes ignore legacy decorative gt_dial textures unless
    // running on oem_cyan, keeping the cluster razor-sharp and glare-free.
    if (tex && tex[0] && strcmp(tex, "none") != 0 &&
        (!Themes.active().flat || strcmp(tex, "gt_dial") != 0)) {
        const lv_img_dsc_t *src = nullptr;
        if      (!strcmp(tex, "carbon"))  src = &tex_carbon;
        else if (!strcmp(tex, "mesh"))    src = &tex_mesh;
        else if (!strcmp(tex, "gt"))      src = &tex_gt;
        else if (!strcmp(tex, "gt_dial")) src = &tex_gt_dial;
        if (src) {
            const bool full = src->header.w >= LCD_WIDTH &&
                              src->header.h >= LCD_HEIGHT;
            lv_obj_set_style_bg_img_src(root, src, 0);
            lv_obj_set_style_bg_img_tiled(root, !full, 0);
            lv_obj_set_style_bg_img_opa(root, cfg["texture_opa"] | 255, 0);
        } else {
            log_w("unknown texture '%s' — ignored", tex);
        }
    }

    const char *asset = cfg["background_asset"] | (const char *)nullptr;
    if (asset && asset[0]) {
        sd.hasCustomBg = true;
        String src = String("L:") + asset;
        lv_obj_t *img = lv_img_create(root);
        lv_img_set_src(img, src.c_str());
        lv_obj_center(img);
    }
}

void UIBuilder::applyUnitsToBinding(GaugeBinding &b) {
    b.xf       = Units.resolve(b.metricId, b.cfgUnits, b.cfgDecimals, b.lockUnits);
    b.units    = b.xf.units;
    b.decimals = b.xf.decimals;
    b.minV     = b.xf.apply(b.rawMinV);
    b.maxV     = b.xf.apply(b.rawMaxV);
    if (b.maxV <= b.minV) b.maxV = b.minV + 1.0f;
    b.unit     = intUnitFor(b.minV, b.maxV, 1e8f);
}

void UIBuilder::parseCommon(GaugeBinding &b, JsonObject cfg) {
    b.metricId    = parseMetricId(cfg["metric_id"]);
    b.label       = String(cfg["label"] | "");
    b.cfgUnits    = String(cfg["units"] | "");
    b.cfgDecimals = (uint8_t)constrain((int)(cfg["decimals"] | 0), 0, 6);
    b.rawMinV     = cfg["min"] | 0.0f;
    b.rawMaxV     = cfg["max"] | 100.0f;
    if (b.rawMaxV <= b.rawMinV) b.rawMaxV = b.rawMinV + 1.0f;
    b.counts      = cfg["count"] | false;
    applyUnitsToBinding(b);

    JsonObject th = cfg["thresholds"];
    if (!th.isNull()) {
        parseThreshold(b.warn, th["warning"], false);
        parseThreshold(b.crit, th["critical"], true);
    }
}

void UIBuilder::parseThreshold(ThresholdCfg &t, JsonObject cfg, bool critical) {
    if (cfg.isNull()) return;
    t.enabled        = true;
    t.value          = cfg["value"] | 0.0f;
    t.hyst           = fabsf(cfg["hysteresis"] | 0.0f);
    t.above          = strcmp(cfg["direction"] | "above", "below") != 0;
    const char *col  = cfg["color"] | "";
    t.hasCustomColor = hasHexColor(col);
    t.color          = colorFromHex(col, critical ? lv_color_hex(uiCrit())
                                                  : lv_color_hex(uiWarn()));
    if (critical) t.overlayText = String(cfg["overlay_text"] | "");
}

/* ───────────── Shared helper for building a Motorsport Tile ─────────────── */

static void populateTile(lv_obj_t *card, GaugeBinding &b, int w, int h,
                         int valPx, lv_style_t *stCap, lv_style_t *stUnit,
                         bool wantBar = false) {
    const int leftPad = 9;
    b.nameLabel = makeCaptionStyled(card, stCap, b.label.c_str(),
                                    LV_ALIGN_TOP_LEFT, leftPad, 3);
    lv_obj_set_width(b.nameLabel, w - leftPad - 28);
    lv_label_set_long_mode(b.nameLabel, LV_LABEL_LONG_CLIP);

    b.modeLabel = makeLabel(card, "", fontForSize(14, false),
                            lv_color_hex(uiAccent()), LV_ALIGN_TOP_RIGHT, -6, 3);
    lv_obj_add_flag(b.modeLabel, LV_OBJ_FLAG_HIDDEN);

    const bool compact = h < 66;
    const lv_font_t *vf = fontForSize(valPx, true);
    if (compact) {
        // MoTeC race tile layout: uppercase caption top-left, big right-aligned value+unit
        if (b.units.length()) {
            b.unitLabel = lv_label_create(card);
            lv_obj_add_style(b.unitLabel, stUnit, 0);
            lv_label_set_text(b.unitLabel, b.units.c_str());
            lv_obj_align(b.unitLabel, LV_ALIGN_BOTTOM_RIGHT, -7, wantBar ? -7 : -5);
        }
        const int unitRoom = b.units.length() ? (int)(b.units.length() * 8 + 8) : 0;
        b.valueLabel = makeLabel(card, "--", vf, b.normalColor,
                                 LV_ALIGN_BOTTOM_RIGHT, -7 - unitRoom, wantBar ? -4 : -1);
        lv_obj_set_width(b.valueLabel, max(24, w - leftPad - unitRoom - 8));
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_RIGHT, 0);
    } else {
        b.valueLabel = makeLabel(card, "--", vf, b.normalColor,
                                 LV_ALIGN_CENTER, 0, 3);
        lv_obj_set_width(b.valueLabel, w - 12);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);

        b.unitLabel = lv_label_create(card);
        lv_obj_add_style(b.unitLabel, stUnit, 0);
        lv_label_set_text(b.unitLabel, b.units.c_str());
        lv_obj_align(b.unitLabel, LV_ALIGN_BOTTOM_MID, 0, wantBar ? -11 : -5);

        if (h >= 84) {
            b.peakLabel = makeLabel(card, "", fontForSize(14, false),
                                    lv_color_hex(uiAccent()), LV_ALIGN_TOP_RIGHT, -8, 5);
            lv_obj_add_flag(b.peakLabel, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (wantBar && h >= 44) {
        lv_obj_t *bar = lv_bar_create(card);
        lv_obj_set_pos(bar, leftPad, h - 5);
        lv_obj_set_size(bar, w - leftPad - 7, 3);
        lv_bar_set_range(bar, 0, 1000);
        lv_bar_set_value(bar, 0, LV_ANIM_OFF);
        lv_obj_set_style_radius(bar, 1, 0);
        lv_obj_set_style_radius(bar, 1, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, lv_color_hex(uiAccent()), LV_PART_INDICATOR);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        b.bar = bar;
    }
}

/* ══════════ SCREEN: "race_dash" (AiM / MoTeC Digital Race Dash) ══════════ */

void UIBuilder::buildRaceDash(ScreenDef &sd, JsonObject cfg) {
    _races.emplace_back();
    RaceView &rv     = _races.back();
    rv.screen        = _screens.size() - 1;
    sd.race          = (int)_races.size() - 1;
    sd.bindings.reserve(3 + 2 * RACE_SIDE_MAX);

    const String hdrTitle = screenTitle(cfg);

    /* 1. Top Segmented LED Shift-Light Bar */
    JsonObject sb = cfg["shift_bar"];
    const bool sbEn = !partOff(cfg["shift_bar"]) && (sb.isNull() ? true : (sb["enabled"] | true));
    if (sbEn) {
        rv.hasShift       = true;
        rv.shift.metricId = sb["metric_id"].isNull() ? (uint16_t)METRIC_ID_RPM
                                                     : parseMetricId(sb["metric_id"]);
        const int segs    = sb["segments"] | 15;
        rv.shift.segments = (uint8_t)constrain(segs, 5, 24);
        rv.shift.startRpm = sb["start"]   | 3500.0f;
        rv.shift.shiftRpm = sb["rpm"]     | 6000.0f;
        rv.shift.redline  = sb["redline"] | 6500.0f;
        const int fhz     = sb["flash_hz"] | 8;
        rv.shift.flashHz  = (uint8_t)constrain(fhz, 0, 20);
        const char *st    = sb["style"] | "leds";
        rv.shift.style    = !strcmp(st, "blocks") ? 1 : (!strcmp(st, "mirror") ? 2 : 0);
        if (rv.shift.startRpm >= rv.shift.shiftRpm)
            rv.shift.startRpm = rv.shift.shiftRpm - 500.0f;

        lv_obj_t *bar = lv_obj_create(sd.root);
        lv_obj_remove_style_all(bar);
        lv_obj_set_pos(bar, 8, 5);
        lv_obj_set_size(bar, LCD_WIDTH - 16, 17);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(bar, shiftBarDrawCb, LV_EVENT_DRAW_MAIN, &rv.shift);
        rv.shift.obj = bar;
    } else if (hdrTitle.length()) {
        addHeaderStyled(sd.root, &_stHeader, hdrTitle.c_str());
    }

    /* 2. Side Tile Columns (up to 4 left + 4 right; defaults to Subaru BM CVT set) */
    struct DefTile { uint16_t id; const char *lbl, *u; uint8_t dec; float mn, mx, wrn, crt; };
    static const DefTile kDefLeft[4] = {
        {METRIC_ID_COOLANT_TEMP, "COOLANT",  "\xC2\xB0" "C", 0,  40, 130, 105, 112},
        {METRIC_ID_IAT,          "IAT",      "\xC2\xB0" "C", 0, -20,  90,  65,  75},
        {METRIC_ID_TIMING_ADV,   "TIMING",   "\xC2\xB0",     1, -10,  55,   0,   0},
        {METRIC_ID_THROTTLE,     "THROTTLE", "%",            0,   0, 100,   0,   0},
    };
    static const DefTile kDefRight[4] = {
        {METRIC_ID_ATF_TEMP,     "CVTF",     "\xC2\xB0" "C", 0,  20, 135, 105, 115},
        {METRIC_ID_OIL_TEMP,     "OIL TEMP", "\xC2\xB0" "C", 0,  40, 150, 115, 125},
        {METRIC_ID_ENGINE_LOAD,  "LOAD",     "%",            0,   0, 100,   0,   0},
        {METRIC_ID_MAF,          "MAF",      "g/s",          1,   0, 180,   0,   0},
    };

    const int tileTop = sbEn ? 28 : 34;
    const int tileBot = 248;
    const int sideW   = 118;

    auto buildSide = [&](const char *key, const DefTile *defs, int colX) {
        if (partOff(cfg[key])) return;
        JsonArray arr = cfg[key].as<JsonArray>();
        const bool useDef = cfg[key].isNull();
        const size_t n = useDef ? 4 : min((size_t)arr.size(), RACE_SIDE_MAX);
        if (n == 0) return;
        const int gap   = 5;
        const int tileH = ((tileBot - tileTop) - (int)(n - 1) * gap) / (int)n;
        const int vPx   = tileH >= 72 ? 44 : 32;

        for (size_t i = 0; i < n; i++) {
            sd.bindings.emplace_back();
            GaugeBinding &b = sd.bindings.back();
            b.kind        = WidgetKind::Cell;
            b.defaultRole = (uint8_t)UiRole::Text;
            bool wantBar  = false;
            if (useDef) {
                b.metricId    = defs[i].id;
                b.label       = defs[i].lbl;
                b.cfgUnits    = defs[i].u;
                b.cfgDecimals = defs[i].dec;
                b.rawMinV     = defs[i].mn;
                b.rawMaxV     = defs[i].mx;
                applyUnitsToBinding(b);
                b.normalColor = lv_color_hex(uiText());
                if (defs[i].wrn > 0) {
                    b.warn.enabled = true; b.warn.value = defs[i].wrn; b.warn.hyst = 3;
                    b.warn.color = lv_color_hex(uiWarn());
                }
                if (defs[i].crt > 0) {
                    b.crit.enabled = true; b.crit.value = defs[i].crt; b.crit.hyst = 3;
                    b.crit.color = lv_color_hex(uiCrit());
                }
            } else {
                JsonObject tc = arr[i];
                parseCommon(b, tc);
                const char *col = tc["color"] | "";
                b.hasCustomColor = hasHexColor(col);
                b.normalColor = colorFromHex(col, lv_color_hex(uiText()));
                wantBar = tc["bar"] | false;
            }

            lv_obj_t *card = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                            colX, tileTop + (int)i * (tileH + gap),
                                            sideW, tileH, &b.accentBar);
            b.card = card;
            populateTile(card, b, sideW, tileH, vPx, &_stCaption, &_stUnit, wantBar);
        }
    };
    buildSide("left",  kDefLeft,  8);
    buildSide("right", kDefRight, LCD_WIDTH - 8 - sideW);

    /* 3. Centre Arena: Horizontal RPM Strip + Hero + CVT Gear Box + Sub-Hero */
    const int midX = 8 + sideW + 8;
    const int midW = LCD_WIDTH - 2 * midX;

    JsonObject rs = cfg["rpm_strip"];
    const bool rsEn = !partOff(cfg["rpm_strip"]) && (rs.isNull() ? true : (rs["enabled"] | true));
    if (rsEn) {
        rv.hasStrip          = true;
        rv.strip.metricId    = rs["metric_id"].isNull() ? (uint16_t)METRIC_ID_RPM
                                                        : parseMetricId(rs["metric_id"]);
        rv.strip.minV        = rs["min"].isNull() ? 0.0f    : rs["min"].as<float>();
        rv.strip.maxV        = rs["max"].isNull() ? 7000.0f : rs["max"].as<float>();
        if (rv.strip.maxV <= rv.strip.minV) rv.strip.maxV = rv.strip.minV + 1000.0f;
        rv.strip.redline     = rs["redline"]        | 6500.0f;
        rv.strip.tickDiv     = rs["tick_label_div"] | 1000.0f;
        rv.strip.units       = String(rs["units"]   | "(x1000)");
        const char *scol     = rs["color"] | "";
        rv.strip.hasCustomRgb = hasHexColor(scol);
        if (rv.strip.hasCustomRgb) rv.strip.customRgb = strtoul(scol + 1, nullptr, 16);

        lv_obj_t *stObj = lv_obj_create(sd.root);
        lv_obj_remove_style_all(stObj);
        lv_obj_set_pos(stObj, midX, tileTop);
        lv_obj_set_size(stObj, midW, 24);
        lv_obj_clear_flag(stObj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(stObj, rpmStripDrawCb, LV_EVENT_DRAW_MAIN, &rv.strip);
        rv.strip.obj = stObj;
    }

    /* Hero Value (configurable to ANY metric — default Speed 96 px!) */
    uint16_t heroMetric = METRIC_ID_SPEED;
    JsonVariant hVar = cfg["hero"];
    if (!partOff(hVar)) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        dashPart(b, hVar, METRIC_ID_SPEED, "", "km/h", 0, 260, 0);
        b.kind        = WidgetKind::Cell;
        b.defaultRole = (uint8_t)UiRole::Text;
        const char *col = hVar["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor = colorFromHex(col, lv_color_hex(uiText()));
        heroMetric    = b.metricId;

        const int heroPx  = hVar["value_font"] | 96;
        const int heroTop = rsEn ? (tileTop + 26) : (tileTop + 6);
        if (b.label.length()) {
            b.nameLabel = makeCaptionStyled(sd.root, &_stCaption, b.label.c_str(),
                                            LV_ALIGN_TOP_MID, 0, heroTop);
        }
        b.valueLabel = makeLabel(sd.root, "--", fontForSize(heroPx, true),
                                 b.normalColor, LV_ALIGN_TOP_MID, 0,
                                 heroTop + (b.label.length() ? 14 : 0));
        lv_obj_set_width(b.valueLabel, midW);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);

        b.unitLabel = lv_label_create(sd.root);
        lv_obj_add_style(b.unitLabel, &_stUnit, 0);
        lv_label_set_text(b.unitLabel, b.units.c_str());
        lv_obj_align(b.unitLabel, LV_ALIGN_TOP_MID, 0, heroTop + 76);
    }

    /* CVT / Gear Badge */
    JsonObject gObj = cfg["gear"];
    const bool gEn = !partOff(cfg["gear"]) && (gObj.isNull() ? true : (gObj["enabled"] | true));
    if (gEn) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        dashPart(b, cfg["gear"], METRIC_ID_GEAR, "CVT", "", -1, 7, 0);
        b.kind        = WidgetKind::Cell;
        b.fmt         = ValueFmt::Gear;
        b.defaultRole = (uint8_t)UiRole::Accent;
        const char *col = gObj["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor = colorFromHex(col, lv_color_hex(uiAccent()));

        const int gw = 98, gh = 44;
        lv_obj_t *gcard = makeCardStyled(sd.root, &_stCard, nullptr,
                                         (LCD_WIDTH - gw) / 2, 180, gw, gh);
        if (b.label.length()) {
            b.nameLabel = makeCaptionStyled(gcard, &_stCaption, b.label.c_str(),
                                            LV_ALIGN_TOP_LEFT, 7, 4);
        }
        b.valueLabel = makeLabel(gcard, "--", fontForSize(38, true), b.normalColor,
                                 LV_ALIGN_CENTER, b.label.length() ? 8 : 0, 1);
        b.subBadge   = makeLabel(gcard, "", fontForSize(14, false),
                                 lv_color_hex(uiTextDim()), LV_ALIGN_TOP_RIGHT, -6, 4);
        rv.gearCard  = gcard;
        rv.gearVal   = b.valueLabel;
    }

    /* Sub-Hero Readout (defaults to RPM when Hero is Speed, or Speed when Hero is RPM) */
    JsonObject subObj = cfg["sub_hero"];
    const bool subEn = !partOff(cfg["sub_hero"]) && (subObj.isNull() ? true : (subObj["enabled"] | true));
    if (subEn) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        const uint16_t defSub = (heroMetric == METRIC_ID_RPM) ? METRIC_ID_SPEED : METRIC_ID_RPM;
        const char    *defU   = (defSub == METRIC_ID_SPEED)   ? "km/h"          : "RPM";
        dashPart(b, cfg["sub_hero"], defSub, "", defU, 0, 9000, 0);
        b.kind        = WidgetKind::TextRow;
        b.inlineUnits = true;
        b.defaultRole = (uint8_t)UiRole::TextDim;
        const char *col = subObj["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor = colorFromHex(col, lv_color_hex(uiTextDim()));

        b.valueLabel = makeLabel(sd.root, "--", fontForSize(20, false), b.normalColor,
                                 LV_ALIGN_TOP_MID, 0, 228);
        lv_obj_set_width(b.valueLabel, midW);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);
    }

    /* 4. Bottom Status Strip: Turn Signals at corners + Telltales */
    rv.turn[0] = makeLamp(sd.root, ICON_TURN_L, 10, LCD_HEIGHT - 23);
    rv.turn[1] = makeLamp(sd.root, ICON_TURN_R, LCD_WIDTH - 34, LCD_HEIGHT - 23);
    rv.slots   = 5;
    for (size_t k = 0; k < rv.slots; k++) {
        rv.slot[k]     = makeLamp(sd.root, ICON_WARN, 42 + (int)k * 26, LCD_HEIGHT - 23);
        rv.slotIcon[k] = ICON_WARN;
        rv.slotRgb[k]  = LAMP_HIDDEN;
        lv_obj_add_flag(rv.slot[k], LV_OBJ_FLAG_HIDDEN);
    }
}

/* ═════════ SCREEN: "canvas" (Build Any Custom Page From 0!) ══════════════ */

void UIBuilder::buildCanvas(ScreenDef &sd, JsonObject cfg) {
    _races.emplace_back();
    RaceView &rv = _races.back();
    rv.screen    = _screens.size() - 1;
    sd.race      = (int)_races.size() - 1;

    addHeaderStyled(sd.root, &_stHeader, screenTitle(cfg).c_str());

    JsonArray items = cfg["items"].as<JsonArray>();
    const size_t count = min((size_t)items.size(), CANVAS_MAX_ITEMS);
    if (count == 0) return;

    sd.bindings.reserve(count);
    rv.extraShifts.reserve(count);
    rv.anims.reserve(count);

    size_t idx = 0;
    for (JsonObject it : items) {
        if (idx >= count) break;
        idx++;

        const char *kind = it["kind"] | "tile";
        const int rawX   = it["x"] | 12;
        const int rawY   = it["y"] | 38;
        const int rawW   = it["w"] | 144;
        const int rawH   = it["h"] | 64;
        const int vFont  = it["value_font"] | 32;
        const int x      = constrain(rawX, 0, LCD_WIDTH - 8);
        const int y      = constrain(rawY, 0, LCD_HEIGHT - 8);
        const int w      = constrain(rawW, 16, LCD_WIDTH);
        const int h      = constrain(rawH, 12, LCD_HEIGHT);
        const char *anim = it["anim"] | "none";
        const uint8_t animKind = !strcmp(anim, "fade")     ? 1
                               : !strcmp(anim, "slide_up") ? 2
                               : !strcmp(anim, "slide_in") ? 3 : 0;

        auto regAnim = [&](lv_obj_t *o) {
            if (o && animKind) {
                CanvasAnim ca;
                ca.obj  = o;
                ca.kind = animKind;
                ca.dstX = (int16_t)x;
                ca.dstY = (int16_t)y;
                rv.anims.push_back(ca);
            }
        };

        // 1. Static user-editable custom text label / title / banner
        if (!strcmp(kind, "text")) {
            const char *txt = it["label"] | "";
            const char *col = it["color"] | "";
            lv_color_t c = colorFromHex(col, lv_color_hex(uiText()));
            lv_obj_t *lbl = lv_label_create(sd.root);
            lv_obj_set_pos(lbl, x, y);
            lv_obj_set_width(lbl, w);
            lv_label_set_text(lbl, txt);
            lv_obj_set_style_text_font(lbl, fontForSize(vFont, false), 0);
            lv_obj_set_style_text_color(lbl, c, 0);
            lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
            regAnim(lbl);
            continue;
        }

        // 2. Segmented LED shift-light strip placed anywhere
        if (!strcmp(kind, "shift")) {
            rv.extraShifts.emplace_back();
            ShiftBarState &sb = rv.extraShifts.back();
            sb.metricId = it["metric_id"].isNull() ? (uint16_t)METRIC_ID_RPM
                                                   : parseMetricId(it["metric_id"]);
            sb.startRpm = it["min"].isNull() ? 3500.0f : it["min"].as<float>();
            sb.shiftRpm = it["max"].isNull() ? 6000.0f : it["max"].as<float>();
            if (sb.shiftRpm <= sb.startRpm) sb.shiftRpm = sb.startRpm + 500.0f;
            sb.redline  = sb.shiftRpm + 500.0f;
            sb.segments = (uint8_t)constrain(w / 28, 5, 24);
            lv_obj_t *bar = lv_obj_create(sd.root);
            lv_obj_remove_style_all(bar);
            lv_obj_set_pos(bar, x, y);
            lv_obj_set_size(bar, w, h);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(bar, shiftBarDrawCb, LV_EVENT_DRAW_MAIN, &sb);
            sb.obj = bar;
            regAnim(bar);
            continue;
        }

        // Metric-bound custom widgets
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, it);
        const char *col  = it["color"] | "";
        b.hasCustomColor = hasHexColor(col);

        if (!strcmp(kind, "readout")) {
            b.kind        = WidgetKind::Cell;
            b.defaultRole = (uint8_t)UiRole::Text;
            b.normalColor = colorFromHex(col, lv_color_hex(uiText()));
            lv_obj_t *box = lv_obj_create(sd.root);
            lv_obj_remove_style_all(box);
            lv_obj_set_pos(box, x, y);
            lv_obj_set_size(box, w, h);
            lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            if (b.label.length())
                b.nameLabel = makeCaptionStyled(box, &_stCaption, b.label.c_str(),
                                                LV_ALIGN_TOP_MID, 0, 0);
            b.valueLabel = makeLabel(box, "--", fontForSize(vFont, true),
                                     b.normalColor, LV_ALIGN_CENTER, 0,
                                     b.label.length() ? 4 : -4);
            lv_obj_set_width(b.valueLabel, w);
            lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);
            if (b.units.length()) {
                b.unitLabel = lv_label_create(box);
                lv_obj_add_style(b.unitLabel, &_stUnit, 0);
                lv_label_set_text(b.unitLabel, b.units.c_str());
                lv_obj_align(b.unitLabel, LV_ALIGN_BOTTOM_MID, 0, 0);
            }
            regAnim(box);
        } else if (!strcmp(kind, "gear")) {
            b.kind        = WidgetKind::Cell;
            b.fmt         = ValueFmt::Gear;
            b.defaultRole = (uint8_t)UiRole::Accent;
            b.normalColor = colorFromHex(col, lv_color_hex(uiAccent()));
            lv_obj_t *card = makeCardStyled(sd.root, &_stCard, nullptr, x, y, w, h);
            b.card = card;
            if (b.label.length())
                b.nameLabel = makeCaptionStyled(card, &_stCaption, b.label.c_str(),
                                                LV_ALIGN_TOP_LEFT, 7, 4);
            b.valueLabel = makeLabel(card, "--", fontForSize(vFont, true),
                                     b.normalColor, LV_ALIGN_CENTER, 0, 2);
            b.subBadge = makeLabel(card, "", fontForSize(14, false),
                                   lv_color_hex(uiTextDim()), LV_ALIGN_TOP_RIGHT, -6, 4);
            regAnim(card);
        } else if (!strcmp(kind, "bar")) {
            b.kind        = WidgetKind::Bar;
            b.inlineUnits = true;
            b.defaultRole = (uint8_t)UiRole::Accent;
            b.normalColor = colorFromHex(col, lv_color_hex(uiAccent()));
            lv_obj_t *card = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                            x, y, w, h, &b.accentBar);
            b.card = card;
            b.nameLabel  = makeCaptionStyled(card, &_stCaption, b.label.c_str(),
                                             LV_ALIGN_TOP_LEFT, 9, 4);
            b.valueLabel = makeLabel(card, "--", fontForSize(max(16, min(vFont, 28)), false),
                                     lv_color_hex(uiText()), LV_ALIGN_TOP_RIGHT, -8, 2);
            lv_obj_t *bar = lv_bar_create(card);
            lv_obj_set_pos(bar, 9, h - 13);
            lv_obj_set_size(bar, max(12, w - 18), 7);
            lv_bar_set_range(bar, 0, 1000);
            lv_bar_set_value(bar, 0, LV_ANIM_OFF);
            lv_obj_set_style_radius(bar, 2, 0);
            lv_obj_set_style_radius(bar, 2, LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(bar, lv_color_hex(uiLine()), LV_PART_MAIN);
            lv_obj_set_style_bg_color(bar, b.normalColor, LV_PART_INDICATOR);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            b.bar = bar;
            regAnim(card);
        } else if (!strcmp(kind, "arc")) {
            b.kind        = WidgetKind::Arc;
            b.defaultRole = (uint8_t)UiRole::Accent;
            b.normalColor = colorFromHex(col, lv_color_hex(uiAccent()));
            const int d = min(w, h);
            lv_obj_t *arc = lv_arc_create(sd.root);
            lv_obj_set_pos(arc, x + (w - d) / 2, y + (h - d) / 2);
            lv_obj_set_size(arc, d, d);
            lv_arc_set_bg_angles(arc, 135, 45);
            lv_arc_set_range(arc, 0, 1000);
            lv_arc_set_value(arc, 0);
            lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
            lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_width(arc, max(6, d / 14), LV_PART_MAIN);
            lv_obj_set_style_arc_width(arc, max(6, d / 14), LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(arc, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
            lv_obj_set_style_arc_color(arc, b.normalColor, LV_PART_INDICATOR);
            b.arc        = arc;
            b.nameLabel  = makeCaptionStyled(arc, &_stCaption, b.label.c_str(),
                                             LV_ALIGN_CENTER, 0, -d / 4);
            b.valueLabel = makeLabel(arc, "--", fontForSize(vFont, true),
                                     lv_color_hex(uiText()), LV_ALIGN_CENTER, 0, 2);
            b.unitLabel  = lv_label_create(arc);
            lv_obj_add_style(b.unitLabel, &_stUnit, 0);
            lv_label_set_text(b.unitLabel, b.units.c_str());
            lv_obj_align(b.unitLabel, LV_ALIGN_CENTER, 0, d / 4);
            regAnim(arc);
        } else {
            // Default: flat motorsport value tile
            b.kind        = WidgetKind::Cell;
            b.defaultRole = (uint8_t)UiRole::Text;
            b.normalColor = colorFromHex(col, lv_color_hex(uiText()));
            lv_obj_t *card = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                            x, y, w, h, &b.accentBar);
            b.card = card;
            populateTile(card, b, w, h, vFont, &_stCaption, &_stUnit, false);
            regAnim(card);
        }
    }
}

static void animObjOpa(void *var, int32_t v) {
    lv_obj_set_style_opa(static_cast<lv_obj_t *>(var), (lv_opa_t)v, 0);
}

void UIBuilder::runCanvasAnims(RaceView &rv) {
    for (size_t i = 0; i < rv.anims.size(); i++) {
        const CanvasAnim &ca = rv.anims[i];
        if (!ca.obj) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, ca.obj);
        lv_anim_set_time(&a, 240);
        lv_anim_set_delay(&a, (uint32_t)(i * 25));
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        if (ca.kind == 1) {
            lv_anim_set_exec_cb(&a, animObjOpa);
            lv_anim_set_values(&a, LV_OPA_0, LV_OPA_COVER);
            lv_anim_start(&a);
        } else if (ca.kind == 2) {
            lv_anim_set_exec_cb(&a, animSetY);
            lv_anim_set_values(&a, ca.dstY + 18, ca.dstY);
            lv_anim_start(&a);
        } else if (ca.kind == 3) {
            lv_anim_set_exec_cb(&a, animSetX);
            lv_anim_set_values(&a, ca.dstX + (ca.dstX < LCD_WIDTH / 2 ? -24 : 24), ca.dstX);
            lv_anim_start(&a);
        }
    }
}

/* ═══════════ Existing Screen Types — Reworked Motorsport Graphics ════════ */

void UIBuilder::buildArcGauge(ScreenDef &sd, JsonObject cfg) {
    sd.bindings.reserve(1);
    sd.bindings.emplace_back();
    GaugeBinding &b = sd.bindings.back();
    parseCommon(b, cfg);
    b.kind        = WidgetKind::Arc;
    b.defaultRole = (uint8_t)UiRole::Accent;

    JsonObject ac    = cfg["arc"];
    int  startAngle  = ac["start_angle"] | 135;
    int  endAngle    = ac["end_angle"]   | 45;
    int  width       = ac["width"]       | 14;
    bool rounded     = ac["rounded"]     | false;
    const char *col  = ac["color"] | "";
    b.hasCustomColor = hasHexColor(col);
    b.normalColor    = colorFromHex(col, lv_color_hex(uiAccent()));
    lv_color_t trackCl = colorFromHex(ac["bg_color"] | "", lv_color_hex(uiLineSoft()));

    const int cx = LCD_WIDTH / 2, cy = LCD_HEIGHT / 2;
    if (cfg["dial_face"] | true) makeFace(sd.root, cx, cy, true);

    lv_obj_t *arc = lv_arc_create(sd.root);
    lv_obj_set_size(arc, ds::FACE_D - 12, ds::FACE_D - 12);
    lv_obj_align(arc, LV_ALIGN_CENTER, 0, 0);
    lv_arc_set_bg_angles(arc, startAngle, endAngle);
    lv_arc_set_rotation(arc, 0);
    lv_arc_set_range(arc, 0, 1000);
    lv_arc_set_value(arc, 0);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, trackCl, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, b.normalColor, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, rounded, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, rounded, LV_PART_INDICATOR);
    b.arc = arc;

    const int reqPx = cfg["value_font"] | 48;
    const lv_font_t *valFont = fontForSize(reqPx >= 48 ? 64 : reqPx, true);
    b.nameLabel  = makeCaptionStyled(sd.root, &_stCaption, b.label.c_str(),
                                     LV_ALIGN_CENTER, 0, -56);
    b.valueLabel = makeLabel(sd.root, "--", valFont, lv_color_hex(uiText()),
                             LV_ALIGN_CENTER, 0, -4);
    b.unitLabel  = lv_label_create(sd.root);
    lv_obj_add_style(b.unitLabel, &_stUnit, 0);
    lv_label_set_text(b.unitLabel, b.units.c_str());
    lv_obj_align(b.unitLabel, LV_ALIGN_CENTER, 0, 38);

    b.peakLabel  = makeLabel(sd.root, "", fontForSize(14, false),
                             lv_color_hex(uiAccent()), LV_ALIGN_CENTER, 0, 60);
    lv_obj_add_flag(b.peakLabel, LV_OBJ_FLAG_HIDDEN);
}

void UIBuilder::buildMeterGauge(ScreenDef &sd, JsonObject cfg) {
    sd.bindings.reserve(1);
    sd.bindings.emplace_back();
    GaugeBinding &b = sd.bindings.back();
    parseCommon(b, cfg);
    b.kind         = WidgetKind::Meter;
    b.tickLabelDiv = cfg["tick_label_div"] | 1.0f;

    JsonObject ac   = cfg["arc"];
    int startAngle  = ac["start_angle"] | 135;
    int endAngle    = ac["end_angle"]   | 45;
    int angleRange  = ((endAngle - startAngle) % 360 + 360) % 360;
    if (angleRange == 0) angleRange = 270;
    const char *col = ac["color"] | "";
    b.hasCustomColor = hasHexColor(col);
    b.defaultRole    = (uint8_t)UiRole::Crit;
    b.normalColor    = colorFromHex(col, lv_color_hex(UI_NEEDLE));

    const int cx = LCD_WIDTH / 2, cy = LCD_HEIGHT / 2;
    lv_obj_t *meter = makeDial(sd.root, cx, cy, cfg["dial_face"] | true);
    b.meter = meter;
    lv_meter_scale_t *scale = dialScale(meter, b.unit, b.minV, b.maxV,
                                        cfg["major_tick_every"] | 0.0f,
                                        startAngle, angleRange);
    if (b.warn.enabled && b.warn.above) {
        const float wf = b.xf.apply(b.warn.value);
        const float wt = b.crit.enabled ? b.xf.apply(b.crit.value) : b.maxV;
        dialZone(meter, scale, b.unit, wf, wt, b.warn.color);
    }
    if (b.crit.enabled && b.crit.above)
        dialZone(meter, scale, b.unit, b.xf.apply(b.crit.value), b.maxV, b.crit.color);

    b.needle = lv_meter_add_needle_line(meter, scale, 4, b.normalColor, -14);
    lv_meter_set_indicator_value(meter, b.needle, inUnits(b.minV, b.unit));
    if (b.tickLabelDiv > 1.0f || b.unit > 1.0f)
        lv_obj_add_event_cb(meter, meterTickLabelCb, LV_EVENT_DRAW_PART_BEGIN, &b);

    const int reqPx = cfg["value_font"] | 40;
    b.nameLabel  = makeCaptionStyled(sd.root, &_stCaption, b.label.c_str(),
                                     LV_ALIGN_CENTER, 0, 26);
    b.valueLabel = makeLabel(sd.root, "--", fontForSize(reqPx, true),
                             lv_color_hex(uiText()), LV_ALIGN_CENTER, 0, 54);
    b.unitLabel  = lv_label_create(sd.root);
    lv_obj_add_style(b.unitLabel, &_stUnit, 0);
    lv_label_set_text(b.unitLabel, b.units.c_str());
    lv_obj_align(b.unitLabel, LV_ALIGN_CENTER, 0, 84);

    b.peakLabel  = makeLabel(sd.root, "", fontForSize(14, false),
                             lv_color_hex(uiAccent()), LV_ALIGN_CENTER, 0, -44);
    lv_obj_add_flag(b.peakLabel, LV_OBJ_FLAG_HIDDEN);
    for (lv_obj_t *l : {b.nameLabel, b.valueLabel, b.unitLabel}) {
        lv_obj_set_width(l, 150);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    }
}

void UIBuilder::buildQuad(ScreenDef &sd, JsonObject cfg) {
    JsonArray cells = cfg["cells"].as<JsonArray>();
    size_t count = min((size_t)cells.size(), (size_t)GRID_MAX_CELLS);
    if (count == 0) return;
    sd.bindings.reserve(count);
    addHeaderStyled(sd.root, &_stHeader, screenTitle(cfg).c_str());

    const int cols = (count <= 2) ? (int)count
                   : (count <= 4) ? 2
                   : (count <= 6) ? 3
                                  : 4;
    const int rows  = (int)((count + cols - 1) / cols);
    const int areaW = LCD_WIDTH - 2 * ds::MARGIN;
    const int areaH = ds::BOTTOM - ds::TOP;
    const int cellW = (areaW - (cols - 1) * ds::GUTTER) / cols;
    const int cellH = (areaH - (rows - 1) * ds::GUTTER) / rows;
    const int valPx = (cols <= 2) ? (rows == 1 ? 64 : 44)
                    : (cols == 3) ? 44 : 32;

    size_t i = 0;
    for (JsonObject cellCfg : cells) {
        if (i >= count) break;
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, cellCfg);
        b.kind           = WidgetKind::Cell;
        b.defaultRole    = (uint8_t)UiRole::Text;
        const char *col  = cellCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

        const int c = (int)i % cols, r = (int)i / cols;
        lv_obj_t *card = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                        ds::MARGIN + c * (cellW + ds::GUTTER),
                                        ds::TOP + r * (cellH + ds::GUTTER),
                                        cellW, cellH, &b.accentBar);
        b.card = card;
        populateTile(card, b, cellW, cellH, valPx, &_stCaption, &_stUnit, false);
        i++;
    }
}

void UIBuilder::buildTextList(ScreenDef &sd, JsonObject cfg) {
    JsonArray rows = cfg["rows"].as<JsonArray>();
    const size_t count = min((size_t)rows.size(), (size_t)TEXTLIST_MAX_ROWS);
    sd.bindings.reserve(count);
    addHeaderStyled(sd.root, &_stHeader, screenTitle(cfg).c_str());
    if (count == 0) return;

    const bool twoCol = count > 5;
    const int  perCol = (int)((count + (twoCol ? 1 : 0)) / (twoCol ? 2 : 1));
    const int  areaW  = LCD_WIDTH - 2 * ds::MARGIN;
    const int  cardW  = twoCol ? (areaW - ds::GUTTER) / 2 : areaW;
    const int  cardH  = ds::BOTTOM - ds::TOP;
    const int  pitch  = (cardH - 8) / max(perCol, 1);

    lv_obj_t *card[2] = {nullptr, nullptr};
    card[0] = makeCardStyled(sd.root, &_stCard, &_stAccentBar, ds::MARGIN, ds::TOP, cardW, cardH);
    if (twoCol) card[1] = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                         ds::MARGIN + cardW + ds::GUTTER, ds::TOP, cardW, cardH);

    size_t i = 0;
    for (JsonObject rowCfg : rows) {
        if (i >= count) break;
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, rowCfg);
        b.kind           = WidgetKind::TextRow;
        b.defaultRole    = (uint8_t)UiRole::Text;
        const char *col  = rowCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

        const int colIdx = twoCol ? (int)i / perCol : 0;
        const int slot   = twoCol ? (int)i % perCol : (int)i;
        lv_obj_t *parent = card[colIdx];
        const int y = 4 + slot * pitch;
        if (slot > 0) makeRuleStyled(parent, &_stRule, 12, y, cardW - 24);

        b.nameLabel  = makeCaptionStyled(parent, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, 14, y + (pitch - 16) / 2);
        b.valueLabel = makeLabel(parent, "--", fontForSize(24, false),
                                 b.normalColor, LV_ALIGN_TOP_RIGHT,
                                 -14, y + (pitch - 24) / 2);
        lv_obj_set_width(b.valueLabel, cardW / 2 + 12);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_RIGHT, 0);
        i++;
    }
}

void UIBuilder::buildBars(ScreenDef &sd, JsonObject cfg) {
    JsonArray rows = cfg["rows"].as<JsonArray>();
    size_t count = min((size_t)rows.size(), (size_t)BARS_MAX_ROWS);
    if (count == 0) return;
    sd.bindings.reserve(count);
    addHeaderStyled(sd.root, &_stHeader, screenTitle(cfg).c_str());

    const int cardW = LCD_WIDTH - 2 * ds::MARGIN;
    const int cardH = ds::BOTTOM - ds::TOP;
    lv_obj_t *card = makeCardStyled(sd.root, &_stCard, nullptr,
                                    ds::MARGIN, ds::TOP, cardW, cardH);
    const int pitch = (cardH - 8) / (int)count;
    const int barW  = cardW - 28;

    size_t i = 0;
    for (JsonObject rowCfg : rows) {
        if (i >= count) break;
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, rowCfg);
        b.kind           = WidgetKind::Bar;
        b.inlineUnits    = true;
        b.defaultRole    = (uint8_t)UiRole::Accent;
        const char *col  = rowCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiAccent()));

        const int y = 5 + (int)i * pitch;
        b.nameLabel  = makeCaptionStyled(card, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, 14, y + 1);
        b.valueLabel = makeLabel(card, "--", fontForSize(20, false),
                                 lv_color_hex(uiText()), LV_ALIGN_TOP_RIGHT, -14, y - 2);
        lv_obj_set_width(b.valueLabel, 136);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_RIGHT, 0);

        lv_obj_t *bar = lv_bar_create(card);
        lv_obj_set_pos(bar, 14, y + pitch - 13);
        lv_obj_set_size(bar, barW, 8);
        lv_bar_set_range(bar, 0, 1000);
        lv_bar_set_value(bar, 0, LV_ANIM_OFF);
        lv_obj_set_style_radius(bar, Themes.active().flat ? 1 : 3, 0);
        lv_obj_set_style_radius(bar, Themes.active().flat ? 1 : 3, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, lv_color_hex(uiLine()), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, b.normalColor, LV_PART_INDICATOR);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        b.bar = bar;
        i++;
    }
}

void UIBuilder::buildCluster(ScreenDef &sd, JsonObject cfg) {
    sd.bindings.reserve(2 + 4);
    const int cx = 6 + ds::FACE_D / 2, cy = LCD_HEIGHT / 2 + 2;
    const int px = ds::FACE_D + 16, pw = LCD_WIDTH - px - ds::MARGIN;

    JsonObject dialCfg = cfg["dial"];
    if (!dialCfg.isNull()) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, dialCfg);
        b.kind           = WidgetKind::Meter;
        b.tickLabelDiv   = dialCfg["tick_label_div"] | 1.0f;
        const char *col  = dialCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.defaultRole    = (uint8_t)UiRole::Crit;
        b.normalColor    = colorFromHex(col, lv_color_hex(UI_NEEDLE));

        lv_obj_t *meter = makeDial(sd.root, cx, cy, dialCfg["dial_face"] | true);
        b.meter = meter;
        lv_meter_scale_t *scale = dialScale(meter, b.unit, b.minV, b.maxV,
                                            dialCfg["major_tick_every"] | 0.0f, 135, 270);
        if (b.warn.enabled && b.warn.above)
            dialZone(meter, scale, b.unit, b.xf.apply(b.warn.value),
                     b.crit.enabled ? b.xf.apply(b.crit.value) : b.maxV, b.warn.color);
        if (b.crit.enabled && b.crit.above)
            dialZone(meter, scale, b.unit, b.xf.apply(b.crit.value), b.maxV, b.crit.color);
        b.needle = lv_meter_add_needle_line(meter, scale, 4, b.normalColor, -14);
        lv_meter_set_indicator_value(meter, b.needle, inUnits(b.minV, b.unit));
        if (b.tickLabelDiv > 1.0f || b.unit > 1.0f)
            lv_obj_add_event_cb(meter, meterTickLabelCb, LV_EVENT_DRAW_PART_BEGIN, &b);

        b.nameLabel  = makeCaptionStyled(sd.root, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, cx - 60, cy + 26);
        b.valueLabel = makeLabel(sd.root, "--", fontForSize(32, true),
                                 lv_color_hex(uiText()), LV_ALIGN_TOP_LEFT, cx - 60, cy + 44);
        b.unitLabel  = lv_label_create(sd.root);
        lv_obj_add_style(b.unitLabel, &_stUnit, 0);
        lv_label_set_text(b.unitLabel, b.units.c_str());
        lv_obj_align(b.unitLabel, LV_ALIGN_TOP_LEFT, cx - 60, cy + 80);
        for (lv_obj_t *l : {b.nameLabel, b.valueLabel, b.unitLabel}) {
            lv_obj_set_width(l, 120);
            lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        }
    }

    JsonObject mainCfg = cfg["main"];
    const int heroH = 98;
    if (!mainCfg.isNull()) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, mainCfg);
        b.kind           = WidgetKind::Cell;
        b.defaultRole    = (uint8_t)UiRole::Text;
        const char *col  = mainCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

        lv_obj_t *hcard = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                         px, ds::TOP, pw, heroH, &b.accentBar);
        b.card       = hcard;
        b.nameLabel  = makeCaptionStyled(hcard, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, 10, 6);
        b.valueLabel = makeLabel(hcard, "--", fontForSize(64, true), b.normalColor,
                                 LV_ALIGN_CENTER, 0, 4);
        b.unitLabel  = lv_label_create(hcard);
        lv_obj_add_style(b.unitLabel, &_stUnit, 0);
        lv_label_set_text(b.unitLabel, b.units.c_str());
        lv_obj_align(b.unitLabel, LV_ALIGN_BOTTOM_RIGHT, -10, -6);
        lv_obj_set_width(b.valueLabel, pw - 20);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);
    }

    JsonArray side = cfg["side"].as<JsonArray>();
    const size_t n = min((size_t)side.size(), (size_t)4);
    const int gridY = ds::TOP + heroH + ds::GUTTER;
    const int gridH = ds::BOTTOM - gridY;
    const int tileW = (pw - ds::GUTTER) / 2;
    const int tileH = (gridH - ds::GUTTER) / 2;
    size_t i = 0;
    for (JsonObject s : side) {
        if (i >= n) break;
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        parseCommon(b, s);
        b.kind           = WidgetKind::Cell;
        b.defaultRole    = (uint8_t)UiRole::Text;
        const char *col  = s["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

        const int c = (int)i % 2, r = (int)i / 2;
        lv_obj_t *tcard = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                         px + c * (tileW + ds::GUTTER),
                                         gridY + r * (tileH + ds::GUTTER),
                                         tileW, tileH, &b.accentBar);
        b.card = tcard;
        populateTile(tcard, b, tileW, tileH, 28, &_stCaption, &_stUnit, false);
        i++;
    }
}

void UIBuilder::buildChart(ScreenDef &sd, JsonObject cfg) {
    JsonArray series = cfg["series"].as<JsonArray>();
    const bool multi = !series.isNull() && series.size() > 0;
    const size_t count = multi ? min((size_t)series.size(), CHART_MAX_SERIES) : 1;
    sd.bindings.reserve(count);
    addHeaderStyled(sd.root, &_stHeader, screenTitle(cfg, "TREND").c_str());

    const int rawPts = cfg["points"] | 120;
    const uint16_t points   = constrain(rawPts, 10, 240);
    const uint32_t periodMs = cfg["sample_ms"] | 1000;
    const int cardW = LCD_WIDTH - 2 * ds::MARGIN;
    const int cardH = ds::BOTTOM - ds::TOP;
    lv_obj_t *card = makeCardStyled(sd.root, &_stCard, nullptr,
                                    ds::MARGIN, ds::TOP, cardW, cardH);

    char span[32];
    snprintf(span, sizeof(span), "%lu s", (unsigned long)(points * periodMs / 1000));
    makeLabel(card, span, fontForSize(14, false), lv_color_hex(uiDim()),
              LV_ALIGN_TOP_RIGHT, -12, 6);

    lv_obj_t *chart = lv_chart_create(card);
    lv_obj_set_pos(chart, 10, 24);
    lv_obj_set_size(chart, cardW - 22, cardH - 24 - 50);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(chart, points);

    const float rawChartMin = cfg["min"] | 0.0f;
    const float rawChartMax = fmaxf(cfg["max"] | 100.0f, rawChartMin + 1.0f);
    // Single-metric charts honour unit conversion on Y range; multi-series keeps
    // shared raw range unless single.
    UnitXform chartXf;
    if (!multi) {
        chartXf = Units.resolve(parseMetricId(cfg["metric_id"]),
                                String(cfg["units"] | ""),
                                (uint8_t)constrain((int)(cfg["decimals"] | 0), 0, 6));
    }
    const float chartMin  = multi ? rawChartMin : chartXf.apply(rawChartMin);
    const float chartMax  = multi ? rawChartMax : chartXf.apply(rawChartMax);
    const float chartUnit = intUnitFor(chartMin, chartMax, 30000.0f);
    lv_chart_set_range(chart, LV_CHART_AXIS_PRIMARY_Y,
                       chartPoint(chartMin, chartUnit), chartPoint(chartMax, chartUnit));
    lv_chart_set_update_mode(chart, LV_CHART_UPDATE_MODE_SHIFT);
    lv_chart_set_div_line_count(chart, 4, 0);
    lv_obj_set_style_bg_opa(chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(chart, 0, 0);
    lv_obj_set_style_line_color(chart, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 1, LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_pad_all(chart, 2, 0);
    lv_obj_set_style_size(chart, 0, LV_PART_INDICATOR);
    lv_obj_clear_flag(chart, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    const int legendY = cardH - 44;
    const int slotW   = (cardW - 24) / (int)count;
    makeRuleStyled(card, &_stRule, 12, legendY - 5, cardW - 24);

    for (size_t i = 0; i < count; i++) {
        JsonObject sc = multi ? series[i].as<JsonObject>() : cfg;
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        b.lockUnits     = multi;
        parseCommon(b, sc);
        b.unit          = chartUnit;
        b.kind          = WidgetKind::Chart;
        b.chartPeriod   = sc["sample_ms"] | periodMs;
        const char *col = sc["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor   = colorFromHex(col, lv_color_hex(kSeriesColors[i % 4]));
        b.chart  = chart;
        b.series = lv_chart_add_series(chart, b.normalColor, LV_CHART_AXIS_PRIMARY_Y);
        lv_chart_set_all_value(chart, b.series, LV_CHART_POINT_NONE);

        const int x0 = 14 + (int)i * slotW;
        lv_obj_t *dot = lv_obj_create(card);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_pos(dot, x0, legendY + 4);
        lv_obj_set_style_radius(dot, 2, 0);
        lv_obj_set_style_bg_color(dot, b.normalColor, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

        b.nameLabel  = makeCaptionStyled(card, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, x0 + 13, legendY + 1);
        b.valueLabel = makeLabel(card, "--", fontForSize(18, false),
                                 lv_color_hex(uiText()), LV_ALIGN_TOP_LEFT,
                                 x0 + 13, legendY + 17);
        b.inlineUnits = true;
        lv_obj_set_width(b.nameLabel,  slotW - 18);
        lv_obj_set_width(b.valueLabel, slotW - 18);
        lv_label_set_long_mode(b.nameLabel,  LV_LABEL_LONG_DOT);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_DOT);
    }
}

/* ---- dash: modernized motorsport hybrid instrument cluster --------------- */

void UIBuilder::dashPart(GaugeBinding &b, JsonVariant v, uint16_t id,
                         const char *label, const char *units, float minV,
                         float maxV, uint8_t dec) {
    JsonObject o  = v.as<JsonObject>();
    b.metricId    = o["metric_id"].isNull() ? id : parseMetricId(o["metric_id"]);
    b.label       = String(o["label"] | label);
    b.cfgUnits    = String(o["units"] | units);
    b.cfgDecimals = (uint8_t)constrain((int)(o["decimals"] | dec), 0, 6);
    b.rawMinV     = o["min"] | minV;
    b.rawMaxV     = o["max"] | maxV;
    if (b.rawMaxV <= b.rawMinV) b.rawMaxV = b.rawMinV + 1.0f;
    applyUnitsToBinding(b);
    JsonObject th = o["thresholds"];
    if (!th.isNull()) {
        parseThreshold(b.warn, th["warning"], false);
        parseThreshold(b.crit, th["critical"], true);
    }
}

void UIBuilder::buildDash(ScreenDef &sd, JsonObject cfg) {
    _dash.emplace_back();
    DashView &dv     = _dash.back();
    dv.screen        = _screens.size() - 1;
    sd.dash          = (int)_dash.size() - 1;
    sd.showTelltales = false;
    sd.bindings.reserve(9);

    const int cx = 6 + ds::FACE_D / 2, cy = LCD_HEIGHT / 2 + 2;
    const int px = ds::FACE_D + 16, pw = LCD_WIDTH - px - ds::MARGIN;

    JsonVariant sl = cfg["shift_light"];
    const float shiftRpm = sl["rpm"] | 6500.0f;

    /* Lamps: header band over the right deck */
    if (!partOff(cfg["lamps"])) {
        dv.ghosts = cfg["ghost_lamps"] | true;
        bool hasTurn[2] = {false, false};
        for (size_t i = 0; i < _lamps.size(); i++) {
            const Lamp &l = _lamps[i];
            if (l.enabled && (l.icon == ICON_TURN_L || l.icon == ICON_TURN_R))
                hasTurn[l.icon == ICON_TURN_R] = true;
        }
        if (hasTurn[0]) dv.turn[0] = makeLamp(sd.root, ICON_TURN_L, px + 2, 6);
        if (hasTurn[1]) dv.turn[1] = makeLamp(sd.root, ICON_TURN_R, px + pw - 26, 6);
        dv.slots = DASH_LAMP_SLOTS;
        for (size_t k = 0; k < dv.slots; k++) {
            dv.slot[k]     = makeLamp(sd.root, ICON_WARN, px, 6);
            dv.slotIcon[k] = ICON_WARN;
            dv.slotRgb[k]  = LAMP_HIDDEN;
            lv_obj_add_flag(dv.slot[k], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* Left: precision motorsport tachometer */
    JsonVariant tachCfg = cfg["tach"];
    uint16_t rpmMetric = METRIC_ID_RPM;
    if (!partOff(tachCfg)) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        dashPart(b, tachCfg, METRIC_ID_RPM, "RPM", "", 0, 8000, 0);
        b.kind           = WidgetKind::Meter;
        const char *col  = tachCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.defaultRole    = (uint8_t)UiRole::Crit;
        b.normalColor    = colorFromHex(col, lv_color_hex(UI_NEEDLE));
        b.tickLabelDiv   = tachCfg["tick_label_div"] | (b.maxV >= 1000 ? 1000.0f : 1.0f);
        rpmMetric        = b.metricId;

        lv_obj_t *meter = makeDial(sd.root, cx, cy, tachCfg["dial_face"] | false);
        b.meter = meter;
        lv_meter_scale_t *scale = dialScale(meter, b.unit, b.minV, b.maxV,
                                            tachCfg["major_tick_every"] | 0.0f, 135, 270);
        if (b.warn.enabled || b.crit.enabled) {
            if (b.warn.enabled && b.warn.above)
                dialZone(meter, scale, b.unit, b.xf.apply(b.warn.value),
                         b.crit.enabled ? b.xf.apply(b.crit.value) : b.maxV, b.warn.color);
            if (b.crit.enabled && b.crit.above)
                dialZone(meter, scale, b.unit, b.xf.apply(b.crit.value), b.maxV, b.crit.color);
        } else {
            const float redline = tachCfg["redline"] | shiftRpm;
            if (redline > b.minV && redline < b.maxV) {
                const float step = (b.maxV - b.minV) / 8.0f;
                dialZone(meter, scale, b.unit, fmaxf(b.minV, redline - step), redline,
                         lv_color_hex(uiWarn()));
                dialZone(meter, scale, b.unit, redline, b.maxV, lv_color_hex(uiCrit()));
            }
        }
        b.needle = lv_meter_add_needle_line(meter, scale, 4, b.normalColor, -14);
        lv_meter_set_indicator_value(meter, b.needle, inUnits(b.minV, b.unit));
        if (b.tickLabelDiv > 1.0f || b.unit > 1.0f)
            lv_obj_add_event_cb(meter, meterTickLabelCb, LV_EVENT_DRAW_PART_BEGIN, &b);

        b.valueLabel = makeLabel(sd.root, "--", fontForSize(20, true),
                                 lv_color_hex(uiTextDim()), LV_ALIGN_TOP_LEFT,
                                 cx - 50, cy + 74);
        b.nameLabel  = makeCaptionStyled(sd.root, &_stCaption, b.label.c_str(),
                                         LV_ALIGN_TOP_LEFT, cx - 50, cy + 96);
        for (lv_obj_t *l : {b.valueLabel, b.nameLabel}) {
            lv_obj_set_width(l, 100);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        }
    }

    /* Segmented 5-brick shift-light bar inside upper tach arch */
    if (!partOff(sl)) {
        dv.shift      = true;
        dv.rpmMetric  = rpmMetric;
        dv.shiftRpm   = shiftRpm;
        dv.shiftStart = sl["start"] | (shiftRpm - 1500.0f);
        if (dv.shiftStart >= dv.shiftRpm) dv.shiftStart = dv.shiftRpm - 1;
        for (int k = 0; k < 5; k++) {
            lv_obj_t *led = lv_obj_create(sd.root);
            lv_obj_remove_style_all(led);
            lv_obj_set_size(led, 15, 8);
            lv_obj_set_pos(led, cx - 45 + k * 19, cy - 58);
            lv_obj_set_style_radius(led, 2, 0);
            lv_obj_set_style_bg_opa(led, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(led, lv_color_hex(UI_LAMP_OFF), 0);
            lv_obj_clear_flag(led, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            dv.led[k]    = led;
            dv.ledRgb[k] = UI_LAMP_OFF;
        }
    }

    /* Gear: crisp Rajdhani hero letter under the hub */
    JsonVariant gCfg = cfg["gear"];
    if (!partOff(gCfg)) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        dashPart(b, gCfg, METRIC_ID_GEAR, "GEAR", "", -1, 6, 0);
        b.kind           = WidgetKind::Cell;
        b.fmt            = ValueFmt::Gear;
        b.defaultRole    = (uint8_t)UiRole::Accent;
        const char *col  = gCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiAccent()));
        b.valueLabel     = makeLabel(sd.root, "--", fontForSize(44, true), b.normalColor,
                                     LV_ALIGN_TOP_LEFT, cx - 40, cy + 18);
        lv_obj_set_width(b.valueLabel, 80);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);
        dv.gearBox = b.valueLabel;
        dv.gearRgb = 0;
        // The manual gate's shift arrows, up over down beside the gear, as
        // the car's cluster shows them.
        dv.arrows = makeLabel(sd.root, "", fontForSize(16, false), lv_color_hex(uiText()),
                              LV_ALIGN_TOP_LEFT, cx + 18, cy + 26);
        lv_obj_set_style_text_line_space(dv.arrows, -2, 0);
    }

    /* Right telemetry deck: Hero Speed card + Fuel/Temp strip + 4 Flat Mini-Tiles */
    JsonVariant spCfg = cfg["speed"];
    if (!partOff(spCfg)) {
        sd.bindings.emplace_back();
        GaugeBinding &b = sd.bindings.back();
        dashPart(b, spCfg, METRIC_ID_SPEED, "", "km/h", 0, 260, 0);
        b.kind           = WidgetKind::Cell;
        b.defaultRole    = (uint8_t)UiRole::Text;
        const char *col  = spCfg["color"] | "";
        b.hasCustomColor = hasHexColor(col);
        b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

        lv_obj_t *spCard = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                          px, ds::TOP, pw, 72, &b.accentBar);
        b.card = spCard;
        if (b.label.length())
            b.nameLabel = makeCaptionStyled(spCard, &_stCaption, b.label.c_str(),
                                            LV_ALIGN_TOP_LEFT, 9, 5);
        b.valueLabel = makeLabel(spCard, "--", fontForSize(64, true), b.normalColor,
                                 LV_ALIGN_CENTER, -10, 1);
        b.unitLabel  = lv_label_create(spCard);
        lv_obj_add_style(b.unitLabel, &_stUnit, 0);
        lv_label_set_text(b.unitLabel, b.units.c_str());
        lv_obj_align(b.unitLabel, LV_ALIGN_BOTTOM_RIGHT, -9, -6);
        lv_obj_set_width(b.valueLabel, pw - 50);
        lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_CENTER, 0);
    }

    /* Fuel and coolant bars */
    const bool hasFuel = !partOff(cfg["fuel"]);
    const bool hasTemp = !partOff(cfg["temp"]);
    if (hasFuel || hasTemp) {
        lv_obj_t *barCard = makeCardStyled(sd.root, &_stCard, nullptr,
                                           px, ds::TOP + 77, pw, 54);
        struct BarSpec {
            const char *key; uint16_t id; const char *units;
            float mn, mx; int y; uint8_t icon;
        };
        static const BarSpec kBars[2] = {
            {"fuel", METRIC_ID_FUEL_LEVEL,   "%",             0, 100,  3, ICON_FUEL},
            {"temp", METRIC_ID_COOLANT_TEMP, "\xC2\xB0" "C", 40, 130, 27, ICON_COOLANT},
        };
        for (const BarSpec &bs : kBars) {
            JsonVariant v = cfg[bs.key];
            if (partOff(v)) continue;
            sd.bindings.emplace_back();
            GaugeBinding &b = sd.bindings.back();
            dashPart(b, v, bs.id, "", bs.units, bs.mn, bs.mx, 0);
            b.kind           = WidgetKind::Bar;
            b.inlineUnits    = true;
            b.defaultRole    = (uint8_t)UiRole::Accent;
            const char *col  = v["color"] | "";
            b.hasCustomColor = hasHexColor(col);
            b.normalColor    = colorFromHex(col, lv_color_hex(uiAccent()));

            lv_obj_t *ic = makeLamp(barCard, bs.icon, 7, bs.y);
            lv_obj_set_style_img_recolor(ic, lv_color_hex(uiMuted()), 0);
            (bs.icon == ICON_FUEL ? dv.fuelIcon : dv.tempIcon) = ic;
            (bs.icon == ICON_FUEL ? dv.fuelRgb  : dv.tempRgb)  = uiMuted();

            lv_obj_t *bar = lv_bar_create(barCard);
            lv_obj_set_pos(bar, 36, bs.y + 8);
            lv_obj_set_size(bar, pw - 36 - 64, 7);
            lv_bar_set_range(bar, 0, 1000);
            lv_bar_set_value(bar, 0, LV_ANIM_OFF);
            lv_obj_set_style_radius(bar, 2, 0);
            lv_obj_set_style_radius(bar, 2, LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(bar, lv_color_hex(uiLine()), LV_PART_MAIN);
            lv_obj_set_style_bg_color(bar, b.normalColor, LV_PART_INDICATOR);
            lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            b.bar = bar;

            b.valueLabel = makeLabel(barCard, "--", fontForSize(16, false),
                                     lv_color_hex(uiText()), LV_ALIGN_TOP_RIGHT, -8, bs.y + 3);
            lv_obj_set_width(b.valueLabel, 58);
            lv_label_set_long_mode(b.valueLabel, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(b.valueLabel, LV_TEXT_ALIGN_RIGHT, 0);
        }
    }

    /* Four flat motorsport mini-tiles (2x2) */
    static const struct { uint16_t id; const char *label, *units; uint8_t dec; }
    kInfo[4] = {
        {METRIC_ID_BATT_VOLTAGE, "BATT",  "V",               1},
        {METRIC_ID_OIL_TEMP,     "OIL",   "\xC2\xB0" "C",    0},
        {METRIC_ID_IAT,          "IAT",   "\xC2\xB0" "C",    0},
        {METRIC_ID_BOOST,        "BOOST", "bar",             2},
    };
    JsonVariant infoCfg = cfg["info"];
    if (!partOff(infoCfg)) {
        JsonArray arr = infoCfg.as<JsonArray>();
        const size_t n = arr.isNull() ? 4 : min((size_t)arr.size(), (size_t)4);
        const int colW = (pw - 5) / 2;
        const int rowH = 39;
        const int baseY = ds::TOP + 136;
        for (size_t i = 0; i < n; i++) {
            sd.bindings.emplace_back();
            GaugeBinding &b = sd.bindings.back();
            if (arr.isNull())
                dashPart(b, JsonVariant(), kInfo[i].id, kInfo[i].label,
                         kInfo[i].units, 0, 100, kInfo[i].dec);
            else
                dashPart(b, arr[i], 0, "", "", 0, 100, 0);
            b.kind           = WidgetKind::Cell;
            b.defaultRole    = (uint8_t)UiRole::Text;
            const char *col  = arr.isNull() ? "" : (arr[i]["color"] | "");
            b.hasCustomColor = hasHexColor(col);
            b.normalColor    = colorFromHex(col, lv_color_hex(uiText()));

            const int tx = px + (int)(i % 2) * (colW + 5);
            const int ty = baseY + (int)(i / 2) * (rowH + 5);
            lv_obj_t *tcard = makeCardStyled(sd.root, &_stCard, &_stAccentBar,
                                             tx, ty, colW, rowH, &b.accentBar);
            b.card = tcard;
            populateTile(tcard, b, colW, rowH, 24, &_stCaption, &_stUnit, false);
        }
    }
}

/* ---- watchdog list ------------------------------------------------------- */

void UIBuilder::parseWatchdog() {
    JsonObject wd = Config.layout()["watchdog"];
    _watchEnabled = wd.isNull() ? true : (wd["enabled"] | true);
    _watchPopups  = wd.isNull() ? true : (wd["show_popup"] | true);
    _alertAsBar   = strcmp(wd["alert_style"] | "bar", "card") != 0;

    JsonArray items = wd["items"].as<JsonArray>();
    if (items.isNull()) return;

    for (JsonObject it : items) {
        WatchItem w;
        w.metricId    = parseMetricId(it["metric_id"]);
        w.label       = String(it["label"] | "");
        w.cfgUnits    = String(it["units"] | "");
        w.cfgDecimals = (uint8_t)constrain((int)(it["decimals"] | 0), 0, 6);
        w.xf          = Units.resolve(w.metricId, w.cfgUnits, w.cfgDecimals);
        w.units       = w.xf.units;
        w.decimals    = w.xf.decimals;
        w.popup       = it["popup"] | true;
        parseThreshold(w.warn, it["warning"],  false);
        parseThreshold(w.crit, it["critical"], true);

        if (!w.metricId) continue;
        if (!w.warn.enabled && !w.crit.enabled) {
            log_w("watchdog item 0x%04X has no thresholds — ignored", w.metricId);
            continue;
        }
        if (!w.label.length()) w.label = String("0x") + String(w.metricId, HEX);
        _watch.push_back(w);
    }
    log_i("Watchdog: %u item(s), %s", (unsigned)_watch.size(),
          _watchEnabled ? "armed" : "disabled");
}

/* ---- diagnostics screen -------------------------------------------------- */

void UIBuilder::buildDiag(ScreenDef &sd) {
    sd.isDiag = true;
    addHeaderStyled(sd.root, &_stHeader, "DIAGNOSTICS");

    // Theme quick-cycle pill in the top-right header!
    _diagThemeBtn = makeCardStyled(sd.root, &_stCard, nullptr, LCD_WIDTH - 166, 5, 156, 26);
    _diagThemeLbl = makeLabel(_diagThemeBtn, Themes.active().name.c_str(),
                              fontForSize(14, false), lv_color_hex(uiAccent()),
                              LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_width(_diagThemeLbl, 146);
    lv_label_set_long_mode(_diagThemeLbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(_diagThemeLbl, LV_TEXT_ALIGN_CENTER, 0);

    static const char *names[DIAG_ROWS] = {"Link", "Rate", "Drops", "Seq",
                                           "SRAM", "PSRAM", "LVGL", "GPIO"};

    const int perColumn = DIAG_ROWS / 2;
    const int cardW = (LCD_WIDTH - 2 * ds::MARGIN - ds::GUTTER) / 2;
    const int pitch = 30;
    const int cardH = perColumn * pitch + 8;
    lv_obj_t *card[2] = {
        makeCardStyled(sd.root, &_stCard, nullptr, ds::MARGIN, ds::TOP, cardW, cardH),
        makeCardStyled(sd.root, &_stCard, nullptr, ds::MARGIN + cardW + ds::GUTTER, ds::TOP, cardW, cardH)};

    for (int i = 0; i < DIAG_ROWS; i++) {
        const int col = i / perColumn, slot = i % perColumn;
        const int y   = 4 + slot * pitch;
        if (slot > 0) makeRuleStyled(card[col], &_stRule, 12, y, cardW - 24);
        makeCaptionStyled(card[col], &_stCaption, names[i], LV_ALIGN_TOP_LEFT, 12, y + 7);
        _diagVals[i] = makeLabel(card[col], "--", fontForSize(18, false),
                                 lv_color_hex(uiText()), LV_ALIGN_TOP_RIGHT, -12, y + 4);
        lv_obj_set_width(_diagVals[i], cardW - 76);
        lv_label_set_long_mode(_diagVals[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(_diagVals[i], LV_TEXT_ALIGN_RIGHT, 0);
    }

    const int touchY = ds::TOP + cardH + ds::GUTTER;
    lv_obj_t *tc = makeCardStyled(sd.root, &_stCard, nullptr, ds::MARGIN, touchY,
                                  LCD_WIDTH - 2 * ds::MARGIN, 30);
    makeCaptionStyled(tc, &_stCaption, "TOUCH", LV_ALIGN_LEFT_MID, 12, 0);
    _diagTouch = makeLabel(tc, "--", fontForSize(16, false), lv_color_hex(uiText()),
                           LV_ALIGN_LEFT_MID, 76, 0);

    struct Sw { uint32_t rgb; const char *tag; };
    static const Sw swatches[] = {
        {0xFF0000, "R"}, {0x00FF00, "G"}, {0x0000FF, "B"}, {0x00FFFF, "C"},
        {0xFF00FF, "M"}, {0xFFFF00, "Y"}, {0xFFFFFF, "W"},
    };
    const int n = sizeof(swatches) / sizeof(swatches[0]);
    const int gap = 8;
    const int sw  = (LCD_WIDTH - 2 * ds::MARGIN - (n - 1) * gap) / n;
    const int swY = touchY + 30 + ds::GUTTER;
    for (int i = 0; i < n; i++) {
        lv_obj_t *box = lv_obj_create(sd.root);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, sw, 22);
        lv_obj_set_pos(box, ds::MARGIN + i * (sw + gap), swY);
        lv_obj_set_style_bg_color(box, lv_color_hex(swatches[i].rgb), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(box, 3, 0);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *tag = lv_label_create(box);
        lv_label_set_text(tag, swatches[i].tag);
        lv_obj_set_style_text_color(tag, lv_color_black(), 0);
        lv_obj_set_style_text_font(tag, fontForSize(14, false), 0);
        lv_obj_center(tag);
    }
}

/* ═══════════════════════ driving: G-meter and timers ═════════════════════ */

void UIBuilder::buildGMeter(ScreenDef &sd, JsonObject cfg) {
    _gmeters.emplace_back();
    sd.gmeter = (int)_gmeters.size() - 1;
    const String title = screenTitle(cfg, "G-METER");
    gmeterBuild(_gmeters.back(), sd.root, LCD_WIDTH, LCD_HEIGHT,
                cfg["max_g"] | 1.0f, title.c_str());
}

void UIBuilder::buildPerf(ScreenDef &sd, JsonObject cfg) {
    _perfViews.emplace_back();
    sd.perf = (int)_perfViews.size() - 1;
    PerfView &pv = _perfViews.back();
    pv.mph = (Units.speedUnit() == SpeedUnit::Mph);
    const String title = screenTitle(cfg, "PERFORMANCE");
    perfBuild(pv, sd.root, LCD_WIDTH, LCD_HEIGHT, title.c_str());
}

void UIBuilder::buildPark(ScreenDef &sd, JsonObject cfg) {
    _parks.emplace_back();
    sd.park = (int)_parks.size() - 1;
    ParkView &v = _parks.back();
    v.metric = cfg["metric_id"].isNull() ? (uint16_t)METRIC_ID_STEERING_ANGLE
                                         : parseMetricId(cfg["metric_id"]);
    CarGeom g;
    g.ratio     = cfg["steer_ratio"] | 15.0f;
    g.wheelbase = (cfg["wheelbase_mm"] | 2750.0f) / 1000.0f;
    const String title = screenTitle(cfg, "PARKING");
    parkBuild(v, sd.root, LCD_WIDTH, LCD_HEIGHT, cfg["steer_max"] | 540.0f,
              cfg["straight_deg"] | 10.0f, !strcmp(cfg["view"] | "wheel", "path"),
              g, title.c_str());
}

void UIBuilder::buildCar(ScreenDef &sd, JsonObject cfg) {
    _cars.emplace_back();
    sd.car = (int)_cars.size() - 1;
    CarGeom g;
    g.ratio     = cfg["steer_ratio"] | 15.0f;
    g.wheelbase = (cfg["wheelbase_mm"] | 2750.0f) / 1000.0f;
    g.path      = cfg["path"] | true;
    const String title = screenTitle(cfg, "VEHICLE");
    carScreenBuild(_cars.back(), sd.root, LCD_WIDTH, LCD_HEIGHT, g, title.c_str());
}

void UIBuilder::buildHorizon(ScreenDef &sd, JsonObject cfg) {
    _horizons.emplace_back();
    sd.horizon = (int)_horizons.size() - 1;
    const String title = screenTitle(cfg, "ATTITUDE");
    horizonBuild(_horizons.back(), sd.root, LCD_WIDTH, LCD_HEIGHT, cfg["range"] | 20.0f, title.c_str());
}

void UIBuilder::buildCvt(ScreenDef &sd, JsonObject cfg) {
    _cvts.emplace_back();
    sd.cvt = (int)_cvts.size() - 1;
    const String title = screenTitle(cfg, "CVT");
    cvtBuild(_cvts.back(), sd.root, LCD_WIDTH, LCD_HEIGHT, title.c_str());
}

/* ═══════════════════════════ the car's health ════════════════════════════ */

void UIBuilder::addHealth(ScreenDef &sd, HealthPage page, const char *title, MapLayer layer) {
    _healths.emplace_back();
    sd.health = (int)_healths.size() - 1;
    healthBuild(_healths.back(), page, sd.root, LCD_WIDTH, LCD_HEIGHT, title, layer);
}

void UIBuilder::buildEngineMap(ScreenDef &sd, JsonObject cfg) {
    Book.want(CarBook::MAP);
    Book.loadBands(cfg["load_metric"].isNull() ? (uint16_t)METRIC_ID_TORQUE_NM : parseMetricId(cfg["load_metric"]),
                   cfg["load_step"] | 30.0f);
    const char *layer = cfg["layer"] | "fuel";
    const String title = screenTitle(cfg, "ENGINE MAP");
    addHealth(sd, HealthPage::Map, title.c_str(), !strcmp(layer, "knock") ? MapLayer::Knock
                                       : !strcmp(layer, "misfires") ? MapLayer::Misfires : MapLayer::Fuel);
}

void UIBuilder::buildBattery(ScreenDef &sd, JsonObject cfg) {
    Book.want(CarBook::BATTERY);
    const String title = screenTitle(cfg, "BATTERY");
    addHealth(sd, HealthPage::Battery, title.c_str());
}

void UIBuilder::buildFuelTest(ScreenDef &sd, JsonObject cfg) {
    Book.want(CarBook::TANK);
    Book.fillPercent(cfg["fill_pct"] | 12.0f);
    const String title = screenTitle(cfg, "FUEL TEST");
    addHealth(sd, HealthPage::Fuel, title.c_str());
}

void UIBuilder::buildInspection(ScreenDef &sd, JsonObject cfg) {
    const String title = screenTitle(cfg, "INSPECTION CHECK");
    addHealth(sd, HealthPage::Tests, title.c_str());
}

void UIBuilder::buildComputers(ScreenDef &sd, JsonObject cfg) {
    // The first such page names them; a second shows the same.
    if (!(Book.wanted() & CarBook::COMPUTERS)) {
        Book.want(CarBook::COMPUTERS);
        JsonArray computers = cfg["computers"].as<JsonArray>();
        const size_t n = min((size_t)computers.size(), (size_t)COMPUTERS_MAX);
        for (size_t i = 0; i < n; i++) {
            JsonObject c = computers[i];
            const uint16_t ids[COMPUTER_IDS] = {parseMetricId(c["metric_id"]), parseMetricId(c["metric_id_2"]),
                                                parseMetricId(c["metric_id_3"])};
            Book.addComputer(c["label"] | "?", ids, COMPUTER_IDS, c["ignition"] | false);
        }
        if (!n) Book.usualComputers();
    }
    const String title = screenTitle(cfg, "COMPUTERS");
    addHealth(sd, HealthPage::Computers, title.c_str());
}

CvtState UIBuilder::cvtState() {
    CvtState s;
    auto get = [](uint16_t id, float &out) {
        MetricSample m;
        if (!Telemetry.peek(id, m) || !(m.flags & METRIC_FLAG_VALID) || m.stale) return false;
        out = m.raw;
        return true;
    };
    float v;
    if (get(METRIC_ID_CVT_MODE, v)) s.mode = (int8_t)lroundf(v);
    s.lever = reverseEngaged() ? 'R' : (char)gearLever();
    if (s.lever == 'M') { s.gear = (int8_t)manualGear(); s.arrows = (int8_t)shiftArrows(); }
    if (!s.gear && get(METRIC_ID_GEAR, v)) {
        const long g = lroundf(v);
        if (g >= 1 && g <= 9) s.gear = (int8_t)g;
    }
    if (get(METRIC_ID_CVT_RATIO, v)) s.ratio = v;
    if (get(METRIC_ID_TC_STATE, v))  s.tc = (int8_t)lroundf(v);
    if (get(METRIC_ID_TC_SLIP, v))   s.slip = v;
    if (get(METRIC_ID_ATF_TEMP, v))  s.atf = v;
    return s;
}

CarState UIBuilder::carState() {
    auto flag = [](uint16_t id) -> int8_t {
        MetricSample s;
        if (!Telemetry.peek(id, s) || !(s.flags & METRIC_FLAG_VALID) || s.stale) return -1;
        return s.raw >= 0.5f ? 1 : 0;
    };
    CarState s;
    const uint16_t doors[4] = {METRIC_ID_DOOR_FL, METRIC_ID_DOOR_FR, METRIC_ID_DOOR_RL, METRIC_ID_DOOR_RR};
    for (int i = 0; i < 4; i++) s.door[i] = flag(doors[i]);
    s.anyDoor   = flag(METRIC_ID_DOOR_OPEN);
    s.boot      = flag(METRIC_ID_TRUNK);
    s.bonnet    = flag(METRIC_ID_HOOD);
    s.lights    = flag(METRIC_ID_SW_LIGHTS);
    s.highBeam  = flag(METRIC_ID_HIGH_BEAM);
    s.handbrake = flag(METRIC_ID_HANDBRAKE);
    const int l = _lamps.find("turn_left"), r = _lamps.find("turn_right");
    s.turnL = l >= 0 && _lamps[(size_t)l].enabled ? _lamps[(size_t)l].on : flag(METRIC_ID_TURN_LEFT) == 1;
    s.turnR = r >= 0 && _lamps[(size_t)r].enabled ? _lamps[(size_t)r].on : flag(METRIC_ID_TURN_RIGHT) == 1;
    s.reverse = reverseEngaged() || gearLever() == 'R';
    s.gear = s.reverse ? 'R' : (char)gearLever();
    if (!s.gear) {
        MetricSample g;
        if (Telemetry.peek(METRIC_ID_GEAR, g) && (g.flags & METRIC_FLAG_VALID) && !g.stale) {
            const long n = lroundf(g.raw);
            s.gear = n < 0 ? 'R' : n == 0 ? 'N' : n <= 9 ? (char)('0' + n) : 0;
        }
    }
    return s;
}

bool UIBuilder::condHolds(const ScreenCond &c) {
    if (!c.metric) {
        char a = 0, b = 0;
        if (reverseEngaged()) {
            a = 'R';
        } else {
            a = (char)gearLever();
            MetricSample g;
            const int m = a == 'M' ? manualGear() : 0;      // the manual gate's gear
            if (m) {
                b = (char)('0' + m);
            } else if (Telemetry.peek(METRIC_ID_GEAR, g) && (g.flags & METRIC_FLAG_VALID) && !g.stale) {
                const long n = lroundf(g.raw);
                b = n < 0 ? 'R' : n == 0 ? 'N' : n <= 9 ? (char)('0' + n) : 0;
            }
        }
        if (!a && !b) return false;
        const bool is = c.gear == a || c.gear == b;
        return c.op == ScreenCond::NE ? !is : is;
    }
    if (c.metric == METRIC_ID_DOOR_OPEN) {
        static const uint16_t DOORS[4] = {METRIC_ID_DOOR_FL, METRIC_ID_DOOR_FR,
                                          METRIC_ID_DOOR_RL, METRIC_ID_DOOR_RR};
        bool anyKnown = false, anyOpen = false;
        for (uint16_t id : DOORS) {
            MetricSample d;
            if (Telemetry.peek(id, d) && (d.flags & METRIC_FLAG_VALID) && !d.stale) {
                anyKnown = true;
                if (d.raw >= 0.5f) anyOpen = true;
            }
        }
        MetricSample s;
        const bool direct = Telemetry.peek(c.metric, s) && (s.flags & METRIC_FLAG_VALID) && !s.stale;
        if (!direct && !anyKnown) return false;
        const float v = (anyOpen || (direct && s.raw >= 0.5f)) ? 1.0f : 0.0f;
        return screenCondCompare(c.op, v, c.value);
    }
    MetricSample s;
    if (!Telemetry.peek(c.metric, s) || !(s.flags & METRIC_FLAG_VALID) || s.stale) return false;
    return screenCondCompare(c.op, s.raw, c.value);
}

void UIBuilder::updateDrive(uint32_t now, float lerp) {
    float v;
    uint32_t ms;
    const bool speed = Telemetry.stamped(METRIC_ID_SPEED, v, ms);
    if (speed && ms != _perfStamp) {
        _perfStamp = ms;
        _perfLocalMs = now;
        float rpm;
        uint32_t rms;
        _perf.feed(ms, v, Telemetry.stamped(METRIC_ID_RPM, rpm, rms) ? rpm : NAN);
    }

    const ScreenDef &sd = _screens[_active];
    if (sd.perf >= 0) {
        _perfViews[sd.perf].mph = (Units.speedUnit() == SpeedUnit::Mph);
        perfUpdate(_perfViews[sd.perf], _perf, _perfStamp + (now - _perfLocalMs), speed);
    }
    if (sd.gmeter >= 0) {
        MetricSample la{}, lo{};
        const bool latOk = sampleOnce(METRIC_ID_LAT_ACCEL, lerp, la) &&
                           (la.flags & METRIC_FLAG_VALID) && !la.stale;
        const bool lonOk = sampleOnce(METRIC_ID_LON_ACCEL, lerp, lo) &&
                           (lo.flags & METRIC_FLAG_VALID) && !lo.stale;
        gmeterUpdate(_gmeters[sd.gmeter], la.value, latOk, lo.value, lonOk);
    }
    if (sd.park >= 0) {
        ParkView &pv = _parks[sd.park];
        MetricSample st{};
        const bool ok = sampleOnce(pv.metric, lerp, st) && (st.flags & METRIC_FLAG_VALID) && !st.stale;
        if (pv.pathView) {
            const CarState cs = carState();
            parkUpdate(pv, st.value, ok, &cs);
        } else {
            parkUpdate(pv, st.value, ok);
        }
    }
    if (sd.car >= 0) {
        CarState cs = carState();
        MetricSample a{};
        cs.angleOk = sampleOnce(METRIC_ID_STEERING_ANGLE, lerp, a) && (a.flags & METRIC_FLAG_VALID) && !a.stale;
        cs.angle = a.value;
        carScreenUpdate(_cars[sd.car], cs);
    }
    if (sd.horizon >= 0) {
        MetricSample p{}, r{}, g{};
        const bool pOk = sampleOnce(METRIC_ID_ROAD_PITCH, lerp, p) && (p.flags & METRIC_FLAG_VALID) && !p.stale;
        const bool rOk = sampleOnce(METRIC_ID_ROAD_ROLL, lerp, r) && (r.flags & METRIC_FLAG_VALID) && !r.stale;
        const bool gOk = sampleOnce(METRIC_ID_ROAD_GRADE, lerp, g) && (g.flags & METRIC_FLAG_VALID) && !g.stale;
        horizonUpdate(_horizons[sd.horizon], p.value, pOk, r.value, rOk, g.value, gOk);
    }
    if (sd.cvt >= 0) cvtUpdate(_cvts[sd.cvt], cvtState());
    if (sd.health >= 0) {
        healthUpdate(_healths[sd.health], now, Units.speedUnit() == SpeedUnit::Mph, Units.tempUnit() == TempUnit::Fahrenheit);
        // The computers' page says itself what a silent one's card would.
        const int quiet = _healths[sd.health].page == HealthPage::Computers ? _lamps.find("silent") : -1;
        if (quiet >= 0 && _lamps[(size_t)quiet].on) _lamps.acknowledge((size_t)quiet, now);
    }
}

/* ═══════════════════════════════ runtime ═════════════════════════════════ */

void UIBuilder::uiTimerCb(lv_timer_t *t) {
    static_cast<UIBuilder *>(t->user_data)->tick();
}

bool UIBuilder::busLightsOn() {
    if (Telemetry.nightMode()) return true;
    MetricSample sw;
    return Telemetry.peek(METRIC_ID_SW_LIGHTS, sw) &&
           (sw.flags & METRIC_FLAG_VALID) && !sw.stale && sw.raw >= 0.5f;
}

void UIBuilder::tick() {
    if (_configActive) return;
    if (_calActive) {
        if (millis() - _calSinceMs < CAL_TIMEOUT_MS) { hideOverlays(); return; }
        cancelTouchCalibration();
    }

    const bool night = (_nightOverride == NightOverride::ForceDay)   ? false
                     : (_nightOverride == NightOverride::ForceNight) ? true
                     : busLightsOn();
    if (night != _night) {
        _night       = night;
        _manualTheme = false;
        applyNight(night);
    }

    if (_sweepActive) return;
    if (_busyMs) {
        if (millis() - _busySinceMs < _busyMs) return;
        _busyMs = 0;
        uncoverOutgoing();
    }

    const float lerp = Config.lerpSpeed();
    const uint32_t now = millis();
    if (!++_tickNo) _tickNo = 1;               // 0 is "no tick"
    const bool reverse = reverseEngaged();
    const int  lever   = gearLever();
    _tickManual = lever == 'M' && !reverse ? (int8_t)manualGear() : 0;
    _tickArrows = lever == 'M' && !reverse ? (int8_t)shiftArrows() : -1;

    for (size_t si = 0; si < _screens.size(); si++) {
        const bool visible = (si == _active);
        for (auto &b : _screens[si].bindings) {
            MetricSample s{};
            const bool ok = sampleOnce(b.metricId, lerp, s);
            if (b.counts) s.asCount();
            bool usable = ok && (s.flags & METRIC_FLAG_VALID) && !s.stale;
            float shown = s.value;
            int   cvtSubGear = 0;

            if (b.fmt == ValueFmt::Gear) {
                // In the manual gate the CVT's own manual gear (M1-M6) where
                // the bus has it, else the gear itself; the lever's letter
                // otherwise, and the reverse switch over everything.
                if (usable && s.raw >= 1.0f && s.raw <= 9.0f)
                    cvtSubGear = (int)lroundf(s.raw);
                shown = s.raw;
                if (reverse) { shown = -1; usable = true; }
                else if (_tickManual) { shown = (float)_tickManual; usable = true; }
                else if (lever && !(lever == 'M' && usable && s.raw >= 1)) {
                    shown = (float)lever;
                    usable = true;
                }
            } else if (usable && isfinite(s.raw)) {
                if (s.raw < b.minSeen) b.minSeen = s.raw;
                if (s.raw > b.maxSeen) b.maxSeen = s.raw;
            }

            evalAlarm(b, s.raw, s.flags, usable);           // (all zero where !ok)
            if (usable) b.lastValue = shown;

            if (b.chart && b.series && usable &&
                now - b.lastChartMs >= b.chartPeriod) {
                b.lastChartMs = now;
                lv_chart_set_next_value(b.chart, b.series,
                                        chartPoint(b.xf.apply(s.raw), b.unit));
            }

            if (visible) {
                if (b.subBadge) {
                    // The manual gate: the shifts the gearbox will take
                    // (else "M"), the gear itself in the big figure.
                    char subTxt[16] = "";
                    if (!reverse && (_tickManual || _tickArrows >= 0)) {
                        const char *a = arrowsText(_tickArrows, false);
                        strlcpy(subTxt, a[0] ? a : "M", sizeof(subTxt));
                    } else if (lever == 'M' && cvtSubGear >= 1 && cvtSubGear <= 9) {
                        snprintf(subTxt, sizeof(subTxt), "M%d", cvtSubGear);
                    } else if (lever == 'D' && cvtSubGear >= 1 && cvtSubGear <= 4) {
                        // In D the virtual step alone, as the CVT screen has
                        // it ("D 4"): "M4" read as the manual gate. 6 is the
                        // neutral idle control, never a step.
                        snprintf(subTxt, sizeof(subTxt), "%d", cvtSubGear);
                    }
                    setLabelText(b.subBadge, b.lastSubText, sizeof(b.lastSubText), subTxt);
                }
                renderBinding(b, shown, usable, s.peak);
            }
        }
    }

    Book.tick(now);                            // before the lamps: one reads what it finds
    _lamps.update(Telemetry, now);
    const int dash = _screens[_active].dash;
    if (dash >= 0) updateDash(_dash[dash], lerp, now);
    const int race = _screens[_active].race;
    if (race >= 0) updateRace(_races[race], lerp, now);

    updateDrive(now, lerp);
    if (_diagIndex >= 0 && (size_t)_diagIndex == _active) updateDiag();
    updateTelltaleStrip();
    manageAlert();

    if (lv_obj_t *icon = _screens[_active].linkIcon) setHidden(icon, Telemetry.linkUp());

    if (!_configActive && !_calActive) {
        const int to = _auto.tick(_active, now, [this](const ScreenCond &c) { return condHolds(c); });
        if (to >= 0 && (size_t)to < _screens.size()) loadScreen((size_t)to, (size_t)to > _active);
    }
}

bool UIBuilder::sampleOnce(uint16_t id, float lerp, MetricSample &s) {
    return Telemetry.sample(id, lerp, s, _tickNo);
}

bool UIBuilder::reverseEngaged() {
    MetricSample r;
    return Telemetry.peek(METRIC_ID_REVERSE, r) &&
           (r.flags & METRIC_FLAG_VALID) && !r.stale && r.raw >= 0.5f;
}

int UIBuilder::gearLever() {
    MetricSample r;
    if (!Telemetry.peek(METRIC_ID_GEAR_LEVER, r) || !(r.flags & METRIC_FLAG_VALID) || r.stale)
        return 0;
    const long c = lroundf(r.raw);
    return c > 32 && c < 127 ? (int)c : 0;
}

int UIBuilder::manualGear() {
    MetricSample m;
    if (!Telemetry.peek(METRIC_ID_GEAR_MANUAL, m) || !(m.flags & METRIC_FLAG_VALID) || m.stale)
        return 0;
    const long g = lroundf(m.raw);
    return g >= 1 && g <= 9 ? (int)g : 0;
}

int UIBuilder::shiftArrows() {
    auto flag = [](uint16_t id) -> int {
        MetricSample m;
        if (!Telemetry.peek(id, m) || !(m.flags & METRIC_FLAG_VALID) || m.stale) return -1;
        return m.raw >= 0.5f ? 1 : 0;
    };
    const int up = flag(METRIC_ID_SHIFT_UP_OK), down = flag(METRIC_ID_SHIFT_DOWN_OK);
    if (up < 0 && down < 0) return -1;
    return (up == 1 ? 1 : 0) | (down == 1 ? 2 : 0);
}

void UIBuilder::formatBinding(const GaugeBinding &b, float v, char *out,
                              size_t n) {
    if (b.fmt == ValueFmt::Gear && !isnan(v)) {
        const long g = lroundf(v);
        if (g < 0)       strlcpy(out, "R", n);
        else if (g == 0) strlcpy(out, "N", n);
        else if (g <= 9) snprintf(out, n, "%ld", g);
        else if (g > 32 && g < 127 && n >= 2) { out[0] = (char)g; out[1] = '\0'; }
        else             strlcpy(out, "--", n);
        return;
    }
    formatValue(out, n, v, b.decimals);
}

void UIBuilder::renderBinding(GaugeBinding &b, float value, bool usable,
                              float peak) {
    char buf[28];
    if (!usable) {
        b.readsAs = NAN;
        setLabelText(b.valueLabel, b.lastText, sizeof(b.lastText), "--");
        setGaugeValue(b, b.minV);
        return;
    }

    float chosenRaw = value;
    if (b.fmt != ValueFmt::Gear) {
        if (b.viewMode == TileMode::Max && isfinite(b.maxSeen))      chosenRaw = b.maxSeen;
        else if (b.viewMode == TileMode::Min && isfinite(b.minSeen)) chosenRaw = b.minSeen;
    }
    const float dispVal = (b.fmt == ValueFmt::Gear) ? chosenRaw : b.xf.apply(chosenRaw);

    setGaugeValue(b, dispVal);
    // Written only when its last digit moves: most of a glide's ticks do not.
    if (b.valueLabel && (b.fmt == ValueFmt::Gear || !numReadsSame(dispVal, b.decimals, b.readsAs))) {
        formatBinding(b, dispVal, buf, sizeof(buf));
        if ((b.kind == WidgetKind::TextRow || b.inlineUnits) && b.units.length()) {
            char withUnits[36];
            NumLine(withUnits, sizeof withUnits) << buf << " " << b.units.c_str();
            setLabelText(b.valueLabel, b.lastText, sizeof(b.lastText), withUnits);
        } else {
            setLabelText(b.valueLabel, b.lastText, sizeof(b.lastText), buf);
        }
    }
    if (b.peakLabel && _peaksShown && peak > -INFINITY) {
        char peakTxt[36];
        formatValue(buf, sizeof(buf), b.xf.apply(peak), b.decimals);
        NumLine(peakTxt, sizeof peakTxt) << LV_SYMBOL_UP " " << buf;
        setLabelText(b.peakLabel, b.lastPeakText, sizeof(b.lastPeakText), peakTxt);
    }
}

void UIBuilder::setGaugeValue(GaugeBinding &b, float v) {
    v = constrain(v, b.minV, b.maxV);
    if (b.arc) {
        const int32_t pos =
            (int32_t)lroundf((v - b.minV) / (b.maxV - b.minV) * 1000.0f);
        if (pos != b.lastArcVal) {
            b.lastArcVal = pos;
            if (fastDrawArcMoves(b.arc, pos)) lv_arc_set_value(b.arc, pos);
        }
    }
    if (b.needle) {
        // The needle stands on whole degrees (30 rpm each on an 8000 rpm dial):
        // set again between two of them, the same picture was drawn anew.
        const int32_t iv = inUnits(v, b.unit);
        if (iv != b.lastNeedleVal) {
            b.lastNeedleVal = iv;
            if (fastDrawNeedleDeg(b.needle, iv) != fastDrawNeedleDeg(b.needle, b.needle->end_value))
                lv_meter_set_indicator_value(b.meter, b.needle, iv);
        }
    }
    if (b.bar) {
        const int32_t pos =
            (int32_t)lroundf((v - b.minV) / (b.maxV - b.minV) * 1000.0f);
        if (pos != b.lastBarVal) {
            b.lastBarVal = pos;
            if (fastDrawBarMoves(b.bar, pos)) lv_bar_set_value(b.bar, pos, LV_ANIM_OFF);
        }
    }
}

/* ─────────────────────────── alarm state machine ────────────────────────── */

static bool thresholdCrossed(const ThresholdCfg &t, float v) {
    if (!t.enabled) return false;
    return t.above ? (v >= t.value) : (v <= t.value);
}

static bool thresholdCleared(const ThresholdCfg &t, float v) {
    if (!t.enabled) return true;
    return t.above ? (v < t.value - t.hyst) : (v > t.value + t.hyst);
}

void UIBuilder::evalAlarm(GaugeBinding &b, float raw, uint8_t flags,
                          bool usable) {
    AlarmState desired = b.state;

    if (!_gaugeAlarms || !usable) {
        desired = AlarmState::Normal;
    } else {
        switch (b.state) {
            case AlarmState::Normal:
                if      (thresholdCrossed(b.crit, raw)) desired = AlarmState::Critical;
                else if (thresholdCrossed(b.warn, raw)) desired = AlarmState::Warning;
                break;
            case AlarmState::Warning:
                if      (thresholdCrossed(b.crit, raw)) desired = AlarmState::Critical;
                else if (thresholdCleared(b.warn, raw)) desired = AlarmState::Normal;
                break;
            case AlarmState::Critical:
                if (thresholdCleared(b.crit, raw))
                    desired = thresholdCrossed(b.warn, raw) ? AlarmState::Warning
                                                            : AlarmState::Normal;
                break;
        }
        if      (flags & METRIC_FLAG_CRITICAL) desired = AlarmState::Critical;
        else if ((flags & METRIC_FLAG_WARNING) && desired == AlarmState::Normal)
            desired = AlarmState::Warning;
    }

    if (desired != b.state) {
        b.state = desired;
        onAlarmChanged(b);
    }
}

void UIBuilder::styleTileAlarm(GaugeBinding &b) {
    if (!b.card) return;
    const ThemeDef &th = Themes.active();
    if (!th.warnFill || b.state == AlarmState::Normal) {
        // Restore shared theme card look (remove local bg/border overrides)
        lv_obj_remove_local_style_prop(b.card, LV_STYLE_BG_COLOR, 0);
        lv_obj_remove_local_style_prop(b.card, LV_STYLE_BG_GRAD_DIR, 0);
        lv_obj_remove_local_style_prop(b.card, LV_STYLE_BORDER_COLOR, 0);
        lv_obj_remove_local_style_prop(b.card, LV_STYLE_BORDER_WIDTH, 0);
        if (b.nameLabel) lv_obj_remove_local_style_prop(b.nameLabel, LV_STYLE_TEXT_COLOR, 0);
        if (b.unitLabel) lv_obj_remove_local_style_prop(b.unitLabel, LV_STYLE_TEXT_COLOR, 0);
        return;
    }

    const bool crit = (b.state == AlarmState::Critical);
    const lv_color_t fill = crit ? (b.crit.enabled && b.crit.hasCustomColor ? b.crit.color : lv_color_hex(th.crit))
                                 : (b.warn.enabled && b.warn.hasCustomColor ? b.warn.color : lv_color_hex(th.warn));
    const lv_color_t fg   = lv_color_hex(crit ? th.critText : th.warnText);

    lv_obj_set_style_bg_color(b.card, fill, 0);
    lv_obj_set_style_bg_grad_dir(b.card, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_border_color(b.card, fill, 0);
    lv_obj_set_style_border_width(b.card, 2, 0);
    if (b.valueLabel) lv_obj_set_style_text_color(b.valueLabel, fg, 0);
    if (b.nameLabel)  lv_obj_set_style_text_color(b.nameLabel, fg, 0);
    if (b.unitLabel)  lv_obj_set_style_text_color(b.unitLabel, fg, 0);
}

void UIBuilder::onAlarmChanged(GaugeBinding &b) {
    stopPulse(b);
    switch (b.state) {
        case AlarmState::Normal:
            styleTileAlarm(b);
            setBindingColor(b, b.normalColor);
            break;
        case AlarmState::Warning: {
            const lv_color_t wc = (b.warn.enabled && b.warn.hasCustomColor)
                                      ? b.warn.color : lv_color_hex(uiWarn());
            setBindingColor(b, wc);
            styleTileAlarm(b);
            if (!b.card || !Themes.active().warnFill) startPulse(b);
            break;
        }
        case AlarmState::Critical: {
            const lv_color_t cc = (b.crit.enabled && b.crit.hasCustomColor)
                                      ? b.crit.color : lv_color_hex(uiCrit());
            setBindingColor(b, cc);
            styleTileAlarm(b);
            startPulse(b);     // Critical tiles/arcs pulse unmistakably!
            break;
        }
    }
}

void UIBuilder::setBindingColor(GaugeBinding &b, lv_color_t c) {
    if (b.arc)
        lv_obj_set_style_arc_color(b.arc, c, LV_PART_INDICATOR);
    if (b.bar) {
        const lv_color_t bc = (b.kind == WidgetKind::Cell &&
                               b.state == AlarmState::Normal && !b.hasCustomColor)
                                  ? lv_color_hex(uiAccent()) : c;
        lv_obj_set_style_bg_color(b.bar, bc, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(b.bar, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
    }
    if (b.needle) {
        b.needle->type_data.needle_line.color = c;
        lv_obj_invalidate(b.meter);
    }
    if (b.valueLabel &&
        (b.kind == WidgetKind::Cell || b.kind == WidgetKind::TextRow) &&
        !(b.card && Themes.active().warnFill && b.state != AlarmState::Normal))
        lv_obj_set_style_text_color(b.valueLabel, c, 0);
}

void UIBuilder::startPulse(GaugeBinding &b) {
    if (b.card && Themes.active().warnFill) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, b.card);
        lv_anim_set_exec_cb(&a, animBgOpa);
        lv_anim_set_values(&a, 255, 110);
        lv_anim_set_time(&a, 280);
        lv_anim_set_playback_time(&a, 280);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
        b.pulsing = true;
        return;
    }
    lv_obj_t *target = b.arc ? b.arc : b.valueLabel;
    if (!target) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, target);
    lv_anim_set_exec_cb(&a, b.arc ? animArcOpa : animTextOpa);
    lv_anim_set_values(&a, 255, 90);
    lv_anim_set_time(&a, 320);
    lv_anim_set_playback_time(&a, 320);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
    b.pulsing = true;
}

void UIBuilder::stopPulse(GaugeBinding &b) {
    if (!b.pulsing) return;
    if (b.card) {
        lv_anim_del(b.card, animBgOpa);
        lv_obj_set_style_bg_opa(b.card, LV_OPA_COVER, 0);
    }
    if (b.arc) {
        lv_anim_del(b.arc, animArcOpa);
        lv_obj_set_style_arc_opa(b.arc, LV_OPA_COVER, LV_PART_INDICATOR);
    }
    if (b.valueLabel) {
        lv_anim_del(b.valueLabel, animTextOpa);
        lv_obj_set_style_text_opa(b.valueLabel, LV_OPA_COVER, 0);
    }
    b.pulsing = false;
}

/* ═════════════════════ motorsport alert banner / card ════════════════════ */

static void alarmDetail(const WatchItem &w, char *out, size_t n) {
    const ThresholdCfg &t = (w.state == AlarmState::Critical && w.crit.enabled)
                                ? w.crit : w.warn;
    if (!t.enabled) {
        strlcpy(out, "REPORTED BY MASTER", n);
        return;
    }
    char lim[16];
    formatValue(lim, sizeof(lim), w.xf.apply(t.value), w.decimals);
    snprintf(out, n, "%s  \xE2\x80\xA2  LIMIT %s %s", t.above ? "HIGH" : "LOW",
             lim, w.units.c_str());
}

void UIBuilder::buildAlertCard() {
    _alertCard = lv_obj_create(lv_layer_top());
    lv_obj_set_style_bg_color(_alertCard, lv_color_hex(UI_ALERT_BG), 0);
    lv_obj_set_style_bg_opa(_alertCard, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(_alertCard, 0, 0);
    lv_obj_clear_flag(_alertCard, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    if (_alertAsBar) {
        lv_obj_set_size(_alertCard, LCD_WIDTH, 26);
        lv_obj_align(_alertCard, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_radius(_alertCard, 0, 0);
        lv_obj_set_style_border_side(_alertCard, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(_alertCard, 2, 0);
    } else {
        lv_obj_set_size(_alertCard, 290, 118);
        lv_obj_center(_alertCard);
        lv_obj_set_style_radius(_alertCard, uiThemeRadius(), 0);
        lv_obj_set_style_border_width(_alertCard, 2, 0);
    }

    _alertIcon   = makeLabel(_alertCard, LV_SYMBOL_WARNING, &lv_font_montserrat_20,
                             lv_color_white(), LV_ALIGN_LEFT_MID, 0, 0);
    _alertName   = makeLabel(_alertCard, "", fontForSize(18, false),
                             lv_color_white(), LV_ALIGN_LEFT_MID, 0, 0);
    _alertValue  = makeLabel(_alertCard, "", fontForSize(24, false),
                             lv_color_white(), LV_ALIGN_LEFT_MID, 0, 0);
    _alertDetail = makeLabel(_alertCard, "", fontForSize(14, false),
                             lv_color_hex(UI_TEXT_DIM), LV_ALIGN_LEFT_MID, 0, 0);
    _alertMore   = makeLabel(_alertCard, "", fontForSize(14, false),
                             lv_color_hex(UI_TEXT_DIM),
                             _alertAsBar ? LV_ALIGN_RIGHT_MID : LV_ALIGN_BOTTOM_RIGHT,
                             -8, _alertAsBar ? 0 : -4);

    _alertImg = lv_img_create(_alertCard);
    lv_img_set_src(_alertImg, Telltales::iconImage(ICON_WARN));
    lv_obj_set_style_img_recolor_opa(_alertImg, LV_OPA_COVER, 0);
    lv_obj_clear_flag(_alertImg, LV_OBJ_FLAG_CLICKABLE);

    for (lv_obj_t *l : {_alertName, _alertValue, _alertDetail})
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);

    _alertLampLayout = true;
    applyAlertLayout(false);
    lv_obj_add_flag(_alertCard, LV_OBJ_FLAG_HIDDEN);
}

void UIBuilder::applyAlertLayout(bool lamp) {
    if (lamp == _alertLampLayout) return;
    _alertLampLayout = lamp;

    auto place = [](lv_obj_t *o, const lv_font_t *font, int x, int y, int w) {
        if (font) lv_obj_set_style_text_font(o, font, 0);
        lv_obj_align(o, LV_ALIGN_LEFT_MID, x, y);
        if (w > 0) lv_obj_set_width(o, w);
    };

    if (lamp) {
        lv_obj_add_flag(_alertIcon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(_alertImg, LV_OBJ_FLAG_HIDDEN);
        if (_alertAsBar) {
            place(_alertImg,    nullptr,                 12,  0, 0);
            place(_alertName,   fontForSize(18, false),  44,  0, 160);
            place(_alertValue,  fontForSize(18, false), 208,  0,  76);
            place(_alertDetail, fontForSize(14, false), 290,  0, 128);
        } else {
            place(_alertImg,    nullptr,                 20,   0, 0);
            place(_alertName,   fontForSize(18, false),  74, -26, 198);
            place(_alertValue,  fontForSize(18, false),  74,  -2, 198);
            place(_alertDetail, fontForSize(14, false),  74,  24, 198);
        }
        lv_obj_set_style_text_color(_alertName, lv_color_white(), 0);
    } else {
        lv_obj_clear_flag(_alertIcon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(_alertImg, LV_OBJ_FLAG_HIDDEN);
        if (_alertAsBar) {
            place(_alertIcon,   &lv_font_montserrat_20,  12,  0, 0);
            place(_alertName,   fontForSize(18, false),  42,  0, 112);
            place(_alertValue,  fontForSize(24, false), 158,  0, 128);
            place(_alertDetail, fontForSize(14, false), 292,  0, 120);
        } else {
            place(_alertIcon,   &lv_font_montserrat_32,  18,   0, 0);
            place(_alertName,   fontForSize(18, false),  74, -32, 198);
            place(_alertValue,  fontForSize(32, false),  74,  -2, 198);
            place(_alertDetail, fontForSize(14, false),  74,  28, 198);
        }
        lv_obj_set_style_text_color(_alertName, lv_color_white(), 0);
    }
    _alertLastName[0] = _alertLastValue[0] = _alertLastDetail[0] = '\0';
    _alertDetailWide = false;
    _alertKey = 0;
}

void UIBuilder::hideAlert() {
    if (!_alertShown) return;
    if (_alertPulsing) {
        lv_anim_del(_alertCard, animBorderOpa);
        lv_obj_set_style_border_opa(_alertCard, LV_OPA_COVER, 0);
        _alertPulsing = false;
    }
    lv_obj_add_flag(_alertCard, LV_OBJ_FLAG_HIDDEN);
    _alertShown = false;
    _alertLevel = AlarmState::Normal;
    _alertKey   = 0;
}

void UIBuilder::hideOverlays() {
    hideAlert();
    if (_strip && _stripShown) {
        lv_obj_add_flag(_strip, LV_OBJ_FLAG_HIDDEN);
        _stripShown = false;
    }
}

void UIBuilder::showAlert(const AlertView &v, uint8_t othersActive) {
    const bool critical = (v.level == AlarmState::Critical);
    const bool lamp     = (v.img != nullptr);

    if (!_alertShown) {
        lv_obj_clear_flag(_alertCard, LV_OBJ_FLAG_HIDDEN);
        _alertShown = true;
    }
    applyAlertLayout(lamp);

    if (v.level != _alertLevel || v.key != _alertKey) {
        _alertLevel = v.level;
        _alertKey   = v.key;
        lv_obj_set_style_border_color(_alertCard, v.accent, 0);
        // Motorsport full-width critical bar uses deep high-contrast crimson ground
        lv_obj_set_style_bg_color(_alertCard,
            critical ? lv_color_hex(0x3B0812) : lv_color_hex(0x281B05), 0);
        lv_obj_set_style_text_color(_alertIcon, v.accent, 0);
        if (lamp) {
            lv_img_set_src(_alertImg, v.img);
            lv_obj_set_style_img_recolor(_alertImg, v.accent, 0);
        }

        if (_alertPulsing) {
            lv_anim_del(_alertCard, animBorderOpa);
            _alertPulsing = false;
        }
        if (critical) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, _alertCard);
            lv_anim_set_exec_cb(&a, animBorderOpa);
            lv_anim_set_values(&a, 255, 60);
            lv_anim_set_time(&a, 300);
            lv_anim_set_playback_time(&a, 300);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
            _alertPulsing = true;
        }
        lv_obj_set_style_border_opa(_alertCard, LV_OPA_COVER, 0);
    }

    if (v.scrollDetail != _alertDetailScroll) {
        _alertDetailScroll = v.scrollDetail;
        lv_label_set_long_mode(_alertDetail, v.scrollDetail ? LV_LABEL_LONG_SCROLL_CIRCULAR
                                                            : LV_LABEL_LONG_DOT);
        _alertLastDetail[0] = '\0';
    }
    setLabelText(_alertName,   _alertLastName,   sizeof(_alertLastName),   v.name);
    setLabelText(_alertValue,  _alertLastValue,  sizeof(_alertLastValue),  v.value);
    setLabelText(_alertDetail, _alertLastDetail, sizeof(_alertLastDetail), v.detail);

    const bool wide = lamp && !v.value[0];
    if (wide != _alertDetailWide) {
        _alertDetailWide = wide;
        if (_alertAsBar) {
            lv_obj_align(_alertDetail, LV_ALIGN_LEFT_MID, wide ? 208 : 290, 0);
            lv_obj_set_width(_alertDetail, wide ? 212 : 128);
        } else {
            lv_obj_align(_alertDetail, LV_ALIGN_LEFT_MID, 74, wide ? 2 : 24);
        }
    }

    if (othersActive != _alertOthers) {        // a text set is a label drawn
        _alertOthers = othersActive;
        if (othersActive) lv_label_set_text_fmt(_alertMore, "+%u more", othersActive);
        else              lv_label_set_text(_alertMore, "");
    }
}

void UIBuilder::evalWatchdog() {
    for (auto &w : _watch) {
        MetricSample s;
        const bool ok = Telemetry.peek(w.metricId, s);
        w.usable = ok && (s.flags & METRIC_FLAG_VALID) && !s.stale;

        if (!w.usable) {
            w.state = AlarmState::Normal;
            continue;
        }
        w.lastValue = s.raw;

        AlarmState desired = w.state;
        switch (w.state) {
            case AlarmState::Normal:
                if      (thresholdCrossed(w.crit, s.raw)) desired = AlarmState::Critical;
                else if (thresholdCrossed(w.warn, s.raw)) desired = AlarmState::Warning;
                break;
            case AlarmState::Warning:
                if      (thresholdCrossed(w.crit, s.raw)) desired = AlarmState::Critical;
                else if (thresholdCleared(w.warn, s.raw)) desired = AlarmState::Normal;
                break;
            case AlarmState::Critical:
                if (thresholdCleared(w.crit, s.raw))
                    desired = thresholdCrossed(w.warn, s.raw) ? AlarmState::Warning
                                                              : AlarmState::Normal;
                break;
        }
        if      (s.flags & METRIC_FLAG_CRITICAL) desired = AlarmState::Critical;
        else if ((s.flags & METRIC_FLAG_WARNING) && desired == AlarmState::Normal)
            desired = AlarmState::Warning;

        w.state = desired;
    }
}

void UIBuilder::manageAlert() {
    const uint32_t now = millis();

    if (_watchEnabled) evalWatchdog();

    if (_ackActive) {
        bool still = false;
        if (_watchEnabled)
            for (const auto &w : _watch)
                still |= (w.metricId == _ackMetric && w.state != AlarmState::Normal);
        if (!still || (int32_t)(now - _ackUntilMs) >= 0) _ackActive = false;
    }

    const WatchItem *bw = nullptr;
    int bl = -1;
    uint8_t active = 0;

    if (_watchEnabled) {
        for (const auto &w : _watch) {
            if (w.state == AlarmState::Normal) continue;
            active++;
            if (!_watchPopups || !w.popup) continue;
            if (_ackActive && w.metricId == _ackMetric && w.state == _ackLevel) continue;
            const bool better = !bw ||
                (w.state == AlarmState::Critical && bw->state != AlarmState::Critical);
            if (better) bw = &w;
        }
    }
    for (size_t i = 0; i < _lamps.size(); i++) {
        if (!_lamps.wantsPopup(i, now)) continue;
        bool covered = false;
        if (_watchEnabled && _watchPopups)
            for (const auto &w : _watch)
                covered |= (w.popup && w.metricId == _lamps[i].metric &&
                            (w.state == AlarmState::Critical ||
                             (w.state == AlarmState::Warning && !_lamps[i].critical)));
        if (covered) continue;
        active++;
        if (bl < 0 || _lamps.rank(i) < _lamps.rank((size_t)bl)) bl = (int)i;
    }

    if ((!bw && bl < 0) || !_screens[_active].allowPopup) { hideAlert(); return; }

    const bool watchCrit = bw && bw->state == AlarmState::Critical;
    const bool lampCrit  = bl >= 0 && _lamps[bl].critical;
    const bool useLamp   = bl >= 0 && (!bw || (lampCrit && !watchCrit));

    AlertView v;
    char value[36], detail[48], codeLine[28];
    if (useLamp) {
        const Lamp &l = _lamps[bl];
        v.key    = ALERT_LAMP_KEY | (uint32_t)bl;
        v.level  = l.critical ? AlarmState::Critical : AlarmState::Warning;
        v.accent = lv_color_hex(Telltales::toneRgb(l.tone));
        v.img    = Telltales::iconImage(l.icon, !_alertAsBar);
        v.name   = l.title;
        _lamps.valueText((size_t)bl, value, sizeof(value));
        // Convert service km when user selected mph
        if (!strcmp(l.key, "service") && Units.speedUnit() == SpeedUnit::Mph) {
            MetricSample sv;
            if (Telemetry.peek(l.metric, sv)) {
                const long mi = lroundf(fabsf(sv.raw) * 0.6213712f);
                if (sv.raw < 0) snprintf(value, sizeof(value), "OVERDUE %ld mi", mi);
                else            snprintf(value, sizeof(value), "%ld mi", mi);
            }
        }
        v.value  = value;
        v.detail = l.detail;
        if (_lamps.codeText((size_t)bl, now, codeLine, sizeof(codeLine), detail, sizeof(detail))) {
            v.name   = codeLine;
            value[0] = '\0';
            v.detail = detail;
            v.scrollDetail = true;
        }
        // A computer gone silent: which one, and for how long.
        if (l.metric == LOCAL_ID_SILENT &&
            Book.silentText(now, codeLine, sizeof(codeLine), detail, sizeof(detail))) {
            v.name   = codeLine;
            value[0] = '\0';
            v.detail = detail;
        }
        _lamps.shown((size_t)bl, now);
    } else {
        const WatchItem &w = *bw;
        const bool critical = (w.state == AlarmState::Critical);
        v.key    = w.metricId;
        v.level  = w.state;
        v.accent = critical ? (w.crit.enabled ? w.crit.color : lv_color_hex(uiCrit()))
                            : (w.warn.enabled ? w.warn.color : lv_color_hex(uiWarn()));
        v.name   = w.label.c_str();
        char num[16];
        formatValue(num, sizeof(num), w.xf.apply(w.lastValue), w.decimals);
        snprintf(value, sizeof(value), "%s %s", num, w.units.c_str());
        v.value  = value;
        if (critical && w.crit.enabled && w.crit.overlayText.length())
            strlcpy(detail, w.crit.overlayText.c_str(), sizeof(detail));
        else
            alarmDetail(w, detail, sizeof(detail));
        v.detail = detail;
    }
    showAlert(v, active > 1 ? (uint8_t)(active - 1) : 0);
}

bool UIBuilder::acknowledgeAlert() {
    if (!_alertShown) return false;
    const uint32_t now = millis();
    if (_alertKey >= ALERT_LAMP_KEY) {
        _lamps.acknowledge(_alertKey - ALERT_LAMP_KEY, now);
    } else {
        _ackActive  = true;
        _ackMetric  = (uint16_t)_alertKey;
        _ackLevel   = _alertLevel;
        _ackUntilMs = now + Config.alertAckMs();
    }
    hideAlert();
    showToast("ALERT MUTED");
    return true;
}

/* ═════════════════════════════ lamp strip ════════════════════════════════ */

static constexpr int STRIP_PITCH = 28, STRIP_PAD = 5;

void UIBuilder::buildTelltaleStrip() {
    if (!_lamps.strip()) return;
    _strip = lv_obj_create(lv_layer_top());
    lv_obj_set_size(_strip, STRIP_PITCH + 8, 30);
    lv_obj_set_style_radius(_strip, uiThemeRadius(), 0);
    lv_obj_set_style_bg_color(_strip, lv_color_hex(uiPanel()), 0);
    lv_obj_set_style_bg_opa(_strip, LV_OPA_90, 0);
    lv_obj_set_style_border_width(_strip, 1, 0);
    lv_obj_set_style_border_color(_strip, lv_color_hex(uiLine()), 0);
    lv_obj_set_style_pad_all(_strip, 0, 0);
    lv_obj_clear_flag(_strip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(_strip, LV_ALIGN_TOP_RIGHT, -ds::MARGIN + 2, 3);

    for (size_t j = 0; j < STRIP_SLOTS; j++) {
        _stripImg[j] = makeLamp(_strip, ICON_WARN, 0, 0);
        lv_obj_align(_stripImg[j], LV_ALIGN_LEFT_MID, STRIP_PAD + (int)j * STRIP_PITCH, 0);
        lv_obj_add_flag(_stripImg[j], LV_OBJ_FLAG_HIDDEN);
        _stripIcon[j] = ICON_WARN;
        _stripRgb[j]  = LAMP_HIDDEN;
    }
    _stripMore = makeLabel(_strip, "", fontForSize(14, false),
                           lv_color_hex(uiMuted()), LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(_stripMore, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(_strip, LV_OBJ_FLAG_HIDDEN);
}

void UIBuilder::updateTelltaleStrip() {
    if (!_strip) return;

    int slots[STRIP_SLOTS];
    int more = 0;
    size_t n = 0;
    if (_lamps.strip() && _screens[_active].showTelltales)
        n = collectLamps(_lamps, true, slots, _lamps.stripFull() ? STRIP_SLOTS : 2, more);

    if (n == 0) {
        if (_stripShown) { lv_obj_add_flag(_strip, LV_OBJ_FLAG_HIDDEN); _stripShown = false; }
        return;
    }

    int moreSlot = -1;
    for (size_t j = 0; j < STRIP_SLOTS; j++) {
        uint32_t want = LAMP_HIDDEN;
        if (j < n && slots[j] < 0) {
            moreSlot = (int)j;
        } else if (j < n) {
            const Lamp &l = _lamps[(size_t)slots[j]];
            if (l.icon != _stripIcon[j]) {
                _stripIcon[j] = l.icon;
                lv_img_set_src(_stripImg[j], Telltales::iconImage(l.icon));
            }
            want = l.lit ? Telltales::toneRgb(l.tone) : UI_LAMP_OFF;
        }
        setLamp(_stripImg[j], _stripRgb[j], want);
    }
    const int moreKey = more > 0 ? more * 16 + moreSlot : -1;
    if (moreKey != _stripMoreN) {
        _stripMoreN = moreKey;
        if (more > 0) {
            lv_label_set_text_fmt(_stripMore, "+%d", more);
            lv_obj_align(_stripMore, LV_ALIGN_LEFT_MID,
                         STRIP_PAD + moreSlot * STRIP_PITCH + 2, 0);
            lv_obj_clear_flag(_stripMore, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(_stripMore, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (n != _stripCount) {
        _stripCount = n;
        lv_obj_set_width(_strip, (int)n * STRIP_PITCH + 8);
    }
    if (!_stripShown) { lv_obj_clear_flag(_strip, LV_OBJ_FLAG_HIDDEN); _stripShown = true; }
}

/* ═══════════════════ dash & race_dash / canvas runtime ═══════════════════ */

/** @brief Light a shift bar for @p rawVal, and have only the segments that
 *         change drawn (neighbours together: LVGL keeps 32 areas a frame). */
static void updateShiftState(ShiftBarState &sb, float rawVal, uint32_t now) {
    const float span = fmaxf(sb.shiftRpm - sb.startRpm, 1.0f);
    const float frac = constrain((rawVal - sb.startRpm) / span, 0.0f, 1.0f);
    const int   of   = sb.style == 2 ? (sb.segments + 1) / 2 : sb.segments;
    const int16_t lit = (int16_t)lroundf(frac * of);
    const bool over   = (rawVal >= sb.shiftRpm) && (sb.flashHz > 0);
    const uint32_t halfPeriod = sb.flashHz ? max(25u, 500u / sb.flashHz) : 100u;
    const bool fl     = over ? (((now / halfPeriod) & 1u) == 0u) : true;
    if (!sb.obj || (lit == sb.lit && over == sb.over && fl == sb.flash)) return;

    const ShiftBarState was = sb;
    sb.lit   = lit;
    sb.over  = over;
    sb.flash = fl;
    for (int i = 0, from = -1; i <= sb.segments; i++) {
        const bool changed = i < sb.segments && shiftLight(was, i) != shiftLight(sb, i);
        if (changed && from < 0) from = i;
        if (!changed && from >= 0) {
            const lv_area_t a = shiftSegments(sb, from, i - 1);
            lv_obj_invalidate_area(sb.obj, &a);
            from = -1;
        }
    }
}

/** @brief Fill the rev strip to @p v, and have only the stretch between the
 *         old end and the new one drawn - all of the bar where its colour
 *         changes. What is drawn is what was asked to be: the value used to
 *         move on without it, and a part drawn for another reason showed the
 *         newer one, a sliver of it. */
static void setStrip(RpmStripState &st, float v) {
    const int was = stripFill(st, st.shown), now = stripFill(st, v);
    const bool recolour = (v >= st.redline) != (st.shown >= st.redline);
    if (now == was && !recolour && now >= 0) return;       // (-1: not laid out yet)
    st.shown = v;
    const lv_area_t &box = st.obj->coords;
    const lv_area_t a = {(lv_coord_t)(box.x1 + STRIP_BAR_IN + 1 + (recolour ? 0 : min(was, now))),
                         (lv_coord_t)(box.y1 + 1),
                         (lv_coord_t)(box.x1 + STRIP_BAR_IN + max(was, now)),
                         (lv_coord_t)(box.y1 + STRIP_BAR_H - 2)};
    lv_obj_invalidate_area(st.obj, &a);
}

void UIBuilder::updateRace(RaceView &rv, float lerp, uint32_t now) {
    if (rv.hasShift) {
        MetricSample s{};
        float v = 0;
        if (sampleOnce(rv.shift.metricId, lerp, s) && (s.flags & METRIC_FLAG_VALID) && !s.stale)
            v = s.raw;
        updateShiftState(rv.shift, v, now);

        if (rv.gearVal) {
            const bool over = (v >= rv.shift.shiftRpm) && (rv.shift.flashHz > 0);
            const uint32_t want = (over && rv.shift.flash) ? Themes.active().shiftHi : 0;
            if (want != rv.gearFlashRgb) {
                rv.gearFlashRgb = want;
                if (want) {
                    lv_obj_set_style_text_color(rv.gearVal, lv_color_hex(want), 0);
                } else {
                    for (auto &b : _screens[rv.screen].bindings)
                        if (b.valueLabel == rv.gearVal)
                            lv_obj_set_style_text_color(rv.gearVal, b.normalColor, 0);
                }
            }
        }
    }

    for (auto &sb : rv.extraShifts) {
        MetricSample s{};
        float v = 0;
        if (sampleOnce(sb.metricId, lerp, s) && (s.flags & METRIC_FLAG_VALID) && !s.stale)
            v = s.raw;
        updateShiftState(sb, v, now);
    }

    if (rv.hasStrip && rv.strip.obj) {
        MetricSample s{};
        float v = rv.strip.minV;
        if (sampleOnce(rv.strip.metricId, lerp, s) && (s.flags & METRIC_FLAG_VALID) && !s.stale)
            v = s.value;
        setStrip(rv.strip, v);
    }

    uint32_t rgb;
    bool lit;
    for (int t = 0; t < 2; t++) {
        if (!rv.turn[t]) continue;
        uint32_t want = UI_LAMP_OFF;
        if (_lamps.iconState(t ? ICON_TURN_R : ICON_TURN_L, rgb, lit) && lit) want = rgb;
        setLamp(rv.turn[t], rv.turnRgb[t], want);
    }

    if (rv.slots) {
        int slots[5];
        int more = 0;
        const size_t n = collectLamps(_lamps, false, slots, rv.slots, more);
        for (size_t k = 0; k < rv.slots; k++) {
            uint32_t want = LAMP_HIDDEN;
            if (k < n && slots[k] >= 0) {
                const Lamp &l = _lamps[(size_t)slots[k]];
                if (l.icon != rv.slotIcon[k]) {
                    rv.slotIcon[k] = l.icon;
                    lv_img_set_src(rv.slot[k], Telltales::iconImage(l.icon));
                }
                want = l.lit ? Telltales::toneRgb(l.tone) : UI_LAMP_OFF;
            }
            setLamp(rv.slot[k], rv.slotRgb[k], want);
        }
    }
}

void UIBuilder::updateDash(DashView &dv, float lerp, uint32_t now) {
    uint32_t rgb;
    bool lit;

    if (dv.slots) {
        int slots[DASH_LAMP_SLOTS];
        int more = 0;
        const size_t n = collectLamps(_lamps, false, slots, dv.slots, more);
        const int px = ds::FACE_D + 16, pw = LCD_WIDTH - px - ds::MARGIN;
        const int x0 = px + pw / 2 - ((int)n * 28 - 4) / 2;
        for (size_t k = 0; k < dv.slots; k++) {
            uint32_t want = LAMP_HIDDEN;
            if (k < n && slots[k] >= 0) {
                const Lamp &l = _lamps[(size_t)slots[k]];
                if (l.icon != dv.slotIcon[k]) {
                    dv.slotIcon[k] = l.icon;
                    lv_img_set_src(dv.slot[k], Telltales::iconImage(l.icon));
                }
                want = l.lit ? Telltales::toneRgb(l.tone) : UI_LAMP_OFF;
                if (lv_obj_get_x(dv.slot[k]) != x0 + (int)k * 28)
                    lv_obj_set_x(dv.slot[k], x0 + (int)k * 28);
            }
            setLamp(dv.slot[k], dv.slotRgb[k], want);
        }
    }
    for (int t = 0; t < 2; t++) {
        uint32_t want = dv.ghosts ? UI_LAMP_OFF : LAMP_HIDDEN;
        if (_lamps.iconState(t ? ICON_TURN_R : ICON_TURN_L, rgb, lit) && lit) want = rgb;
        setLamp(dv.turn[t], dv.turnRgb[t], want);
    }

    const struct { lv_obj_t *img; uint32_t *cache; uint8_t icon; } marks[2] = {
        {dv.fuelIcon, &dv.fuelRgb, ICON_FUEL}, {dv.tempIcon, &dv.tempRgb, ICON_COOLANT}};
    for (const auto &mk : marks) {
        uint32_t want = uiMuted();
        if (_lamps.iconState(mk.icon, rgb, lit) && lit) want = rgb;
        setLamp(mk.img, *mk.cache, want);
    }

    if (dv.arrows && _tickArrows != dv.arrowsShown) {
        dv.arrowsShown = _tickArrows;
        lv_label_set_text(dv.arrows, arrowsText(_tickArrows, true));
    }

    if (dv.shift) {
        MetricSample s{};
        float rpm = 0;
        if (sampleOnce(dv.rpmMetric, lerp, s) && (s.flags & METRIC_FLAG_VALID) && !s.stale)
            rpm = s.raw;
        const bool over  = rpm >= dv.shiftRpm;
        const bool flash = ((now / 60) & 1) == 0;
        const ThemeDef &th = Themes.active();
        const uint32_t kLed[5] = {th.shiftLo, th.shiftLo, th.shiftMid,
                                  th.shiftMid, th.shiftHi};
        for (int k = 0; k < 5; k++) {
            const float at = dv.shiftStart + (dv.shiftRpm - dv.shiftStart) * k / 4.0f;
            const uint32_t want = over ? (flash ? th.shiftHi : th.shiftOff)
                                       : (rpm >= at ? kLed[k] : th.shiftOff);
            if (want != dv.ledRgb[k]) {
                dv.ledRgb[k] = want;
                lv_obj_set_style_bg_color(dv.led[k], lv_color_hex(want), 0);
            }
        }
        if (dv.gearBox) {
            const uint32_t want = (over && flash) ? th.shiftHi : 0;
            if (want != dv.gearRgb) {
                dv.gearRgb = want;
                if (want) {
                    lv_obj_set_style_text_color(dv.gearBox, lv_color_hex(want), 0);
                } else {
                    for (auto &b : _screens[dv.screen].bindings)
                        if (b.valueLabel == dv.gearBox)
                            lv_obj_set_style_text_color(dv.gearBox, b.normalColor, 0);
                }
            }
        }
    }
}

/* ---- diagnostics --------------------------------------------------------- */

void UIBuilder::updateDiag() {
    LinkStats st = Telemetry.stats();
    const bool up = Telemetry.linkUp();
    char buf[28];

    setLabelText(_diagVals[0], _diagLast[0], sizeof(_diagLast[0]), up ? "UP" : "DOWN");
    const uint32_t rgb = up ? uiOk() : uiCrit();
    if (rgb != _diagUpRgb) {                       // a colour set is a label drawn
        _diagUpRgb = rgb;
        lv_obj_set_style_text_color(_diagVals[0], lv_color_hex(rgb), 0);
    }

    snprintf(buf, sizeof(buf), "%d pkt/s", (int)st.packetsPerSecond);
    setLabelText(_diagVals[1], _diagLast[1], sizeof(_diagLast[1]), buf);
    snprintf(buf, sizeof(buf), "%u", st.packetsDropped);
    setLabelText(_diagVals[2], _diagLast[2], sizeof(_diagLast[2]), buf);
    snprintf(buf, sizeof(buf), "%u", st.lastSequenceId);
    setLabelText(_diagVals[3], _diagLast[3], sizeof(_diagLast[3]), buf);
    snprintf(buf, sizeof(buf), "%u KB", ESP.getFreeHeap() / 1024);
    setLabelText(_diagVals[4], _diagLast[4], sizeof(_diagLast[4]), buf);

    const uint32_t psk = ESP.getFreePsram() / 1024;
    if (psk) snprintf(buf, sizeof(buf), "%u KB", psk);
    else     strlcpy(buf, "NONE", sizeof(buf));
    setLabelText(_diagVals[5], _diagLast[5], sizeof(_diagLast[5]), buf);

    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    snprintf(buf, sizeof(buf), "%u/%uK",
             (unsigned)((mon.total_size - mon.free_size) / 1024),
             (unsigned)(mon.total_size / 1024));
    setLabelText(_diagVals[6], _diagLast[6], sizeof(_diagLast[6]), buf);

    char scan[24];
    Button.scanState(scan, sizeof(scan));
    setLabelText(_diagVals[7], _diagLast[7], sizeof(_diagLast[7]), scan);

    char t[36];
    snprintf(t, sizeof(t), "r%d,%d  %d,%d  max%d,%d %s",
             Touch.ctrlX(), Touch.ctrlY(), Touch.rawX(), Touch.rawY(),
             Touch.seenMaxX(), Touch.seenMaxY(), Touch.lastGesture());
    setLabelText(_diagTouch, _diagTouchLast, sizeof(_diagTouchLast), t);
}

/* ---- navigation / gestures / touch -------------------------------------- */

/** The path the slide's easing takes, on even pixels only: see coverOutgoing. */
static lv_anim_path_cb_t s_slidePath = lv_anim_path_ease_out;
static int32_t evenPath(const lv_anim_t *a) { return s_slidePath(a) & ~1; }

/**
 * @brief While a page slides over another, LVGL draws both wherever either
 *        moves - and the one underneath is hidden there: all that changes from
 *        a frame to the next lies under the incoming page. An empty box on top
 *        of the outgoing one says so when LVGL asks what covers an area, and
 *        it starts drawing that page there: with nothing. (Even pixels: the
 *        areas are widened to them, and one column of the outgoing page beside
 *        the edge would have all of it drawn.)
 */
void UIBuilder::coverOutgoing(lv_obj_t *root) {
    // Making it is no reason to draw the page once more (but what else on the
    // page waits to be laid out is).
    lv_disp_t *d = lv_disp_get_default();
    lv_obj_update_layout(root);
    lv_disp_enable_invalidation(d, false);
    _shutter = makeBox(root, LCD_WIDTH, LCD_HEIGHT);
    lv_obj_set_style_bg_opa(_shutter, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(_shutter, [](lv_event_t *e) {
        lv_cover_check_info_t *info = (lv_cover_check_info_t *)lv_event_get_param(e);
        const lv_disp_t *dp = lv_disp_get_default();
        // Only for the page that is going (a slide may be cut short by the
        // next, and this page be the one on show for a frame).
        const bool going = dp->prev_scr && dp->prev_scr != dp->act_scr &&
                           lv_obj_get_screen(lv_event_get_target(e)) == dp->prev_scr;
        info->res = going && _lv_area_is_in(info->area, &dp->act_scr->coords, 0) ? LV_COVER_RES_COVER
                                                                                 : LV_COVER_RES_NOT_COVER;
    }, LV_EVENT_COVER_CHECK, nullptr);
    lv_obj_update_layout(root);
    lv_disp_enable_invalidation(d, true);
}

void UIBuilder::uncoverOutgoing() {
    if (_shutter) lv_obj_del(_shutter);
    _shutter = nullptr;
}

void UIBuilder::loadScreen(size_t idx, bool forward) {
    // A change of page takes hold at its animation's first step, the next
    // frame's. Asked for the page before while it waits, LVGL takes it for one
    // that is up already and does nothing: the other came up all the same, with
    // nothing here writing to it. So let it begin.
    if (lv_disp_get_default()->scr_to_load) lv_anim_refr_now();
    const uint32_t ms = Config.swipeAnimMs();
    const char *style = Config.swipeAnimStyle();
    lv_scr_load_anim_t anim;
    if (!strcmp(style, "none"))      anim = LV_SCR_LOAD_ANIM_NONE;
    else if (!strcmp(style, "fade")) anim = LV_SCR_LOAD_ANIM_FADE_ON;
    else if (!strcmp(style, "move"))
        anim = forward ? LV_SCR_LOAD_ANIM_MOVE_LEFT : LV_SCR_LOAD_ANIM_MOVE_RIGHT;
    else
        anim = forward ? LV_SCR_LOAD_ANIM_OVER_LEFT : LV_SCR_LOAD_ANIM_OVER_RIGHT;

    for (auto &b : _screens[idx].bindings) {
        MetricSample s{};
        const bool ok = Telemetry.sample(b.metricId, 1.0f, s);
        if (b.counts) s.asCount();
        const bool usable = ok && (s.flags & METRIC_FLAG_VALID) && !s.stale;
        renderBinding(b, s.value, usable, s.peak);
    }

    uncoverOutgoing();                       // a slide cut short by this one
    lv_obj_t *outgoing = _screens[_active].scr, *under = _screens[_active].root;
    _active      = idx;
    if (_screens[idx].dash >= 0)
        updateDash(_dash[_screens[idx].dash], Config.lerpSpeed(), millis());
    if (_screens[idx].health >= 0) {
        HealthView &hv = _healths[_screens[idx].health];
        hv.lastMs = 0;
        healthUpdate(hv, millis(), Units.speedUnit() == SpeedUnit::Mph, Units.tempUnit() == TempUnit::Fahrenheit);
    }
    if (_screens[idx].race >= 0) {
        updateRace(_races[_screens[idx].race], Config.lerpSpeed(), millis());
        runCanvasAnims(_races[_screens[idx].race]);
    }
    updateTelltaleStrip();
    _busySinceMs = millis();
    _busyMs      = (anim == LV_SCR_LOAD_ANIM_NONE) ? 0 : ms + 40;
    lv_scr_load_anim(_screens[idx].scr, anim,
                     anim == LV_SCR_LOAD_ANIM_NONE ? 0 : ms, 0, false);

    s_slidePath = easingFromName(Config.swipeEasing());
    const bool fades = anim == LV_SCR_LOAD_ANIM_FADE_ON;
    if (lv_anim_t *a = lv_anim_get(_screens[idx].scr, nullptr)) a->path_cb = fades ? s_slidePath : evenPath;
    if (lv_anim_t *a = lv_anim_get(outgoing, nullptr))          a->path_cb = fades ? s_slidePath : evenPath;
    if (outgoing != _screens[idx].scr &&
        (anim == LV_SCR_LOAD_ANIM_OVER_LEFT || anim == LV_SCR_LOAD_ANIM_OVER_RIGHT)) coverOutgoing(under);
}

size_t UIBuilder::swipeStep(size_t from, int dir) const {
    const size_t n = _screens.size();
    bool any = false;
    for (const auto &s : _screens) any |= s.inSwipe;
    for (size_t k = 1; k < n; k++) {
        const size_t i = dir > 0 ? (from + k) % n : (from + n - k) % n;
        if (!any || _screens[i].inSwipe) return i;
    }
    return from;
}

void UIBuilder::nextScreen() {
    if (_calActive) { cancelTouchCalibration(); return; }
    if (_configActive || _screens.size() < 2) return;
    const size_t to = swipeStep(_active, 1);
    if (to == _active) return;
    _auto.swiped();
    loadScreen(to, true);
}

void UIBuilder::prevScreen() {
    if (_calActive) { cancelTouchCalibration(); return; }
    if (_configActive || _screens.size() < 2) return;
    const size_t to = swipeStep(_active, -1);
    if (to == _active) return;
    _auto.swiped();
    loadScreen(to, false);
}

bool UIBuilder::tapPage() {
    if (_configActive || _screens.empty()) return false;
    const int h = _screens[_active].health;
    return h >= 0 && healthTap(_healths[h]);
}

void UIBuilder::onTap(int16_t x, int16_t y) {
    if (_configActive || _calActive || _screens.empty()) return;

    // 1. On the DIAGNOSTICS screen, tapping the top-right theme badge cycles themes!
    if (_diagIndex >= 0 && (size_t)_diagIndex == _active && _diagThemeBtn) {
        lv_area_t ba;
        lv_obj_get_coords(_diagThemeBtn, &ba);
        if (x >= ba.x1 - 6 && x <= ba.x2 + 6 && y >= ba.y1 - 6 && y <= ba.y2 + 6) {
            cycleThemeWithToast();
            return;
        }
    }

    // 2. Tapping the bottom page-dot bar jumps directly to that screen!
    if (y >= LCD_HEIGHT - 24 && _screens.size() >= 2) {
        std::vector<size_t> sw;
        for (size_t i = 0; i < _screens.size(); i++)
            if (_screens[i].inSwipe) sw.push_back(i);
        if (sw.size() >= 2 && sw.size() <= MAX_DOTS) {
            const int rowW = ((int)sw.size() - 1) * 12 + 12;
            const int rx0  = (LCD_WIDTH - rowW) / 2;
            if (x >= rx0 - 12 && x <= rx0 + rowW + 12) {
                const int slot = constrain((x - rx0 + 6) / 12, 0, (int)sw.size() - 1);
                const size_t target = sw[(size_t)slot];
                if (target != _active) {
                    _auto.swiped();
                    loadScreen(target, target > _active);
                }
                return;
            }
        }
    }

    // 3. The engine map turns to its next layer.
    ScreenDef &sd = _screens[_active];
    if (tapPage()) return;

    // 4. Tapping a motorsport tile cycles LIVE -> MAX -> MIN on that tile!
    for (auto &b : sd.bindings) {
        if (!b.card || b.fmt == ValueFmt::Gear) continue;
        lv_area_t ca;
        lv_obj_get_coords(b.card, &ca);
        if (x >= ca.x1 && x <= ca.x2 && y >= ca.y1 && y <= ca.y2) {
            b.viewMode = (b.viewMode == TileMode::Live) ? TileMode::Max
                       : (b.viewMode == TileMode::Max)  ? TileMode::Min
                                                        : TileMode::Live;
            if (b.modeLabel) {
                if (b.viewMode == TileMode::Live) {
                    lv_obj_add_flag(b.modeLabel, LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_label_set_text(b.modeLabel, b.viewMode == TileMode::Max ? "MAX" : "MIN");
                    lv_obj_set_style_text_color(b.modeLabel, lv_color_hex(uiAccent()), 0);
                    lv_obj_clear_flag(b.modeLabel, LV_OBJ_FLAG_HIDDEN);
                }
            }
            b.readsAs = NAN;
            MetricSample s{};
            const bool ok = Telemetry.peek(b.metricId, s);
            if (b.counts) s.asCount();
            renderBinding(b, s.value, ok && (s.flags & METRIC_FLAG_VALID) && !s.stale, s.peak);
            return;
        }
    }

    // 4. Fallback: toggle global peak badges (classic behaviour).
    togglePeaks();
}

void UIBuilder::togglePeaks() {
    if (_configActive) return;
    _peaksShown = !_peaksShown;
    for (auto &sd : _screens)
        for (auto &b : sd.bindings)
            if (b.peakLabel) {
                if (_peaksShown) lv_obj_clear_flag(b.peakLabel, LV_OBJ_FLAG_HIDDEN);
                else             lv_obj_add_flag(b.peakLabel, LV_OBJ_FLAG_HIDDEN);
            }
    showToast(_peaksShown ? "PEAKS ON" : "PEAKS OFF");
}

void UIBuilder::cycleNightOverride() {
    if (_configActive) return;
    _manualTheme = false;
    switch (_nightOverride) {
        case NightOverride::Auto:
            _nightOverride = NightOverride::ForceDay;
            showToast("DAY MODE");
            break;
        case NightOverride::ForceDay:
            _nightOverride = NightOverride::ForceNight;
            showToast("NIGHT MODE");
            break;
        default:
            _nightOverride = NightOverride::Auto;
            showToast("AUTO DAY/NIGHT");
            break;
    }
}

void UIBuilder::cycleThemeWithToast() {
    const ThemeDef &t = Themes.cycleNext();
    _manualTheme = true;
    applyActiveTheme();
    String msg = String("THEME: ") + t.name;
    msg.toUpperCase();
    showToast(msg.c_str());
}

void UIBuilder::resetPeaksWithToast() {
    if (_configActive) return;
    Telemetry.resetPeaks();
    for (auto &sd : _screens) {
        for (auto &b : sd.bindings) {
            b.minSeen = INFINITY;
            b.maxSeen = -INFINITY;
            b.viewMode = TileMode::Live;
            if (b.modeLabel) lv_obj_add_flag(b.modeLabel, LV_OBJ_FLAG_HIDDEN);
            b.lastPeakText[0] = '\0';
            b.readsAs         = NAN;
        }
    }
    showToast("PEAKS RESET");
}

/* ---- toast ---------------------------------------------------------------- */

void UIBuilder::toastTimerCb(lv_timer_t *t) {
    auto *self = static_cast<UIBuilder *>(t->user_data);
    if (self->_toast) { lv_obj_del(self->_toast); self->_toast = nullptr; }
    self->_toastTimer = nullptr;
}

void UIBuilder::showToast(const char *text) {
    if (_toast)      { lv_obj_del(_toast);      _toast = nullptr; }
    if (_toastTimer) { lv_timer_del(_toastTimer); _toastTimer = nullptr; }

    _toast = lv_obj_create(lv_layer_top());
    lv_obj_set_size(_toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(_toast, 14, 0);
    lv_obj_set_style_pad_ver(_toast, 6, 0);
    lv_obj_set_style_radius(_toast, uiThemeRadius(), 0);
    lv_obj_set_style_bg_color(_toast, lv_color_hex(uiPanel()), 0);
    lv_obj_set_style_bg_opa(_toast, LV_OPA_90, 0);
    lv_obj_set_style_border_width(_toast, 1, 0);
    lv_obj_set_style_border_color(_toast, lv_color_hex(uiAccent()), 0);
    lv_obj_clear_flag(_toast, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(_toast, LV_ALIGN_TOP_MID, 0, 30);

    lv_obj_t *l = lv_label_create(_toast);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, fontForSize(16, false), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(uiText()), 0);
    lv_obj_center(l);

    _toastTimer = lv_timer_create(toastTimerCb, 1300, this);
    lv_timer_set_repeat_count(_toastTimer, 1);
}

/* ---- boot motorsport self-test sweep ------------------------------------- */

void UIBuilder::sweepExecCb(void *var, int32_t v) {
    auto *self = static_cast<UIBuilder *>(var);
    ScreenDef &sd = self->_screens[self->_active];
    char buf[28];
    const float frac = v / 1000.0f;
    for (auto &b : sd.bindings) {
        if (b.fmt == ValueFmt::Gear) continue;
        float fake = b.minV + (b.maxV - b.minV) * frac;
        self->setGaugeValue(b, fake);
        if (b.valueLabel) {
            formatBinding(b, fake, buf, sizeof(buf));
            if ((b.kind == WidgetKind::TextRow || b.inlineUnits) && b.units.length()) {
                char wu[36];
                NumLine(wu, sizeof wu) << buf << " " << b.units.c_str();
                setLabelText(b.valueLabel, b.lastText, sizeof(b.lastText), wu);
            } else {
                setLabelText(b.valueLabel, b.lastText, sizeof(b.lastText), buf);
            }
            b.readsAs = NAN;
        }
    }
    if (sd.race >= 0) {
        RaceView &rv = self->_races[sd.race];
        if (rv.hasShift) {
            const float rpm = rv.shift.startRpm +
                              (rv.shift.redline - rv.shift.startRpm) * frac;
            updateShiftState(rv.shift, rpm, millis());
        }
        if (rv.hasStrip && rv.strip.obj)
            setStrip(rv.strip, rv.strip.minV + (rv.strip.maxV - rv.strip.minV) * frac);
    }
    if (sd.dash >= 0) {
        DashView &dv = self->_dash[sd.dash];
        if (dv.shift) {
            const ThemeDef &th = Themes.active();
            const uint32_t kLed[5] = {th.shiftLo, th.shiftLo, th.shiftMid, th.shiftMid, th.shiftHi};
            const int lit = (int)lroundf(frac * 5.0f);
            for (int k = 0; k < 5; k++) {
                const uint32_t want = k < lit ? kLed[k] : th.shiftOff;
                if (want == dv.ledRgb[k]) continue;
                dv.ledRgb[k] = want;
                lv_obj_set_style_bg_color(dv.led[k], lv_color_hex(want), 0);
            }
        }
    }
}

void UIBuilder::sweepReadyCb(lv_anim_t *a) {
    static_cast<UIBuilder *>(a->var)->_sweepActive = false;
}

void UIBuilder::startupSweep() {
    if (_screens.empty() || _screens[_active].bindings.empty()) return;
    _sweepActive = true;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, this);
    lv_anim_set_exec_cb(&a, sweepExecCb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, UI_SWEEP_UP_MS);
    lv_anim_set_playback_time(&a, UI_SWEEP_DOWN_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_ready_cb(&a, sweepReadyCb);
    lv_anim_start(&a);
}

/* ---- live theme & day/night application ---------------------------------- */

void UIBuilder::applyActiveTheme() {
    refreshThemeStyles();
    lv_obj_report_style_change(&_stCard);
    lv_obj_report_style_change(&_stAccentBar);
    lv_obj_report_style_change(&_stRule);
    lv_obj_report_style_change(&_stCaption);
    lv_obj_report_style_change(&_stUnit);
    lv_obj_report_style_change(&_stHeader);

    const ThemeDef &th = Themes.active();
    // Respect explicit custom day_bg/night_bg if user set one on oem_cyan,
    // otherwise use the selected theme's own engineered background!
    lv_color_t bg = lv_color_hex(th.bg);
    if (th.id == "oem_cyan") {
        bg = colorFromHex(_night ? Config.nightBg() : Config.dayBg(), bg);
    }

    for (auto &sd : _screens) {
        if (sd.scr) lv_obj_set_style_bg_color(sd.scr, bg, 0);
        if (sd.root && !sd.hasCustomBg) lv_obj_set_style_bg_color(sd.root, bg, 0);
        for (auto &b : sd.bindings) {
            if (!b.hasCustomColor) {
                b.normalColor = lv_color_hex(uiThemeColor(b.defaultRole));
            }
            if (!b.warn.hasCustomColor) b.warn.color = lv_color_hex(th.warn);
            if (!b.crit.hasCustomColor) b.crit.color = lv_color_hex(th.crit);
            onAlarmChanged(b);
            if (b.valueLabel && b.kind == WidgetKind::Arc)
                lv_obj_set_style_text_color(b.valueLabel, lv_color_hex(th.text), 0);
            if (b.peakLabel)
                lv_obj_set_style_text_color(b.peakLabel, lv_color_hex(th.accent), 0);
            if (b.modeLabel)
                lv_obj_set_style_text_color(b.modeLabel, lv_color_hex(th.accent), 0);
            if (b.subBadge)
                lv_obj_set_style_text_color(b.subBadge, lv_color_hex(th.textDim), 0);
        }
    }
    for (auto &dv : _dash)
        if (dv.arrows) lv_obj_set_style_text_color(dv.arrows, lv_color_hex(th.text), 0);

    if (_strip) {
        lv_obj_set_style_bg_color(_strip, lv_color_hex(th.panel), 0);
        lv_obj_set_style_border_color(_strip, lv_color_hex(th.border), 0);
        lv_obj_set_style_radius(_strip, th.radius, 0);
    }
    if (_diagThemeLbl) {
        lv_label_set_text(_diagThemeLbl, th.name.c_str());
        lv_obj_set_style_text_color(_diagThemeLbl, lv_color_hex(th.accent), 0);
    }
    if (lv_obj_t *act = lv_scr_act()) lv_obj_invalidate(act);
}

void UIBuilder::applyNight(bool night) {
    lv_theme_default_init(lv_disp_get_default(),
                          lv_palette_main(LV_PALETTE_CYAN),
                          lv_palette_main(LV_PALETTE_RED),
                          night, LV_FONT_DEFAULT);
    if (!_manualTheme) {
        Themes.select(night ? Config.themeNight() : Config.themeDay());
    }
    applyActiveTheme();
    Display.setBrightness(Config.backlightLevel(night));
}

/* ═════════════════════ touch calibration wizard ══════════════════════════ */

void UIBuilder::startTouchCalibration() {
    _calActive  = true;
    _calSinceMs = millis();
    hideOverlays();
    _calStep    = 0;

    if (!_calScreen) {
        _calScreen = lv_obj_create(nullptr);
        lv_obj_set_style_bg_color(_calScreen, lv_color_hex(uiBg()), 0);

        makeLabel(_calScreen, "TOUCH CALIBRATION", fontForSize(18, false),
                  lv_color_hex(uiAccent()), LV_ALIGN_TOP_MID, 0, 22);
        _calArrow = makeLabel(_calScreen, LV_SYMBOL_RIGHT,
                              &lv_font_montserrat_48, lv_color_hex(uiText()),
                              LV_ALIGN_CENTER, 0, -20);
        _calTitle = makeLabel(_calScreen, "", fontForSize(24, false),
                              lv_color_hex(uiText()), LV_ALIGN_CENTER, 0, 40);
        _calHint  = makeLabel(_calScreen, "", fontForSize(14, false),
                              lv_color_hex(uiMuted()), LV_ALIGN_BOTTOM_MID, 0, -24);
    }

    lv_label_set_text(_calArrow, LV_SYMBOL_RIGHT);
    lv_label_set_text(_calTitle, "Swipe LEFT to RIGHT");
    lv_label_set_text(_calHint, "one long swipe across the whole screen");
    lv_scr_load(_calScreen);
    Touch.beginCalibration();
}

void UIBuilder::cancelTouchCalibration() {
    if (!_calActive) return;
    _calActive = false;
    Touch.endCalibration();
    leaveCalibration();
    showToast("TOUCH NOT CALIBRATED");
}

void UIBuilder::leaveCalibration() {
    if (_configActive) showConfigScreen(_cfgSsid.c_str(), _cfgIp.c_str());
    else if (!_screens.empty()) lv_scr_load(_screens[_active].scr);
}

void UIBuilder::onCalibrationDrag(int16_t dxRaw, int16_t dyRaw) {
    if (!_calActive) return;

    const float len = sqrtf((float)dxRaw * dxRaw + (float)dyRaw * dyRaw);
    if (len < 30.0f) {
        lv_label_set_text(_calHint, "too short - swipe further");
        return;
    }

    if (_calStep == 0) {
        _calHdx = dxRaw;
        _calHdy = dyRaw;
        _calStep = 1;
        lv_label_set_text(_calArrow, LV_SYMBOL_DOWN);
        lv_label_set_text(_calTitle, "Swipe TOP to BOTTOM");
        lv_label_set_text(_calHint, "one long swipe down the whole screen");
        return;
    }

    TouchCal c;
    const float hLen = sqrtf((float)_calHdx * _calHdx + (float)_calHdy * _calHdy);
    c.hx    = _calHdx / hLen;
    c.hy    = _calHdy / hLen;
    c.vx    = dxRaw / len;
    c.vy    = dyRaw / len;
    c.hLen  = hLen;
    c.vLen  = len;
    c.valid = true;

    Touch.setCalibration(c);
    Touch.endCalibration();
    Config.saveTouchCal(c);

    _calActive = false;
    lv_label_set_text(_calArrow, LV_SYMBOL_OK);
    lv_label_set_text(_calTitle, "Calibrated");
    lv_label_set_text(_calHint, "swipes should work now");
    showToast("TOUCH CALIBRATED");

    lv_timer_t *t = lv_timer_create([](lv_timer_t *tm) {
        static_cast<UIBuilder *>(tm->user_data)->leaveCalibration();
        lv_timer_del(tm);
    }, 1200, this);
    lv_timer_set_repeat_count(t, 1);
}

/* ═══════════════════ colour, theme & config AP screens ═══════════════════ */

void UIBuilder::previewTimerCb(lv_timer_t *t) {
    auto *self = static_cast<UIBuilder *>(t->user_data);
    self->_previewTimer = nullptr;
    if (self->_configActive && !self->_calActive)
        self->showConfigScreen(self->_cfgSsid.c_str(), self->_cfgIp.c_str());
}

void UIBuilder::showColorPreview() {
    if (!_previewScreen) {
        _previewScreen = lv_obj_create(nullptr);
        lv_obj_set_style_bg_color(_previewScreen, lv_color_hex(UI_BG_DAY), 0);

        makeLabel(_previewScreen, "COLOUR CALIBRATION", fontForSize(18, false),
                  lv_color_hex(UI_ACCENT), LV_ALIGN_TOP_MID, 0, 10);

        struct Sw { uint32_t rgb; const char *tag; };
        static const Sw sw[] = {
            {0xFF0000,"R"},{0x00FF00,"G"},{0x0000FF,"B"},
            {0x00FFFF,"C"},{0xFF00FF,"M"},{0xFFFF00,"Y"},{0xFFFFFF,"W"},
        };
        const int n = 7, w = 58, gap = 8;
        const int x0 = (LCD_WIDTH - (n * w + (n - 1) * gap)) / 2;
        for (int i = 0; i < n; i++) {
            lv_obj_t *b = lv_obj_create(_previewScreen);
            lv_obj_set_size(b, w, 60);
            lv_obj_set_pos(b, x0 + i * (w + gap), 40);
            lv_obj_set_style_bg_color(b, lv_color_hex(sw[i].rgb), 0);
            lv_obj_set_style_border_width(b, 0, 0);
            lv_obj_set_style_radius(b, 4, 0);
            lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *tg = lv_label_create(b);
            lv_label_set_text(tg, sw[i].tag);
            lv_obj_set_style_text_color(tg, lv_color_black(), 0);
            lv_obj_center(tg);
        }

        const int steps = 12, sw2 = 34;
        const int gx = (LCD_WIDTH - steps * sw2) / 2;
        for (int i = 0; i < steps; i++) {
            const uint8_t v = (uint8_t)(255 * i / (steps - 1));
            lv_obj_t *b = lv_obj_create(_previewScreen);
            lv_obj_set_size(b, sw2, 52);
            lv_obj_set_pos(b, gx + i * sw2, 118);
            lv_obj_set_style_bg_color(b, lv_color_make(v, v, v), 0);
            lv_obj_set_style_border_width(b, 0, 0);
            lv_obj_set_style_radius(b, 0, 0);
            lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        }

        makeLabel(_previewScreen, "grey ramp - pull a channel down until it looks neutral",
                  fontForSize(14, false), lv_color_hex(UI_MUTED),
                  LV_ALIGN_TOP_MID, 0, 180);
        makeLabel(_previewScreen, "SAMPLE 8888", fontForSize(32, true),
                  lv_color_hex(UI_TEXT), LV_ALIGN_BOTTOM_MID, 0, -14);
    }

    lv_scr_load(_previewScreen);
    if (_previewTimer) lv_timer_del(_previewTimer);
    _previewTimer = lv_timer_create(previewTimerCb, 6000, this);
    lv_timer_set_repeat_count(_previewTimer, 1);
}

void UIBuilder::showThemePreview(const char *themeId) {
    if (!Themes.select(themeId)) return;
    _manualTheme = true;
    applyActiveTheme();
    if (_configActive && !_calActive && !_screens.empty()) {
        lv_scr_load(_screens[_active].scr);
        if (_previewTimer) lv_timer_del(_previewTimer);
        _previewTimer = lv_timer_create(previewTimerCb, 5000, this);
        lv_timer_set_repeat_count(_previewTimer, 1);
    }
}

void UIBuilder::showConfigScreen(const char *ssid, const char *ip) {
    _configActive = true;
    hideOverlays();
    _cfgSsid = ssid;
    _cfgIp   = ip;

    if (_configScreen) {
        if (lv_scr_act() != _configScreen)
            lv_scr_load_anim(_configScreen, LV_SCR_LOAD_ANIM_FADE_ON, 250, 0, false);
        return;
    }

    // Rectangular 480x272 motorsport portal screen (built once, zero heap leak)
    lv_obj_t *scr = lv_obj_create(nullptr);
    _configScreen = scr;
    lv_obj_set_style_bg_color(scr, lv_color_hex(uiBg()), 0);

    lv_obj_t *card = makeCardStyled(scr, &_stCard, &_stAccentBar,
                                    32, 24, LCD_WIDTH - 64, LCD_HEIGHT - 48);

    lv_obj_t *spin = lv_spinner_create(card, 1800, 48);
    lv_obj_set_size(spin, 76, 76);
    lv_obj_align(spin, LV_ALIGN_LEFT_MID, 28, 0);
    lv_obj_set_style_arc_width(spin, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spin, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spin, lv_color_hex(uiLineSoft()), LV_PART_MAIN);
    lv_obj_set_style_arc_color(spin, lv_color_hex(uiAccent()), LV_PART_INDICATOR);

    makeLabel(card, LV_SYMBOL_WIFI, &lv_font_montserrat_24,
              lv_color_hex(uiAccent()), LV_ALIGN_LEFT_MID, 54, 0);

    makeLabel(card, "GAUGE STUDIO", fontForSize(28, false),
              lv_color_hex(uiText()), LV_ALIGN_TOP_LEFT, 132, 28);
    makeCaptionStyled(card, &_stCaption, "WI-FI ACCESS POINT",
                      LV_ALIGN_TOP_LEFT, 132, 66);
    makeLabel(card, ssid, fontForSize(20, false),
              lv_color_hex(uiText()), LV_ALIGN_TOP_LEFT, 132, 84);

    makeCaptionStyled(card, &_stCaption, "OPEN IN BROWSER",
                      LV_ALIGN_TOP_LEFT, 132, 118);
    char url[48];
    snprintf(url, sizeof(url), "http://%s", ip);
    makeLabel(card, url, fontForSize(24, false),
              lv_color_hex(uiAccent()), LV_ALIGN_TOP_LEFT, 132, 136);

    char hold[40];
    snprintf(hold, sizeof(hold), "Hold %us to apply & reboot",
             (unsigned)(GESTURE_HOLD_CONFIG_MS / 1000));
    makeLabel(card, hold, fontForSize(14, false),
              lv_color_hex(uiDim()), LV_ALIGN_BOTTOM_RIGHT, -16, -12);

    lv_scr_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_ON, 250, 0, false);
}
