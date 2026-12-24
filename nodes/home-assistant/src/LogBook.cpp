/**
 * @file LogBook.cpp
 * @brief See LogBook.h.
 */
#include "LogBook.h"

#include <math.h>
#include <string.h>

#include <new>

#include "SelfTests.h"

namespace {
constexpr uint32_t FRESH_MS = 2500;      ///< A value older than this is not integrated on.
constexpr float    BRAKE_G = 0.35f, START_G = 0.35f, CORNER_G = 0.45f, G_REARM = 0.20f;
constexpr uint32_t G_HOLD_MS = 300;
constexpr float    HOT_C = 108;          ///< As the screens' overheating lamp.
constexpr float    WARM_FROM_C = 60, WARM_C = 80;
constexpr float    MAF_TO_LPH = 3600.0f / 14.7f / 745.0f;   ///< Petrol, at lambda 1.
constexpr float    PI_F = 3.14159265f;

Stamp stampNow(uint32_t now) { Stamp s; s.ms = now ? now : 1; return s; }
void settleOne(Stamp &s, uint32_t now, int64_t epoch) {
    if (!s.at && s.ms) s.at = epoch - (int64_t)((now - s.ms) / 1000);
}
template <class F> void eachStamp(BookState &s, F f) {
    Stamp *all[] = {&s.filledAt, &s.tripSince, &s.engineAt, &s.parkedAt, &s.leftAt, &s.arrivedAt, &s.heardAt,
                    &s.now.started, &s.now.ended};
    for (Stamp *p : all) f(*p);
    for (size_t i = 0; i < s.lastCount && i < BookState::KEEP_DRIVES; i++) { f(s.last[i].started); f(s.last[i].ended); }
    for (size_t i = 0; i < s.eventCount && i < BookState::KEEP_EVENTS; i++) f(s.event[i].at);
}
/** Whole seconds out of a millisecond remainder that keeps what is left. */
uint32_t wholeSeconds(float &ms) {
    const uint32_t s = (uint32_t)(ms / 1000.0f);
    ms -= (float)s * 1000.0f;
    return s;
}
float limited(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
}  // namespace

/* ── The track ─────────────────────────────────────────────────────────────── */

void Track::clear() {
    const uint32_t m = MAGIC;
    memset((void *)this, 0, sizeof *this);
    magic = m;
    unit = 1;
    gapM = 10;
    speedEvery = 2;
}

void Track::point(float kmh) {
    // Too far for the unit: twice the unit, half the figures.
    while (fabsf(x / unit) > 32000 || fabsf(y / unit) > 32000) {
        unit *= 2;
        for (size_t i = 0; i < n; i++) { px[i] = (int16_t)(px[i] / 2); py[i] = (int16_t)(py[i] / 2); }
    }
    if (n >= POINTS) {                          // full: every second point, twice as far apart
        for (size_t i = 0; i < POINTS / 2; i++) { px[i] = px[2 * i]; py[i] = py[2 * i]; pv[i] = pv[2 * i]; }
        n = POINTS / 2;
        gapM *= 2;
    }
    px[n] = (int16_t)lroundf(x / unit);
    py[n] = (int16_t)lroundf(y / unit);
    pv[n] = (uint8_t)limited(kmh + 0.5f, 0, 255);
    n++;
    sinceM = 0;
}

void Track::add(float kmh, float yawDegS, float dtS) {
    // Yaw is positive to the left (ISO 8855); heading 0 is straight up the picture.
    const float m = kmh / 3.6f * dtS;
    if (isfinite(yawDegS)) {
        heading += yawDegS * (PI_F / 180.0f) * dtS;
        if (turned < 65535) turned++;
    }
    if (heading > PI_F) heading -= 2 * PI_F;
    if (heading < -PI_F) heading += 2 * PI_F;
    x -= m * sinf(heading);
    y += m * cosf(heading);
    if (!n) point(kmh);
    sinceM += m;
    if (sinceM >= gapM) point(kmh);
    speedSum += kmh;
    speedN++;
    sinceS += dtS;
    if (sinceS >= speedEvery) {
        if (speeds >= SPEEDS) {
            for (size_t i = 0; i < SPEEDS / 2; i++) v[i] = (uint8_t)((v[2 * i] + v[2 * i + 1] + 1) / 2);
            speeds = SPEEDS / 2;
            speedEvery *= 2;
        }
        v[speeds++] = (uint8_t)limited(speedSum / speedN + 0.5f, 0, 255);
        sinceS = speedSum = 0;
        speedN = 0;
    }
}

/* ── The book ──────────────────────────────────────────────────────────────── */

void LogBook::begin(const BookState *saved, const Track *track) {
    _s = BookState();
    _s.size = sizeof(BookState);
    _track.clear();
    if (saved && saved->magic == BookState::MAGIC && saved->size == sizeof(BookState) &&
        saved->lastCount <= BookState::KEEP_DRIVES && saved->eventCount <= BookState::KEEP_EVENTS) {
        _s = *saved;
        eachStamp(_s, [](Stamp &s) { s.ms = 0; });
        if (track && track->magic == Track::MAGIC && track->n <= Track::POINTS && track->speeds <= Track::SPEEDS &&
            track->unit >= 1 && track->gapM >= 1 && track->speedEvery >= 1)
            _track = *track;
    }
    for (float &r : _rough) r = -1;
    _tankKm0 = _s.tankKm; _tankUsed0 = _s.tankUsed; _tankCost0 = _s.tankCost; _tankKnock0 = _s.tankKnock;
    _odoHeard = _s.odometer;
    _engineAtLast = _s.driving != 0;
}

void LogBook::event(uint8_t type, uint32_t now, float a, float b, float c, float d, uint32_t code) {
    if (_s.eventCount >= BookState::KEEP_EVENTS) {        // full: the oldest goes
        memmove(&_s.event[0], &_s.event[1], (BookState::KEEP_EVENTS - 1) * sizeof(BookEvent));
        _s.eventCount--;
    }
    BookEvent &e = _s.event[_s.eventCount++];
    e = BookEvent();
    e.type = type;
    e.at = stampNow(now);
    e.a = a; e.b = b; e.c = c; e.d = d;
    e.code = code;
    _urgent = true;
}

void LogBook::eventDelivered() {
    if (!_s.eventCount) return;
    _s.eventCount--;
    memmove(&_s.event[0], &_s.event[1], _s.eventCount * sizeof(BookEvent));
    _urgent = true;
}

void LogBook::startDrive(uint32_t now) {
    _s.now = Drive();
    _s.now.started = _s.now.ended = stampNow(now);
    _s.driving = 1;
    _track.clear();
    _misfireSaid = _hot = _warming = false;
    _g = 0;
    event(EV_DRIVE_STARTED, now);
}

void LogBook::endDrive(uint32_t now) {
    _s.driving = 0;
    _urgent = true;
    if (_s.now.km < 0.2f && _s.now.movingMs < 60000) {    // only started, or moved on the spot: no drive
        _s.now = _s.lastCount ? _s.last[0] : Drive();
        _track.clear();
        // ...and its start is not worth an event either, if it is still here.
        if (_s.eventCount && _s.event[_s.eventCount - 1].type == EV_DRIVE_STARTED) _s.eventCount--;
        return;
    }
    _s.now.file = _file;
    size_t at = 0;                                     // newest first; a recording that came late goes where it belongs
    while (_file && at < _s.lastCount && _s.last[at].file > _file) at++;
    if (at < BookState::KEEP_DRIVES) {
        memmove(&_s.last[at + 1], &_s.last[at], (BookState::KEEP_DRIVES - 1 - at) * sizeof(Drive));
        _s.last[at] = _s.now;
        if (_s.lastCount < BookState::KEEP_DRIVES) _s.lastCount++;
    }
    _s.drives++;
    _newPicture = true;
    event(EV_DRIVE_FINISHED, now, _s.now.km, (float)_s.now.engineMs / 60000.0f, _s.now.litres, _s.now.topKmh);
}

void LogBook::resetTrip(uint32_t now) {
    _s.tripKm = _s.tripL = 0;
    _s.tripS = 0;
    _tripMs = 0;
    _s.tripSince = stampNow(now);
    _urgent = true;
}

float LogBook::consumption() const {
    if (_s.tankKm >= 50 && _s.tankUsed >= 2) return _s.tankUsed / _s.tankKm * 100.0f;
    if (_s.km >= 50 && _s.litres >= 2) return (float)(_s.litres / _s.km * 100.0);
    return 10.0f;
}

float LogBook::rangeKm() const { return _s.tankL < 0 ? -1.0f : _s.tankL / consumption() * 100.0f; }

void LogBook::place(uint32_t now) {
    if (_car.heard) {
        if (!_s.home) {
            _s.home = 1;
            _s.arrivedAt = stampNow(now);
            _urgent = true;
        }
    } else if (_s.home && _heardMs && _silentMs >= LOST_MS && _engineAtLast) {
        _s.home = 0;                                   // it was running, and is gone: it left
        _s.leftAt = stampNow(_heardMs);
        _urgent = true;
    }
}

/* ── Recordings ────────────────────────────────────────────────────────────── */

void LogBook::replay(const BookState &from, uint32_t file) {
    new (this) LogBook();                              // afresh, where it stands: too big for a stack
    begin(&from, nullptr);
    _s.driving = 0;                                    // a drive of the live book's is not the recording's
    _s.eventCount = 0;                                 // only what happens in it
    _s.now = Drive();
    _odoHeard = -1;                                    // a recording has no holes to fill
    _replay = true;
    _file = file;
}

void LogBook::finish(uint32_t now, int64_t epoch) {
    if (_s.driving) endDrive(now);
    settle(now, epoch);
}

bool LogBook::fetched(uint32_t mark) const {
    for (uint32_t f : _s.fetched) if (f == mark) return true;
    return false;
}

void LogBook::adopt(const LogBook &r, uint32_t mark, bool news) {
    const BookState &n = r._s;
    const uint32_t before = _s.drives;
    _s.km = n.km; _s.litres = n.litres; _s.cost = n.cost;
    _s.engineS = n.engineS; _s.idleS = n.idleS; _s.drives = n.drives; _s.starts = n.starts;
    _s.tankL = n.tankL; _s.tankKm = n.tankKm; _s.tankUsed = n.tankUsed; _s.tankCost = n.tankCost; _s.tankKnock = n.tankKnock;
    _s.filledL = n.filledL; _s.prevTankKm = n.prevTankKm; _s.prevTankUsed = n.prevTankUsed; _s.prevTankKnock = n.prevTankKnock;
    _s.filledAt = n.filledAt;
    _s.tripKm = n.tripKm; _s.tripL = n.tripL; _s.tripS = n.tripS;
    _s.levelRecorded = n.levelRecorded;
    memcpy(_s.last, n.last, sizeof _s.last);
    _s.lastCount = n.lastCount;
    // Its milliseconds were the recording's: a time not known by now never will be.
    for (size_t i = 0; i < _s.lastCount; i++) _s.last[i].started.ms = _s.last[i].ended.ms = 0;
    _s.filledAt.ms = 0;
    if (_s.lastCount) _s.now = _s.last[0];
    if (n.drives != before) {
        if (_s.last[0].file == r._file) { _track = r._track; _newPicture = true; }
        for (size_t i = 0; news && i < n.eventCount; i++) {
            if (n.event[i].type == EV_DRIVE_STARTED) continue;      // long over
            event(n.event[i].type, 1, n.event[i].a, n.event[i].b, n.event[i].c, n.event[i].d, n.event[i].code);
            _s.event[_s.eventCount - 1].at.at = n.event[i].at.at;
            _s.event[_s.eventCount - 1].at.ms = 0;
        }
    }
    memmove(&_s.fetched[1], &_s.fetched[0], (BookState::KEEP_FILES - 1) * sizeof _s.fetched[0]);
    _s.fetched[0] = mark;
    _urgent = true;
}

void LogBook::codes(const TelemetryListener &car, uint32_t now) {
    float v = 0;
    if (car.get(METRIC_ID_MIL, v, now, 5000)) {
        const uint8_t on = v != 0.0f;
        if (_s.milKnown && on != _s.mil) event(on ? EV_MIL_ON : EV_MIL_OFF, now);
        _s.mil = on;
        _s.milKnown = 1;
    }
    if (car.get(METRIC_ID_SELF_TESTS, v, now, 5000) && v > 0) {
        const uint32_t tests = (uint32_t)(v + 0.5f);
        if (selfTestsOpen(_s.tests) && selfTestsThere(tests) && !selfTestsOpen(tests)) event(EV_TESTS_DONE, now, selfTestsThere(tests));
        if (selfTestsThere(tests)) _s.tests = tests;
    }
    if (!car.get(METRIC_ID_DTC_TOTAL, v, now, 5000)) return;
    const int total = (int)(v + 0.5f);
    const uint8_t n = (uint8_t)(total < 0 ? 0 : total > (int)BookState::KEEP_CODES ? (int)BookState::KEEP_CODES : total);
    uint32_t have[BookState::KEEP_CODES] = {0};
    for (uint8_t i = 0; i < n; i++) {
        if (!car.get((uint16_t)(METRIC_ID_DTC_1 + i), v, now, 5000) || v <= 0) return;   // not all here yet
        have[i] = (uint32_t)(v + 0.5f);
    }
    // The same code is the same number from the same computer, whether pending or stored by now.
    auto same = [](uint32_t a, uint32_t b) { return (a & ~(3u << 16)) == (b & ~(3u << 16)); };
    if (_s.codesKnown) {
        for (uint8_t i = 0; i < n; i++) {
            bool known = false;
            for (uint8_t k = 0; k < _s.codes; k++) known = known || same(have[i], _s.code[k]);
            if (!known) event(EV_TROUBLE_CODE, now, 0, 0, 0, 0, have[i]);
        }
        if (!n && _s.codes) event(EV_CODES_CLEARED, now, _s.codes);
    }
    memcpy(_s.code, have, sizeof have);
    _s.codes = n;
    _s.codesKnown = 1;
}

void LogBook::tank(const TelemetryListener &car, uint32_t now, float dtS, float burned, const BookSettings &cfg) {
    if (_s.tankL >= 0) _s.tankL = fmaxf(0, _s.tankL - burned);
    float pct = 0;
    const bool known = car.get(METRIC_ID_FUEL_LEVEL, pct, now, 12000) ||
                       car.get(METRIC_ID_FUEL_FILTERED, pct, now, 12000) || car.get(METRIC_ID_FUEL_MAIN, pct, now, 12000);
    if (!_car.engine) {                                // the next start reads the tank anew
        _level = -1;
        _levelS = 0;
        return;
    }
    if (!known || cfg.tankLitres < 5) return;
    if (_replay) _s.levelRecorded = 1;
    // The needle swings with the road (60 to 47 % on one drive that burned 0.7 L):
    // our own reckoning goes by what is burned, and follows it only slowly.
    const float reading = limited(pct, 0, 100) * cfg.tankLitres / 100.0f;
    if (_level < 0) _level = reading;
    else            _level += (reading - _level) * fminf(1, dtS / 40.0f);
    _levelS += dtS;
    // After the ignition a needle takes its time to rise: wait until the average has caught up with it.
    const bool settled = _levelS >= 30 && fabsf(reading - _level) < cfg.tankLitres * 0.04f;
    if (_s.tankL < 0) {
        if (settled) _s.tankL = _level;
        return;
    }
    if (settled && _levelS >= 45 && _level - _s.tankL >= fmaxf(8, cfg.tankLitres * 0.12f)) {
        _s.filledL = _level - _s.tankL;
        _s.filledAt = _s.engineAt;                     // filled before this start: what came since is the new tank's
        _s.prevTankKm = _tankKm0;
        _s.prevTankUsed = _tankUsed0;
        _s.prevTankKnock = _tankKnock0;
        _s.tankL = _level;
        _s.tankKm -= _tankKm0;
        _s.tankUsed -= _tankUsed0;
        _s.tankCost -= _tankCost0;
        _s.tankKnock = _s.now.knock;
        _tankKm0 = _tankUsed0 = _tankCost0 = _tankKnock0 = 0;
        event(EV_REFUELLED, now, _s.filledL, _s.prevTankKm,
              _s.prevTankKm >= 1 ? _s.prevTankUsed / _s.prevTankKm * 100.0f : 0);
    } else if (_car.moving) {
        _s.tankL += (_level - _s.tankL) * dtS / 1800.0f;
    }
}

void LogBook::drive(const TelemetryListener &car, uint32_t now, float dtS, const BookSettings &cfg) {
    Drive &d = _s.now;
    const uint32_t dtMs = (uint32_t)(dtS * 1000.0f + 0.5f);
    float v = 0, kmh = 0, rpm = 0, burned = 0;
    const bool speedKnown = car.get(METRIC_ID_SPEED, kmh, now, FRESH_MS) && kmh >= 0 && kmh < 400;
    const bool rpmKnown = car.get(METRIC_ID_RPM, rpm, now, FRESH_MS) && rpm >= 0 && rpm < 20000;

    /* Distance: the speed over time. */
    if (speedKnown) {
        const float km = kmh / 3600.0f * dtS;
        d.km += km;
        _s.km += km;
        _s.tankKm += km;
        _s.tripKm += km;
        _kmSinceOdo += km;
        if (_car.moving) d.movingMs += dtMs;
        if (kmh > d.topKmh) d.topKmh = kmh;
        float yaw = 0;
        if (car.get(METRIC_ID_YAW_RATE, yaw, now, FRESH_MS)) {
            // Standing, the car does not turn: what the sensor reads then is its own offset.
            if (kmh < 0.5f && fabsf(yaw) < 2) _yaw0 += (yaw - _yaw0) * fminf(1, dtS / 5.0f);
            _track.add(kmh, kmh < 0.5f ? 0 : yaw - _yaw0, dtS);
        } else {
            _track.add(kmh, NAN, dtS);
        }
    }

    /* Time, and what the engine burns. */
    if (_car.engine) {
        d.engineMs += dtMs;
        d.ended = stampNow(now);
        _engMs += dtMs;
        _tripMs += dtMs;
        if (!_car.moving) _idleMs += dtMs;
        _s.engineS += wholeSeconds(_engMs);
        _s.tripS += wholeSeconds(_tripMs);
        _s.idleS += wholeSeconds(_idleMs);
        float rate = 0, cut = 0;
        bool known = car.get(METRIC_ID_FUEL_RATE, rate, now, FRESH_MS) || car.get(METRIC_ID_FUEL_FLOW, rate, now, FRESH_MS);
        const bool cutKnown = car.get(METRIC_ID_FUEL_CUT, cut, now, FRESH_MS);
        if (!known && car.get(METRIC_ID_MAF, v, now, FRESH_MS)) {
            rate = cutKnown && cut != 0.0f ? 0 : v * MAF_TO_LPH;
            known = true;
        }
        if (known) {
            burned = limited(rate, 0, 150) / 3600.0f * dtS;
            d.flags |= Drive::FUEL_KNOWN;
            d.litres += burned;
            _s.litres += burned;
            _s.tankUsed += burned;
            _s.tripL += burned;
            const float cost = burned * cfg.price;
            _s.cost += cost;
            // A price set only now goes for what this drive and this tank burned before it, too.
            d.cost = d.cost > 0 ? d.cost + cost : d.litres * cfg.price;
            _s.tankCost = _s.tankCost > 0 ? _s.tankCost + cost : _s.tankUsed * cfg.price;
        }
        if (_car.moving && cutKnown && cut != 0.0f) d.coastMs += dtMs;
        if (rpmKnown && rpm > d.topRpm) d.topRpm = (uint16_t)rpm;
        if (d.engineMs > 10000 && car.get(METRIC_ID_BATT_VOLTAGE, v, now, 12000) && v > 5 && v < 20 &&
            (d.lowVolt == 0 || v < d.lowVolt)) d.lowVolt = v;
    }

    /* Temperatures, the warm-up, overheating. */
    if (car.get(METRIC_ID_COOLANT_TEMP, v, now, 12000) && v > -50 && v < 200) {
        if (d.hotCoolant == -99 && d.engineMs < 60000 && v < WARM_FROM_C) _warming = true;
        if (v > d.hotCoolant) d.hotCoolant = (int16_t)lroundf(v);
        if (_warming && _car.engine) {
            d.warmMs += dtMs;
            if (v >= WARM_C) _warming = false;
        }
        if (v < HOT_C) _hotMs = 0;
        else if (!_hotMs) _hotMs = now ? now : 1;
        else if (!_hot && now - _hotMs >= 3000) {
            _hot = true;
            event(EV_OVERHEATING, now, v);
        }
    }
    if (car.get(METRIC_ID_ATF_TEMP, v, now, 12000) && v > -50 && v < 250 && v > d.hotGearbox)
        d.hotGearbox = (int16_t)lroundf(v);

    /* Hard braking, starts and corners: the car's own g, smoothed over a third of a second. */
    float lon = 0, lat = 0;
    if (_car.moving && car.get(METRIC_ID_LON_ACCEL, lon, now, FRESH_MS) && car.get(METRIC_ID_LAT_ACCEL, lat, now, FRESH_MS)) {
        d.flags |= Drive::G_KNOWN;
        _g += (sqrtf(lon * lon + lat * lat) - _g) * fminf(1, dtS / 0.3f);
        if (_g > d.topG) d.topG = _g;
        auto hard = [&](bool over, bool under, uint32_t &since, bool &counted, uint8_t &count) {
            if (over) {
                if (!since) since = now ? now : 1;
                if (!counted && now - since >= G_HOLD_MS) { counted = true; if (count < 255) count++; }
            } else if (under) {
                since = 0;
                counted = false;
            }
        };
        hard(lon <= -BRAKE_G, lon > -G_REARM, _brakeMs, _braked, d.brakes);
        hard(lon >= START_G, lon < G_REARM, _startMs, _launched, d.starts);
        hard(fabsf(lat) >= CORNER_G, fabsf(lat) < G_REARM + 0.1f, _cornerMs, _cornered, d.corners);
    }

    /* Knock: what the engine computer takes back, on the move above 1000 rpm (standing, it repeats its last). */
    if (car.get(METRIC_ID_SSM_FINE_KNOCK, v, now, 6000) || car.get(METRIC_ID_SSM_KNOCK_CORR, v, now, 6000)) {
        d.flags |= Drive::KNOCK_KNOWN;
        if (_car.moving && rpmKnown && rpm > 1000 && v < 0 && v > -40) {
            if (v < d.knock) d.knock = v;
            if (v < _s.tankKnock) _s.tankKnock = v;
        }
    }

    /* Misfires: what the engine computer's counters go up by. */
    for (int i = 0; i < 4; i++) {
        if (!car.get((uint16_t)(METRIC_ID_SSM_ROUGH_C1 + i), v, now, 6000) || v < 0) continue;
        d.flags |= Drive::MISFIRE_KNOWN;
        const float before = _rough[i];
        _rough[i] = v;
        if (before < 0) continue;
        const float up = v > before ? v - before : v < before ? v : 0;
        if (up <= 0) continue;
        d.misfires = (uint16_t)fminf(65000, d.misfires + up + 0.5f);
        if (!_misfireSaid || now - _misfireMs >= 300000) {
            _misfireSaid = true;
            _misfireMs = now;
            event(EV_MISFIRE, now, (float)(i + 1), d.misfires, rpmKnown ? rpm : 0, speedKnown ? kmh : 0);
        }
    }
    tank(car, now, dtS, burned, cfg);
}

void LogBook::settle(uint32_t now, int64_t epoch) {
    if (epoch) eachStamp(_s, [&](Stamp &s) { settleOne(s, now, epoch); });
}

void LogBook::update(const TelemetryListener &car, uint32_t now, int64_t epoch, const BookSettings &cfg) {
    const uint32_t since = _begun && !_deaf ? now - _lastMs : 0;       // time that has been listened to
    float dtS = _begun ? (float)(now - _lastMs) / 1000.0f : 0;
    if (dtS > (_replay ? 5.0f : 1.0f)) dtS = _replay ? 5.0f : 1.0f;   // held up: live, the odometer has the rest
    if (!_begun) _engineOffMs = now;
    _begun = true;
    _lastMs = now;

    /* What it is doing. */
    float v = 0, rpm = 0, kmh = 0;
    if (car.heard() && _heardMs != car.lastFrameMs()) {
        _heardMs = car.lastFrameMs() ? car.lastFrameMs() : 1;
        _silentMs = now - _heardMs < 0x80000000u ? now - _heardMs : 0;
        _s.heardAt = stampNow(_heardMs);
    } else {
        _silentMs += since;
    }
    _car.heard = _heardMs && _silentMs <= 3000;
    const bool rpmKnown = car.get(METRIC_ID_RPM, rpm, now, FRESH_MS);
    const bool speedKnown = car.get(METRIC_ID_SPEED, kmh, now, FRESH_MS);
    // The master repeats a value for some seconds after the car has gone quiet;
    // the car's own frames, counted, say at once that it has.
    const bool counted = car.get(METRIC_ID_MASTER_CAN_RX, v, now, 3000);
    if (_car.heard && (counted ? v > 0 : rpmKnown || speedKnown)) {
        _asleepMs = 0;
        _awakeSeen = true;
    } else {
        _asleepMs += since;
    }
    _car.awake = _awakeSeen && _asleepMs < 3000;

    const bool turning = _car.awake && rpmKnown && rpm >= (_car.engine ? 150.0f : 300.0f);
    if (turning) {
        if (!_engineOnMs) _engineOnMs = now ? now : 1;
        _offSeen = false;
        if (!_car.engine && now - _engineOnMs >= 500) {
            _car.engine = true;
            if (_replay || !cfg.recorded) _s.starts++;
            _s.engineAt = stampNow(now);
            _tankKm0 = _s.tankKm; _tankUsed0 = _s.tankUsed; _tankCost0 = _s.tankCost; _tankKnock0 = _s.tankKnock;
            if (!_s.driving && (_replay || !cfg.recorded)) startDrive(now);
        }
    } else {
        _engineOnMs = 0;
        // Out of hearing is not off: it may have driven away.
        const bool gone = (!_car.heard || _deaf) && !_replay;
        if (gone) _offSeen = false;
        else if (!_offSeen) { _offSeen = true; if (_car.engine) _engineOffMs = now; }
        if (_car.engine && !gone && now - _engineOffMs >= (rpmKnown && _car.awake ? 1000u : 4000u)) {
            _car.engine = false;
            _s.parkedAt = stampNow(_engineOffMs);
            _urgent = true;
        }
    }
    if (_car.heard) _engineAtLast = _car.engine;
    if (speedKnown && kmh >= 2) { _car.moving = true; _stopSeen = false; }
    else if (_car.moving && (!speedKnown || kmh < 1)) {
        if (!_stopSeen) { _stopSeen = true; _stopMs = now; }
        if (now - _stopMs >= 2000) _car.moving = false;
    }

    /* The odometer: what the car drove while it was not heard. */
    uint32_t odoAt = 0;
    float odo = 0;
    if (speedKnown) {
        if (_speedMs && now - _speedMs > 5000) { _gap = true; _gapMs = now; _gapLen = now - _speedMs; }
        _speedMs = now ? now : 1;
    }
    if ((car.last(METRIC_ID_ODOMETER, odo, &odoAt) || car.last(METRIC_ID_SSM_ODOMETER, odo, &odoAt)) && odo > 0 &&
        now - odoAt < 3000 && (!_gap || odoAt - _gapMs < 0x80000000u)) {
        if ((_gap || !_odoSeen) && _odoHeard > 0) {
            const float missed = (float)(odo - _odoHeard) - _kmSinceOdo;
            // With recordings the drive is theirs to tell: counted here too, it would be there twice.
            if (missed > 0.15f && missed < 5000 && (_replay || !cfg.recorded)) {
                _s.km += missed;
                _s.tankKm += missed;
                _s.tripKm += missed;
                if (_s.driving) {
                    _s.now.km += missed;
                    if (!_odoSeen || _gapLen > 120000) _s.now.flags |= Drive::BLIND;
                }
            }
        }
        _gap = false;
        _odoSeen = true;
        if (odo != _odoHeard) { _odoHeard = odo; _kmSinceOdo = 0; }
        _s.odometer = odo;
    }

    if (_s.driving) {
        drive(car, now, dtS, cfg);
        const bool gone = (!_car.heard || _deaf) && !_replay && _engineAtLast;
        if (!_car.engine && !gone && now - _engineOffMs >= GAP_MS) endDrive(now);
    }
    if (!_replay) {
        // Recorded without the fuel level, the tank is looked at while the car is here.
        if (!_s.driving && cfg.recorded && !_s.levelRecorded) tank(car, now, dtS, 0, cfg);
        codes(car, now);
        place(now);
    }
    settle(now, epoch);
}
