/**
 * @file Theme.h
 * @ingroup ui
 * @brief Runtime motorsport theme engine for the 480x272 cluster:
 *        shipped themes (Race, Night, Subaru Blue, MoTeC Classic, Daylight,
 *        Reference Cyan) + user-created / uploaded / deleted themes stored on
 *        LittleFS (/themes/<id>.json) and mirrored in layout.json.
 */
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <lvgl.h>
#include <stdint.h>
#include <vector>

/** Semantic colour roles shared with Palette.h's uiThemeColor() bridge. */
enum class UiRole : uint8_t {
    Bg = 0,
    BgGrad,
    Surface,
    SurfaceLow,
    Panel,
    Border,
    BorderSoft,
    Text,
    TextDim,
    Muted,
    Dim,
    Accent,
    AccentAlt,
    Ok,
    Warn,
    WarnText,
    Crit,
    CritText,
    ShiftLo,
    ShiftMid,
    ShiftHi,
    ShiftOff,
    LampOff,
};

/** One complete cluster visual theme (colours + geometry + font style). */
struct ThemeDef {
    String   id;
    String   name;
    bool     builtin        = false;
    bool     overridden     = false;

    uint32_t bg             = 0x05070A;
    uint32_t bgGrad         = 0x05070A;
    uint32_t surface        = 0x0D1117;
    uint32_t surfaceLow     = 0x0D1117;
    uint32_t panel          = 0x090D12;
    uint32_t border         = 0x303C4A;
    uint32_t borderSoft     = 0x212A35;
    uint32_t text           = 0xF4F8FB;
    uint32_t textDim        = 0xC8D2D8;
    uint32_t muted          = 0x9AA7B0;
    uint32_t dim            = 0x5A6870;
    uint32_t accent         = 0x00E5FF;
    uint32_t accentAlt      = 0x40C4FF;
    uint32_t ok             = 0x69F0AE;
    uint32_t warn           = 0xFFC400;
    uint32_t warnText       = 0x080A0D;
    uint32_t crit           = 0xFF1744;
    uint32_t critText       = 0xFFFFFF;
    uint32_t shiftLo        = 0x00E676;
    uint32_t shiftMid       = 0xFFB300;
    uint32_t shiftHi        = 0xFF1744;
    uint32_t shiftOff       = 0x181E26;
    uint32_t lampOff        = 0x1A2A33;

    uint8_t  radius         = 4;     /**< Tile corner radius [0..16 px].       */
    uint8_t  borderWidth    = 1;     /**< Tile border thickness [0..3 px].     */
    bool     flat           = true;  /**< Flat motorsport fill (no gradient).  */
    bool     accentBar      = false; /**< 3px left accent stripe on tiles.     */
    bool     warnFill       = true;  /**< Solid amber/red fill on tile alarm.  */
    bool     motorsportFont = true;  /**< Rajdhani tabular vs Montserrat.      */
};

class ThemeManager {
public:
    /** Load factory themes, then overlay /themes/<id>.json and layout["themes"]. */
    void begin(JsonVariantConst layoutThemes);

    /** Switch the active theme by id (falls back to "race" if unknown). */
    bool select(const char *id);

    /** Cycle to the next installed theme; returns the newly active theme. */
    const ThemeDef &cycleNext();

    /** Currently active theme. */
    const ThemeDef &active() const { return _themes[_activeIdx]; }

    /** Lookup a theme by id, or nullptr. */
    const ThemeDef *find(const char *id) const;

    /** All installed themes (built-in + custom). */
    const std::vector<ThemeDef> &all() const { return _themes; }

    /** Create or update a theme and persist `/themes/<id>.json`. */
    bool saveTheme(JsonObjectConst src, String &err);

    /** Delete a custom theme or reset an overridden built-in theme. */
    bool deleteTheme(const char *id, String &err);

    /** Serialize all themes (with builtin/overridden flags) into @p arr. */
    void toJson(JsonArray arr) const;

    /** Serialize custom/overridden themes only, for embedding in layout.json. */
    void customToJson(JsonArray arr) const;

    /** Serialize a single theme to a JsonObject. */
    static void themeToJson(const ThemeDef &t, JsonObject o);

    /** Pick the appropriate compiled font for @p px under the active theme.
     *  @param numericOnly true when the label only ever shows digits/gear/units,
     *                     allowing the 64 px and 96 px hero faces. */
    const lv_font_t *font(int px, bool numericOnly = false) const;

private:
    void seedBuiltins();
    void loadFromFs();
    bool applyJsonToTheme(JsonObjectConst src, ThemeDef &dst, bool allowNewId, String &err);
    bool writeThemeFile(const ThemeDef &t);

    std::vector<ThemeDef> _themes;
    size_t                _activeIdx = 0;
};

extern ThemeManager Themes;
