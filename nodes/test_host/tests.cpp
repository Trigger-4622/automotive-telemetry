/**
 * @file tests.cpp
 * @brief The listener nodes' logic on a PC: the shared TelemetryListener,
 *        the relay controller's rules and the home station's publishing.
 *        Output as scripts/check_sync.py's: "  ok   what" / "  FAIL what".
 */
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "HomePublish.h"
#include "RelayRules.h"
#include "TelemetryListener.h"

static int s_fails = 0, s_checks = 0;
static void check(bool ok, const std::string &what, const std::string &detail = "") {
    s_checks++;
    if (!ok) s_fails++;
    std::printf("  %s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), detail.empty() ? "" : "   ", detail.c_str());
}

/** A DTC_n channel's value as the master packs it (DtcText.h's dtcPack: that
 *  header's table is the home station's own, in HomePublish.cpp). */
static float dtcPackForTest(uint16_t raw, uint8_t kind, uint8_t module) {
    return (float)((uint32_t)raw | (uint32_t)(kind & 3) << 16 | (uint32_t)(module & 0x0F) << 18);
}

/** A frame as the master sends it: these metrics, VALID unless said. */
static std::vector<uint8_t> frame(uint32_t seq, std::vector<std::pair<uint16_t, float>> m, uint8_t flags = METRIC_FLAG_VALID) {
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
    auto skip = frame(7, {{METRIC_ID_RPM, 3000}});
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

static void home() {
    std::printf("HomePublish\n");
    TelemetryListener car;
    char topic[128], payload[1024], value[32];
    const HomeSensor *fuel = nullptr, *mil = nullptr, *codes = nullptr, *odo = nullptr;
    for (size_t i = 0; i < HOME_SENSOR_COUNT; i++) {
        if (HOME_SENSORS[i].metric == METRIC_ID_FUEL_LEVEL) fuel = &HOME_SENSORS[i];
        if (HOME_SENSORS[i].metric == METRIC_ID_MIL) mil = &HOME_SENSORS[i];
        if (HOME_SENSORS[i].metric == METRIC_ID_DTC_TOTAL) codes = &HOME_SENSORS[i];
        if (HOME_SENSORS[i].metric == METRIC_ID_ODOMETER) odo = &HOME_SENSORS[i];
    }
    check(fuel && mil && codes && odo, "fuel, the check-engine light, the codes and the odometer are published");
    if (!fuel || !mil || !codes || !odo) return;
    homeDiscovery(*fuel, "car", "My car", topic, sizeof topic, payload, sizeof payload);
    const std::string p = payload;
    check(std::string(topic) == "homeassistant/sensor/car/fuel/config", "discovery topic", topic);
    check(p.find("\"state_topic\":\"cartelem/car/fuel\"") != std::string::npos &&
              p.find("\"unit_of_measurement\":\"%\"") != std::string::npos &&
              p.find("\"unique_id\":\"cartelem_car_fuel\"") != std::string::npos &&
              p.find("\"name\":\"My car\"") != std::string::npos && p.back() == '}',
          "discovery payload: state topic, unit, unique id, the device", p);
    homeDiscovery(*mil, "car", "My car", topic, sizeof topic, payload, sizeof payload);
    check(std::string(topic) == "homeassistant/binary_sensor/car/mil/config" &&
              std::string(payload).find("\"payload_on\":\"ON\"") != std::string::npos,
          "the check-engine light is a binary sensor");
    homeDiscovery(*codes, "car", "My car", topic, sizeof topic, payload, sizeof payload);
    check(std::string(payload).find("\"json_attributes_topic\":\"cartelem/car/codes/attributes\"") != std::string::npos,
          "the codes carry their list as attributes");
    check(!homeState(*fuel, car, "car", topic, sizeof topic, value, sizeof value), "nothing heard: no state");
    auto f = frame(1, {{METRIC_ID_FUEL_LEVEL, 41.6f}, {METRIC_ID_MIL, 1}, {METRIC_ID_DTC_TOTAL, 2},
                       {METRIC_ID_DTC_1, dtcPackForTest(0x0420, 0, 0)}, {METRIC_ID_DTC_2, dtcPackForTest(0x1718, 0, 1)},
                       {METRIC_ID_SSM_ODOMETER, 242905.7f}});
    car.ingest(f.data(), (int)f.size(), 1000);
    // Each state worked out before its check: the order a call's arguments
    // are evaluated in is the compiler's.
    bool got = homeState(*fuel, car, "car", topic, sizeof topic, value, sizeof value);
    check(got && std::string(topic) == "cartelem/car/fuel" && std::string(value) == "42", "fuel's state, rounded", value);
    got = homeState(*odo, car, "car", topic, sizeof topic, value, sizeof value);
    check(got && std::string(value) == "242906", "the odometer from SSM2's where OBD-II has none", value);
    got = homeState(*mil, car, "car", topic, sizeof topic, value, sizeof value);
    check(got && std::string(value) == "ON", "the check-engine light: ON", value);
    homeCodes(car, payload, sizeof payload);
    const std::string c = payload;
    check(c.find("\"code\":\"P0420\"") != std::string::npos && c.find("\"code\":\"P1718\"") != std::string::npos &&
              c.find("\"computer\":\"transmission\"") != std::string::npos && c.rfind("]}") == c.size() - 2,
          "the codes with their names and computers", c);
    check(homeState(*fuel, car, "car", topic, sizeof topic, value, sizeof value),
          "a parked car's last values are still published (not just fresh ones)");
}

static void plan() {
    std::printf("HomePublish: when\n");
    const HomeTiming t = {30000, 20000, 300000, 60000, 12};
    TelemetryListener car;
    HomePlan p;
    check(homeDue(p, car, 1000, t) == HOME_NOT_NOW, "nothing heard: nothing to publish");
    uint32_t now = 1000, seq = 1;
    auto send = [&](std::vector<std::pair<uint16_t, float>> m) {
        auto f = frame(seq++, m);
        car.ingest(f.data(), (int)f.size(), now);
    };
    send({{METRIC_ID_FUEL_LEVEL, 50}});
    check(homeDue(p, car, now, t) == HOME_PERIODIC, "the car heard: the first publish at once");
    homePublished(p, car, now, t);
    now += 10000;
    send({{METRIC_ID_FUEL_LEVEL, 50}});
    check(homeDue(p, car, now, t) == HOME_NOT_NOW, "driving: not again before 5 minutes");
    send({{METRIC_ID_FUEL_LEVEL, 10}});
    check(homeDue(p, car, now, t) == HOME_NOT_NOW, "low fuel within the alert's minute: waits");
    now += 60000;
    send({{METRIC_ID_FUEL_LEVEL, 10}});
    check(homeDue(p, car, now, t) == HOME_ALERT, "...then goes: an alert");
    homePublished(p, car, now, t);
    now += 25000;                                         // the car goes quiet
    check(homeDue(p, car, now, t) == HOME_PARKED, "quiet 20 s: parked, its values go out");
    homePublished(p, car, now, t);
    now += 3600000;
    check(homeDue(p, car, now, t) == HOME_NOT_NOW, "...once a stop");
    send({{METRIC_ID_FUEL_LEVEL, 60}});
    check(homeDue(p, car, now, t) != HOME_NOT_NOW, "driving again after the hour: published");
    homePublished(p, car, now, t);
    now += 25000;
    check(homeDue(p, car, now, t) == HOME_PARKED, "...and the next stop too");
    HomePlan same;
    same.sameChannel = true;
    homePublished(same, car, now, t);
    now += 31000;
    send({{METRIC_ID_FUEL_LEVEL, 60}});
    check(homeDue(same, car, now, t) == HOME_PERIODIC, "the home network on the car's channel: every 30 s");
}

int main() {
    listener();
    relays();
    home();
    plan();
    std::printf("\nnodes: %d/%d checks passed\n", s_checks - s_fails, s_checks);
    return s_fails ? 1 : 0;
}
