/**
 * @file Theme.cpp
 * @ingroup ui
 * @brief Runtime motorsport theme engine implementation.
 */
#include "Theme.h"

#include <LittleFS.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Palette.h"
#include "RaceFonts.h"

ThemeManager Themes;

/* ─────────────────────────── hex helpers ────────────────────────────────── */

static uint32_t parseHex24(const char *s, uint32_t fallback) {
    if (!s) return fallback;
    if (s[0] == '#') s++;
    if (strlen(s) < 6) return fallback;
    for (int i = 0; i < 6; i++) {
        if (!isxdigit((unsigned char)s[i])) return fallback;
    }
    return (uint32_t)strtoul(s, nullptr, 16) & 0xFFFFFFu;
}

static void fmtHex24(uint32_t rgb, char out[8]) {
    snprintf(out, 8, "#%06X", (unsigned)(rgb & 0xFFFFFFu));
}

static bool validThemeId(const char *id) {
    if (!id || !id[0]) return false;
    const size_t n = strlen(id);
    if (n > 28) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = id[i];
        if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
    }
    return true;
}

/* ─────────────────────────── shipped themes ─────────────────────────────── */

static ThemeDef makeBuiltin(size_t idx) {
    ThemeDef t;
    t.builtin = true;
    switch (idx) {
        case 0: // Race (AiM / MoTeC high-contrast dark, default day theme)
            t.id             = "race";
            t.name           = "Race (AiM / MoTeC)";
            t.bg             = 0x05070A;
            t.bgGrad         = 0x05070A;
            t.surface        = 0x0D1117;
            t.surfaceLow     = 0x0D1117;
            t.panel          = 0x090C11;
            t.border         = 0x354250;
            t.borderSoft     = 0x222B36;
            t.text           = 0xF5F9FC;
            t.textDim        = 0xC8D2D8;
            t.muted          = UI_MUTED;      // 0x9AA7B0
            t.dim            = UI_DIM;        // 0x5A6870
            t.accent         = 0xFF2A1A;      // Motorsport Red
            t.accentAlt      = 0xFF9E00;      // Motorsport Amber
            t.ok             = UI_OK;         // 0x69F0AE
            t.warn           = UI_WARN;       // 0xFFC400
            t.warnText       = 0x080A0D;
            t.crit           = UI_CRIT;       // 0xFF1744
            t.critText       = 0xFFFFFF;
            t.shiftLo        = 0x00E676;
            t.shiftMid       = 0xFFB300;
            t.shiftHi        = 0xFF1744;
            t.shiftOff       = 0x1A1F27;
            t.lampOff        = UI_LAMP_OFF;   // 0x1A2A33
            t.radius         = 4;
            t.borderWidth    = 1;
            t.flat           = true;
            t.accentBar      = false;
            t.warnFill       = true;
            t.motorsportFont = true;
            break;

        case 1: // Night (low-glare deep black + warm amber/red only)
            t.id             = "night";
            t.name           = "Night (Low Glare Amber)";
            t.bg             = 0x000000;
            t.bgGrad         = 0x000000;
            t.surface        = 0x090501;
            t.surfaceLow     = 0x090501;
            t.panel          = 0x060300;
            t.border         = 0x522E08;
            t.borderSoft     = 0x361E05;
            t.text           = 0xFFA733;
            t.textDim        = 0xD9821E;
            t.muted          = 0xA86418;
            t.dim            = 0x5C350B;
            t.accent         = 0xFF8C1A;
            t.accentAlt      = 0xFF5722;
            t.ok             = 0x69F0AE;
            t.warn           = 0xFFB300;
            t.warnText       = 0x080400;
            t.crit           = 0xFF1744;
            t.critText       = 0xFFFFFF;
            t.shiftLo        = 0xFFA733;
            t.shiftMid       = 0xFF6D00;
            t.shiftHi        = 0xFF1744;
            t.shiftOff       = 0x260F08;
            t.lampOff        = 0x1E1208;
            t.radius         = 4;
            t.borderWidth    = 1;
            t.flat           = true;
            t.accentBar      = false;
            t.warnFill       = true;
            t.motorsportFont = true;
            break;

        case 2: // Subaru WR Blue (graphite + WR-blue left stripe)
            t.id             = "subaru_blue";
            t.name           = "Subaru WR Blue";
            t.bg             = 0x0E1219;
            t.bgGrad         = 0x080B10;
            t.surface        = 0x161D28;
            t.surfaceLow     = 0x121822;
            t.panel          = 0x101620;
            t.border         = 0x2D3C54;
            t.borderSoft     = 0x222E42;
            t.text           = 0xF4F7FC;
            t.textDim        = 0xC6D2E4;
            t.muted          = 0x8FA2BE;
            t.dim            = 0x51627A;
            t.accent         = 0x1E6BFF;
            t.accentAlt      = 0x00D4FF;
            t.ok             = 0x69F0AE;
            t.warn           = 0xFFC400;
            t.warnText       = 0x0A0E14;
            t.crit           = 0xFF1744;
            t.critText       = 0xFFFFFF;
            t.shiftLo        = 0x1E6BFF;
            t.shiftMid       = 0xFFB300;
            t.shiftHi        = 0xFF1744;
            t.shiftOff       = 0x1C2534;
            t.lampOff        = 0x1A2434;
            t.radius         = 5;
            t.borderWidth    = 1;
            t.flat           = true;
            t.accentBar      = true;
            t.warnFill       = true;
            t.motorsportFont = true;
            break;

        case 3: // MoTeC Classic (sharp corners, black + emerald/yellow/red bands)
            t.id             = "motec";
            t.name           = "MoTeC Classic";
            t.bg             = 0x000000;
            t.bgGrad         = 0x000000;
            t.surface        = 0x090E0B;
            t.surfaceLow     = 0x090E0B;
            t.panel          = 0x060A08;
            t.border         = 0x394D42;
            t.borderSoft     = 0x24332B;
            t.text           = 0xFFFFFF;
            t.textDim        = 0xD0DFD6;
            t.muted          = 0x7FA88E;
            t.dim            = 0x466150;
            t.accent         = 0x00E676;
            t.accentAlt      = 0xFFD600;
            t.ok             = 0x00E676;
            t.warn           = 0xFFD600;
            t.warnText       = 0x050806;
            t.crit           = 0xFF1744;
            t.critText       = 0xFFFFFF;
            t.shiftLo        = 0x00E676;
            t.shiftMid       = 0xFFD600;
            t.shiftHi        = 0xFF1744;
            t.shiftOff       = 0x17211B;
            t.lampOff        = 0x16221B;
            t.radius         = 2;
            t.borderWidth    = 1;
            t.flat           = true;
            t.accentBar      = false;
            t.warnFill       = true;
            t.motorsportFont = true;
            break;

        case 4: // Daylight (high-sun crisp white surface + jet-black digits)
            t.id             = "daylight";
            t.name           = "Daylight (Bright Sun)";
            t.bg             = 0xEDF1F5;
            t.bgGrad         = 0xE2E8F0;
            t.surface        = 0xFFFFFF;
            t.surfaceLow     = 0xF8FAFC;
            t.panel          = 0xE2E8F0;
            t.border         = 0x1E293B;
            t.borderSoft     = 0x334155;
            t.text           = 0x090D14;
            t.textDim        = 0x1E293B;
            t.muted          = 0x475569;
            t.dim            = 0x94A3B8;
            t.accent         = 0x0055FF;
            t.accentAlt      = 0x0284C7;
            t.ok             = 0x16A34A;
            t.warn           = 0xF59E0B;
            t.warnText       = 0x090D14;
            t.crit           = 0xDC2626;
            t.critText       = 0xFFFFFF;
            t.shiftLo        = 0x16A34A;
            t.shiftMid       = 0xF59E0B;
            t.shiftHi        = 0xDC2626;
            t.shiftOff       = 0xCBD5E1;
            t.lampOff        = 0xCBD5E1;
            t.radius         = 4;
            t.borderWidth    = 2;
            t.flat           = true;
            t.accentBar      = false;
            t.warnFill       = true;
            t.motorsportFont = true;
            break;

        default: // Reference Cyan (matches round screen's exact Palette.h)
            t.id             = "oem_cyan";
            t.name           = "Reference Cyan";
            t.bg             = UI_BG_DAY;
            t.bgGrad         = UI_BG_GRAD;
            t.surface        = UI_CARD;
            t.surfaceLow     = UI_CARD_LOW;
            t.panel          = UI_PANEL;
            t.border         = UI_LINE;
            t.borderSoft     = UI_LINE_SOFT;
            t.text           = UI_TEXT;
            t.textDim        = UI_TEXT_DIM;
            t.muted          = UI_MUTED;
            t.dim            = UI_DIM;
            t.accent         = UI_ACCENT;
            t.accentAlt      = UI_ACCENT_ALT;
            t.ok             = UI_OK;
            t.warn           = UI_WARN;
            t.warnText       = 0x080A0D;
            t.crit           = UI_CRIT;
            t.critText       = 0xFFFFFF;
            t.shiftLo        = UI_LAMP_GREEN;
            t.shiftMid       = UI_WARN;
            t.shiftHi        = UI_CRIT;
            t.shiftOff       = UI_LAMP_OFF;
            t.lampOff        = UI_LAMP_OFF;
            t.radius         = 8;
            t.borderWidth    = 1;
            t.flat           = false;
            t.accentBar      = false;
            t.warnFill       = false;
            t.motorsportFont = false;
            break;
    }
    return t;
}

static constexpr size_t NUM_BUILTINS = 6;

void ThemeManager::seedBuiltins() {
    _themes.clear();
    _themes.reserve(NUM_BUILTINS + 4);
    for (size_t i = 0; i < NUM_BUILTINS; i++) {
        _themes.push_back(makeBuiltin(i));
    }
    _activeIdx = 0;
}

void ThemeManager::begin(JsonVariantConst layoutThemes) {
    seedBuiltins();
    if (!LittleFS.exists("/themes")) LittleFS.mkdir("/themes");
    // Embedded themes in layout.json first, then standalone /themes/*.json files.
    if (layoutThemes.is<JsonArrayConst>()) {
        for (JsonObjectConst o : layoutThemes.as<JsonArrayConst>()) {
            String err;
            ThemeDef tmp;
            const char *id = o["id"] | "";
            if (!validThemeId(id)) continue;
            int idx = -1;
            for (size_t i = 0; i < _themes.size(); i++)
                if (_themes[i].id == id) { idx = (int)i; break; }
            if (idx >= 0) {
                tmp = _themes[idx];
                if (applyJsonToTheme(o, tmp, false, err)) {
                    if (tmp.builtin) tmp.overridden = true;
                    _themes[idx] = tmp;
                }
            } else if (_themes.size() < 20) {
                tmp = makeBuiltin(0);
                tmp.builtin = false;
                if (applyJsonToTheme(o, tmp, true, err)) _themes.push_back(tmp);
            }
        }
    }
    loadFromFs();
}

void ThemeManager::loadFromFs() {
    File dir = LittleFS.open("/themes");
    if (!dir || !dir.isDirectory()) return;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        if (f.isDirectory()) { f.close(); continue; }
        String nm = f.name();
        if (!nm.endsWith(".json")) { f.close(); continue; }
        JsonDocument doc;
        DeserializationError de = deserializeJson(doc, f);
        f.close();
        if (de || !doc.is<JsonObject>()) continue;
        JsonObjectConst o = doc.as<JsonObjectConst>();
        const char *id = o["id"] | "";
        if (!validThemeId(id)) continue;
        String err;
        int idx = -1;
        for (size_t i = 0; i < _themes.size(); i++)
            if (_themes[i].id == id) { idx = (int)i; break; }
        if (idx >= 0) {
            ThemeDef tmp = _themes[idx];
            if (applyJsonToTheme(o, tmp, false, err)) {
                if (tmp.builtin) tmp.overridden = true;
                _themes[idx] = tmp;
            }
        } else if (_themes.size() < 20) {
            ThemeDef tmp = makeBuiltin(0);
            tmp.builtin = false;
            if (applyJsonToTheme(o, tmp, true, err)) _themes.push_back(tmp);
        }
    }
    dir.close();
}

bool ThemeManager::select(const char *id) {
    if (id && id[0]) {
        for (size_t i = 0; i < _themes.size(); i++) {
            if (_themes[i].id == id) {
                _activeIdx = i;
                return true;
            }
        }
    }
    _activeIdx = 0;
    return false;
}

const ThemeDef &ThemeManager::cycleNext() {
    if (_themes.empty()) seedBuiltins();
    _activeIdx = (_activeIdx + 1) % _themes.size();
    return _themes[_activeIdx];
}

const ThemeDef *ThemeManager::find(const char *id) const {
    if (!id) return nullptr;
    for (const auto &t : _themes) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

bool ThemeManager::applyJsonToTheme(JsonObjectConst s, ThemeDef &d,
                                    bool allowNewId, String &err) {
    const char *id = s["id"] | d.id.c_str();
    if (!validThemeId(id)) {
        err = "Theme id must be 1-28 letters, digits, '_' or '-'";
        return false;
    }
    if (allowNewId) d.id = id;
    const char *nm = s["name"] | (const char *)nullptr;
    if (nm && nm[0]) d.name = String(nm).substring(0, 36);
    else if (!d.name.length()) d.name = d.id;

    auto col = [&](const char *k, uint32_t &field) {
        if (s[k].is<const char *>()) field = parseHex24(s[k].as<const char *>(), field);
    };
    col("bg",          d.bg);
    col("bg_grad",     d.bgGrad);
    col("surface",     d.surface);
    col("surface_low", d.surfaceLow);
    col("panel",       d.panel);
    col("border",      d.border);
    col("border_soft", d.borderSoft);
    col("text",        d.text);
    col("text_dim",    d.textDim);
    col("muted",       d.muted);
    col("dim",         d.dim);
    col("accent",      d.accent);
    col("accent_alt",  d.accentAlt);
    col("ok",          d.ok);
    col("warn",        d.warn);
    col("warn_text",   d.warnText);
    col("crit",        d.crit);
    col("crit_text",   d.critText);
    col("shift_lo",    d.shiftLo);
    col("shift_mid",   d.shiftMid);
    col("shift_hi",    d.shiftHi);
    col("shift_off",   d.shiftOff);
    col("lamp_off",    d.lampOff);

    if (!s["radius"].isNull())       d.radius       = (uint8_t)constrain((int)(s["radius"] | 4), 0, 16);
    if (!s["border_width"].isNull()) d.borderWidth  = (uint8_t)constrain((int)(s["border_width"] | 1), 0, 3);
    if (!s["flat"].isNull())         d.flat         = s["flat"] | true;
    if (!s["accent_bar"].isNull())   d.accentBar    = s["accent_bar"] | false;
    if (!s["warn_fill"].isNull())    d.warnFill     = s["warn_fill"] | true;
    if (s["font"].is<const char *>())
        d.motorsportFont = strcmp(s["font"].as<const char *>(), "clean") != 0;
    else if (!s["motorsport_font"].isNull())
        d.motorsportFont = s["motorsport_font"] | true;

    if (d.flat && s["surface_low"].isNull()) d.surfaceLow = d.surface;
    if (d.flat && s["bg_grad"].isNull())     d.bgGrad     = d.bg;
    return true;
}

bool ThemeManager::writeThemeFile(const ThemeDef &t) {
    if (!LittleFS.exists("/themes")) LittleFS.mkdir("/themes");
    const String path = String("/themes/") + t.id + ".json";
    const String tmp  = path + ".tmp";
    File f = LittleFS.open(tmp, "w");
    if (!f) return false;
    JsonDocument doc;
    themeToJson(t, doc.to<JsonObject>());
    const size_t exp = measureJson(doc);
    const size_t wr  = serializeJson(doc, f);
    f.close();
    if (!wr || wr != exp) {
        LittleFS.remove(tmp);
        return false;
    }
    if (!LittleFS.rename(tmp.c_str(), path.c_str())) {
        LittleFS.remove(path);
        if (!LittleFS.rename(tmp.c_str(), path.c_str())) return false;
    }
    return true;
}

bool ThemeManager::saveTheme(JsonObjectConst src, String &err) {
    if (_themes.empty()) seedBuiltins();
    const char *id = src["id"] | "";
    if (!validThemeId(id)) {
        err = "Theme id must be 1-28 letters, digits, '_' or '-'";
        return false;
    }
    int idx = -1;
    for (size_t i = 0; i < _themes.size(); i++)
        if (_themes[i].id == id) { idx = (int)i; break; }

    ThemeDef next = (idx >= 0) ? _themes[idx] : makeBuiltin(0);
    if (idx < 0) {
        if (_themes.size() >= 20) {
            err = "Maximum of 20 themes reached — delete one first";
            return false;
        }
        next.builtin    = false;
        next.overridden = false;
    }
    if (!applyJsonToTheme(src, next, idx < 0, err)) return false;
    if (next.builtin) next.overridden = true;

    if (!writeThemeFile(next)) {
        err = "Flash write failed while saving theme";
        return false;
    }
    if (idx >= 0) _themes[idx] = next;
    else          _themes.push_back(next);
    return true;
}

bool ThemeManager::deleteTheme(const char *id, String &err) {
    if (!validThemeId(id)) {
        err = "Invalid theme id";
        return false;
    }
    int idx = -1;
    for (size_t i = 0; i < _themes.size(); i++)
        if (_themes[i].id == id) { idx = (int)i; break; }
    if (idx < 0) {
        err = "Theme not found";
        return false;
    }

    const String path = String("/themes/") + id + ".json";
    if (LittleFS.exists(path)) LittleFS.remove(path);

    if (_themes[idx].builtin) {
        // Built-in themes reset cleanly back to factory defaults!
        for (size_t b = 0; b < NUM_BUILTINS; b++) {
            ThemeDef orig = makeBuiltin(b);
            if (orig.id == id) {
                _themes[idx] = orig;
                return true;
            }
        }
        err = "Built-in definition missing";
        return false;
    }

    const String curId = _themes[_activeIdx].id;
    _themes.erase(_themes.begin() + idx);
    select(curId.c_str());
    return true;
}

void ThemeManager::themeToJson(const ThemeDef &t, JsonObject o) {
    char hex[8];
    auto put = [&](const char *k, uint32_t v) { fmtHex24(v, hex); o[k] = hex; };
    o["id"]         = t.id;
    o["name"]       = t.name;
    o["builtin"]    = t.builtin;
    o["overridden"] = t.overridden;
    put("bg",          t.bg);
    put("bg_grad",     t.bgGrad);
    put("surface",     t.surface);
    put("surface_low", t.surfaceLow);
    put("panel",       t.panel);
    put("border",      t.border);
    put("border_soft", t.borderSoft);
    put("text",        t.text);
    put("text_dim",    t.textDim);
    put("muted",       t.muted);
    put("dim",         t.dim);
    put("accent",      t.accent);
    put("accent_alt",  t.accentAlt);
    put("ok",          t.ok);
    put("warn",        t.warn);
    put("warn_text",   t.warnText);
    put("crit",        t.crit);
    put("crit_text",   t.critText);
    put("shift_lo",    t.shiftLo);
    put("shift_mid",   t.shiftMid);
    put("shift_hi",    t.shiftHi);
    put("shift_off",   t.shiftOff);
    put("lamp_off",    t.lampOff);
    o["radius"]          = t.radius;
    o["border_width"]    = t.borderWidth;
    o["flat"]            = t.flat;
    o["accent_bar"]      = t.accentBar;
    o["warn_fill"]       = t.warnFill;
    o["font"]            = t.motorsportFont ? "motorsport" : "clean";
}

void ThemeManager::toJson(JsonArray arr) const {
    for (const auto &t : _themes) {
        themeToJson(t, arr.add<JsonObject>());
    }
}

void ThemeManager::customToJson(JsonArray arr) const {
    for (const auto &t : _themes) {
        if (!t.builtin || t.overridden) {
            themeToJson(t, arr.add<JsonObject>());
        }
    }
}

const lv_font_t *ThemeManager::font(int px, bool numericOnly) const {
    const bool ms = _themes.empty() ? true : _themes[_activeIdx].motorsportFont;
    if (ms) {
        if (numericOnly) {
            if (px >= 80) return &lv_font_rajdhani_96;
            if (px >= 54) return &lv_font_rajdhani_64;
        }
        if (px >= 38) return &lv_font_rajdhani_44;
        if (px >= 28) return &lv_font_rajdhani_32;
        if (px >= 21) return &lv_font_rajdhani_24;
        if (px >= 16) return &lv_font_rajdhani_18;
        return &lv_font_rajdhani_14;
    }
    struct { int sz; const lv_font_t *f; } table[] = {
        {12, &lv_font_montserrat_12}, {14, &lv_font_montserrat_14},
        {16, &lv_font_montserrat_16}, {20, &lv_font_montserrat_20},
        {24, &lv_font_montserrat_24}, {28, &lv_font_montserrat_28},
        {32, &lv_font_montserrat_32}, {40, &lv_font_montserrat_40},
        {48, &lv_font_montserrat_48},
    };
    const lv_font_t *best = table[0].f;
    int bestErr = 999;
    for (auto &e : table) {
        const int err = abs(e.sz - px);
        if (err < bestErr) { bestErr = err; best = e.f; }
    }
    return best;
}

/* ─────────────── Palette.h bridge for shared UI modules ────────────────── */

uint32_t uiThemeColor(uint8_t role) {
    if (Themes.all().empty()) {
        // Early fallback before ThemeManager::begin()
        static const ThemeDef def = makeBuiltin(0);
        switch ((UiRole)role) {
            case UiRole::Bg:         return def.bg;
            case UiRole::BgGrad:     return def.bgGrad;
            case UiRole::Surface:    return def.surface;
            case UiRole::SurfaceLow: return def.surfaceLow;
            case UiRole::Panel:      return def.panel;
            case UiRole::Border:     return def.border;
            case UiRole::BorderSoft: return def.borderSoft;
            case UiRole::Text:       return def.text;
            case UiRole::TextDim:    return def.textDim;
            case UiRole::Muted:      return def.muted;
            case UiRole::Dim:        return def.dim;
            case UiRole::Accent:     return def.accent;
            case UiRole::AccentAlt:  return def.accentAlt;
            case UiRole::Ok:         return def.ok;
            case UiRole::Warn:       return def.warn;
            case UiRole::WarnText:   return def.warnText;
            case UiRole::Crit:       return def.crit;
            case UiRole::CritText:   return def.critText;
            case UiRole::ShiftLo:    return def.shiftLo;
            case UiRole::ShiftMid:   return def.shiftMid;
            case UiRole::ShiftHi:    return def.shiftHi;
            case UiRole::ShiftOff:   return def.shiftOff;
            case UiRole::LampOff:    return def.lampOff;
        }
    }
    const ThemeDef &t = Themes.active();
    switch ((UiRole)role) {
        case UiRole::Bg:         return t.bg;
        case UiRole::BgGrad:     return t.bgGrad;
        case UiRole::Surface:    return t.surface;
        case UiRole::SurfaceLow: return t.surfaceLow;
        case UiRole::Panel:      return t.panel;
        case UiRole::Border:     return t.border;
        case UiRole::BorderSoft: return t.borderSoft;
        case UiRole::Text:       return t.text;
        case UiRole::TextDim:    return t.textDim;
        case UiRole::Muted:      return t.muted;
        case UiRole::Dim:        return t.dim;
        case UiRole::Accent:     return t.accent;
        case UiRole::AccentAlt:  return t.accentAlt;
        case UiRole::Ok:         return t.ok;
        case UiRole::Warn:       return t.warn;
        case UiRole::WarnText:   return t.warnText;
        case UiRole::Crit:       return t.crit;
        case UiRole::CritText:   return t.critText;
        case UiRole::ShiftLo:    return t.shiftLo;
        case UiRole::ShiftMid:   return t.shiftMid;
        case UiRole::ShiftHi:    return t.shiftHi;
        case UiRole::ShiftOff:   return t.shiftOff;
        case UiRole::LampOff:    return t.lampOff;
    }
    return UI_ACCENT;
}

uint8_t uiThemeRadius() {
    return Themes.all().empty() ? 4 : Themes.active().radius;
}

uint8_t uiThemeBorderW() {
    return Themes.all().empty() ? 1 : Themes.active().borderWidth;
}

bool uiThemeFlat() {
    return Themes.all().empty() ? true : Themes.active().flat;
}

const lv_font_t *uiThemeFont(int px, bool numericOnly) {
    return Themes.font(px, numericOnly);
}
