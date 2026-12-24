#pragma once
/**
 * @file LogBook.h
 * @brief What the node works out from the car's values: when things happened,
 *        this drive and the ones before, totals, the tank, new trouble codes.
 *        Plain C++, tested on a PC (nodes/test_host).
 *
 * The node is at home and hears the car only near it. A drive comes from the
 * master's own recording of it, fetched once the car is parked in range
 * (Fetcher.h): replay() runs its rows through the same update() as the live
 * values, on the recording's clock, and adopt() takes the result over.
 * Without recordings the odometer says how far an outing went, and nothing
 * more (Drive::BLIND).
 *
 * update() runs ten times a second. A drive starts with the engine and ends
 * GAP_MS after it stops (a short stop is part of the drive). What is worth
 * keeping is in one plain struct (BookState), saved as it is.
 *
 * Times: the clock comes from the home network. A Stamp keeps the node's own
 * milliseconds too, and settles into a time once the clock is known.
 */
#include <stddef.h>
#include <stdint.h>

#include "MasterClock.h"
#include "TelemetryListener.h"

struct Stamp {
    int64_t  at = 0;     ///< Unix time, 0 = not known (yet).
    uint32_t ms = 0;     ///< This boot's clock, 0 = from an earlier boot.
};

/** One drive, going on or over. */
struct Drive {
    Stamp    started, ended;
    uint32_t engineMs = 0, movingMs = 0, coastMs = 0, warmMs = 0;
    float    km = 0, litres = 0, cost = 0;
    float    topKmh = 0, topG = 0, lowVolt = 0, knock = 0;   ///< lowVolt 0: not known. knock: most timing pulled, <= 0.
    int16_t  hotCoolant = -99, hotGearbox = -99;             ///< -99: not known.
    uint16_t topRpm = 0, misfires = 0;
    uint8_t  brakes = 0, starts = 0, corners = 0;
    uint8_t  flags = 0;
    uint32_t file = 0;                       ///< The recording it is from, 0 = none.
    static constexpr uint8_t BLIND = 1;      ///< Not recorded, most of it out of hearing: distance and times only.
    static constexpr uint8_t FUEL_KNOWN = 2; ///< The car says what it burns.
    static constexpr uint8_t KNOCK_KNOWN = 4, MISFIRE_KNOWN = 8, G_KNOWN = 16;
};

enum BookEventType : uint8_t {
    EV_NONE, EV_DRIVE_STARTED, EV_DRIVE_FINISHED, EV_REFUELLED, EV_TROUBLE_CODE, EV_CODES_CLEARED,
    EV_MIL_ON, EV_MIL_OFF, EV_MISFIRE, EV_OVERHEATING, EV_TESTS_DONE, EV_TYPES
};
extern const char *const BOOK_EVENT_NAMES[EV_TYPES];   ///< "drive_finished"... ([0] unused).

struct BookEvent {
    uint8_t  type = EV_NONE;
    Stamp    at;
    float    a = 0, b = 0, c = 0, d = 0;  ///< By type: LogBook.cpp, eventText().
    uint32_t code = 0;                    ///< EV_TROUBLE_CODE: the packed value.
};

struct BookState {
    static constexpr uint32_t MAGIC = 0x424B3032;   ///< "10KB": another layout is another magic.
    static constexpr size_t KEEP_DRIVES = 20, KEEP_EVENTS = 12, KEEP_CODES = 8, KEEP_FILES = 64;
    uint32_t magic = MAGIC;
    uint32_t size = 0;
    // Since the node was set up
    double   km = 0, litres = 0, cost = 0;
    uint32_t engineS = 0, idleS = 0, drives = 0, starts = 0;
    // The tank
    float    tankL = -1;                            ///< Litres left, by our own reckoning; -1 not known.
    float    tankKm = 0, tankUsed = 0, tankCost = 0, tankKnock = 0;
    float    filledL = 0, prevTankKm = 0, prevTankUsed = 0, prevTankKnock = 0;
    Stamp    filledAt;
    // The trip meter
    float    tripKm = 0, tripL = 0;
    uint32_t tripS = 0;
    Stamp    tripSince;
    // When things happened
    Stamp    engineAt, parkedAt, leftAt, arrivedAt, heardAt;
    uint8_t  home = 1;                              ///< The car is at home, as far as we know.
    uint8_t  driving = 0;                           ///< `now` is a drive that has not ended.
    uint8_t  mil = 0, milKnown = 0, codesKnown = 0, codes = 0;
    uint32_t code[KEEP_CODES] = {0};
    uint32_t tests = 0;                             ///< The car's self-tests (SelfTests.h), 0 = not known.
    double   odometer = -1;                         ///< Last one heard, km.
    Drive    now;                                   ///< This drive, or the last one.
    Drive    last[KEEP_DRIVES];                     ///< Newest first.
    uint8_t  lastCount = 0;
    uint8_t  levelRecorded = 0;                     ///< The recordings have the fuel level: the tank is reckoned from them.
    uint32_t fetched[KEEP_FILES] = {0};             ///< Recordings already in the book (LogBook::mark), newest first.
    uint8_t  channel = 0;                           ///< The radio channel the car was last heard on, 0 = not yet.
    uint8_t  caughtUp = 0;                          ///< All there were when the node was new are in: from now on they are news.
    MasterClock clock;                              ///< When they were.
    uint8_t  eventCount = 0;
    BookEvent event[KEEP_EVENTS];                   ///< Oldest first, not delivered yet.
};

/** The drive's line and its speed, for the picture (Picture.h). */
struct Track {
    static constexpr size_t POINTS = 480, SPEEDS = 200;
    static constexpr uint32_t MAGIC = 0x54523031;
    uint32_t magic = MAGIC;
    uint16_t n = 0, speeds = 0;
    float    unit = 1;                  ///< Metres to a step of x and y.
    float    gapM = 10;                 ///< Metres between two points.
    float    speedEvery = 2;            ///< Seconds between two speeds.
    float    x = 0, y = 0, heading = 0; ///< Where the car is now: metres, radians.
    float    sinceM = 0, sinceS = 0, speedSum = 0;
    uint16_t speedN = 0;
    uint16_t turned = 0;                ///< Points with the turn rate known: none, and there is no line to draw.
    int16_t  px[POINTS], py[POINTS];
    uint8_t  pv[POINTS];                ///< Speed at the point, km/h.
    uint8_t  v[SPEEDS];                 ///< Speed over time, km/h.
    void clear();
    /** @p yawDegS: the turn rate, positive to the left; NAN where the car does not say. */
    void add(float kmh, float yawDegS, float dtS);
private:
    void point(float kmh);
};

/** What the car is doing, from the values heard. */
struct CarNow {
    bool heard = false, awake = false, engine = false, moving = false;
};

struct BookSettings {
    float tankLitres = 65, price = 0;
    bool  recorded = false;          ///< The drives come from the master's recordings: live, only what is seen at home.
};

class LogBook {
public:
    static constexpr uint32_t GAP_MS = 90000;        ///< The engine off this long: the drive is over.
    static constexpr uint32_t LOST_MS = 60000;       ///< A running car not heard this long: it left.
    static constexpr float    CO2_PER_LITRE = 2.31f; ///< kg, petrol.

    /** Carry on from what was saved (nullptr: nothing was, or it did not read). */
    void begin(const BookState *saved, const Track *track);
    /** @p epoch: unix time, 0 while the clock is not known. */
    void update(const TelemetryListener &car, uint32_t nowMs, int64_t epoch, const BookSettings &cfg);
    /** The radio is away from the car's channel (on a visit to the home
     *  network): that nothing is heard then says nothing about the car. */
    void deaf(bool away) { _deaf = away; }
    void resetTrip(uint32_t nowMs);

    /* A recording, run through a second log book: replay() with the live one's
     * state, update() for every row on the recording's own milliseconds,
     * finish(), and the live one adopt()s it. Dropped instead, nothing has
     * changed. */
    void replay(const BookState &from, uint32_t file);
    void finish(uint32_t nowMs, int64_t epoch);
    /** @p mark: the recording's, which will not be fetched again. @p news: tell
     *  what happened in it (not for old drives, fetched by a new node). */
    void adopt(const LogBook &replayed, uint32_t mark, bool news);
    /** A recording by its number and size - numbers start over when all are deleted. */
    static uint32_t mark(uint32_t number, uint32_t bytes) { return (number * 2654435761u ^ bytes) | 1; }
    bool fetched(uint32_t mark) const;
    void channel(uint8_t c) { if (c && _s.channel != c) { _s.channel = c; _urgent = true; } }
    void caughtUp() { if (!_s.caughtUp) { _s.caughtUp = 1; _urgent = true; } }
    /** The master's own clock, as its messages say it. */
    void clock(uint32_t masterMs, int64_t epoch) { _s.clock.heard(masterMs, epoch); }

    const CarNow    &car() const { return _car; }
    const BookState &state() const { return _s; }
    const Track     &track() const { return _track; }
    float consumption() const;                        ///< L/100 km to reckon the range with.
    float rangeKm() const;                            ///< -1 not known.
    /** Something worth writing to the flash at once (a drive over, a fill-up). */
    bool  takeUrgent() { const bool u = _urgent; _urgent = false; return u; }
    /** The picture is another one than at the last call. */
    bool  takeNewPicture() { const bool p = _newPicture; _newPicture = false; return p; }
    const BookEvent *firstEvent() const { return _s.eventCount ? &_s.event[0] : nullptr; }
    void  eventDelivered();
    /** An event as Home Assistant's event entity takes it. */
    static size_t eventText(const BookEvent &e, char *out, size_t cap);

private:
    void event(uint8_t type, uint32_t now, float a = 0, float b = 0, float c = 0, float d = 0, uint32_t code = 0);
    void startDrive(uint32_t now);
    void endDrive(uint32_t now);
    void drive(const TelemetryListener &car, uint32_t now, float dtS, const BookSettings &cfg);
    void tank(const TelemetryListener &car, uint32_t now, float dtS, float burned, const BookSettings &cfg);
    void codes(const TelemetryListener &car, uint32_t now);
    void place(uint32_t now);
    void settle(uint32_t now, int64_t epoch);

    BookState _s;
    Track     _track;
    CarNow    _car;
    bool      _urgent = false, _newPicture = false, _begun = false;
    bool      _replay = false;                        ///< A recording is run through it.
    bool      _deaf = false;
    uint32_t  _file = 0;
    uint32_t  _lastMs = 0, _engineOnMs = 0, _engineOffMs = 0, _stopMs = 0;
    bool      _awakeSeen = false, _stopSeen = false, _offSeen = false;
    uint32_t  _heardMs = 0;
    uint32_t  _silentMs = 0, _asleepMs = 0;           ///< Listened so long without the master; without the car's own bus.
    bool      _engineAtLast = false;                  ///< The engine was on when the car was last heard.
    double    _odoHeard = -1;                         ///< The odometer when it was last heard.
    float     _kmSinceOdo = 0;                        ///< Driven by the speed since the odometer last moved.
    bool      _odoSeen = false, _gap = false;         ///< _gap: not heard for a while, the odometer not looked at since.
    uint32_t  _gapMs = 0, _gapLen = 0, _speedMs = 0;
    // Edges and averages
    float     _g = 0, _yaw0 = 0, _level = -1, _levelS = 0;
    float     _tankKm0 = 0, _tankUsed0 = 0, _tankCost0 = 0, _tankKnock0 = 0;   ///< The tank at the last engine start.
    uint32_t  _brakeMs = 0, _startMs = 0, _cornerMs = 0, _hotMs = 0;
    bool      _braked = false, _launched = false, _cornered = false, _hot = false, _warming = false;
    float     _rough[4] = {0, 0, 0, 0};
    uint32_t  _misfireMs = 0;
    bool      _misfireSaid = false;
    float     _idleMs = 0, _engMs = 0, _tripMs = 0;
};
