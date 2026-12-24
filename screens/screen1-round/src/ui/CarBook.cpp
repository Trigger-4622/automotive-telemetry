/**
 * @file CarBook.cpp
 * @brief What the display works out and remembers of the car - see CarBook.h.
 */
#include "CarBook.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <ctype.h>

#include "MasterPacket.h"
#include "SelfTests.h"
#include "TelemetryStore.h"

CarBook Book;

static constexpr const char *BOOK_PATH = "/carbook.bin";
/** Written first, then renamed over BOOK_PATH: a power cut leaves the old one. */
static constexpr const char *BOOK_TMP  = "/carbook.tmp";
static constexpr uint32_t    BOOK_MAGIC = 0x314B4243;      // "CBK1"

// The file is these as they stand: the same on both boards, and on the PC.
static_assert(sizeof(MapCell) == 12, "MapCell is part of the file");
static_assert(sizeof(EngineMap) == 30 * 12 + 20, "EngineMap is part of the file");
static_assert(sizeof(Tank) == 44, "Tank is part of the file");
static_assert(sizeof(SilentLog) == 20, "SilentLog is part of the file");

/** @brief A value that is here and fresh. */
static bool val(uint16_t id, float &out) {
    MetricSample s;
    if (!Telemetry.peek(id, s) || !(s.flags & METRIC_FLAG_VALID) || s.stale) return false;
    out = s.raw;
    return true;
}

static uint32_t crc32(const uint8_t *p, size_t n, uint32_t c = 0) {
    c = ~c;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

static uint16_t capped(uint32_t v) { return v > 0xFFFF ? 0xFFFF : (uint16_t)v; }

/* ═══════════════════════════════ a tank ═══════════════════════════════ */

void Tank::add(const Tank &t) {
    km += t.km;
    litres += t.litres;
    fuelKm += t.fuelKm;
    for (int z = 0; z < CORR_ZONES; z++) { corr[z] += t.corr[z]; corrS[z] += t.corrS[z]; }
    if (t.knock < knock) knock = t.knock;
    pulls = capped((uint32_t)pulls + t.pulls);
    misfires = capped((uint32_t)misfires + t.misfires);
}

float Tank::per100() const { return fuelKm >= 1.0f && litres > 0 ? litres / fuelKm * 100.0f : NAN; }

float Tank::correction() const {
    float means = 0, sum = 0, secs = 0;
    bool every = true;
    for (int z = 0; z < CORR_ZONES; z++) {
        if (corrS[z] >= 20) means += corr[z] / corrS[z];
        else every = false;
        sum += corr[z];
        secs += corrS[z];
    }
    return every ? means / CORR_ZONES : secs >= 20 ? sum / secs : NAN;
}

/* ═════════════════════════════ the settings ═══════════════════════════ */

void CarBook::loadBands(uint16_t metric, float step) {
    if (metric) _loadMetric = metric;
    if (step > 0) _loadStep = step;
}

bool CarBook::addComputer(const char *name, const uint16_t *ids, int n, bool ignition) {
    if (_nComputers >= COMPUTERS_MAX) return false;
    CarComputer &c = _c[_nComputers++];
    c = CarComputer();
    strlcpy(c.name, name, sizeof c.name);
    for (int i = 0; i < n && i < COMPUTER_IDS; i++) c.id[i] = ids[i];
    c.ignition = ignition;
    return true;
}

/*
 * The BM Legacy's, each by values that come in its own frames (0x231 and
 * 0x232; 0x253 and 0x252; 0x334 and 0x331; 0x705 and 0x491; 0x432) and that
 * the master neither asks for nor works out when those stop. So not the revs:
 * it would ask the engine computer, which goes on answering for three seconds
 * after it has stopped talking; nor the G, nor the outside temperature.
 */
void CarBook::usualComputers() {
    static const struct { const char *name; uint16_t id[COMPUTER_IDS]; bool ignition; } USUAL[] = {
        {"Engine",  {METRIC_ID_TORQUE_NM, METRIC_ID_TORQUE_REQ_NM, METRIC_ID_FUEL_CUT}, true},
        {"Gearbox", {METRIC_ID_TURBINE_RPM, METRIC_ID_CVT_RATIO, METRIC_ID_ATF_TEMP}, true},
        {"Brakes",  {METRIC_ID_WHEEL_FL, METRIC_ID_WHEEL_RR, METRIC_ID_YAW_RATE}, false},
        {"Dash",    {METRIC_ID_FUEL_FLOW, METRIC_ID_ODOMETER, 0}, false},
        {"Body",    {METRIC_ID_DOOR_FL, METRIC_ID_DOOR_FR, METRIC_ID_TRUNK}, false},
    };
    for (const auto &u : USUAL) addComputer(u.name, u.id, COMPUTER_IDS, u.ignition);
}

/* ═══════════════════════════════ the file ═════════════════════════════ */

void CarBook::begin() {
    _f = Kept();
    _f.map.metric = _loadMetric;
    _f.map.step = _loadStep;
    if (!_want) return;
    // A save a power cut stopped half way: the one before it stands.
    if (LittleFS.exists(BOOK_TMP)) LittleFS.remove(BOOK_TMP);
    if (!LittleFS.exists(BOOK_PATH)) return;
    File f = LittleFS.open(BOOK_PATH, "r");
    if (!f) return;
    const size_t size = f.size();
    Kept k;
    bool ok = size >= sizeof(uint32_t) * 3 && size <= 4096;
    if (ok) {
        // As much of it as this firmware knows; all of it checked.
        const size_t data = size - sizeof(uint32_t);
        uint32_t sum = 0, was = 0;
        for (size_t at = 0; ok && at < data;) {
            uint8_t b[64];
            const size_t n = data - at < sizeof b ? data - at : sizeof b;
            ok = f.readBytes((char *)b, n) == n;
            sum = crc32(b, n, sum);
            for (size_t i = 0; i < n && at + i < sizeof k; i++) ((uint8_t *)&k)[at + i] = b[i];
            at += n;
        }
        ok = ok && f.readBytes((char *)&was, sizeof was) == sizeof was && was == sum &&
             k.magic == BOOK_MAGIC && k.bytes == data;
    }
    f.close();
    if (!ok) {
        log_w("%s unreadable - begun anew", BOOK_PATH);
        return;
    }
    _f = k;
    // Other bands now: the old cells would lie.
    if (_f.map.metric != _loadMetric || fabsf(_f.map.step - _loadStep) > 0.01f) {
        _f.map = EngineMap();
        _f.map.metric = _loadMetric;
        _f.map.step = _loadStep;
    }
    log_i("car book: %d km on the engine map, %d tanks", (int)_f.map.km, tanks());
}

bool CarBook::save() {
    Kept k = _f;
    k.magic = BOOK_MAGIC;
    k.bytes = sizeof k;
    k.tank[0].add(_run);                       // (the run itself goes on)
    const uint32_t sum = crc32((const uint8_t *)&k, sizeof k);
    _savedMs = millis();
    _news = false;
    _kmDirty = 0;
    File f = LittleFS.open(BOOK_TMP, "w");
    bool ok = f && f.write((const uint8_t *)&k, sizeof k) == sizeof k &&
              f.write((const uint8_t *)&sum, sizeof sum) == sizeof sum;
    f.close();
    if (ok && !LittleFS.rename(BOOK_TMP, BOOK_PATH)) {
        LittleFS.remove(BOOK_PATH);
        ok = LittleFS.rename(BOOK_TMP, BOOK_PATH);
    }
    if (!ok) {
        LittleFS.remove(BOOK_TMP);
        log_w("%s not written", BOOK_PATH);
    }
    return ok;
}

void CarBook::clear(uint8_t parts) {
    if (parts & MAP) {
        _f.map = EngineMap();
        _f.map.metric = _loadMetric;
        _f.map.step = _loadStep;
    }
    if (parts & TANK) {
        for (Tank &t : _f.tank) t = Tank();
        _run = Tank();
        _f.level = -1;
    }
    if (parts & COMPUTERS) for (SilentLog &l : _f.log) l = SilentLog();
    save();
}

void CarBook::toJson(JsonObject o) const {
    o["drives"] = _f.drives;
    JsonObject m = o["map"].to<JsonObject>();
    m["km"] = lroundf(_f.map.km);
    char id[8];
    snprintf(id, sizeof id, "0x%04X", _f.map.metric);
    m["load_metric"] = id;
    m["load_step"] = _f.map.step;
    JsonArray rpm = m["rpm"].to<JsonArray>();
    for (float r : MAP_RPM) rpm.add((int)r);
    JsonArray cyl = m["misfires"].to<JsonArray>();
    for (uint16_t n : _f.map.misfires) cyl.add(n);
    JsonArray cells = m["cells"].to<JsonArray>();
    for (int r = 0; r < MAP_ROWS; r++) {
        for (int c = 0; c < MAP_COLS; c++) {
            const MapCell &l = _f.map.cell[r][c];
            if (!l.secs && !l.knock && !l.misfires) continue;
            JsonObject e = cells.add<JsonObject>();
            e["load"] = r * _f.map.step;
            e["rpm"] = c ? (int)MAP_RPM[c - 1] : 0;
            if (l.secs) e["correction"] = lroundf(l.corr * 10) / 10.0f;
            e["secs"] = l.secs;
            if (l.knock) e["knock"] = l.knock / 100.0f;
            if (l.misfires) { e["misfires"] = l.misfires; e["cylinders"] = l.cyls; }
        }
    }
    JsonArray t = o["tanks"].to<JsonArray>();
    for (int i = 0; i < tanks(); i++) {
        const Tank k = tank(i);
        JsonObject e = t.add<JsonObject>();
        e["km"] = lroundf(k.km);
        if (isfinite(k.per100())) e["l_100km"] = lroundf(k.per100() * 10) / 10.0f;
        if (isfinite(k.correction())) e["correction"] = lroundf(k.correction() * 10) / 10.0f;
        e["knock"] = lroundf(k.knock * 100) / 100.0f;
        e["pulls"] = k.pulls;
        e["misfires"] = k.misfires;
    }
    JsonArray s = o["silent"].to<JsonArray>();
    for (const SilentLog &l : _f.log) {
        if (!l.times) continue;
        JsonObject e = s.add<JsonObject>();
        e["name"] = (const char *)l.name;
        e["times"] = l.times;
        e["longest_s"] = l.longestS;
        e["last_s"] = l.lastS;
        e["drives_ago"] = (uint16_t)(_f.drives - l.drive);
    }
}

/* ═════════════════════════════ every tick ═════════════════════════════ */

void CarBook::tick(uint32_t now) {
    if (_begun && now - _lastMs < TICK_MS) return;
    const float dt = _begun ? fminf((now - _lastMs) * 0.001f, 1.0f) : 0.0f;
    if (!_begun) _savedMs = now;
    _begun = true;
    _lastMs = now;

    // What the car says of its self-tests; how many are left, for any rule or lamp.
    float v;
    if (val(METRIC_ID_SELF_TESTS, v) && selfTestsThere((uint32_t)v)) {
        _t.bits = (uint32_t)v;
        Telemetry.put(LOCAL_ID_TESTS_LEFT, (float)selfTestsOpen(_t.bits));
    }
    if (val(METRIC_ID_MIL, v)) _t.mil = v >= 0.5f;
    if (val(METRIC_ID_DTC_TOTAL, v) || val(METRIC_ID_DTC_COUNT, v)) _t.codes = (int)lroundf(v);
    if (val(METRIC_ID_DIST_CLEARED, v)) _t.clearedKm = v;
    if (!_want) return;

    if (!Telemetry.linkUp()) {
        // Nothing heard: nothing to judge. For a minute, and the car has been off.
        if (_up) { _up = false; _downMs = now; }
        for (int i = 0; i < _nComputers; i++) _c[i].missing = false;
        if (!_slept && now - _downMs >= OFF_MS) {
            _slept = _newDrive = true;
            endRun();
            _b = BatteryBook();
            _barSum = _barT = _slow = _peak = _lowS = _chargeS = 0;
            for (int i = 0; i < _nComputers; i++) {
                if (_c[i].silent) silentOver(_c[i], _downMs);
                _c[i].heard = false;
            }
            _on = false;
        }
        return;
    }
    if (!_up) { _up = true; _upMs = now; }
    _slept = false;

    _speedOk = val(METRIC_ID_SPEED, _speed);
    float rpm = 0;
    const bool turns = val(METRIC_ID_RPM, rpm) && rpm > ENGINE_RPM;
    if (turns) {
        _turnedMs = now;
        if (!_runs) startRun();
    } else if (_runs && now - _turnedMs > 3000) {
        endRun();
    }
    if (turns) {
        _runS += dt;
        where(rpm);
        knock();
        misfires();
        travel(dt);
        fuelLevel(dt);
        _secs += dt;
        if (_secs >= 1.0f) { _secs = fmodf(_secs, 1.0f); learn(); }
    }
    if (_want & BATTERY) batteryTick(dt);
    if (_want & COMPUTERS) {
        computersTick(now);
        int n = 0;
        for (int i = 0; i < _nComputers; i++) n += _c[i].silent;
        Telemetry.put(LOCAL_ID_SILENT, (float)n);
    }

    // Kept while the car stands: at the next stop when there is news, once a
    // minute's drive for the rest - and after five minutes without one.
    _standS = _speedOk && _speed < 1.0f ? _standS + dt : 0;
    const uint32_t since = now - _savedMs;
    const bool more = _kmDirty >= 0.2f;
    if ((_standS >= 2 && ((_news && since >= 15000) || (more && since >= 60000))) ||
        ((_news || more) && since >= 300000)) save();
}

void CarBook::startRun() {
    _runs = true;
    _run = Tank();
    _runS = _secs = 0;
    _lvlS = 0;
    _filled = false;
    _knock = NAN;
    _at[0] = _at[1] = _at[2] = -1;
    if (_newDrive) { _newDrive = false; _f.drives++; }
}

void CarBook::endRun() {
    if (!_runs) return;
    _runs = false;
    _f.tank[0].add(_run);
    _run = Tank();
    _at[0] = _at[1] = _at[2] = -1;
    if (_kmDirty > 0) _news = true;
}

/** Where in its range the engine is. */
void CarBook::where(float rpm) {
    _at[2] = _at[1];
    _at[1] = _at[0];
    _at[0] = -1;
    float load;
    if (!val(_loadMetric, load)) return;
    int c = 0;
    while (c < MAP_COLS - 1 && rpm >= MAP_RPM[c]) c++;
    const int r = constrain((int)floorf(load / _loadStep), 0, MAP_ROWS - 1);
    _at[0] = (int8_t)(r * MAP_COLS + c);
}

/** Once a second: the correction the engine computer has learned for where it is. */
void CarBook::learn() {
    float cut, c;
    if (_at[0] < 0 || (val(METRIC_ID_FUEL_CUT, cut) && cut >= 0.5f)) return;
    if (!val(METRIC_ID_SSM_AF_LEARN, c) && !val(METRIC_ID_LTFT_B1, c)) return;
    if (_want & MAP) {
        MapCell &m = *cellAt(_at[0]);
        if (m.secs < MAP_MEMORY_S) m.secs++;
        m.corr += (c - m.corr) / m.secs;
    }
    const int z = _at[0] % MAP_COLS == 0 ? 0 : _at[0] / MAP_COLS < 2 ? 1 : 2;
    _run.corr[z] += c;
    _run.corrS[z] += 1;
}

/**
 * Timing pulled for knock. The value is what the engine computer has learned
 * and goes on showing: an event is its going further down. What is read now
 * happened since the reading before, so it goes to where the engine was half a
 * second ago.
 */
void CarBook::knock() {
    float k;
    uint16_t id = METRIC_ID_SSM_FINE_KNOCK;
    if (!val(id, k) && !val(id = METRIC_ID_SSM_KNOCK_CORR, k)) return;
    if (id != _knockId) { _knockId = id; _knock = NAN; }
    if (isfinite(_knock) && k < _knock - 0.2f && k <= -0.2f) {
        if (_want & MAP) {
            if (MapCell *m = cellAt(_at[2] >= 0 ? _at[2] : _at[0])) {
                const float h = fmaxf(k * 100.0f, -32000.0f);
                if (h < m->knock) m->knock = (int16_t)lroundf(h);
            }
        }
        if (k < _run.knock) _run.knock = k;
        if (k <= -1.0f) { _run.pulls = capped((uint32_t)_run.pulls + 1); _news = true; }
    }
    _knock = k;
}

/** The misfire counters' rises, as the store adds them up (asCount()). */
void CarBook::misfires() {
    for (int c = 0; c < 4; c++) {
        MetricSample s;
        if (!Telemetry.peek((uint16_t)(METRIC_ID_SSM_ROUGH_C1 + c), s)) continue;
        const float d = s.counted >= _counted[c] ? s.counted - _counted[c] : s.counted;
        _counted[c] = s.counted;
        const uint32_t n = d > 0.5f ? (uint32_t)lroundf(d) : 0;
        if (!n) continue;
        _news = true;
        _run.misfires = capped(_run.misfires + n);
        if (!(_want & MAP)) continue;
        _f.map.misfires[c] = capped(_f.map.misfires[c] + n);
        if (MapCell *m = cellAt(_at[2] >= 0 ? _at[2] : _at[0])) {
            m->misfires = capped(m->misfires + n);
            if (m->times < 255) m->times++;
            m->cyls |= (uint8_t)(1 << c);
        }
    }
}

void CarBook::travel(float dt) {
    const float km = _speedOk && _speed > 0 ? _speed * dt / 3600.0f : 0;
    _run.km += km;
    _f.map.km += km;
    _kmDirty += km;
    // The car's own rate; else the one its air says at 14.7 to 1.
    float r;
    if (!val(METRIC_ID_FUEL_RATE, r) && !val(METRIC_ID_FUEL_FLOW, r)) {
        if (!val(METRIC_ID_MAF, r)) return;
        r *= 3600.0f / 14.7f / 745.0f;
    }
    if (r >= 0 && _speedOk) {
        _run.litres += r * dt / 3600.0f;
        _run.fuelKm += km;
    }
}

/**
 * A fill-up: the level settles well above where it last was. The sender
 * swings by eight per cent on this car's drives, so it is averaged over a
 * minute; and only a start's first minutes can show one - nobody fills up with
 * the engine running, but a long climb looks like it. What was driven since
 * the start is the new tank's.
 */
void CarBook::fuelLevel(float dt) {
    float v;
    if (!(_want & TANK) || !val(METRIC_ID_FUEL_LEVEL, v)) return;
    if (_lvlS <= 0) _lvl = v;
    _lvlS += dt;
    _lvl += (v - _lvl) * fminf(1.0f, dt / fminf(_lvlS, 60.0f));
    if (_lvlS < LEVEL_SETTLE_S) return;
    if (_f.level < 0) { _f.level = _lvl; _filled = true; return; }      // the first there is: nothing to compare
    if (!_filled && _runS < FILL_WITHIN_S && _lvl - _f.level >= _fill) {
        _filled = _news = true;
        for (int i = TANKS - 1; i > 0; i--) _f.tank[i] = _f.tank[i - 1];
        _f.tank[0] = Tank();
        _f.level = _lvl;
        return;
    }
    // The reading may go on rising after a fill-up; else it falls, slowly.
    if (_filled && _lvl > _f.level) _f.level = _lvl;
    else _f.level += (_lvl - _f.level) * dt / 1800.0f;
}

Tank CarBook::tank(int i) const {
    Tank t = _f.tank[i];
    if (!i) t.add(_run);
    return t;
}

int CarBook::tanks() const {
    int n = 1;
    for (int i = 1; i < TANKS; i++) if (_f.tank[i].km > 0) n = i + 1;
    return n;
}

/* ═════════════════════════════ the battery ════════════════════════════ */

void CarBook::batteryBar(float v, float dt) {
    _barSum += v * dt;
    _barT += dt;
    if (_barT < _b.barS) return;
    const float mean = _barSum / _barT;
    _barSum = _barT = 0;
    if (_b.bars == BATT_BARS) {                   // full: two bars become one, twice as long
        for (int i = 0; i < BATT_BARS / 2; i++) _b.bar[i] = (int8_t)((_b.bar[2 * i] + _b.bar[2 * i + 1]) / 2);
        _b.bars = BATT_BARS / 2;
        _b.barS = capped(_b.barS * 2u);
    }
    _b.bar[_b.bars++] = (int8_t)constrain(lroundf(mean), -127L, 127L);
}

void CarBook::batteryTick(float dt) {
    float m;
    _b.ampsOk  = val(METRIC_ID_BATT_CURRENT, _b.amps);
    _b.voltsOk = val(METRIC_ID_BATT_VOLTAGE, _b.volts);
    _b.tempOk  = val(METRIC_ID_BATT_TEMP, _b.temp);
    _b.mode    = val(METRIC_ID_SSM_ALT_MODE, m) ? (int8_t)lroundf(m) : -1;

    // The current where the car gives one; until then, or without, the voltage.
    if (_b.ampsOk && _b.byVolts) { _b.byVolts = false; _b.bars = 0; _b.barS = 5; _barSum = _barT = 0; }
    if (!_b.ampsOk && !_b.bars && _b.voltsOk) _b.byVolts = true;
    if (_b.byVolts) { if (_b.voltsOk) batteryBar((_b.volts - 12.0f) * 10.0f, dt); }
    else if (_b.ampsOk) batteryBar(_b.amps, dt);

    if (!_runs || !_b.ampsOk) return;
    // Counted from the start on? The engine computer says how long it has run.
    float run;
    if (!_b.known && val(METRIC_ID_RUN_TIME, run)) _b.known = run - _runS < 60.0f;
    _b.net += _b.amps * dt / 3600.0f;
    _chargeS += dt;
    if (_chargeS <= dt) _slow = _b.amps;
    _slow += (_b.amps - _slow) * dt / 60.0f;
    if (_slow > _peak) _peak = _slow;
    // What the stop took goes back in, and then the charging dies away.
    if (_b.full || _chargeS < 120) return;
    _lowS = _slow < fmaxf(2.0f, 0.15f * _peak) ? _lowS + dt : 0;
    if (_lowS >= 60) { _b.full = true; _b.cost = fmaxf(0.0f, _b.net); }
}

/* ════════════════════════════ the computers ═══════════════════════════ */

SilentLog *CarBook::logFor(const char *name) {
    SilentLog *free = nullptr;
    for (SilentLog &l : _f.log) {
        if (l.times && !strcmp(l.name, name)) return &l;
        if (!l.times && !free) free = &l;
    }
    if (free) { *free = SilentLog(); strlcpy(free->name, name, sizeof free->name); }
    return free;
}

const SilentLog *CarBook::silentLog(const char *name) const {
    for (const SilentLog &l : _f.log) if (l.times && !strcmp(l.name, name)) return &l;
    return nullptr;
}

void CarBook::silentOver(CarComputer &c, uint32_t now) {
    c.silent = false;
    _news = true;
    _overAt = (int)(&c - _c);
    _overMs = now;
    _overS = capped((now - c.sinceMs) / 1000);
    if (SilentLog *l = logFor(c.name)) {
        l->lastS = _overS;
        if (l->lastS > l->longestS) l->longestS = l->lastS;
    }
}

/**
 * A computer whose values have stopped while others' come on is silent. Not
 * when the car is switched off: then every one that goes with the ignition
 * stops at the same moment, and the rest (brakes, dash and body on this car)
 * talk on for half a minute and more, one by one falling asleep.
 */
void CarBook::computersTick(uint32_t now) {
    if (now - _upMs < GONE_MS) return;             // the link is back: hear them all first
    bool on = false, any = false;
    int talking = 0;
    for (int i = 0; i < _nComputers; i++) {
        CarComputer &c = _c[i];
        uint32_t age = UINT32_MAX, print = 2166136261u;
        for (uint16_t id : c.id) {
            MetricSample s;
            if (!id || !Telemetry.peek(id, s)) continue;
            const uint32_t a = Telemetry.ageOf(id);
            if (a < age) age = a;
            uint32_t bits;
            memcpy(&bits, &s.raw, sizeof bits);
            print = (print ^ bits) * 16777619u;
        }
        c.talks = age <= GONE_MS;
        if (c.talks) {
            c.lastMs = now - age;
            if (print != c.print) { c.print = print; c.changeMs = c.lastMs; }
        }
        talking += c.talks;
        any |= c.ignition;
        on |= c.talks && c.ignition;
    }
    if (!any) on = talking * 2 > _nComputers;
    _on = on;
    for (int i = 0; i < _nComputers; i++) {
        CarComputer &c = _c[i];
        if (!on || c.talks) {
            if (c.silent) silentOver(c, now);
            c.heard = on;
            c.missing = false;
            continue;
        }
        if (!c.heard) continue;
        if (!c.missing) {
            c.missing = true;
            c.missMs = now;
        } else if (!c.silent && now - c.missMs >= SILENT_HOLD_MS) {
            c.silent = _news = true;
            // The master repeats a last value for a while: where they changed
            // all the time, the last new one tells when the computer stopped.
            c.sinceMs = c.lastMs - c.changeMs <= 15000 ? c.changeMs : c.lastMs;
            if (SilentLog *l = logFor(c.name)) {
                l->times = capped(l->times + 1u);
                l->drive = _f.drives;
            }
        }
        if (c.silent) {
            if (SilentLog *l = logFor(c.name)) {
                l->lastS = capped((now - c.sinceMs) / 1000);
                if (l->lastS > l->longestS) l->longestS = l->lastS;
            }
        }
    }
}

int CarBook::silent() const {
    int at = -1;
    for (int i = 0; i < _nComputers; i++)
        if (_c[i].silent && (at < 0 || (int32_t)(_c[i].sinceMs - _c[at].sinceMs) < 0)) at = i;
    return at;
}

uint32_t CarBook::silentS(int i, uint32_t now) const {
    return _c[i].silent ? (now - _c[i].sinceMs) / 1000 : 0;
}

bool CarBook::silentText(uint32_t now, char *head, size_t hn, char *detail, size_t dn) const {
    const int gone = silent(), i = gone >= 0 ? gone : _overAt;
    if (i < 0 || (gone < 0 && now - _overMs > 30000)) return false;
    char name[COMPUTER_NAME];
    auto upper = [&name](const char *in) {
        strlcpy(name, in, sizeof name);
        for (char *p = name; *p; p++) *p = (char)toupper((unsigned char)*p);
        return (const char *)name;
    };
    int n = 0;
    for (int k = 0; k < _nComputers; k++) n += _c[k].silent;
    if (!n) {
        snprintf(head, hn, "%s BACK", upper(_c[i].name));
        snprintf(detail, dn, "WAS SILENT FOR %u s", (unsigned)_overS);
    } else if (n == 1) {
        snprintf(head, hn, "%s SILENT", upper(_c[i].name));
        snprintf(detail, dn, "NOTHING HEARD FOR %u s", (unsigned)silentS(i, now));
    } else {
        snprintf(head, hn, "%d SILENT", n);
        size_t at = 0;
        detail[0] = 0;
        for (int k = 0; k < _nComputers && at + 1 < dn; k++)
            if (_c[k].silent) at += (size_t)snprintf(detail + at, dn - at, "%s%s", at ? ", " : "", upper(_c[k].name));
    }
    return true;
}
