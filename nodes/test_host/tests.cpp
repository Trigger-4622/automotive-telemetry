/**
 * @file tests.cpp
 * @brief The listener nodes' logic on a PC: the shared TelemetryListener and
 *        the relay controller's rules; the Home Assistant node's is in
 *        ha_tests.cpp.
 *        Output as scripts/check_sync.py's: "  ok   what" / "  FAIL what".
 */
#include "tests.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "RelayRules.h"
#include "TelemetryListener.h"

static int s_fails = 0, s_checks = 0;
void check(bool ok, const std::string &what, const std::string &detail) {
    s_checks++;
    if (!ok) s_fails++;
    std::printf("  %s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), detail.empty() ? "" : "   ", detail.c_str());
}

std::vector<uint8_t> frame(uint32_t seq, const std::vector<std::pair<uint16_t, float>> &m, uint8_t flags) {
    MasterTelemetryPacket p;
    std::memset(&p, 0, sizeof p);
    p.sequence_id = seq;
    p.timestamp_ms = seq * 100;
    p.metric_count = (uint8_t)m.size();
    for (size_t i = 0; i < m.size(); i++) {
        p.metrics[i].metric_id = m[i].first;
        p.metrics[i].value = m[i].second;
        p.metrics[i].flags = flags;
    }
    const uint8_t *b = (const uint8_t *)&p;
    return std::vector<uint8_t>(b, b + TELEMETRY_PACKET_SIZE(m.size()));
}

static void listener() {
    std::printf("TelemetryListener\n");
    TelemetryListener car;
    float v = 0;
    auto f = frame(1, {{METRIC_ID_RPM, 2500}, {METRIC_ID_SPEED, 50}});
    check(car.ingest(f.data(), (int)f.size(), 1000) && car.get(METRIC_ID_RPM, v, 1000) && v == 2500,
          "a frame's values are kept");
    auto g = frame(2, {{METRIC_ID_COOLANT_TEMP, 90}});
    car.ingest(g.data(), (int)g.size(), 1100);
    check(car.get(METRIC_ID_SPEED, v, 1100) && v == 50 && car.get(METRIC_ID_COOLANT_TEMP, v, 1100),
          "a burst's frames merge by metric");
    check(!car.get(METRIC_ID_RPM, v, 2600) && car.last(METRIC_ID_RPM, v) && v == 2500,
          "older than 1.5 s: not known, though its last reading is kept");
    auto bad = f;
    bad.pop_back();
    check(!car.ingest(bad.data(), (int)bad.size(), 1200) && car.badFrames() == 1,
          "a frame shorter than its count is not taken");
    std::vector<uint8_t> huge(9, 0);
    huge[8] = 29;
    check(!car.ingest(huge.data(), (int)huge.size(), 1200), "a count over 28 is not taken");
    auto inv = frame(3, {{METRIC_ID_FUEL_LEVEL, 40}}, 0);
    car.ingest(inv.data(), (int)inv.size(), 1300);
    check(!car.get(METRIC_ID_FUEL_LEVEL, v, 1300), "a value without its VALID flag is not known");
    auto nan = frame(4, {{METRIC_ID_OIL_TEMP, NAN}});
    car.ingest(nan.data(), (int)nan.size(), 1300);
    check(!car.last(METRIC_ID_OIL_TEMP, v), "a value that is no number is no value");
    uint16_t id = 0;
    uint32_t at = 0;
    check(car.slot(0, id, v, at) && id == METRIC_ID_RPM && v == 2500 && at == 1000 && !car.slot(car.size(), id, v, at),
          "every value by its place, in the order first heard");
    auto skip = frame(8, {{METRIC_ID_RPM, 3000}});
    car.ingest(skip.data(), (int)skip.size(), 1400);
    check(car.seqGaps() == 3, "frames lost on the air are counted", std::to_string(car.seqGaps()));
    auto again = frame(1, {{METRIC_ID_RPM, 900}});
    car.ingest(again.data(), (int)again.size(), 1500);
    check(car.seqGaps() == 3 && car.get(METRIC_ID_RPM, v, 1500) && v == 900,
          "a master that starts again is not a loss");
    check(car.heardWithin(1500, 0) && !car.heardWithin(4000, 2000), "heard within, by the last frame");
}

static void relays() {
    std::printf("RelayRules\n");
    const RelayRule fan = {"fan", 26, false, RELAY_PWM, {{METRIC_ID_COOLANT_TEMP, true, 95, 92}}, 1,
                           0, 0, METRIC_ID_COOLANT_TEMP, 95, 105, 30, 100, false};
    const RelayRule spray = {"spray", 25, true, RELAY_SWITCH,
                             {{METRIC_ID_IAT, true, 55, 50}, {METRIC_ID_THROTTLE, true, 80, 70}}, 2,
                             2000, 0, 0, 0, 0, 0, 0, false};
    const RelayRule cam = {"cam", 33, true, RELAY_PULSE, {{METRIC_ID_LON_ACCEL, false, -0.6f, -0.3f}}, 1,
                           0, 500, 0, 0, 0, 0, 0, false};
    TelemetryListener car;
    uint32_t t = 1000, seq = 1;
    auto send = [&](std::vector<std::pair<uint16_t, float>> m) {
        auto f = frame(seq++, m);
        car.ingest(f.data(), (int)f.size(), t);
    };
    RelayState sf, ss, sc;
    check(relayEvaluate(fan, sf, car, t) == 0 && sf.stale, "nothing heard: the safe state (off)");
    send({{METRIC_ID_COOLANT_TEMP, 94}});
    check(relayEvaluate(fan, sf, car, t) == 0, "the fan: off below 95");
    send({{METRIC_ID_COOLANT_TEMP, 96}});
    check(relayEvaluate(fan, sf, car, t) == 37, "...on above 95, 30 % plus a tenth of the way",
          std::to_string(relayEvaluate(fan, sf, car, t)));
    send({{METRIC_ID_COOLANT_TEMP, 93}});
    check(relayEvaluate(fan, sf, car, t) == 30, "...still on at 93: off only below 92 (its duty floor)");
    send({{METRIC_ID_COOLANT_TEMP, 110}});
    check(relayEvaluate(fan, sf, car, t) == 100, "...full above 105");
    send({{METRIC_ID_COOLANT_TEMP, 91}});
    check(relayEvaluate(fan, sf, car, t) == 0, "...off below 92");
    send({{METRIC_ID_IAT, 60}, {METRIC_ID_THROTTLE, 50}});
    check(relayEvaluate(spray, ss, car, t) == 0, "the sprayer: hot air alone is not enough");
    send({{METRIC_ID_IAT, 60}, {METRIC_ID_THROTTLE, 90}});
    check(relayEvaluate(spray, ss, car, t) == 100, "...hot air at full throttle: on");
    t += 500;
    send({{METRIC_ID_IAT, 60}, {METRIC_ID_THROTTLE, 10}});
    check(relayEvaluate(spray, ss, car, t) == 100, "...throttle off, but on for 2 s at least");
    t += 1600;
    send({{METRIC_ID_IAT, 60}, {METRIC_ID_THROTTLE, 10}});
    check(relayEvaluate(spray, ss, car, t) == 0, "...and off after them");
    send({{METRIC_ID_LON_ACCEL, -0.7f}});
    check(relayEvaluate(cam, sc, car, t) == 100, "the dashcam: a pulse on a hard stop");
    t += 300;
    send({{METRIC_ID_LON_ACCEL, -0.7f}});
    check(relayEvaluate(cam, sc, car, t) == 100, "...still pressed 300 ms in");
    t += 300;
    send({{METRIC_ID_LON_ACCEL, -0.7f}});
    check(relayEvaluate(cam, sc, car, t) == 0, "...released after 500 ms, though the stop goes on");
    t += 100;
    send({{METRIC_ID_LON_ACCEL, -0.1f}});
    relayEvaluate(cam, sc, car, t);
    t += 100;
    send({{METRIC_ID_LON_ACCEL, -0.8f}});
    check(relayEvaluate(cam, sc, car, t) == 100, "...and again on the next hard stop");
    send({{METRIC_ID_COOLANT_TEMP, 100}});
    relayEvaluate(fan, sf, car, t);
    t += 2000;                                          // the master goes quiet
    check(relayEvaluate(fan, sf, car, t) == 0 && sf.stale, "a value not heard for 1.5 s: the safe state at once");
    RelayRule fanOn = fan;
    fanOn.staleOn = true;
    RelayState so;
    check(relayEvaluate(fanOn, so, car, t) == 100, "...or on, where the rule says so");
    send({{METRIC_ID_COOLANT_TEMP, 93}});
    check(relayEvaluate(fan, sf, car, t) == 0, "known again: from scratch (93 is below the 95 that turns it on)");
}

void haTests();   // ha_tests.cpp

int main() {
    listener();
    relays();
    haTests();
    std::printf("\nnodes: %d/%d checks passed\n", s_checks - s_fails, s_checks);
    return s_fails ? 1 : 0;
}
