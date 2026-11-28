/**
 * @file AutoScreen.h
 * @brief Screens that come up by themselves: a screen's own conditions -
 *        on the gear, the speed or any metric - in layout.json.
 *
 * Shared by both displays (identical, scripts/check_sync.py). Keys on a
 * screen (Gauge Studio: "Show this screen by itself"):
 *
 *   "show_when":     [ condition, ... ]  conditions that bring the screen up
 *   "match":         "all" | "any"       every condition (default), or any one
 *   "hold_ms":       250                 must hold this long first [ms]
 *   "max_s":         0                   auto-return after this [s] (0 = stay)
 *   "back_after_s":  10                  they stop holding: back this much later
 *   "back_now_when": [ condition, ... ]  one holds while waiting: back at once
 *
 * A condition is {"gear": "R"} (or "op": "!=" for "is not"; P R N D M or a
 * gear number - the reverse switch, the lever's letter and the gear number all
 * count, as the gear readout shows them) or {"metric_id": "0x010D", "op": ">",
 * "value": 15}, op one of > < >= <= == != ("==" and "!=" compare whole
 * numbers). A value the display has not got, or has not had for the stale
 * time, holds no condition - so nothing comes up on missing data. A rule with
 * a condition that will not read is left out whole (a part of it would be a
 * different rule).
 *
 * Only a sustained change (hold_ms) brings a screen up: passing through R on
 * a P-R-N-D gate or a one-sample glitch leaves the display alone. With max_s
 * set, a static state like Park shows the screen briefly and returns on its
 * own instead of trapping the display. A swipe while an automatic screen is up
 * keeps the driver's screen and suppresses brief re-trigger flickers for
 * CLEAR_MS.
 */
#pragma once
#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <vector>

/** @brief One condition of a screen's rule. */
struct ScreenCond {
    enum Op : uint8_t { GT, LT, GE, LE, EQ, NE };
    uint16_t metric = 0;   /**< The metric compared; 0 = the gear.             */
    char     gear   = 0;   /**< The gear: 'P' 'R' 'N' 'D' 'M' or '1'-'9'.      */
    Op       op     = GT;
    float    value  = 0;
};

/** @brief Compare as a condition does: "==" and "!=" on whole numbers. */
bool screenCondCompare(ScreenCond::Op op, float a, float b);

/** @brief Whether a condition holds now (false when what it reads is unknown). */
using ScreenCondTest = std::function<bool(const ScreenCond &)>;

/** @brief Every screen's rule, and which one has its screen up. */
class AutoScreens {
public:
    /** How long conditions must stay clear before a swiped-away rule re-arms. */
    static constexpr uint32_t CLEAR_MS = 1000;

    /** @brief Read screen @p index's rule, if it has one. At boot. */
    void add(JsonObjectConst screen, size_t index);
    /** @brief Once a tick. @return The screen to change to, or -1. */
    int  tick(size_t active, uint32_t now, const ScreenCondTest &holds);
    /** @brief The driver changed screens: theirs stays. */
    void swiped();
    size_t rules() const { return _rules.size(); }

private:
    struct Rule {
        size_t   screen = 0;
        std::vector<ScreenCond> when, backNow;
        uint32_t backMs      = 10000;
        uint32_t holdMs      = 250;
        uint32_t maxMs       = 0;
        bool     anyMode     = false;
        bool     on          = false, was = false;
        bool     pending     = false;
        uint32_t sinceMs     = 0;
        uint32_t lastMask    = 0, ackedMask = 0;
        bool     dismissed   = false, clearRunning = false;
        uint32_t clearSince  = 0;
    };
    static bool parseCond(JsonVariantConst v, ScreenCond &c);
    static bool anyHolds(const std::vector<ScreenCond> &cs, const ScreenCondTest &holds);
    int         leaveCurrent(size_t active);

    std::vector<Rule> _rules;
    int      _cur     = -1;   /**< The rule whose screen is up, or -1.          */
    size_t   _back    = 0;    /**< The screen before the first rule's.          */
    uint32_t _shownMs = 0;    /**< When _cur's screen came up.                  */
    bool     _off     = false;/**< _cur's conditions no longer hold...          */
    uint32_t _offMs   = 0;    /**< ...since this millis().                      */
};
