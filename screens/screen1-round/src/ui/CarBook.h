/**
 * @file CarBook.h
 * @brief What the display works out and remembers of the car: where in its
 *        range the engine is corrected, pulls its timing and misfires (the
 *        engine map), one tank of fuel against the next, the battery since the
 *        start, and which of the car's computers has stopped talking.
 *
 * The master passes on what the car says and nothing of its own; what it means
 * is for the displays to find out, and these four take more than the reading
 * of the moment. No LVGL here: HealthViews.h draws it, the harness drives it.
 *
 * Shared by both displays (identical, scripts/check_sync.py). Only what the
 * layout has a page for is worked out (want()). The map, the tanks and the
 * silent computers outlive the ignition: /carbook.bin on the display's own
 * file system, written while the car stands - a write holds the picture for a
 * tenth of a second - or after five minutes without a stop.
 */
#pragma once

#include <ArduinoJson.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>

/** @name The display's own values
 *  Kept in the store beside the master's (TelemetryStore::put) while they are
 *  known, so that a screen's rule, a lamp or a gauge can use them. Never on
 *  the air: the master has none of its own.
 *  @{ */
#define LOCAL_ID_SILENT      0xE001  /**< The car's computers silent now      [-] */
#define LOCAL_ID_TESTS_LEFT  0xE002  /**< Self-tests the car has not finished [-] */
/** @} */

/* ═══════════════════════════ the engine map ═══════════════════════════ */

/** Engine speed bands across, load bands up. */
static constexpr int   MAP_COLS = 5, MAP_ROWS = 6;
/** Where the second band and the ones after it begin [rpm]. */
static constexpr float MAP_RPM[MAP_COLS - 1] = {1000, 1500, 2000, 3000};
/** A cell's correction is the mean of its last this many seconds, or fewer. */
static constexpr uint16_t MAP_MEMORY_S = 300;
/** ...and is shown once it rests on this many. */
static constexpr uint16_t MAP_SHOW_S = 4;

/** @brief One cell of the map. */
struct MapCell {
    float    corr     = 0;   /**< The fuel correction the ECU has learned there [%].  */
    uint16_t secs     = 0;   /**< Seconds of driving it rests on.                     */
    int16_t  knock    = 0;   /**< The most timing pulled there [0.01 deg], 0 or less. */
    uint16_t misfires = 0;   /**< Counted there...                                    */
    uint8_t  times    = 0;   /**< ...in this many readings...                         */
    uint8_t  cyls     = 0;   /**< ...on these cylinders: bit 0 is cylinder 1.         */
};

/** @brief The map: rows from light load up, columns from low revs up. */
struct EngineMap {
    MapCell  cell[MAP_ROWS][MAP_COLS];
    uint16_t misfires[4] = {};   /**< By cylinder.                                */
    float    km     = 0;         /**< Driven since it was begun.                  */
    float    step   = 30;        /**< A load band's height...                     */
    uint16_t metric = 0x1013;    /**< ...of this: torque in Nm, or a load in %.   */
    uint16_t spare  = 0;
};

/* ════════════════════════════ the tanks ═══════════════════════════════ */

/** Tanks kept: this one and those before it. */
static constexpr int TANKS = 4;
/** What the correction is averaged over: idling, light load, pulling. */
static constexpr int CORR_ZONES = 3;

/** @brief What one tank of fuel showed. */
struct Tank {
    float    km     = 0;                /**< Driven on it.                             */
    float    litres = 0;                /**< Burned...                                 */
    float    fuelKm = 0;                /**< ...over this far: with the rate known.    */
    float    corr[CORR_ZONES]  = {};    /**< The learned correction, summed [% s]...   */
    float    corrS[CORR_ZONES] = {};    /**< ...over these seconds of each.            */
    float    knock  = 0;                /**< The most timing pulled [deg], 0 or less.  */
    uint16_t pulls  = 0;                /**< Times it was a degree or more.            */
    uint16_t misfires = 0;

    void  add(const Tank &t);
    /** @return L/100 km; NAN while it is too early to say. */
    float per100() const;
    /**
     * @return The fuel correction [%], NAN while it is too early. The engine
     *         is corrected differently idling and pulling (this car: -11 and
     *         -6 %): the mean of the three zones' means, so that a tank driven
     *         in traffic compares with one driven on the motorway.
     */
    float correction() const;
};

/* ════════════════════════════ the battery ═════════════════════════════ */

/** Bars of the history since the start. */
static constexpr int BATT_BARS = 60;

/** @brief The battery since the car was switched on. */
struct BatteryBook {
    bool     ampsOk = false, voltsOk = false, tempOk = false;
    float    amps = 0, volts = 0, temp = 0;    /**< Into the battery is positive.      */
    int8_t   mode = -1;            /**< The alternator's control mode, -1 unknown.     */
    bool     byVolts = false;      /**< The bars are the voltage: no current is read.  */
    int8_t   bar[BATT_BARS] = {};  /**< Mean current [A], or voltage from 12 V [0.1 V]. */
    uint8_t  bars = 0;
    uint16_t barS = 5;             /**< Seconds a bar stands for: doubles when full.   */
    float    net  = 0;             /**< Charge put in since the engine started [Ah].   */
    bool     known = false;        /**< ...counted from the start on.                  */
    bool     full  = false;        /**< Charging has died away: net is...              */
    float    cost  = 0;            /**< ...what the stop and the start had cost [Ah].  */
};

/* ═══════════════════════════ the self-tests ═══════════════════════════ */

/** @brief What the car last said of itself. Kept: it does not change once the
 *         car is off, and the master asks for it seconds after a start. */
struct TestsBook {
    uint32_t bits = 0;          /**< METRIC_ID_SELF_TESTS (SelfTests.h), 0 not heard yet. */
    bool     mil = false;       /**< The check-engine light is on.                  */
    int      codes = -1;        /**< Trouble codes, -1 not read yet.                */
    float    clearedKm = -1;    /**< Driven since they were cleared, -1 unknown.    */
};

/* ═══════════════════════════ the computers ════════════════════════════ */

static constexpr int COMPUTERS_MAX = 8, COMPUTER_IDS = 3, COMPUTER_NAME = 12;

/** @brief One of the car's computers, known by values only it sends. */
struct CarComputer {
    char     name[COMPUTER_NAME] = "";
    uint16_t id[COMPUTER_IDS] = {};
    bool     ignition = false;  /**< Off with the ignition (others talk on for a while). */
    bool     heard  = false;    /**< Since the ignition came on.                    */
    bool     talks  = false;    /**< Its values are coming now.                     */
    bool     silent = false;    /**< They have stopped, and other computers talk on. */
    uint32_t sinceMs = 0;       /**< Silent since this millis().                    */

    bool     missing = false;   /**< They have stopped, not yet for long enough...  */
    uint32_t missMs  = 0;       /**< ...to say so: since this millis().             */
    uint32_t lastMs = 0, changeMs = 0;   /**< Its last value, its last new one.     */
    uint32_t print   = 0;       /**< Its values' fingerprint, to tell a new one.    */
};

/** @brief How often a computer has been silent, over all drives. */
struct SilentLog {
    char     name[COMPUTER_NAME] = "";
    uint16_t times = 0;
    uint16_t longestS = 0;
    uint16_t lastS = 0;
    uint16_t drive = 0;         /**< CarBook::drives() when it last was.            */
};

/* ══════════════════════════════ the book ══════════════════════════════ */

class CarBook {
public:
    /** What a page needs (want()). */
    enum Part : uint8_t { MAP = 1, TANK = 2, BATTERY = 4, COMPUTERS = 8, ALL = 15 };

    static constexpr uint32_t TICK_MS     = 250;
    static constexpr float    ENGINE_RPM  = 400;
    /** A value not come for this long has stopped (the master repeats each
     *  every 300 ms)... */
    static constexpr uint32_t GONE_MS = 1500;
    /** ...and its computer is silent after this much more, with others still
     *  talking. Switched off, all that go with the ignition stop within 60 ms
     *  of each other (three drives recorded), and here within half a second.
     *  The master repeats a last value for metric_ttl_ms (this car: 10 s), so
     *  a computer is named some 13 s after its last word. */
    static constexpr uint32_t SILENT_HOLD_MS = 1500;
    /** The master not heard for this long: the car has been off since. */
    static constexpr uint32_t OFF_MS = 60000;
    /** A fuel level is believed after this long, and only a start's first ten
     *  minutes can show a fill-up. */
    static constexpr float    LEVEL_SETTLE_S = 90, FILL_WITHIN_S = 600;

    /** @name What the layout asks for, before begin()
     *  @{ */
    void want(uint8_t parts) { _want |= parts; }
    uint8_t wanted() const { return _want; }
    /** @param metric Torque or a load. @param step A band's height in its unit. */
    void loadBands(uint16_t metric, float step);
    /** @param pct The fuel level's rise that is a fill-up [%]. */
    void fillPercent(float pct) { if (pct >= 3) _fill = pct; }
    /** @return false when there is no room for another. */
    bool addComputer(const char *name, const uint16_t *ids, int n, bool ignition);
    /** @brief This car's, where the layout names none. */
    void usualComputers();
    /** @} */

    /** @brief Read back what was kept. After the file system is mounted. */
    void begin();
    /** @brief Once a UI tick; works every TICK_MS. */
    void tick(uint32_t now);
    /** @brief Write it now. @return false when it could not. */
    bool save();
    /** @brief Before a restart: what has not been written yet. */
    void flush() { if (_news || _kmDirty > 0) save(); }
    /** @brief Forget the parts' record (MAP, TANK, COMPUTERS). */
    void clear(uint8_t parts);
    /** @brief The record, for the studio and for a file to keep. */
    void toJson(JsonObject o) const;

    const EngineMap &map() const { return _f.map; }
    /** @return Row * MAP_COLS + column where the engine is now, -1 not running. */
    int  mapAt() const { return _at[0]; }
    /** @param i 0 this tank, 1 the one before... */
    Tank tank(int i) const;
    /** @return Tanks there is something of, this one included. */
    int  tanks() const;
    const BatteryBook &battery() const { return _b; }
    const TestsBook &tests() const { return _t; }

    int  computers() const { return _nComputers; }
    const CarComputer &computer(int i) const { return _c[i]; }
    /** @return The ignition is on, as far as the computers show. */
    bool computersOn() const { return _on; }
    /** @return The computer silent longest, -1 none. */
    int  silent() const;
    /** @return Its silence so far [s]. */
    uint32_t silentS(int i, uint32_t now) const;
    /** @brief The alert card's two lines: the silent one, or the one that was
     *         until a moment ago. @return false when there is none. */
    bool silentText(uint32_t now, char *head, size_t hn, char *detail, size_t dn) const;
    /** @return Its record; null when it was never silent. */
    const SilentLog *silentLog(const char *name) const;
    /** @return Drives counted, for "3 drives ago". */
    uint16_t drives() const { return _f.drives; }

private:
    /** What is kept, as it stands in the file. New fields go to the end: a
     *  shorter file is an older one, and what it lacks starts empty. */
    struct Kept {
        uint32_t  magic = 0;
        uint16_t  bytes = 0, drives = 0;
        EngineMap map;
        Tank      tank[TANKS];
        float     level = -1;             /**< The fuel level last settled on [%], -1 none. */
        SilentLog log[COMPUTERS_MAX];
    };

    void startRun();
    void endRun();
    void where(float rpm);
    void learn();
    void misfires();
    void knock();
    void travel(float dt);
    void fuelLevel(float dt);
    void batteryTick(float dt);
    void batteryBar(float v, float dt);
    void computersTick(uint32_t now);
    void silentOver(CarComputer &c, uint32_t now);
    SilentLog *logFor(const char *name);
    MapCell *cellAt(int at) { return at < 0 ? nullptr : &_f.map.cell[at / MAP_COLS][at % MAP_COLS]; }

    Kept     _f;
    Tank     _run;                  /**< This tank since the engine started.          */
    uint8_t  _want = 0;
    float    _fill = 12;
    uint16_t _loadMetric = 0x1013;
    float    _loadStep = 30;

    bool     _begun = false, _up = false, _runs = false, _newDrive = true, _slept = false;
    uint32_t _lastMs = 0, _upMs = 0, _downMs = 0, _turnedMs = 0, _savedMs = 0;
    float    _runS = 0, _secs = 0, _standS = 0, _speed = 0;
    bool     _speedOk = false;
    int8_t   _at[3] = {-1, -1, -1};  /**< Where the engine is, was, and was before.   */
    float    _counted[4] = {};       /**< The misfire counters as last seen.          */
    float    _knock = NAN;           /**< The correction for knock as last read...    */
    uint16_t _knockId = 0;           /**< ...from this value.                         */
    float    _lvl = 0, _lvlS = 0;    /**< The fuel level, averaged, and over how long. */
    bool     _filled = false;        /**< This start's fill-up is entered.            */
    bool     _news = false;          /**< Something worth a write at the next stop.   */
    float    _kmDirty = 0;           /**< Driven since the last write.                */

    TestsBook   _t;
    BatteryBook _b;
    float    _barSum = 0, _barT = 0, _slow = 0, _peak = 0, _lowS = 0, _chargeS = 0;

    CarComputer _c[COMPUTERS_MAX];
    int      _nComputers = 0;
    int      _overAt = -1;           /**< The one that talks again...                 */
    uint32_t _overMs = 0;            /**< ...since this millis()...                   */
    uint16_t _overS = 0;             /**< ...after this long.                         */
    bool     _on = false;
};

/** @brief The display's one book. */
extern CarBook Book;
