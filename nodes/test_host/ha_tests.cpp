/**
 * @file ha_tests.cpp
 * @brief The Home Assistant node's logic on a PC: the log book (drives, tank,
 *        times, codes), the master's API and its recorded drives, the
 *        picture, the entities, what is sent when, the radio's plan and the
 *        settings. nodes/test_ha runs the same code against a real Home
 *        Assistant.
 */
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <sstream>

#include "Entities.h"
#include "HomeNode.h"
#include "LogBook.h"
#include "MasterApi.h"
#include "Picture.h"
#include "Publisher.h"
#include "RadioPlan.h"
#include "Settings.h"
#include "tests.h"

namespace {
constexpr int64_t NOON = 1796299200;   // 2026-12-03 12:00:00 UTC

float code(uint16_t raw, uint8_t kind, uint8_t module) {
    return (float)((uint32_t)raw | (uint32_t)kind << 16 | (uint32_t)module << 18);
}

/** A car and its master on a clock of our own, the log book beside them. */
struct World {
    TelemetryListener car;
    LogBook book;
    BookSettings cfg;
    std::map<uint16_t, float> values;
    uint32_t ms = 1000, seq = 1;
    int64_t bootAt = NOON;         ///< Unix time at ms 0; 0 = the clock is not known.
    bool audible = true;           ///< The master in reach.
    double km = 1000;              ///< The odometer, with what the speed adds.
    std::function<void()> every;   ///< Called ten times a second.

    World() { book.begin(nullptr, nullptr); parked(); }
    void parked() {
        values = {{METRIC_ID_MASTER_CAN_RX, 0}, {METRIC_ID_MASTER_UPTIME, 1}};
    }
    void ignition() {
        values[METRIC_ID_MASTER_CAN_RX] = 1200;
        values[METRIC_ID_RPM] = 0;
        values[METRIC_ID_SPEED] = 0;
        if (!values.count(METRIC_ID_FUEL_LEVEL)) values[METRIC_ID_FUEL_LEVEL] = 50;
    }
    void engine(float rpm = 800, float lph = 0.8f) {
        ignition();
        values[METRIC_ID_RPM] = rpm;
        values[METRIC_ID_FUEL_RATE] = lph;
    }
    void drive(float kmh, float rpm = 1500, float lph = 6) {
        engine(rpm, lph);
        values[METRIC_ID_SPEED] = kmh;
    }
    void run(double seconds) {
        for (int i = 0; i < (int)(seconds * 10 + 0.5); i++) {
            ms += 100;
            if (values.count(METRIC_ID_SPEED)) km += values[METRIC_ID_SPEED] / 36000.0;
            if (values.count(METRIC_ID_ODOMETER)) values[METRIC_ID_ODOMETER] = (float)(std::floor(km * 10) / 10);
            if (audible) {
                std::vector<std::pair<uint16_t, float>> part;
                for (auto &v : values) {
                    part.push_back(v);
                    if (part.size() == TELEMETRY_MAX_METRICS) { send(part); part.clear(); }
                }
                if (!part.empty()) send(part);
            }
            book.update(car, ms, bootAt ? bootAt + ms / 1000 : 0, cfg);
            if (every) every();
        }
    }
    void send(const std::vector<std::pair<uint16_t, float>> &m) {
        auto f = frame(seq++, m);
        car.ingest(f.data(), (int)f.size(), ms);
    }
    std::string events() {
        std::string s;
        const BookState &b = book.state();
        for (int i = 0; i < b.eventCount; i++) s += std::string(s.empty() ? "" : " ") + BOOK_EVENT_NAMES[b.event[i].type];
        return s;
    }
    void forgetEvents() { while (book.firstEvent()) book.eventDelivered(); }
};

std::string num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.3f", v); return b; }
bool near(double a, double b, double by) { return std::fabs(a - b) <= by; }

void drives() {
    std::printf("LogBook: drives\n");
    World w;
    w.run(5);
    check(!w.book.car().awake && !w.book.car().engine, "the master alone, the bus quiet: the car is off");
    w.ignition();
    w.run(5);
    check(w.book.car().awake && !w.book.car().engine && !w.book.state().driving, "ignition on: awake, no drive yet");
    w.values[METRIC_ID_COOLANT_TEMP] = 40;
    w.engine();
    w.run(60);
    w.drive(60, 1500, 6);
    w.run(300);
    w.values[METRIC_ID_COOLANT_TEMP] = 85;
    w.run(300);
    w.engine();
    w.run(30);
    const Drive now = w.book.state().now;
    check(w.book.state().driving && near(now.km, 10, 0.1), "ten minutes at 60 km/h: 10 km", num(now.km));
    check(near(now.litres, 1.02, 0.02), "...at 6 L/h, and 90 s of idling: 1.02 L", num(now.litres));
    check(near(now.engineMs / 1000.0, 690, 2) && near(now.movingMs / 1000.0, 602, 3), "...11.5 minutes, 10 of them moving",
          num(now.engineMs / 1000.0) + " " + num(now.movingMs / 1000.0));
    check(near(now.warmMs / 1000.0, 360, 3) && now.hotCoolant == 85, "...warm after 6 minutes", num(now.warmMs / 1000.0));
    w.ignition();
    w.run(60);
    check(w.book.state().driving && !w.book.car().engine, "stopped for a minute: still the same drive");
    w.drive(50);
    w.run(72);
    check(near(w.book.state().now.km, 11, 0.1) && w.book.state().starts == 2, "...and on again: 11 km, two engine starts",
          num(w.book.state().now.km));
    w.ignition();
    w.run(2);
    w.parked();
    w.run(100);
    const BookState &s = w.book.state();
    check(!s.driving && s.drives == 1 && s.lastCount == 1 && near(s.last[0].km, 11, 0.1), "off for 90 s: the drive is over");
    check(w.events() == "drive_started drive_finished", "...and said so", w.events());
    check(s.last[0].started.at == NOON + 11 && near((double)(s.last[0].ended.at - s.last[0].started.at), 822, 3),
          "...with when it began and ended", num((double)(s.last[0].ended.at - s.last[0].started.at)));
    check(s.parkedAt.at == s.last[0].ended.at || near((double)(s.parkedAt.at - s.last[0].ended.at), 0, 2), "parked since then");
    check(w.book.takeNewPicture() && !w.book.takeNewPicture(), "a new picture, once");
    w.forgetEvents();
    w.engine();
    w.run(20);
    w.parked();
    w.run(100);
    check(s.drives == 1 && w.events().empty() && near(s.now.km, 11, 0.1),
          "the engine only started: no drive, and the last one stays", w.events());

    std::printf("LogBook: the node's restarts, a clock known late\n");
    w.drive(60);
    w.run(120);
    BookState saved = w.book.state();
    Track track = w.book.track();
    World again;
    again.bootAt = 0;                                          // the clock not known yet
    again.book.begin(&saved, &track);
    again.drive(60);
    again.run(60);
    const BookState &t = again.book.state();
    check(t.driving && near(t.now.km, 3, 0.1) && t.now.started.at == saved.now.started.at, "a restart in the middle of a drive carries it on",
          num(t.now.km));
    again.ignition();
    again.run(100);
    check(t.drives == 2 && t.last[0].ended.at == 0, "...over before the clock is known");
    again.bootAt = NOON + 7200;
    again.run(1);
    check(near((double)(t.last[0].ended.at - NOON - 7200), 61, 2), "the clock known at last: the end gets its time",
          num((double)(t.last[0].ended.at - NOON - 7200)));
    saved.size = 5;
    LogBook fresh;
    fresh.begin(&saved, nullptr);
    check(fresh.state().drives == 0, "a book of another firmware's making is not read");

    std::printf("LogBook: the master's repeats, gaps, the clock's end\n");
    World r;
    r.values[METRIC_ID_ODOMETER] = 1000;
    r.drive(60);
    r.run(30);
    r.values[METRIC_ID_MASTER_CAN_RX] = 0;                     // the car goes quiet; the master repeats its values for 10 s
    r.run(8);
    check(!r.book.car().awake && !r.book.car().engine, "the car's own frames gone: off, though values are still repeated");
    World g;
    g.values[METRIC_ID_ODOMETER] = 1000;
    g.drive(72);
    g.run(100);
    g.audible = false;
    g.run(50);                                                 // a kilometre not heard
    g.audible = true;
    g.run(50);
    check(near(g.book.state().now.km, 4, 0.12), "50 s not heard at 72 km/h: the odometer fills it in", num(g.book.state().now.km));
    check(!(g.book.state().now.flags & Drive::BLIND), "...too short to call the drive blind");
    World z;
    z.ms = 0xFFFFFFFFu - 60000;
    z.bootAt = NOON - (0xFFFFFFFFu - 60000) / 1000;
    z.drive(60);
    for (int i = 0; i < 2; i++) z.run(59);
    check(near(z.book.state().now.km, 118 / 60.0, 0.05) && z.book.car().engine, "49 days on: the clock wraps, the drive goes on",
          num(z.book.state().now.km));
}

void home() {
    std::printf("LogBook: at home and away\n");
    World w;
    w.values[METRIC_ID_ODOMETER] = 1000;
    w.run(5);
    w.drive(20);
    w.run(30);
    const int64_t gone = NOON + w.ms / 1000;
    w.audible = false;
    w.run(50);
    check(w.book.state().home == 1, "a node at home: 50 s of silence is not gone yet");
    w.run(15);
    check(w.book.state().home == 0 && near((double)(w.book.state().leftAt.at - gone), 0, 2), "...a minute is: left, when last heard");
    w.drive(60);
    w.run(1200);                                               // 20 km out of hearing
    w.drive(20);
    w.audible = true;
    w.run(30);
    check(w.book.state().home == 1 && w.book.state().arrivedAt.at > gone + 1000, "heard again: arrived");
    w.ignition();
    w.run(2);
    w.parked();
    w.run(100);
    const BookState &s = w.book.state();
    check(s.lastCount == 1 && near(s.last[0].km, 20.7, 0.3) && (s.last[0].flags & Drive::BLIND),
          "the whole outing is one drive, its distance the odometer's", num(s.last[0].km));
    w.audible = false;
    w.run(600);
    check(s.home == 1, "parked and not heard (the master asleep): still at home");
}

void tank() {
    std::printf("LogBook: the tank\n");
    World w;
    w.values[METRIC_ID_FUEL_LEVEL] = 59;
    w.engine();
    w.run(31);
    check(near(w.book.state().tankL, 38.35, 0.3), "59 % of 65 L", num(w.book.state().tankL));
    // The needle as on a real drive: from 59 to 47 % and back while 0.7 L are burned.
    w.drive(40, 1500, 4);
    for (int i = 0; i < 60; i++) {
        w.values[METRIC_ID_FUEL_LEVEL] = 53 + 6 * std::cos(i / 5.0f);
        w.run(10);
    }
    check(near(w.book.state().tankL, 37, 2) && w.book.state().filledL == 0, "a swinging needle is no fill-up", num(w.book.state().tankL));
    check(near(w.book.state().tankKm, 6.67, 0.05) && near(w.book.state().tankUsed, 0.68, 0.02), "this tank: 6.7 km, 0.68 L",
          num(w.book.state().tankKm) + " " + num(w.book.state().tankUsed));
    w.values[METRIC_ID_SSM_FINE_KNOCK] = -4;
    w.run(60);
    w.ignition();
    w.run(2);
    w.parked();
    w.run(300);
    const int64_t filled = NOON + w.ms / 1000;
    w.forgetEvents();
    w.engine();
    for (int i = 0; i <= 10; i++) { w.values[METRIC_ID_FUEL_LEVEL] = 55 + 4 * i; w.run(1); }   // the needle rises slowly
    w.run(200);
    const BookState &s = w.book.state();
    check(w.events() == "drive_started refuelled", "the tank full after a stop: a fill-up", w.events());
    check(near(s.filledL, 25, 2.5) && near((double)(s.filledAt.at - filled), 0, 3), "...about 25 L, before this start", num(s.filledL));
    check(s.tankKm < 0.1 && near(s.prevTankKm, 7.3, 0.1) && near(s.prevTankKnock, -4, 0.01), "...the tank before kept, a new one begun",
          num(s.prevTankKm));
    check(near(w.book.rangeKm(), 60.7 / 10 * 100, 20), "about 60.7 L at 10 L/100 km (nothing driven yet to go by): 607 km", num(w.book.rangeKm()));
}

void health() {
    std::printf("LogBook: misfires, knock, hard driving, codes\n");
    World w;
    w.values[METRIC_ID_SSM_ROUGH_C4] = 0;
    w.values[METRIC_ID_SSM_FINE_KNOCK] = 0;
    w.values[METRIC_ID_LON_ACCEL] = w.values[METRIC_ID_LAT_ACCEL] = 0;
    w.drive(30, 1200);
    w.run(20);
    w.forgetEvents();
    for (float v : {5.0f, 5.0f, 0.0f, 7.0f, 0.0f, 1.0f, 0.0f}) { w.values[METRIC_ID_SSM_ROUGH_C4] = v; w.run(2); }
    check(w.book.state().now.misfires == 13, "a counter at 5, then 7, then 1: 13 misfires", num(w.book.state().now.misfires));
    check(w.events() == "misfire" && w.book.state().event[0].a == 4, "...said once, with the cylinder", w.events());
    w.values[METRIC_ID_SSM_FINE_KNOCK] = -6.75f;
    w.run(5);
    check(near(w.book.state().now.knock, -6.75, 0.01), "timing pulled on the move");
    w.engine(700);
    w.values[METRIC_ID_SSM_FINE_KNOCK] = -9;                   // repeated standing: not knock
    w.run(5);
    check(near(w.book.state().now.knock, -6.75, 0.01), "...standing does not count");
    w.values[METRIC_ID_SSM_FINE_KNOCK] = 0;
    w.drive(60);
    auto pull = [&](float lon, float lat, double s) {
        w.values[METRIC_ID_LON_ACCEL] = lon; w.values[METRIC_ID_LAT_ACCEL] = lat; w.run(s);
        w.values[METRIC_ID_LON_ACCEL] = w.values[METRIC_ID_LAT_ACCEL] = 0; w.run(2);
    };
    pull(-0.5f, 0, 1);
    pull(-0.5f, 0, 0.2);                                       // a bump
    pull(-0.25f, 0.2f, 3);
    pull(0.1f, -0.5f, 2);
    pull(0.4f, 0, 1);
    const Drive &d = w.book.state().now;
    check(d.brakes == 1 && d.corners == 1 && d.starts == 1, "one hard stop, one hard corner, one hard start",
          num(d.brakes) + num(d.corners) + num(d.starts));
    check(near(d.topG, 0.5, 0.03), "the highest g", num(d.topG));
    w.forgetEvents();
    w.values[METRIC_ID_DTC_TOTAL] = 1;
    w.values[METRIC_ID_DTC_1] = code(0x0304, 1, 0);
    w.values[METRIC_ID_MIL] = 0;
    w.run(2);
    check(w.events().empty(), "the codes there from the start are no news");
    w.values[METRIC_ID_DTC_1] = code(0x0304, 0, 0);
    w.run(2);
    check(w.events().empty(), "a pending code now stored is the same code");
    w.values[METRIC_ID_DTC_TOTAL] = 2;
    w.run(2);
    check(w.events().empty() && w.book.state().codes == 1, "one of two not heard yet: wait for it");
    w.values[METRIC_ID_DTC_2] = code(0x1718, 0, 1);
    w.values[METRIC_ID_MIL] = 1;
    w.run(2);
    check(w.events() == "check_engine_on trouble_code", "a new code, and the lamp", w.events());
    char t[600];
    eventText(w.book.state().event[1], t, sizeof t);
    check(std::strstr(t, "\"code\":\"P1718\"") && std::strstr(t, "\"computer\":\"transmission\"") && std::strstr(t, "\"kind\":\"stored\""),
          "...with its name and computer", t);
    codesText(w.book.state(), t, sizeof t);
    check(std::string(t) == "P0304, P1718", "the list in words", t);
    w.values[METRIC_ID_DTC_TOTAL] = 0;
    w.run(2);
    codesText(w.book.state(), t, sizeof t);
    check(w.events() == "check_engine_on trouble_code codes_cleared" && std::string(t) == "No codes", "cleared", w.events());
    w.forgetEvents();
    w.values[METRIC_ID_COOLANT_TEMP] = 109;
    w.run(2);
    w.values[METRIC_ID_COOLANT_TEMP] = 100;
    w.run(1);
    check(w.events().empty(), "109 degrees for two seconds: a misreading");
    w.values[METRIC_ID_COOLANT_TEMP] = 109;
    w.run(20);
    check(w.events() == "overheating", "...for longer: overheating, said once", w.events());
    for (int i = 0; i < 30; i++) { w.values[METRIC_ID_MIL] = i & 1; w.run(1); }
    check(w.book.state().eventCount == BookState::KEEP_EVENTS, "nobody to tell: the oldest of too many goes");
}

/** The least of JSON: whether brackets, strings and separators are whole. */
bool json(const std::string &s) {
    std::vector<char> open;
    bool str = false, esc = false;
    char last = 0;
    for (char c : s) {
        if (str) {
            if ((unsigned char)c < 0x20) return false;
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') { str = false; last = '"'; }
            continue;
        }
        if (c == '"') { if (last == '"') return false; str = true; continue; }
        if (c == '{' || c == '[') open.push_back(c);
        if (c == '}' || c == ']') {
            if (open.empty() || last == ',' || last == ':' || (open.back() == '{') != (c == '}')) return false;
            open.pop_back();
        }
        if (c == ',' && (last == ',' || last == '{' || last == '[' || last == ':')) return false;
        last = c;
    }
    return !str && open.empty() && !s.empty();
}

void picture() {
    std::printf("Picture\n");
    struct Text : PictureSink { std::string s; void write(const char *d, size_t n) override { s.append(d, n); } } out;
    World w;
    w.values[METRIC_ID_YAW_RATE] = 0.4f;                       // the sensor's own offset, standing
    w.engine();
    w.run(60);
    for (int side = 0; side < 4; side++) {                     // a square of 500 m, turning left
        w.drive(50);
        w.values[METRIC_ID_YAW_RATE] = 0.4f;
        w.run(36);
        w.values[METRIC_ID_YAW_RATE] = 0.4f + 18;
        w.run(5);
    }
    const Track &t = w.book.track();
    check(std::hypot(t.x, t.y) < 60, "round a square: back where it began", num(t.x) + " " + num(t.y));
    float far = 0;
    for (int i = 0; i < t.n; i++) far = std::fmax(far, std::hypot((float)t.px[i], (float)t.py[i]) * t.unit);
    check(near(far, 800, 60), "...800 m to the far corner", num(far));
    const size_t n = drawPicture(t, w.book.state().now, &out);
    check(n == out.s.size() && drawPicture(t, w.book.state().now, nullptr) == n, "its length is known before it is sent", num((double)n));
    check(out.s.rfind("<svg", 0) == 0 && out.s.substr(out.s.size() - 6) == "</svg>" && out.s.find("nan") == std::string::npos &&
              out.s.find("inf") == std::string::npos, "an SVG, with no nonsense in it");
    if (const char *dir = std::getenv("PICTURES")) std::ofstream(std::string(dir) + "/square.svg") << out.s;
    w.drive(110);
    w.values[METRIC_ID_YAW_RATE] = 0.4f + 0.3f;
    w.run(3 * 3600);                                           // three hours of motorway
    check(t.n <= Track::POINTS && t.n > Track::POINTS / 2 - 1 && t.speeds <= Track::SPEEDS, "three hours: thinned out, not cut off", num(t.n));
    out.s.clear();
    check(drawPicture(t, w.book.state().now, &out) < 16000, "...and still under 16 KB", num((double)out.s.size()));
    World s;
    s.drive(50);
    s.run(120);
    out.s.clear();
    drawPicture(s.book.track(), s.book.state().now, &out);
    check(out.s.find("start") == std::string::npos && out.s.find("km/h") != std::string::npos, "a car without a turn rate: the speed alone");
    Track none;
    none.clear();
    out.s.clear();
    drawPicture(none, Drive(), &out);
    check(out.s.find("No drive yet") != std::string::npos, "no drive yet: says so");
}

const char *extra(uint16_t id) { return id == 0x3013 ? "Engine \"running\"" : nullptr; }

void entities() {
    std::printf("Entities\n");
    bool sorted = true;
    for (size_t i = 1; i < CATALOGUE_N; i++) sorted = sorted && CATALOGUE[i - 1].id < CATALOGUE[i].id;
    check(sorted && catalogueFind(METRIC_ID_RPM) && !catalogueFind(0x3013), "the catalogue is in order");
    check(OWN_N <= Publisher::OWN_ROWS, "there is room for every one of the node's own", num((double)OWN_N));
    Names n;
    n.node = "car";
    n.device = "My \"car\"";
    n.currency = "EUR";
    n.version = "1.0";
    n.page = "http://192.168.1.20";
    n.extraName = extra;
    char topic[96], text[1100];
    size_t longest = 0;
    std::string bad;
    std::map<std::string, int> objects;
    auto look = [&](const Row &r) {
        if (r.kind == Kind::Hidden) return;
        if (!entityConfig(r, n, topic, sizeof topic, text, sizeof text) || !json(text)) bad += std::string(" ") + r.object;
        longest = std::max(longest, std::strlen(text));
        if (r.id != METRIC_ID_SSM_ODOMETER) objects[r.object]++;
    };
    for (size_t i = 0; i < CATALOGUE_N; i++) look(CATALOGUE[i]);
    for (size_t i = 0; i < OWN_N; i++) look(OWN[i]);
    check(bad.empty(), "every announcement fits and is JSON", bad.empty() ? num((double)longest) : bad);
    for (auto &o : objects) if (o.second > 1) bad += " " + o.first;
    check(bad.empty(), "no two entities under one name", bad);
    entityConfig(*catalogueFind(METRIC_ID_FUEL_LEVEL), n, topic, sizeof topic, text, sizeof text);
    check(std::string(topic) == "homeassistant/sensor/car/fuel/config" && std::strstr(text, "\"~\":\"cartelem/car\"") &&
              std::strstr(text, "\"stat_t\":\"~/fuel\"") && std::strstr(text, "\"unit_of_meas\":\"%\"") &&
              std::strstr(text, "\"name\":\"My \\\"car\\\"\"") && !std::strstr(text, "avty"),
          "fuel: its topic, unit and device; kept with the car off", text);
    entityConfig(*catalogueFind(METRIC_ID_RPM), n, topic, sizeof topic, text, sizeof text);
    check(std::strstr(text, "\"avty_tpl\":\"{{value_json.live}}\"") && std::strstr(text, "\"via_device\":\"cartelem_car\""),
          "revs: greyed out with the car off, on the engine's device", text);
    MadeRow made;
    const Row &own = rowOf(0x3013, n, made);
    entityConfig(own, n, topic, sizeof topic, text, sizeof text);
    check(std::string(topic) == "homeassistant/sensor/car/extra_3013/config" && std::strstr(text, "Engine \\\"running\\\""),
          "a custom value under the name it was given", text);
    MadeRow unnamed;
    check(std::string(rowOf(0x3099, n, unnamed).name) == "Value 0x3099", "...or its number");
    auto say = [&](uint16_t id, float v) {
        MadeRow m;
        return valueText(rowOf(id, n, m), v, text, sizeof text) ? std::string(text) : std::string("-");
    };
    check(say(METRIC_ID_RPM, 1449.6f) == "1450" && say(METRIC_ID_BATT_VOLTAGE, 14.321f) == "14.32" &&
              say(METRIC_ID_LON_ACCEL, -0.001f) == "0.00" && say(0x3013, 1) == "1" && say(0x3013, 0.25f) == "0.25",
          "numbers with their decimals, never -0");
    check(say(METRIC_ID_GEAR_LEVER, 'D') == "D" && say(METRIC_ID_GEAR_LEVER, 7) == "-" && say(METRIC_ID_GEAR, -1) == "R" &&
              say(METRIC_ID_GEAR, 0) == "N" && say(METRIC_ID_GEAR, 4) == "4", "the lever and the gears in letters");
    check(say(METRIC_ID_TC_STATE, 2) == "Locked" && say(METRIC_ID_TC_STATE, 9) == "-" && say(METRIC_ID_DOOR_FL, 1) == "ON",
          "states in words");
    float v = 0;
    check(commandOf("car", "cartelem/car/set/fuel_price", "7.42", v) == OWN_SET_PRICE && near(v, 7.42, 0.001) &&
              commandOf("car", "cartelem/car/set/trip_reset", "PRESS", v) == OWN_DO_TRIP, "what Home Assistant sets");
    check(!commandOf("car", "cartelem/car/set/tank_size", "0", v) && !commandOf("car", "cartelem/car/set/fuel_price", "x", v) &&
              !commandOf("car", "cartelem/other/set/tank_size", "60", v) && !commandOf("car", "cartelem/car/set/rpm", "1", v),
          "...and nothing it cannot");
}

/** The broker: what was sent, in order. */
struct Sink : MqttSink {
    struct Message { std::string topic, text; bool retain; };
    std::vector<Message> sent;
    std::map<std::string, std::string> last;
    bool up = true;
    std::string longTopic, longText;
    size_t promised = 0;
    bool longRetain = false, lengths = true;
    bool publish(const char *t, const char *x, bool r) override {
        if (!up) return false;
        sent.push_back({t, x, r});
        last[t] = x;
        return true;
    }
    bool begin(const char *t, size_t len, bool r) override {
        if (!up) return false;
        longTopic = t; longText.clear(); promised = len; longRetain = r;
        return true;
    }
    void write(const char *d, size_t n) override { longText.append(d, n); }
    bool end() override { lengths = lengths && longText.size() == promised; return publish(longTopic.c_str(), longText.c_str(), longRetain); }
    int count(const std::string &topic) const { int n = 0; for (auto &m : sent) n += m.topic == topic; return n; }
    int first(const std::string &topic) const { for (size_t i = 0; i < sent.size(); i++) if (sent[i].topic == topic) return (int)i; return -1; }
};

void publisher() {
    std::printf("Publisher\n");
    World w;
    Publisher p;
    Sink mq;
    NodeFigures f;
    Names n;
    f.tankLitres = 65;
    bool more = false;
    int most = 0;
    w.every = [&] { f.now = NOON + w.ms / 1000; f.startedAt = NOON; const int k = p.step(mq, w.car, w.book, f, n, w.ms, 10, false, more); most = std::max(most, k); };
    w.values[METRIC_ID_DOOR_FL] = 0;
    w.values[METRIC_ID_ODOMETER] = 1000;
    w.engine();
    p.connected(true);
    w.run(30);
    check(mq.sent[0].topic == "cartelem/car/link" && mq.sent[0].retain, "the link first, retained");
    check(mq.last["cartelem/car/link"] == "{\"node\":\"online\",\"live\":\"online\",\"car\":\"home\"}", "...the car on, at home", mq.last["cartelem/car/link"]);
    check(most <= 10, "never more at a time than asked for", num(most));
    check(mq.first("homeassistant/sensor/car/rpm/config") >= 0 &&
              mq.first("homeassistant/sensor/car/rpm/config") < mq.first("cartelem/car/rpm"), "a value is announced before it is sent");
    std::string twice;
    for (auto &m : mq.last) if (m.first.rfind("homeassistant/", 0) == 0 && mq.count(m.first) != 1) twice += " " + m.first;
    check(twice.empty(), "...and once", twice);
    check(!mq.last.count("homeassistant/sensor/car/drive_cost/config") && mq.last.count("homeassistant/number/car/fuel_price/config"),
          "no fuel price set: nothing about money but the price itself");
    mq.sent.clear();
    for (int i = 0; i < 200; i++) { w.values[METRIC_ID_RPM] = 1000 + (i * 37) % 900; w.run(0.1); }
    check(mq.count("cartelem/car/rpm") >= 9 && mq.count("cartelem/car/rpm") <= 11, "revs changing all the time: every 2 s", num(mq.count("cartelem/car/rpm")));
    mq.sent.clear();
    w.values[METRIC_ID_RPM] = 1500;
    w.run(5);
    const int before = mq.count("cartelem/car/rpm");
    for (int i = 0; i < 100; i++) { w.values[METRIC_ID_RPM] = 1500 + (i & 1 ? 8 : -8); w.run(0.1); }
    check(mq.count("cartelem/car/rpm") == before, "a needle that only trembles is not worth a message");
    w.values[METRIC_ID_DOOR_FL] = 1;
    mq.sent.clear();
    w.run(0.2);
    check(mq.count("cartelem/car/door_fl") == 1 && mq.last["cartelem/car/door_fl"] == "ON", "a door: at once");
    check(mq.sent.size() && mq.sent[0].retain, "...and kept");
    f.price = 7;
    n.currency = "EUR";
    w.run(5);
    check(mq.last["homeassistant/sensor/car/drive_cost/config"].find("\"unit_of_meas\":\"EUR\"") != std::string::npos &&
              mq.last["cartelem/car/fuel_price"] == "7.000", "a price set: the money appears");

    w.drive(60);
    w.run(200);
    w.engine();
    w.run(5);
    w.ignition();
    w.run(2);
    w.parked();
    mq.sent.clear();
    w.run(5);
    check(mq.last["cartelem/car/link"].find("\"live\":\"offline\"") != std::string::npos && mq.last["cartelem/car/status"] == "Parked" &&
              mq.last["cartelem/car/engine"] == "OFF", "switched off: live values greyed out, parked");
    w.run(100);
    check(mq.last["cartelem/car/event"].find("\"event_type\":\"drive_finished\"") != std::string::npos &&
              mq.last["cartelem/car/event"].find("\"km\":3.3") != std::string::npos, "the drive's event", mq.last["cartelem/car/event"]);
    for (auto &m : mq.sent) if (m.topic == "cartelem/car/event") check(!m.retain, "...which a restart does not repeat");
    check(json(mq.last["cartelem/car/drives/attributes"]) && mq.last["cartelem/car/drives/attributes"].find("\"km\":3.3") != std::string::npos,
          "the last drives as a list", mq.last["cartelem/car/drives/attributes"]);
    check(mq.last["cartelem/car/drive_picture"].rfind("<svg", 0) == 0 && mq.lengths, "the picture, of the length promised");
    check(mq.last["cartelem/car/drive_distance"] == "3.3" && mq.last["cartelem/car/drive_ended"].rfind("2026-12-03T", 0) == 0, "...and its figures");
    mq.sent.clear();
    w.run(3600);
    check(mq.sent.size() < 120, "an hour parked: hardly a word", num((double)mq.sent.size()));
    std::string live;
    for (auto &m : mq.sent) if (m.topic == "cartelem/car/rpm" || m.topic == "cartelem/car/speed") live = m.topic;
    check(live.empty(), "...and nothing about revs or speed", live);

    mq.up = false;
    w.drive(50);
    w.run(100);
    mq.up = true;
    mq.sent.clear();
    p.connected(false);
    w.run(10);
    check(mq.count("cartelem/car/rpm") >= 1 && mq.count("homeassistant/sensor/car/rpm/config") == 0 &&
              mq.last["cartelem/car/event"].find("drive_started") != std::string::npos,
          "the connection back: the live values and what happened meanwhile, no new announcements", mq.last["cartelem/car/event"]);
    w.values.erase(METRIC_ID_FUEL_RATE);
    w.run(20);
    check(mq.last["cartelem/car/fuel_rate"] == "None", "a value no longer heard with the car on: unknown");
    mq.sent.clear();
    p.connected(true);
    w.run(20);
    check(mq.count("homeassistant/sensor/car/rpm/config") == 1 && mq.count("cartelem/car/fuel") == 1 && mq.count("cartelem/car/drives/attributes") == 1,
          "Home Assistant asks for everything: all of it again");

    World sub;
    Publisher q;
    Sink s2;
    sub.values[METRIC_ID_SSM_ODOMETER] = 242905;
    sub.engine();
    q.connected(true);
    bool m2 = true;
    sub.run(1);
    for (int i = 0; i < 100 && (m2 || !i); i++) q.step(s2, sub.car, sub.book, f, n, sub.ms, 10, true, m2);
    check(!m2 && s2.last["cartelem/car/odometer"] == "242905.0", "a visit: all said in one go; the odometer under one name", s2.last["cartelem/car/odometer"]);
    sub.values[METRIC_ID_ODOMETER] = 242905;
    sub.run(1);
    s2.sent.clear();
    for (int i = 0; i < 100; i++) { sub.run(0.1); q.step(s2, sub.car, sub.book, f, n, sub.ms, 10, true, m2); }
    check(s2.count("cartelem/car/odometer") <= 1, "...and not twice when OBD-II has it too", num(s2.count("cartelem/car/odometer")));
}

void radio() {
    std::printf("RadioPlan\n");
    RadioPlan p;                                               // the home network on the car's channel
    RadioSeen s;
    uint32_t t = 1000;
    check(p.next(s, t) == RadioDo::Join, "joins at once");
    p.joined(true, t);
    s.joined = s.sameChannel = true;
    bool stays = true;
    for (uint32_t i = 0; i < 3600; i++) stays = stays && p.next(s, t + i * 1000) == RadioDo::Nothing;
    check(stays, "on the car's channel: there to stay, and no drives to fetch while the car is away");
    t += 3600000;
    s.heard = true;
    check(p.next(s, t) == RadioDo::Fetch, "the car heard, and off: its drives");
    p.fetched(true, t += 20000);
    p.left(t);
    s.joined = false;
    check(p.next(s, t + 100) == RadioDo::Join, "...and home again");
    p.joined(true, t += 1000);
    s.joined = true;
    check(p.next(s, t + 600000) == RadioDo::Nothing, "...once");
    s.awake = true;
    check(p.next(s, t += 600000) == RadioDo::Nothing && p.next(s, t + 1800000) == RadioDo::Nothing, "the car on: not then");
    s.awake = false;
    p.next(s, t += 1800000);
    check(p.next(s, t + 14000) == RadioDo::Nothing && p.next(s, t + 16000) == RadioDo::Fetch, "15 s after it was switched off");
    p.fetched(false, t += 30000);
    check(p.next(s, t + 50000) == RadioDo::Nothing && p.next(s, t + 61000) == RadioDo::Fetch, "did not come through: again in a minute");
    p.fetched(false, t += 61000);
    check(p.next(s, t + 200000) == RadioDo::Nothing && p.next(s, t + 301000) == RadioDo::Fetch, "...then in five");
    s.drives = false;
    check(p.next(s, t + 4000000) == RadioDo::Nothing, "...or not at all, if so set");
    s.drives = true;
    s.heard = false;
    check(p.next(s, t + 4000000) == RadioDo::Nothing, "...nor when the car is not there");
    s.heard = true;
    s.sameChannel = false;
    s.stay = true;
    check(p.next(s, t + 4000000) == RadioDo::Nothing, "...nor while the radio is on another channel; and it stays while somebody is at its page");
    s.stay = false;
    check(p.next(s, t + 4000000) == RadioDo::Leave, "...no longer than that");

    RadioPlan v;                                               // another channel: visits
    RadioSeen c;
    c.awake = c.heard = true;
    t = 1000;
    v.next(c, t);
    v.joined(true, t += 500);
    c.joined = true;
    check(v.next(c, t + 200) == RadioDo::Nothing, "another channel: a visit, while there is something to say");
    c.nothingMore = true;
    check(v.next(c, t + 700) == RadioDo::Leave, "...then back to the car");
    v.left(t += 700);
    c.joined = c.nothingMore = false;
    check(v.next(c, t + 29000) == RadioDo::Nothing && v.next(c, t + 30000) == RadioDo::Join, "...the next in 30 s");
    c.waiting = true;
    check(v.next(c, t + 4000) == RadioDo::Nothing && v.next(c, t + 6000) == RadioDo::Join, "...or in 5 with something to tell");
    c.waiting = false;
    v.joined(true, t += 6500);
    v.left(t += 1000);
    c.awake = false;
    check(v.next(c, t + 100) == RadioDo::Join, "switched off: its last values go out at once");
    v.joined(true, t += 500);
    v.left(t += 1000);
    check(v.next(c, t + 10000) == RadioDo::Nothing && v.next(c, t + 15000) == RadioDo::Fetch, "...then the drive is fetched");
    v.fetched(true, t += 40000);
    v.left(t);
    check(v.next(c, t + 299000) == RadioDo::Nothing && v.next(c, t + 300000) == RadioDo::Join, "parked: a visit every 5 minutes");
    v.joined(false, t += 300000);
    check(v.next(c, t + 29000) == RadioDo::Nothing && v.next(c, t + 31000) == RadioDo::Join, "would not have us: not again before 30 s");
    v.joined(false, t += 31000);
    check(v.next(c, t + 59000) == RadioDo::Nothing && v.next(c, t + 61000) == RadioDo::Join, "...then a minute");
}

/** A recording as the master writes it: these values, ten rows a second. */
struct Tape {
    std::string file;
    std::vector<uint16_t> ids;
    uint32_t rows = 0;
    Tape(std::vector<uint16_t> which, uint32_t session, uint32_t startMs) : ids(std::move(which)) {
        file = std::string("TLG1") + char(1) + char(10) + char(ids.size()) + char(0);
        put(session);
        put(startMs);
        for (uint16_t id : ids) { file += char(id & 255); file += char(id >> 8); }
    }
    void put(uint32_t v) { for (int i = 0; i < 4; i++) file += char(v >> (8 * i) & 255); }
    void row(uint32_t ms, const std::map<uint16_t, float> &v) {
        put(ms);
        for (uint16_t id : ids) {
            const float f = v.count(id) ? v.at(id) : NAN;
            uint32_t u;
            std::memcpy(&u, &f, 4);
            put(u);
        }
        rows++;
    }
    bool play(Recording &r, size_t piece) const {
        for (size_t i = 0; i < file.size(); i += piece)
            if (!r.feed((const uint8_t *)file.data() + i, std::min(piece, file.size() - i))) return false;
        return true;
    }
};

void recordings() {
    std::printf("MasterApi: recorded drives\n");
    /* The same drive twice: heard all the way, and from the master's recording of it. */
    const std::vector<uint16_t> ids = {METRIC_ID_RPM, METRIC_ID_SPEED, METRIC_ID_FUEL_RATE, METRIC_ID_YAW_RATE, METRIC_ID_LON_ACCEL,
                                       METRIC_ID_LAT_ACCEL, METRIC_ID_COOLANT_TEMP, METRIC_ID_SSM_FINE_KNOCK, METRIC_ID_SSM_ROUGH_C4,
                                       METRIC_ID_FUEL_LEVEL, METRIC_ID_BATT_VOLTAGE};
    World live;
    Tape tape(ids, 3, 5000000);
    uint32_t from = 0;
    live.values[METRIC_ID_SSM_ROUGH_C4] = 0;
    live.values[METRIC_ID_LON_ACCEL] = live.values[METRIC_ID_LAT_ACCEL] = live.values[METRIC_ID_YAW_RATE] = 0;
    live.values[METRIC_ID_COOLANT_TEMP] = 40;
    live.values[METRIC_ID_BATT_VOLTAGE] = 14.2f;
    live.values[METRIC_ID_SSM_FINE_KNOCK] = 0;
    live.every = [&] { if (!from) from = live.ms; tape.row(live.ms - from, live.values); };
    live.engine();
    live.run(40);
    live.drive(50, 1800, 5);
    live.run(100);
    live.values[METRIC_ID_YAW_RATE] = 15;
    live.values[METRIC_ID_SSM_ROUGH_C4] = 5;
    live.values[METRIC_ID_SSM_FINE_KNOCK] = -3;
    live.run(6);
    live.values[METRIC_ID_YAW_RATE] = 0;
    live.values[METRIC_ID_LON_ACCEL] = -0.5f;
    live.run(1);
    live.values[METRIC_ID_LON_ACCEL] = 0;
    live.values[METRIC_ID_COOLANT_TEMP] = 85;
    live.run(200);
    live.engine();
    live.run(20);
    live.every = nullptr;
    const Drive heard = live.book.state().now;

    World node;                                                // a node at home that heard none of it
    node.cfg.recorded = true;
    node.run(5);
    Recording r;
    Recorded which;
    which.number = 12;
    which.bytes = (uint32_t)tape.file.size();
    which.rows = tape.rows;
    r.begin(node.book.state(), which, node.cfg);
    check(r.feed((const uint8_t *)tape.file.data(), Recording::HEADER) && r.headerRead() && r.startMs() == 5000000 && r.session() == 3,
          "the header: the master's uptime at its start");
    r.begin(node.book.state(), which, node.cfg);
    for (size_t i = 0; i < tape.file.size(); i += 777) {
        r.feed((const uint8_t *)tape.file.data() + i, std::min<size_t>(777, tape.file.size() - i));
        if (!i) r.startedAt(NOON - 3600);
    }
    check(r.rows() == tape.rows && node.book.state().drives == 0, "every row of it; nothing in the book until it is whole", num(r.rows()));
    r.adopt(node.book, true);
    const BookState &s = node.book.state();
    const Drive &d = s.last[0];
    check(s.drives == 1 && near(d.km, heard.km, 0.01) && near(d.litres, heard.litres, 0.002) && near(d.engineMs / 1000.0, heard.engineMs / 1000.0, 0.7) &&
              d.topRpm == heard.topRpm && d.misfires == 5 && near(d.knock, -3, 0.01) && d.brakes == 1 && d.hotCoolant == 85,
          "...then the drive as if it had been there", num(d.km) + " km " + num(d.litres) + " L " + num(d.engineMs / 1000.0) + " s");
    check(d.started.at == NOON - 3600 && near((double)(d.ended.at - d.started.at), 367, 3) && !(d.flags & Drive::BLIND), "...with its times",
          num((double)(d.ended.at - d.started.at)));
    check(node.book.track().n > 300 && node.book.takeNewPicture(), "...and its line", num(node.book.track().n));
    check(node.events() == "misfire drive_finished" && s.event[1].at.at > 0, "...and its events", node.events());
    check(near(s.tankL, 32.5 - heard.litres, 0.4) && near(s.km, heard.km, 0.01), "...the tank and the totals too", num(s.tankL));
    check(node.book.fetched(LogBook::mark(12, which.bytes)) && !node.book.fetched(LogBook::mark(12, 5)), "...and is not fetched again");

    node.forgetEvents();
    Recorded early;                                            // an older one that came through later
    early.number = 9;
    early.bytes = 1;
    r.begin(node.book.state(), early, node.cfg);
    tape.play(r, 4096);
    r.adopt(node.book, false);
    check(s.lastCount == 2 && s.last[0].file == 12 && s.last[1].file == 9 && s.drives == 2 && node.events().empty() && !node.book.takeNewPicture(),
          "an older drive goes behind it: no news, and not the picture");
    const double before = s.km;
    r.begin(node.book.state(), early, node.cfg);
    r.feed((const uint8_t *)tape.file.data(), tape.file.size() / 2);
    node.run(1);
    check(s.km == before && s.drives == 2, "one that broke off half way: nothing happened");
    Tape idle({METRIC_ID_RPM, METRIC_ID_SPEED}, 1, 0);
    for (int i = 0; i < 600; i++) idle.row(i * 100, {{METRIC_ID_RPM, 0}, {METRIC_ID_SPEED, 0}});
    r.begin(node.book.state(), early, node.cfg);
    check(idle.play(r, 100), "a recording of the ignition alone reads");
    r.adopt(node.book, true);
    check(s.drives == 2 && node.events().empty(), "...and is no drive");
    for (std::string bad : {std::string("TLG2") + std::string(60, 'x'), std::string("{\"error\":\"no such log\"}"), std::string("TLG1\x01\x0a\xff", 7) + std::string(60, '\0')}) {
        r.begin(node.book.state(), early, node.cfg);
        check(!r.feed((const uint8_t *)bad.data(), bad.size()), "what is no recording is not taken for one", bad.substr(0, 4));
    }
    node.cfg.recorded = true;
    node.values[METRIC_ID_ODOMETER] = 1000;
    node.drive(20);
    node.run(30);
    node.audible = false;
    node.run(600);
    node.audible = true;
    node.run(20);
    node.parked();
    node.run(200);
    check(s.drives == 2 && s.home == 1 && s.leftAt.at && s.arrivedAt.at > s.leftAt.at, "seen from home: it left and came back; the drive is the recording's to tell");
    check(s.km == before && s.odometer > 1003, "...the kilometres too, though the odometer says how many", num(s.km) + " " + num(s.odometer));

    std::printf("MasterApi: what it answers\n");
    MasterDrives list;
    const std::string logs = "{\"on\":true,\"rec\":true,\"file\":\"00014.tlg\",\"rows\":90,\"note\":\"\",\"files\":["
        "{\"name\":\"00012.tlg\",\"bytes\":871000,\"rows\":8710,\"secs\":871,\"hz\":10,\"cols\":24,\"rec\":false},"
        "{\"name\":\"00011.tlg\",\"bytes\":64,\"rows\":0,\"secs\":0,\"hz\":10,\"cols\":24,\"rec\":false},"
        "{\"name\":\"00009.tlg\",\"bytes\":5000,\"rows\":50,\"secs\":5,\"hz\":10,\"cols\":24,\"rec\":false},"
        "{\"name\":\"00014.tlg\",\"bytes\":9000,\"rows\":90,\"secs\":9,\"hz\":10,\"cols\":24,\"rec\":true}]}";
    for (char ch : logs) list.feed(&ch, 1);
    check(list.found() && list.count() == 2 && list[0].number == 9 && list[1].number == 12 && list[1].bytes == 871000 && list.recording(),
          "the list: drives that are over and not empty, oldest first", num((double)list.count()));
    check(list[1].seconds == 871, "...with how long they are", num(list[1].seconds));
    MasterRecords on, off;
    on.feed(logs.data(), logs.size());
    const std::string none1 = "{\"on\":false,\"files\":[{\"on\":true}]}";
    off.feed(none1.data(), none1.size());
    check(on.on() && !off.on(), "...and whether it records at all");
    MasterDrives none;
    const char *page = "<!DOCTYPE html><html>[{\"name\":\"00001.tlg\"}]";
    none.feed(page, std::strlen(page));
    check(!none.found() && !none.count(), "a page is no list");

    std::printf("MasterClock\n");
    MasterClock c;
    check(!c.when(5000000, 900, 0, 0, NOON), "a master never heard: no telling when");
    c.heard(20000000, 0);
    check(!c.starts, "the time of day not known yet: nothing learned");
    c.heard(20000000, NOON);
    check(near((double)c.when(17000000, 900, 0, 0, NOON), NOON - 3000, 2), "the same start of the master's: 50 minutes ago",
          num((double)(NOON - c.when(17000000, 900, 0, 0, NOON))));
    check(!c.when(19500000, 900, 0, 0, NOON), "a drive of 15 minutes that began 8 ago: another start's");
    c.heard(20000000 + 86400000, NOON + 86400 + 4);
    check(c.starts == 1, "its crystal a little off after a day: still the same");
    c.heard(60000, NOON + 90000);
    check(c.starts == 2, "it counts from 0 again: started anew");
    check(near((double)c.when(17000000, 900, 0, 0, NOON + 90000), NOON - 3000, 6), "a drive from before that is placed by the start before",
          num((double)(NOON - c.when(17000000, 900, 0, 0, NOON + 90000))));
    check(!c.when(17000000, 900, NOON, 0, NOON + 90000), "...and not before the drive before it was over");
    c.heard(40000000, NOON + 90000 + 39940);
    const int64_t later = NOON + 90000 + 39940;
    check(near((double)c.when(17000000, 900, 0, 0, later), later - 23000, 2) &&
              near((double)c.when(17000000, 900, 0, NOON - 3060, later), NOON - 3000, 6),
          "both starts would do: the one an engine start was heard at");
    MasterClock w;
    w.heard(0xFFFFFFFFu - 1000000, NOON);
    w.heard(2000000, NOON + 3001);
    check(w.starts == 1 && near((double)w.when(0xFFFFFFFFu - 500000, 600, 0, 0, NOON + 3001), NOON + 500, 2),
          "its count goes over after 49.7 days: nothing to it", num((double)(w.when(0xFFFFFFFFu - 500000, 600, 0, 0, NOON + 3001) - NOON)));
}

/** The master's side of AirPacket.h, as short as it gets (the real one:
 *  master/src/AirApi.cpp, tested with this node in master/test_host). */
struct AirMaster : AirClient::Radio {
    std::map<std::string, std::string> files;                  ///< path -> what GET answers
    bool reads = true, there = true;                           ///< It lets this node read; it is in reach.
    double loss = 0;
    int status = 0;                                            ///< Refuse everything with this.
    std::vector<std::string> asked;                            ///< Each new question's path.
    std::vector<std::vector<uint8_t>> toNode;
    size_t pieces = 0;
    int breakAfter = -1;                                       ///< Out of reach after so many pieces more.
    std::mt19937 rng{7};
    uint16_t tag = 0;
    bool lost() { return loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < loss; }
    void send(const uint8_t *d, size_t n) override {
        AirAsk a = {};
        check(airType(d, (int)n) == AIR_ASK, n < 250 ? "" : "a question is one message");
        if (!reads || !there || lost()) return;
        std::memcpy(&a, d, n);
        if (a.head.tag != tag) { tag = a.head.tag; asked.push_back(a.path); }
        std::string path = a.path;
        const bool rows = path.size() > 7 && path.compare(path.size() - 7, 7, "&rows=1") == 0;
        if (rows) path.resize(path.size() - 7);
        const uint16_t say = status ? (uint16_t)status : files.count(path) ? 200 : 404;
        const std::string none, &f = say == 200 ? files[path] : none;
        const uint8_t cols = rows && f.size() > 16 ? (uint8_t)f[6] : 0;
        const size_t head = 16 + 2 * cols, row = 4 + 4 * cols;
        uint32_t total = (uint32_t)(rows && cols ? (f.size() - head) / row : f.size());
        const uint32_t end = a.until && a.until < total ? a.until : total;
        AirRows pack;
        for (int left = a.pieces; left > 0; left--) {
            AirPiece p;
            airHead(p.head, AIR_PIECE, a.head.tag);
            p.status = say;
            p.at = a.at;
            p.total = total;
            p.count = 0;
            size_t k = 0;
            if (cols) {
                pack.begin(cols, (uint8_t)f[5]);
                while (a.at + p.count < end && p.count < 255) {
                    const uint8_t *r = (const uint8_t *)f.data() + head + (a.at + p.count) * row;
                    const size_t w = pack.pack((uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24, r + 4, p.data + k, AIR_DATA - k);
                    if (!w) break;
                    k += w;
                    p.count++;
                }
            } else if (a.at < end) {
                k = std::min<size_t>(AIR_DATA, end - a.at);
                std::memcpy(p.data, f.data() + a.at, k);
                p.count = (uint8_t)k;
            }
            a.at += p.count;
            p.more = p.count && left > 1 && a.at < end;
            pieces++;
            if (breakAfter > 0 && !--breakAfter) there = false;
            if (there && !lost()) toNode.push_back(std::vector<uint8_t>((uint8_t *)&p, (uint8_t *)&p + AIR_PIECE_HEAD + k));
            if (!p.more) break;
        }
    }
    void list(const std::vector<std::pair<int, const Tape *>> &drives, const char *more = "") {
        std::string l = "{\"on\":true,\"rec\":false,\"files\":[";
        for (auto &d : drives) {
            char b[160], name[40];
            std::snprintf(b, sizeof b, "%s{\"name\":\"%05d.tlg\",\"bytes\":%zu,\"rows\":%u,\"secs\":%u,\"hz\":10,\"cols\":%zu,\"rec\":false}",
                          l.back() == '[' ? "" : ",", d.first, d.second->file.size(), d.second->rows, d.second->rows / 10, d.second->ids.size());
            l += b;
            std::snprintf(name, sizeof name, "/api/log?f=%05d.tlg", d.first);
            files[name] = d.second->file;
        }
        files["/api/logs"] = l + more + "]}";
        if (!files.count("/api/config")) files["/api/config"] = "{\"signals\":[]}";
    }
};

/** A node and a master's broadcasts, ten milliseconds at a time. */
struct NodeWorld {
    HomeNode node{"test"};
    AirMaster master;
    std::map<uint16_t, float> values = {{METRIC_ID_MASTER_CAN_RX, 0}};
    uint32_t ms = 1000, seq = 1, masterMs = 90000000;
    int64_t bootAt = NOON;
    RadioDo did = RadioDo::Nothing;
    NodeWorld() { node.begin(nullptr, nullptr, ms); }
    void run(double seconds, bool joined = false, bool same = false) {
        const uint8_t mac[6] = {0x24, 0x6F, 0x28, 1, 2, 3};
        for (const uint32_t end = ms + (uint32_t)(seconds * 1000 + 0.5); ms < end;) {
            const uint32_t step = node.busy() ? 10 : 100;      // as the board does: often only while it fetches
            ms += step;
            masterMs += step;
            const int64_t now = bootAt ? bootAt + ms / 1000 : 0;
            const bool away = joined && !same;
            if (master.there && !away && ms / 100 != (ms - step) / 100) {
                auto f = frame(seq++, {values.begin(), values.end()});
                std::memcpy(f.data() + offsetof(MasterTelemetryPacket, timestamp_ms), &masterMs, 4);
                node.heard(mac, f.data(), (int)f.size(), -80, ms, now);
            }
            std::vector<std::vector<uint8_t>> in;
            in.swap(master.toNode);
            for (auto &m : in) node.heard(mac, m.data(), (int)m.size(), -80, ms, now);
            OnAir at;
            at.joined = joined;
            at.same = same;
            at.away = away;
            did = node.radio(at, ms);
            node.step(master, ms, now);
        }
    }
};

/** A drive as the master would have recorded it: so many minutes at that speed. */
Tape madeDrive(uint32_t startMs, int minutes, float kmh, float misfireAt = 0) {
    Tape t({METRIC_ID_RPM, METRIC_ID_SPEED, METRIC_ID_FUEL_RATE, METRIC_ID_YAW_RATE, METRIC_ID_SSM_ROUGH_C4, METRIC_ID_FUEL_LEVEL}, 1, startMs);
    std::mt19937 r{startMs};
    for (int i = 0; i < minutes * 600; i++) {
        const bool go = i > 100 && i < minutes * 600 - 100;
        t.row(i * 100, {{METRIC_ID_RPM, (go ? 1800.0f : 750.0f) + (float)(r() % 40)}, {METRIC_ID_SPEED, go ? kmh + (float)(r() % 8) / 8 : 0},
                        {METRIC_ID_FUEL_RATE, go ? 5 : 0.9f}, {METRIC_ID_YAW_RATE, go ? (float)(r() % 5) - 2 : 0},
                        {METRIC_ID_SSM_ROUGH_C4, misfireAt > 0 && i > misfireAt * 600 ? 3.0f : 0.0f}, {METRIC_ID_FUEL_LEVEL, 52}});
    }
    return t;
}

void fetching() {
    std::printf("Fetcher: the drives over the radio\n");
    NodeWorld w;
    HomeNode &n = w.node;
    const BookState &s = n.book.state();
    // The master has counted 90,000 s when the node starts: three drives today, the last one 20 minutes ago.
    const Tape a = madeDrive(70000000, 10, 40), b = madeDrive(80000000, 12, 60, 5), c = madeDrive(88000000, 13, 50, 4);
    w.master.list({{12, &c}, {10, &a}, {11, &b}}, ",{\"name\":\"00009.tlg\",\"bytes\":64,\"rows\":0,\"rec\":false}");
    w.master.files["/api/config"] = "{\"ssid\":\"x\",\"signals\":[{\"metric\":12307,\"name\":\"Engine running\"},{\"metric\":268,\"name\":\"RPM\"}]}";
    w.master.reads = false;
    w.run(60);
    char say[120];
    n.drivesText(say, sizeof say);
    check(!n.fetch.allowed() && s.drives == 0 && std::strstr(say, "allow this node"), "not allowed on the master yet: no answer, and the page says what to do", say);
    w.master.reads = true;
    w.run(90);
    check(s.drives == 3 && !n.fetch.busy() && n.fetch.all(), "allowed: within a minute and a half all three are in", num(s.drives));
    std::string order;
    for (auto &p : w.master.asked) order += p + " ";
    check(order == "/api/logs /api/log?f=00010.tlg /api/log?f=00010.tlg&rows=1 /api/log?f=00011.tlg /api/log?f=00011.tlg&rows=1 "
                   "/api/log?f=00012.tlg /api/log?f=00012.tlg&rows=1 /api/config ", "...the list, each drive once - the oldest first - and the names", order);
    check(s.last[0].file == 12 && s.last[2].file == 10 && near(s.last[0].km, 50.4 * 760 / 3600, 0.2) && near(s.last[1].km, 60.4 * 700 / 3600, 0.2),
          "...as they were driven", num(s.last[0].km) + " " + num(s.last[1].km));
    check(near((double)(s.last[0].started.at - NOON), -2000, 3) && near((double)(s.last[2].started.at - NOON), -20000, 3),
          "...and when, by the master's clock", num((double)(s.last[0].started.at - NOON)) + " " + num((double)(s.last[2].started.at - NOON)));
    std::string ev;
    for (int i = 0; i < s.eventCount; i++) ev += std::string(BOOK_EVENT_NAMES[s.event[i].type]) + " ";
    check(ev == "misfire drive_finished ", "a new node tells of the last one only", ev);
    check(n.cfg.extraName(0x3013) && std::string(n.cfg.extraName(0x3013)) == "Engine running" && n.takeSettings() && !n.takeSettings(),
          "the car's own names, to be saved");
    n.drivesText(say, sizeof say);
    check(std::strstr(say, "All fetched"), "...and the page says so", say);
    const size_t before = w.master.asked.size();
    w.run(7200);
    check(w.master.asked.size() == before, "two hours parked: nothing more is asked");

    /* The next drive: the car goes, comes back, and most of what it says is lost. */
    w.values = {{METRIC_ID_MASTER_CAN_RX, 1200}, {METRIC_ID_RPM, 800}, {METRIC_ID_SPEED, 0}};
    w.run(30);
    const int64_t left = NOON + w.ms / 1000;
    w.master.there = false;
    w.run(1200);
    w.master.there = true;
    w.run(20);
    const Tape d = madeDrive(w.masterMs - 1260000, 20, 45);
    w.master.list({{10, &a}, {11, &b}, {12, &c}, {13, &d}});
    w.master.loss = 0.35;
    w.values = {{METRIC_ID_MASTER_CAN_RX, 0}};
    w.run(12);
    check(w.master.asked.size() == before, "just switched off: not yet");
    w.run(60);
    check(s.drives == 4 && w.master.asked.size() == before + 3, "15 s later: the list and the one new drive, with every third message lost", num(s.drives));
    check(near(s.last[0].km, 45.4 * 1180 / 3600, 0.2) && near((double)(s.last[0].started.at - left), -40, 25), "...whole, and in its place",
          num(s.last[0].km) + " " + num((double)(s.last[0].started.at - left)));

    /* One that breaks off goes on where it was. */
    const Tape e = madeDrive(w.masterMs - 700000, 11, 70);
    w.master.list({{10, &a}, {11, &b}, {12, &c}, {13, &d}, {14, &e}});
    w.master.loss = 0;
    n.plan.fetchAgain();
    w.master.pieces = 0;
    w.master.breakAfter = 60;
    w.run(40);
    check(s.drives == 4 && !n.fetch.busy(), "the car gone in the middle of it: nothing in the book");
    n.drivesText(say, sizeof say);
    check(std::strstr(say, "1 still to come"), "...and the page says so", say);
    w.master.there = true;
    const size_t half = w.master.pieces;
    w.run(120);
    const size_t rest = w.master.pieces - half;
    check(s.drives == 5 && near(s.last[0].km, 70.4 * 640 / 3600, 0.2), "back: the drive is in", num(s.last[0].km));
    NodeWorld all;
    all.master.list({{14, &e}});
    all.run(60);
    check(all.node.book.state().drives == 1 && rest > 20 && rest + 40 < all.master.pieces, "...with only what was missing of it asked for",
          num((double)rest) + " of " + num((double)all.master.pieces));
    check(n.takeSave(w.ms) && !n.takeSave(w.ms), "a drive is worth a write to the flash");

    /* Not now, no such drive, no drive at all, none recorded. */
    NodeWorld v;
    v.master.list({{1, &a}, {2, &b}});
    v.master.status = 503;
    v.run(40);
    check(v.node.book.state().drives == 0 && !v.node.fetch.all(), "the master has no time: later");
    v.master.status = 0;
    v.master.files["/api/log?f=00001.tlg"] = "TLG2 not one of ours, or an older one";
    v.run(120);
    check(v.node.book.state().drives == 1 && v.node.book.state().last[0].file == 2, "one that does not read is passed over");
    const size_t q = v.master.asked.size();
    v.master.files["/api/logs"] = "{\"on\":false,\"rec\":false,\"files\":[]}";
    v.node.plan.fetchAgain();
    v.run(20);
    check(v.master.asked.size() == q + 1 && !v.node.fetch.recorded() && !v.node.bookSettings().recorded, "a master that records nothing: the odometer has to do");
    v.node.cfg.set("drives", "0");
    v.node.plan.fetchAgain();
    v.run(100);
    check(v.master.asked.size() == q + 1, "switched off on the page: nothing is asked");

    /* The trip meter reset while a drive is on its way stays reset. */
    NodeWorld t;
    t.master.list({{1, &a}});
    t.run(1.0);
    t.master.breakAfter = 40;
    t.run(60);
    t.node.command("cartelem/car/set/trip_reset", "PRESS", t.ms);
    t.master.there = true;
    t.run(200);
    check(t.node.book.state().drives == 1 && near(t.node.book.state().tripKm, t.node.book.state().last[0].km, 0.01), "the trip meter reset meanwhile: from that drive on",
          num(t.node.book.state().tripKm));
    t.node.command("cartelem/car/set/fuel_price", "1.85", t.ms);
    check(near(t.node.cfg.price, 1.85, 0.001) && t.node.takeSettings() && t.node.command("cartelem/car/set/restart", "", t.ms) == OWN_DO_RESTART,
          "what Home Assistant sets and asks for");

    /* On the home network on another channel: not while there. */
    NodeWorld u;
    u.master.list({{1, &a}});
    u.run(60, true, false);
    check(u.master.asked.empty(), "on the home network, another channel: it cannot ask the car");
    u.run(60, true, true);
    check(u.node.book.state().drives == 1, "...on the car's own it can");

    /* Its visits to the home network are not the car's silence. */
    NodeWorld x;
    x.values = {{METRIC_ID_MASTER_CAN_RX, 1200}, {METRIC_ID_RPM, 800}, {METRIC_ID_SPEED, 0}};
    x.run(20);
    check(x.node.book.car().engine && x.node.book.car().awake, "the car running at home");
    x.run(200, true, false);
    const BookState &xs = x.node.book.state();
    check(x.node.book.car().engine && x.node.book.car().awake && xs.home && !xs.leftAt.at,
          "three minutes on the home network, another channel: it is running still, as far as anybody knows");
    x.run(5);
    check(x.node.book.car().engine && !x.node.book.takeNewPicture() && xs.home, "...and it was");
    x.master.there = false;
    x.run(50);
    x.run(30, true, false);
    check(xs.home && x.node.book.car().engine, "not heard for 50 s of listening: not yet gone");
    x.run(15);
    check(!xs.home && near((double)(xs.leftAt.at - (NOON + x.ms / 1000)), -95, 2), "a minute of it: it left, when it was last heard",
          num((double)(xs.leftAt.at - (NOON + x.ms / 1000))));
    x.values[METRIC_ID_MASTER_CAN_RX] = 0;
    x.values[METRIC_ID_RPM] = 0;
    x.master.there = true;
    x.run(10);
    check(xs.home && !x.node.book.car().engine && xs.arrivedAt.at > xs.leftAt.at, "back, and off");

    /* Messages of another master. */
    NodeWorld o;
    o.node.cfg.set("master", "24:6f:28:01:02:04");
    o.run(5);
    check(!o.node.car.heard(), "set to another master: this one is not heard");
    o.node.cfg.set("master", "24:6f:28:01:02:03");
    o.run(5);
    check(o.node.car.heard(), "...to this one: it is");
}

void settings(const char *fixture) {
    std::printf("Settings\n");
    Settings s;
    check(!s.ready(), "new: not set up");
    check(s.set("wifi", "Home = sweet home") && s.set("wifi_pass", "a=b\"c") && s.set("broker", "192.168.1.5") && s.set("port", "1884") &&
              s.set("price", "7.42") && s.set("node", "my_car") && s.set("master", "AA:BB:CC:DD:EE:FF") && s.ready(), "set one by one");
    check(!s.set("port", "0") && !s.set("node", "My car") && !s.set("node", "") && !s.set("master", "AA:BB") && !s.set("channel", "14") &&
              !s.set("price", "cheap") && !s.set("wifi", "123456789012345678901234567890123") && !s.set("nonsense", "1"),
          "what a setting cannot take changes nothing");
    s.setExtra(0x3013, "Engine running");
    s.setExtra(0x3014, "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9");
    check(std::strlen(s.extraName(0x3014)) == 24, "a long name is cut between letters", num((double)std::strlen(s.extraName(0x3014))));
    char text[3000];
    check(s.save(text, sizeof text) > 0 && !s.save(text, 20), "saved as lines");
    s.save(text, sizeof text);
    Settings r;
    r.load(text);
    check(std::string(r.wifi) == "Home = sweet home" && std::string(r.wifiPass) == "a=b\"c" && r.port == 1884 && near(r.price, 7.42, 0.001) &&
              std::string(r.node) == "my_car" && std::string(r.extraName(0x3013)) == "Engine running", "...and read back");
    std::ifstream in(fixture);
    std::stringstream all;
    all << in.rdbuf();
    const std::string file = all.str();
    Settings m;
    MasterNames names(m);
    for (size_t i = 0; i < file.size(); i += 37) names.feed(file.data() + i, std::min<size_t>(37, file.size() - i));
    check(names.found() && names.named() >= 10 && m.extraName(0x3013) && std::string(m.extraName(0x3013)) == "Engine running",
          "the car's own names out of the master's settings", num(names.named()));
    MasterNames other(m);
    const char *layout = "{\"screens\":[{\"name\":\"x\",\"metric\":12345}],\"name\":\"signals\"}";
    other.feed(layout, std::strlen(layout));
    check(!other.found() && !other.named(), "...a display's layout has none");
}
}  // namespace

void haTests() {
    drives();
    home();
    tank();
    health();
    picture();
    entities();
    publisher();
    radio();
    recordings();
    fetching();
    settings(MASTER_FIXTURE);
}
