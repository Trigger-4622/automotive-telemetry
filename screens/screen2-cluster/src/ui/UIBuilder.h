/**
 * @file UIBuilder.h
 * @ingroup ui
 * @brief Dynamic motorsport & GT gauge engine for the 480x272 ESP32-S3 dash
 *        cluster: turns layout.json + active Theme into swipeable LVGL screens
 *        and animates them from TelemetryStore.
 *
 * Screen types understood from layout.json:
 *   "race_dash"  — AiM / MoTeC flat digital motorsport dash: segmented LED
 *                  shift bar, horizontal RPM scale strip, configurable 96 px
 *                  hero readout, CVT/gear badge, sub-readout, and up to 8
 *                  flat telemetry tiles (4 left + 4 right)
 *   "canvas"     — custom free-form panel built from 0: up to 16 freely
 *                  positioned (x, y, w, h) tiles, readouts, custom static text
 *                  labels, bars, shift lights, arcs and gear badges with
 *                  per-widget entrance animations
 *   "dash"       — hybrid instrument cluster: tach, speed, gear, fuel,
 *                  temperature, shift light and warning lamps
 *   "cluster"    — landscape tach + big readout + 4 side tiles
 *   "bars"       — up to 6 stacked horizontal MoTeC-style bar gauges
 *   "quad"       — 2 to 8 flat motorsport telemetry tiles
 *   "text_list"  — up to 10 pit-wall label/value rows (1 or 2 columns)
 *   "arc_gauge"  — large arc + big numeric readout
 *   "meter_gauge"— radial dial with needle, ticks & zones
 *   "chart"      — single or 4-trace rolling strip chart
 *   "gmeter"     — friction-circle G-meter
 *   "perf"       — 0-100, 80-120, quarter-mile performance timers
 *   "park"       — steering wheel angle or top-down reversing trajectory
 *   "car"        — top-down Subaru BM Legacy overview (doors/boot/lights/path)
 *   "horizon"    — the road's slope and bank as an aircraft's attitude
 *                  indicator, slope % and bank read out either side
 *   "cvt"        — the Lineartronic CVT: the gear with its step and the shifts
 *                  allowed, the mode, the pulley ratio from LOW to OD, the
 *                  torque converter (OPEN / SLIP / LOCK), the CVT fluid
 *   "engine_map" — the car's health (HealthViews.h): the fuel correction, the
 *                  timing pulled and the misfires by revs and load
 *   "battery"    — its current since the start, and what the last stop cost
 *   "fuel_test"  — this tank of fuel against the ones before
 *   "inspection" — the engine computer's self-tests, done and open
 *   "computers"  — which of the car's computers talk, and which went silent
 *   "diag"       — link, heap, 8 MB PSRAM, active theme, GPIO & touch monitor
 *
 * @{
 */
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <lvgl.h>
#include <vector>

#include "AutoScreen.h"
#include "CarBook.h"
#include "DriveViews.h"
#include "HealthViews.h"
#include "PerfTimer.h"
#include "TelemetryStore.h"
#include "Telltales.h"
#include "Theme.h"
#include "Units.h"

/** @brief Three-tier alarm state, shared by gauges and the watchdog. */
enum class AlarmState : uint8_t {
    Normal,    /**< Within limits.                    */
    Warning,   /**< Warning threshold crossed.        */
    Critical   /**< Critical threshold crossed.       */
};

/** @brief Which LVGL widget family renders a binding. */
enum class WidgetKind : uint8_t {
    Arc,       /**< Large arc plus numeric readout.   */
    Meter,     /**< Needle, ticks and colored zones.  */
    Cell,      /**< One tile/cell of a grid or hero.  */
    TextRow,   /**< One label/value row of a list.    */
    Chart,     /**< Rolling strip chart.              */
    Bar        /**< Horizontal bar gauge.             */
};

/** @name Landscape capacity limits
 *  @{ */
static constexpr size_t GRID_MAX_CELLS    = 8;  /**< 4 columns x 2 rows.     */
static constexpr size_t TEXTLIST_MAX_ROWS = 10; /**< 2 columns of 5.         */
static constexpr size_t BARS_MAX_ROWS     = 6;  /**< Stacked bar gauges.     */
static constexpr size_t CHART_MAX_SERIES  = 4;  /**< Overlaid chart traces.  */
static constexpr size_t RACE_SIDE_MAX     = 4;  /**< Tiles per side column.  */
static constexpr size_t CANVAS_MAX_ITEMS  = 16; /**< Custom panel widgets.   */
/** @} */

/** @brief How a screen change is animated. */
enum class SwipeStyle : uint8_t {
    Over,   /**< Only the incoming screen moves. Cheapest. */
    Move,   /**< Both screens slide. Costs the most.       */
    Fade,   /**< Cross-fade; blends every pixel.           */
    None    /**< Instant. Always perfectly smooth.         */
};

/** @brief How a binding's number is turned into text. */
enum class ValueFmt : uint8_t {
    Number,   /**< The value with its decimals.                     */
    Gear      /**< -1 = "R", 0 = "N", 1-9 as a digit, or lever.     */
};

/** @brief Per-tile touch readout mode (cycled by tapping a tile). */
enum class TileMode : uint8_t {
    Live = 0, /**< Current smoothed value. */
    Max  = 1, /**< Session maximum.        */
    Min  = 2  /**< Session minimum.        */
};

/** @brief One alarm tier parsed from layout.json. */
struct ThresholdCfg {
    bool       enabled = false;  /**< Tier present in the layout.            */
    bool       above   = true;   /**< true: alarm when v >= value            */
    float      value   = 0;      /**< The limit itself (raw metric units).   */
    float      hyst    = 0;      /**< Hysteresis band for clearing.          */
    lv_color_t color   = {};     /**< Accent color for this tier.            */
    bool       hasCustomColor = false; /**< Explicit color in layout.json.   */
    String     overlayText;      /**< Critical only: headline on the card.   */
};

/** @brief A metric bound to a set of LVGL widgets on one screen. */
struct GaugeBinding {
    uint16_t   metricId = 0;        /**< Metric to display — @ref MetricIDs. */
    String     label;               /**< Caption shown above the value.      */
    String     cfgUnits;            /**< Raw unit string from layout.json.   */
    String     units;               /**< Active display unit suffix.         */
    uint8_t    cfgDecimals = 0;     /**< Raw decimals from layout.json.      */
    uint8_t    decimals = 0;        /**< Active display decimal places.      */
    float      rawMinV = 0;         /**< Raw scale minimum.                  */
    float      rawMaxV = 100;       /**< Raw scale maximum.                  */
    float      minV = 0;            /**< Display scale minimum.              */
    float      maxV = 100;          /**< Display scale maximum (> minV).     */
    UnitXform  xf;                  /**< Active unit conversion transform.   */
    bool       lockUnits = false;   /**< Do not auto-convert units.          */
    WidgetKind kind = WidgetKind::Arc;  /**< Which widget family renders it. */
    float      tickLabelDiv = 1;    /**< Meter: divide tick labels (x1000).  */
    float      unit = 1;            /**< Integer scale multiplier.           */
    ValueFmt   fmt = ValueFmt::Number;  /**< How the readout is written.     */
    bool       inlineUnits = false; /**< Readout carries its units: "63 %".  */
    bool       counts = false;      /**< "count": a counter's total this drive. */
    bool       hasCustomColor = false; /**< Explicit color in layout.json.   */
    uint8_t    defaultRole = 7;     /**< Theme UiRole when !hasCustomColor.  */

    /** @name Widget handles
     *  @{ */
    lv_obj_t  *card       = nullptr;  /**< Enclosing motorsport tile card.   */
    lv_obj_t  *accentBar  = nullptr;  /**< Optional 3px left accent stripe.  */
    lv_obj_t  *modeLabel  = nullptr;  /**< "MAX" / "MIN" tap badge on tile.  */
    lv_obj_t  *subBadge   = nullptr;  /**< Manual CVT step badge (e.g. M5).  */
    lv_obj_t  *arc        = nullptr;  /**< Arc indicator.                    */
    lv_obj_t  *meter      = nullptr;  /**< Meter widget owning the needle.   */
    lv_meter_indicator_t *needle = nullptr;  /**< Needle indicator.          */
    lv_obj_t  *valueLabel = nullptr;  /**< Numeric readout.                  */
    lv_obj_t  *unitLabel  = nullptr;  /**< Unit caption.                     */
    lv_obj_t  *nameLabel  = nullptr;  /**< Metric caption.                   */
    lv_obj_t  *peakLabel  = nullptr;  /**< Peak readout; hidden by default.  */
    lv_obj_t  *bar        = nullptr;  /**< Horizontal bar indicator.         */
    /** @} */

    /* chart screens */
    lv_obj_t          *chart       = nullptr;
    lv_chart_series_t *series      = nullptr;
    uint32_t           chartPeriod = 1000;
    uint32_t           lastChartMs = 0;

    lv_color_t   normalColor = {}; /**< Color when not in alarm.             */
    ThresholdCfg warn;             /**< Cosmetic warning tier.               */
    ThresholdCfg crit;             /**< Cosmetic critical tier.              */
    AlarmState   state    = AlarmState::Normal;  /**< Current tier.          */
    bool         pulsing  = false; /**< A pulse animation is running.        */
    float        lastValue = 0;    /**< Last rendered value (raw units).     */
    float        minSeen   = INFINITY;  /**< Lowest raw value seen.          */
    float        maxSeen   = -INFINITY; /**< Highest raw value seen.         */
    TileMode     viewMode  = TileMode::Live; /**< Live / Max / Min on tile.  */

    /* Render guards */
    int32_t lastArcVal    = INT32_MIN;
    int32_t lastNeedleVal = INT32_MIN;
    int32_t lastBarVal    = INT32_MIN;
    char    lastText[28]  = {0};
    float   readsAs       = NAN;  /**< ...as a whole number of its last digit. */
    char    lastPeakText[24] = {0};
    char    lastSubText[12]  = {0};
};

/** @brief Custom-drawn segmented LED shift-light bar (1 LVGL object). */
struct ShiftBarState {
    lv_obj_t *obj       = nullptr;
    uint16_t  metricId  = 0x010C;
    uint8_t   segments  = 15;
    uint8_t   style     = 0;        /**< 0=leds, 1=blocks, 2=mirror(GT3).    */
    uint8_t   flashHz   = 8;
    float     startRpm  = 3500.0f;
    float     shiftRpm  = 6000.0f;
    float     redline   = 6500.0f;
    /** @name As it is drawn (updateShiftState)
     *  @{ */
    int16_t   lit       = 0;        /**< Segments lit; mirrored, from either end. */
    bool      over      = false;    /**< Past the shift point: all flash...  */
    bool      flash     = true;     /**< ...and are on.                      */
    /** @} */
};

/** @brief Custom-drawn MoTeC horizontal RPM strip + scale ruler (1 LVGL obj). */
struct RpmStripState {
    lv_obj_t *obj          = nullptr;
    uint16_t  metricId     = 0x010C;
    float     minV         = 0.0f;
    float     maxV         = 7000.0f;
    float     redline      = 6500.0f;
    float     tickDiv      = 1000.0f;
    String    units;
    uint32_t  customRgb    = 0;
    bool      hasCustomRgb = false;
    float     shown        = 0.0f;     /**< The value as it is drawn (setStrip). */
};

/** @brief Entrance animation spec for a custom canvas widget. */
struct CanvasAnim {
    lv_obj_t *obj  = nullptr;
    uint8_t   kind = 0;   /**< 0=none, 1=fade, 2=slide_up, 3=slide_in.       */
    int16_t   dstX = 0;
    int16_t   dstY = 0;
};

/** @brief Extra state for a "race_dash" or "canvas" screen. */
struct RaceView {
    size_t                   screen   = 0;
    bool                     hasShift = false;
    ShiftBarState            shift;
    bool                     hasStrip = false;
    RpmStripState            strip;
    lv_obj_t                *gearCard = nullptr;
    lv_obj_t                *gearVal  = nullptr;
    uint32_t                 gearFlashRgb = 0;
    lv_obj_t                *turn[2]  = {};
    uint32_t                 turnRgb[2] = {};
    lv_obj_t                *slot[5]  = {};
    uint8_t                  slotIcon[5] = {};
    uint32_t                 slotRgb[5]  = {};
    size_t                   slots    = 0;
    std::vector<ShiftBarState> extraShifts;
    std::vector<CanvasAnim>    anims;
};

/** @brief One entry of the watchdog list. */
struct WatchItem {
    uint16_t     metricId = 0;
    String       label;
    String       cfgUnits;
    String       units;
    uint8_t      cfgDecimals = 0;
    uint8_t      decimals = 0;
    UnitXform    xf;
    ThresholdCfg warn;
    ThresholdCfg crit;
    bool         popup     = true;
    AlarmState   state     = AlarmState::Normal;
    float        lastValue = 0;
    bool         usable    = false;
};

/** @brief One swipeable screen built from layout.json. */
struct ScreenDef {
    lv_obj_t *scr      = nullptr;
    lv_obj_t *root     = nullptr;
    lv_obj_t *linkIcon = nullptr;
    bool      isDiag   = false;
    bool      hasCustomBg = false;
    bool      allowPopup = true;
    bool      inSwipe = true;
    bool      showTelltales = true;
    int       dash     = -1;
    int       race     = -1;       /**< Index into _races, or -1.            */
    int       gmeter   = -1;
    int       perf     = -1;
    int       park     = -1;
    int       car      = -1;
    int       horizon  = -1;       /**< Index into _horizons, or -1.         */
    int       cvt      = -1;       /**< Index into _cvts, or -1.             */
    int       health   = -1;       /**< Index into _healths, or -1.          */
    std::vector<GaugeBinding> bindings;
};

/** @brief What the alert card is showing: a watchdog item or a warning lamp. */
struct AlertView {
    uint32_t    key    = 0;
    AlarmState  level  = AlarmState::Normal;
    lv_color_t  accent = {};
    const lv_img_dsc_t *img = nullptr;
    const char *name   = "";
    const char *value  = "";
    const char *detail = "";
    bool        scrollDetail = false;
};

static constexpr uint32_t ALERT_LAMP_KEY  = 0x10000;
static constexpr size_t   DASH_LAMP_SLOTS = 5;
static constexpr size_t   STRIP_SLOTS     = 10;

struct DashView {
    size_t    screen = 0;
    bool      ghosts = true;
    lv_obj_t *slot[DASH_LAMP_SLOTS] = {};
    uint8_t   slotIcon[DASH_LAMP_SLOTS] = {};
    uint32_t  slotRgb[DASH_LAMP_SLOTS]  = {};
    size_t    slots = 0;
    lv_obj_t *turn[2] = {};
    uint32_t  turnRgb[2] = {};

    bool      shift = false;
    uint16_t  rpmMetric = 0;
    float     shiftRpm = 6500, shiftStart = 5000;
    lv_obj_t *led[5] = {};
    uint32_t  ledRgb[5] = {};
    lv_obj_t *gearBox = nullptr;
    uint32_t  gearRgb = 0;
    lv_obj_t *arrows  = nullptr;   /**< Manual gate: the shifts the gearbox will take. */
    int8_t    arrowsShown = -2;    /**< Last drawn (shiftArrows).                      */

    lv_obj_t *fuelIcon = nullptr, *tempIcon = nullptr;
    uint32_t  fuelRgb = 0, tempRgb = 0;
};

/** @name The layout's room in LVGL's heap (UIBuilder::begin)
 *  LVGL does not report running out of its heap: the next widget comes back
 *  null and the display reboots - into the same layout, for ever (a layout
 *  from the studio with screens added; only a USB erase got out of it, a
 *  plain upload keeps the layout). A screen is built only with room left for
 *  the most a screen of its kind takes on this board (screenRoom), for what
 *  is built after the screens (the lamp strip and the alert card) and a
 *  margin for run time;
 *  else it and the rest of the layout are left out, and the display says so.
 *  The figures are the harness's (`screen_room`, `layout_too_big`).
 *  @{ */
static constexpr size_t UI_SCREEN_ROOM   = 20480;  /**< A kind not in screenRoom(): the biggest. */
static constexpr size_t UI_AFTER_SCREENS = 8192;   /**< The lamp strip and the alert card.     */
static constexpr size_t UI_HEAP_MARGIN   = 2048;   /**< Left for run time (toasts, text).      */
/** @} */

/** @brief LVGL heap free, for the guard above: lv_mem_monitor's on the device.
 *         The PC harness points it at its estimate of the device's (its own
 *         heap is 64-bit and far bigger). */
extern size_t (*uiLvglFreeFn)();

/**
 * @brief Builds the screens and drives them from the telemetry store.
 *
 * Singleton — see @ref UI.
 */
class UIBuilder {
public:
    /** @brief The most a screen of @p type takes in LVGL's heap on this board,
     *         its page dot included: the layout guard's figure (UI_SCREEN_ROOM
     *         for a kind it does not list). */
    static size_t screenRoom(const char *type);
    /**
     * @brief Build every screen from the layout and start the UI timer.
     * @pre ConfigManager::begin has run, so the layout is parsed.
     */
    void begin();
    void startupSweep();

    size_t swipeStep(size_t from, int dir) const;
    void nextScreen();
    void prevScreen();
    void togglePeaks();
    void cycleNightOverride();
    void cycleThemeWithToast();
    void resetPeaksWithToast();
    void onTap(int16_t x, int16_t y);
    /** @brief A tap for the page itself: the engine map turns to its next
     *         layer. @return false: this page does nothing with one. */
    bool tapPage();

    bool acknowledgeAlert();
    void showToast(const char *text);

    void startTouchCalibration();
    void onCalibrationDrag(int16_t dxRaw, int16_t dyRaw);
    void showColorPreview();
    void showThemePreview(const char *themeId);
    void showConfigScreen(const char *ssid, const char *ip);

private:
    enum class NightOverride : uint8_t {
        Auto,
        ForceDay,
        ForceNight
    };

    void initStyles();
    void refreshThemeStyles();
    void applyActiveTheme();

    void buildScreen(JsonObject cfg);
    void addPageDots();
    lv_obj_t *makeRoot(ScreenDef &sd, JsonObject cfg);
    void applyBackground(ScreenDef &sd, lv_obj_t *root, JsonObject cfg);

    void buildArcGauge(ScreenDef &sd, JsonObject cfg);
    void buildMeterGauge(ScreenDef &sd, JsonObject cfg);
    void buildQuad(ScreenDef &sd, JsonObject cfg);
    void buildTextList(ScreenDef &sd, JsonObject cfg);
    void buildBars(ScreenDef &sd, JsonObject cfg);
    void buildCluster(ScreenDef &sd, JsonObject cfg);
    void buildChart(ScreenDef &sd, JsonObject cfg);
    void buildDiag(ScreenDef &sd);
    void buildDash(ScreenDef &sd, JsonObject cfg);
    void buildRaceDash(ScreenDef &sd, JsonObject cfg);
    void buildCanvas(ScreenDef &sd, JsonObject cfg);
    void buildGMeter(ScreenDef &sd, JsonObject cfg);
    void buildPerf(ScreenDef &sd, JsonObject cfg);
    void buildPark(ScreenDef &sd, JsonObject cfg);
    void buildCar(ScreenDef &sd, JsonObject cfg);
    void buildHorizon(ScreenDef &sd, JsonObject cfg);
    void buildCvt(ScreenDef &sd, JsonObject cfg);
    /** @name The pages about the car's health (HealthViews.h, CarBook.h)
     *  @{ */
    /** @brief `"load_metric"`, `"load_step"`: the load bands; `"layer"`: shown first. */
    void buildEngineMap(ScreenDef &sd, JsonObject cfg);
    void buildBattery(ScreenDef &sd, JsonObject cfg);
    /** @brief `"fill_pct"`: the fuel level's rise that is a fill-up. */
    void buildFuelTest(ScreenDef &sd, JsonObject cfg);
    void buildInspection(ScreenDef &sd, JsonObject cfg);
    /** @brief `"computers"`: each with a label and up to three values only it sends. */
    void buildComputers(ScreenDef &sd, JsonObject cfg);
    void addHealth(ScreenDef &sd, HealthPage page, const char *title, MapLayer layer = MapLayer::Fuel);
    /** @} */
    CarState carState();
    /** @return The CVT as the gearbox reports it, for the CVT screen. */
    CvtState cvtState();
    bool condHolds(const ScreenCond &c);
    void updateDrive(uint32_t now, float lerp);
    void dashPart(GaugeBinding &b, JsonVariant v, uint16_t id,
                  const char *label, const char *units, float minV,
                  float maxV, uint8_t dec);
    void buildTelltaleStrip();
    void parseWatchdog();
    void parseCommon(GaugeBinding &b, JsonObject cfg);
    void applyUnitsToBinding(GaugeBinding &b);
    void parseThreshold(ThresholdCfg &t, JsonObject cfg, bool critical);

    static void uiTimerCb(lv_timer_t *t);
    void tick();
    bool busLightsOn();

    void renderBinding(GaugeBinding &b, float value, bool usable, float peak);
    void setGaugeValue(GaugeBinding &b, float v);
    void evalAlarm(GaugeBinding &b, float raw, uint8_t flags, bool usable);
    void onAlarmChanged(GaugeBinding &b);
    void startPulse(GaugeBinding &b);
    void stopPulse(GaugeBinding &b);
    void setBindingColor(GaugeBinding &b, lv_color_t c);
    void styleTileAlarm(GaugeBinding &b);

    void updateDiag();
    bool sampleOnce(uint16_t id, float lerp, MetricSample &s);
    bool reverseEngaged();
    int  gearLever();
    /** @return The gear in the CVT's manual gate (M1-M6, METRIC_ID_GEAR_MANUAL)
     *          while the bus has a fresh one; 0 otherwise. */
    int  manualGear();
    /** @return The shifts the gearbox will take now (METRIC_ID_SHIFT_UP_OK
     *          bit 0, METRIC_ID_SHIFT_DOWN_OK bit 1), or -1 when neither is
     *          on the bus. The car's cluster shows them in the manual gate. */
    int  shiftArrows();
    static void formatBinding(const GaugeBinding &b, float v, char *out,
                              size_t n);

    void updateTelltaleStrip();
    void updateDash(DashView &dv, float lerp, uint32_t now);
    void updateRace(RaceView &rv, float lerp, uint32_t now);
    void runCanvasAnims(RaceView &rv);
    void hideOverlays();
    void applyNight(bool night);
    void loadScreen(size_t idx, bool forward);

    void buildAlertCard();
    void evalWatchdog();
    void manageAlert();
    void showAlert(const AlertView &v, uint8_t othersActive);
    void applyAlertLayout(bool lamp);
    void hideAlert();

    static void sweepExecCb(void *var, int32_t v);
    static void sweepReadyCb(lv_anim_t *a);

    /* Shared LVGL styles updated in-place on live theme switch */
    bool       _stylesReady  = false;
    lv_style_t _stCard{};
    lv_style_t _stAccentBar{};
    lv_style_t _stRule{};
    lv_style_t _stCaption{};
    lv_style_t _stUnit{};
    lv_style_t _stHeader{};

    std::vector<ScreenDef>     _screens;
    std::vector<WatchItem>     _watch;
    Telltales                  _lamps;
    std::vector<DashView>      _dash;
    std::vector<RaceView>      _races;
    std::vector<GMeterView>    _gmeters;
    std::vector<PerfView>      _perfViews;
    std::vector<ParkView>      _parks;
    std::vector<CarScreenView> _cars;
    std::vector<HorizonView>   _horizons;
    std::vector<CvtView>       _cvts;
    std::vector<HealthView>    _healths;
    AutoScreens                _auto;
    PerfTimer                  _perf;
    uint32_t  _perfStamp   = 0;
    uint32_t  _perfLocalMs = 0;

    uint8_t _tickNo = 0;       /**< This tick, for sampleOnce(); never 0 in one. */
    int8_t _tickManual = 0;    /**< manualGear() in the M gate, this tick.  */
    int8_t _tickArrows = -1;   /**< shiftArrows() in the M gate, this tick. */
    bool       _watchEnabled = true;
    bool       _watchPopups  = true;
    bool       _alertAsBar   = true;
    bool       _gaugeAlarms  = true;
    size_t     _active       = 0;       /**< Index of the visible screen.    */
    int        _diagIndex    = -1;      /**< Diagnostics screen, -1 if none. */
    size_t     _screensLeftOut = 0;     /**< Of the layout: no room in LVGL's heap. */
    bool       _sweepActive  = false;   /**< Boot sweep is running.          */
    bool       _configActive = false;   /**< Config screen has taken over.   */
    bool       _peaksShown   = false;   /**< Peak readouts are visible.      */
    bool       _night        = false;   /**< Night palette is applied.       */
    bool       _manualTheme  = false;   /**< User cycled theme manually.     */
    NightOverride _nightOverride = NightOverride::Auto;  /**< Day/night src. */
    lv_timer_t *_timer       = nullptr; /**< Drives @ref tick.               */
    /** Gauge writes are suspended until this time so screen-transition
     *  animations get the whole frame budget (see loadScreen). */
    uint32_t   _busySinceMs  = 0;
    uint32_t   _busyMs       = 0;
    /** What tells LVGL that the page sliding out is covered (coverOutgoing). */
    lv_obj_t  *_shutter      = nullptr;
    void coverOutgoing(lv_obj_t *root);
    void uncoverOutgoing();

    lv_obj_t   *_toast      = nullptr;
    lv_timer_t *_toastTimer = nullptr;
    static void toastTimerCb(lv_timer_t *t);

    lv_obj_t  *_alertCard   = nullptr;
    lv_obj_t  *_alertIcon   = nullptr;
    lv_obj_t  *_alertImg    = nullptr;
    bool       _alertLampLayout = false;
    bool       _alertDetailWide = false;
    lv_obj_t  *_alertName   = nullptr;
    lv_obj_t  *_alertValue  = nullptr;
    lv_obj_t  *_alertDetail = nullptr;
    lv_obj_t  *_alertMore   = nullptr;
    bool       _alertShown  = false;
    bool       _alertPulsing = false;
    AlarmState _alertLevel  = AlarmState::Normal;
    uint32_t   _alertKey    = 0;
    char       _alertLastName[40]   = {0};
    char       _alertLastValue[40]  = {0};
    char       _alertLastDetail[56] = {0};
    bool       _alertDetailScroll = false;
    uint8_t    _alertOthers = 0;        /**< "+N more" as it is written.     */

    bool       _ackActive   = false;
    uint32_t   _ackUntilMs  = 0;
    uint16_t   _ackMetric   = 0;
    AlarmState _ackLevel    = AlarmState::Normal;

    lv_obj_t  *_strip = nullptr;
    lv_obj_t  *_stripImg[STRIP_SLOTS] = {};
    uint8_t    _stripIcon[STRIP_SLOTS] = {};
    uint32_t   _stripRgb[STRIP_SLOTS]  = {};
    lv_obj_t  *_stripMore = nullptr;
    size_t     _stripCount = 0;
    int        _stripMoreN = -1;
    bool       _stripShown = false;

    lv_obj_t   *_calScreen  = nullptr;
    lv_obj_t   *_calTitle   = nullptr;
    lv_obj_t   *_calHint    = nullptr;
    lv_obj_t   *_calArrow   = nullptr;
    uint8_t     _calStep    = 0;
    bool        _calActive  = false;
    uint32_t    _calSinceMs = 0;
    static constexpr uint32_t CAL_TIMEOUT_MS = 60000;
    void cancelTouchCalibration();
    void leaveCalibration();
    int16_t     _calHdx = 0, _calHdy = 0;

    lv_obj_t   *_previewScreen = nullptr;
    lv_obj_t   *_configScreen  = nullptr;
    lv_timer_t *_previewTimer  = nullptr;
    String      _cfgSsid, _cfgIp;
    static void previewTimerCb(lv_timer_t *t);

    static constexpr int DIAG_ROWS = 8;
    lv_obj_t *_diagVals[DIAG_ROWS]     = {};
    char      _diagLast[DIAG_ROWS][28] = {};
    uint32_t  _diagUpRgb      = 0xFFFFFFFFu;   /**< The link row's colour as drawn. */
    lv_obj_t *_diagTouch      = nullptr;
    char      _diagTouchLast[36] = {};
    lv_obj_t *_diagThemeBtn   = nullptr;
    lv_obj_t *_diagThemeLbl   = nullptr;
};

extern UIBuilder UI;

/** @} */
