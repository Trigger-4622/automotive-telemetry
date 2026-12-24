/**
 * @file DriveViews.h
 * @brief The driving screens: the G-meter (a friction-circle dot), the
 *        performance timers (0-100, 80-120, quarter mile), the parking
 *        screen (the steering wheel as the driver has it turned, or the car
 *        from above with its path), the car seen from above (what is open,
 *        the lights, and the path it is about to take) and the attitude
 *        indicator (the road's slope and bank, as an aircraft's).
 *
 * Shared by both displays (identical, scripts/check_sync.py): each lays out
 * in whatever area its UIBuilder gives it - the round board's circle, the
 * cluster's landscape panel. Built once, then updated every UI tick; text and
 * positions are only written when they change, as everywhere else.
 */
#pragma once
#include <lvgl.h>
#include <math.h>
#include <stdint.h>

#include "PerfTimer.h"

/** @brief The G-meter's widgets and what they show now. */
struct GMeterView {
    lv_obj_t *dot = nullptr;           /**< The car's acceleration.            */
    lv_obj_t *lat = nullptr, *lon = nullptr, *peak = nullptr;
    int       cx = 0, cy = 0, r = 0;   /**< The circle, in the parent.         */
    float     maxG = 1.0f;             /**< Its rim.                           */
    float     peakG = 0;               /**< Most combined G this power-on.     */
    int16_t   lastX = INT16_MIN, lastY = INT16_MIN;
    bool      lastShown = true;
    char      lastLat[16] = "", lastLon[16] = "", lastPeak[20] = "";
};

/**
 * @brief Build the G-meter in @p parent (w x h px).
 * @param maxG The rim, in g (the inner ring is half of it).
 */
void gmeterBuild(GMeterView &v, lv_obj_t *parent, int w, int h, float maxG,
                 const char *title = nullptr);
/**
 * @brief Move the dot. ISO 8855 signs, as the master sends them: lateral G
 *        positive turning left, longitudinal positive speeding up. The dot
 *        shows where the car accelerates: up speeding up, down braking, left
 *        in a left-hand bend.
 * @param latOk,lonOk Whether each is known; neither = the dot hides.
 */
void gmeterUpdate(GMeterView &v, float latG, bool latOk, float lonG, bool lonOk);

/** @brief The timers' widgets and what they show now. */
struct PerfView {
    lv_obj_t *status = nullptr;
    lv_obj_t *val[PerfTimer::RUNS] = {}, *best[PerfTimer::RUNS] = {};
    lv_obj_t *trap = nullptr;          /**< The quarter mile's speed at the line. */
    bool      mph  = false;            /**< Convert trap speed to mph on display. */
    char      lastTrap[20] = "";
    char      lastStatus[28] = "";
    uint32_t  lastStatusColor = 0;
    char      lastVal[PerfTimer::RUNS][16] = {}, lastBest[PerfTimer::RUNS][32] = {};
    uint32_t  lastColor[PerfTimer::RUNS] = {};
};

/** @brief Build the timers in @p parent (w x h px). */
void perfBuild(PerfView &v, lv_obj_t *parent, int w, int h, const char *title = nullptr);
/**
 * @param p          The timers.
 * @param masterNow  The master's clock now (for a run in progress).
 * @param speedKnown A speed is arriving at all.
 */
void perfUpdate(PerfView &v, const PerfTimer &p, uint32_t masterNow, bool speedKnown);

/* ═══════════════════════ the attitude indicator ═══════════════════════ */

/** @brief What the attitude indicator draws, for its draw callback (the views
 *         themselves live in vectors that may move): the attitude, and where
 *         that puts everything, in pixels from the dial's corner. Worked out
 *         once a change and not in every strip of every frame: its hundred
 *         sines and products cost 2 ms a frame on the board without an FPU. */
struct HorizonDraw {
    int16_t r = 0;               /**< The dial's radius; its centre is the object's. */
    float   ppd = 5;             /**< Pixels a degree of pitch.                      */
    float   pitch = 0, roll = 0; /**< Degrees: nose up +, right side low +.         */
    bool    ok = false;          /**< Known; else drawn level and dimmed.           */

    struct Rung {                /**< A step of the pitch ladder...                  */
        lv_point_t a, b;
        lv_area_t  num[2];       /**< ...and a ten's number at either end.           */
        int8_t     deg;
    };
    lv_point_t line[2] = {};     /**< The horizon, well past the dial on both sides. */
    Rung       rung[12] = {};
    uint8_t    rungs = 0;
    lv_point_t pointer[3] = {};  /**< The bank pointer.                              */
    lv_point_t bank[10][2] = {}, zero[3] = {};  /**< The bank scale: fixed.          */
};

/**
 * @brief The road's slope and bank, as an aircraft's attitude indicator shows
 *        them: sky over ground, the horizon moving down the dial as the nose
 *        goes up and turning against the bank, the pitch ladder every 5
 *        degrees, the bank scale (10 20 30 45 60) with the pointer that turns
 *        with the horizon, and the car as the fixed aircraft symbol in the
 *        middle. The slope in % and the bank in degrees are read out beside it.
 *        One custom-drawn object, its state on the C++ heap.
 */
struct HorizonView {
    lv_obj_t    *face = nullptr;      /**< The dial (custom drawn).            */
    HorizonDraw *draw = nullptr;      /**< Its state, for good.                */
    lv_obj_t    *grade = nullptr, *bank = nullptr;  /**< The two readouts.     */
    lv_obj_t    *gradeSub = nullptr, *bankSub = nullptr;  /**< Under them.     */
    int16_t      lastP = INT16_MIN, lastR = INT16_MIN;
    int8_t       lastOk = -1;
    char         lastGrade[20] = "", lastBank[20] = "", lastGSub[24] = "", lastBSub[24] = "";
};

/**
 * @brief Build the attitude indicator in @p parent (w x h px).
 * @param rangeDeg Degrees of slope from the centre to the dial's edge.
 */
void horizonBuild(HorizonView &v, lv_obj_t *parent, int w, int h, float rangeDeg,
                  const char *title = nullptr);
/**
 * @brief Move the horizon. Signs as the master sends them: pitch nose up +,
 *        roll right side low +, grade uphill +.
 */
void horizonUpdate(HorizonView &v, float pitchDeg, bool pitchOk, float rollDeg, bool rollOk,
                   float gradePct, bool gradeOk);

/* ═══════════════════════════════ the CVT ═══════════════════════════════ */

/** @brief What the CVT screen shows; each "unknown" while the bus has not got it. */
struct CvtState {
    int8_t mode = -1;     /**< CVT_MODE: 0 auto, 1 manual, 2 neutral idle, 3 off, 4 key on. */
    char   lever = 0;     /**< P R N D M as the gear readout has it; 0 unknown.        */
    int8_t gear = 0;      /**< The step: M1-M6 in the manual gate, 1-4 in D; 0 none.   */
    int8_t arrows = -1;   /**< Shifts allowed in the manual gate: bit 0 up, 1 down.    */
    float  ratio = NAN;   /**< Pulley ratio, 3.58 (low) to 0.57 (overdrive).           */
    int8_t tc = -1;       /**< Torque converter: 0 open, 1 slipping, 2 locked.         */
    float  slip = NAN;    /**< Converter slip, engine less turbine [rpm].              */
    float  atf = NAN;     /**< CVT fluid [deg C].                                      */
};

/** CVT fluid colours: amber from, red from [deg C] (the TR690 runs at 70-90). */
static constexpr float CVT_ATF_WARN = 110.0f, CVT_ATF_CRIT = 120.0f;
/** The ratio bar's ends: the TR690's lowest and highest ratios. */
static constexpr float CVT_RATIO_LOW = 3.6f, CVT_RATIO_OD = 0.55f;

/**
 * @brief The Lineartronic CVT at a glance: the lever's letter with the step
 *        beside it (M1-M6 in the manual gate, the virtual 1-4 in D) and the
 *        shifts the gearbox will take, the mode (AUTO, MANUAL, NEUTRAL IDLE),
 *        the pulley ratio on a bar from LOW to OD, the torque converter as
 *        OPEN / SLIP / LOCK with its slip, and the CVT fluid's temperature.
 *        Labels and one bar: about 2.5 KB of LVGL heap on the round board.
 */
struct CvtView {
    lv_obj_t *mode = nullptr, *gear = nullptr, *step = nullptr, *arrows = nullptr;
    lv_obj_t *bar = nullptr, *ratio = nullptr, *tc[3] = {}, *atf = nullptr, *slip = nullptr;
    char      lastMode[16] = "", lastGear[4] = "", lastStep[4] = "", lastArrows[12] = "";
    char      lastRatio[16] = "", lastAtf[24] = "", lastSlip[24] = "";
    int16_t   lastBar = INT16_MIN;
    int8_t    lastTc = -2;
    uint32_t  lastAtfRgb = 0;
};

/** @brief Build the CVT screen in @p parent (w x h px). */
void cvtBuild(CvtView &v, lv_obj_t *parent, int w, int h, const char *title = nullptr);
/** @brief Show @p s; unknown parts read "--" (the converter's boxes all dim). */
void cvtUpdate(CvtView &v, const CvtState &s);

/* ══════════════════════════ the car from above ══════════════════════════ */

/** @brief What the car from above shows: each -1 while it is not known. */
struct CarState {
    int8_t door[4] = {-1, -1, -1, -1};  /**< FL FR RL RR: 1 open, 0 shut.       */
    int8_t anyDoor = -1;                /**< "A door open", where the single
                                             doors are not known.               */
    int8_t boot = -1, bonnet = -1;
    bool   turnL = false, turnR = false; /**< Each indicator lit now.          */
    int8_t lights = -1, highBeam = -1, handbrake = -1;
    bool   angleOk = false;
    float  angle = 0;                   /**< Steering wheel [deg], + left.      */
    bool   reverse = false;             /**< The path goes back, not ahead.     */
    char   gear = 0;                    /**< 'P' 'R' 'N' 'D' 'M' or '1'-'9'.    */
};

/** @brief The car's measures for the path: from the layout. */
struct CarGeom {
    float ratio = 15.0f;       /**< Steering wheel turns per road wheel turn.  */
    float wheelbase = 2.75f;   /**< [m] - the Legacy BM's.                     */
    bool  path = true;         /**< Draw the path the car is about to take.    */
    float pathM = 3.0f;        /**< Its length at most [m] (and the room).     */
};

/** @brief Number of points along each path line. */
static constexpr int CAR_PATH_PTS = 12;

/**
 * @brief The car seen from above, front up: sculpted chassis, glasshouse and
 *        mirrors, the doors (swung out in amber with a swing sector when open),
 *        boot and bonnet, the indicators at the corners, the headlights (with
 *        forward beam cones) and tail lamps, the front wheels turned by the
 *        steering, and the dynamic trajectory ladder - back from the rear
 *        bumper in reverse, ahead from the front one otherwise.
 *
 * All detailed chassis/glasshouse/wheel/beam/ladder geometry renders inside a
 * single custom draw callback on @c canvas so the illustration costs fewer
 * LVGL heap objects than a plain box.
 */
struct CarView {
    lv_obj_t  *canvas = nullptr;    /**< Custom-drawn bay, silhouette & beams.    */
    lv_obj_t  *body = nullptr;      /**< Chassis bounds box (kept for geometry).  */
    lv_obj_t  *side[6] = {};        /**< Doors FL FR RL RR, boot, bonnet (lines). */
    lv_obj_t  *corner[4] = {};      /**< Indicator lamps FL FR RL RR.             */
    lv_obj_t  *head[2] = {};        /**< Headlights.                              */
    lv_obj_t  *path[2] = {};        /**< Outer corner trajectory rails.           */
    lv_point_t *pts = nullptr;      /**< Ends of side + path lines.               */
    CarGeom    g;
    float      ppm = 20;            /**< Pixels a metre.                          */
    int        cx = 0, axleY = 0;   /**< Centre line and rear axle, in the parent. */
    int        top = 0, bottom = 0; /**< The room the path may use.               */
    int        bayX = 0, bayY = 0, bayW = 0, bayH = 0;
    bool       bayCard = false;     /**< Draw a rounded GT card behind the bay.   */
    bool       showHud = false;     /**< Draw subtle gear & angle HUD in the bay. */
    uint32_t   pathRgb = 0;         /**< Colour of trajectory rungs.              */
    int16_t    lastDeg = INT16_MIN;
    int8_t     lastDir = 0;         /**< -1 back, 1 ahead, 0 no path shown.       */
    bool       lastAngleOk = false;
    int8_t     lastSide[6] = {9, 9, 9, 9, 9, 9};
    uint8_t    lastLamps = 0xFF;
    int8_t     lastHandbrake = -2;
    char       lastGear = -1;
};

/** @brief Build the car in @p parent, centred on @p cx, its rear axle at
 *         @p axleY, @p ppm pixels a metre; the path keeps within top..bottom. */
void carBuild(CarView &v, lv_obj_t *parent, int cx, int axleY, float ppm, int top, int bottom,
              const CarGeom &g);
/** @brief Show @p s: only what changed is redrawn. */
void carUpdate(CarView &v, const CarState &s);

/** @brief The "car" screen: the car from above and what is open, in words. */
struct CarScreenView {
    CarView   car;
    lv_obj_t *status = nullptr;     /**< One line over the car (round).           */
    lv_obj_t *vals = nullptr;       /**< Doors, boot, bonnet, lights, handbrake:
                                         one label, a line each (landscape).     */
    char      lastStatus[40] = "";
    char      lastVals[160] = "";
    uint32_t  lastStatusRgb = 0;
    uint8_t   lastFontSmall = 2;
};
void carScreenBuild(CarScreenView &v, lv_obj_t *parent, int w, int h, const CarGeom &g,
                    const char *title = nullptr);
void carScreenUpdate(CarScreenView &v, const CarState &s);

/** @brief The parking screen's widgets and what they show now. */
struct ParkView {
    uint16_t  metric = 0;              /**< The steering angle's metric.        */
    lv_obj_t *rim = nullptr, *lock = nullptr;
    lv_obj_t *line[4] = {};            /**< Three spokes, then the top stripe.  */
    lv_point_t *pts = nullptr;         /**< Their ends (LVGL keeps the address). */
    lv_obj_t *value = nullptr, *word = nullptr;
    CarView   car;                     /**< The "path" view: the car from above. */
    bool      pathView = false;
    int       cx = 0, cy = 0, r = 0;   /**< The wheel, in the parent.           */
    int       hub = 0;                 /**< Where the spokes start.             */
    float     steerMax = 540;          /**< Full lock, either way [deg].        */
    float     straight = 10;           /**< "Straight" within this [deg].       */
    int16_t   lastDeg = INT16_MIN;
    int8_t    lastSide = 2;            /**< 1 left, -1 right, 0 straight.       */
    bool      lastOk = true;
    char      lastValue[12] = "", lastWord[24] = "";
};

/**
 * @brief Build the parking screen in @p parent (w x h px): the steering wheel,
 *        turned as the driver has it, an arc from straight ahead to full lock,
 *        the angle, and which way - or STRAIGHT, in green, within
 *        @p straightDeg of the centre. With @p pathView the car from above
 *        and its path take the wheel's place.
 * @param steerMax Full lock either way [deg] (the arc's ends).
 */
void parkBuild(ParkView &v, lv_obj_t *parent, int w, int h, float steerMax, float straightDeg,
               bool pathView = false, const CarGeom &g = CarGeom(),
               const char *title = nullptr);
/**
 * @brief Turn the wheel. ISO 8855 signs, as the master sends the angle:
 *        positive is to the left (the wheel turns anticlockwise).
 * @param ok Whether the angle is known; if not, "--" and no wheel position.
 * @param car The rest of the car, for the path view (may be null).
 */
void parkUpdate(ParkView &v, float deg, bool ok, const CarState *car = nullptr);
