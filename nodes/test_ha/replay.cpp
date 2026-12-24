/**
 * @file replay.cpp
 * @brief The Home Assistant node on a PC, for run.py: a day of the car's goes
 *        in as values over time, what the node would send comes out.
 *
 *   replay <values.txt> <speed> <unix time of its start>
 *
 * values.txt has "<ms> <id, hex> <value>" lines in order ("-" for a value that
 * is no longer sent), and "<ms> > away" / "<ms> > home" where the car leaves the
 * node's hearing and comes back into it. A master is played (air_master.h): it
 * sends the values as the real one does - what changed, everything at least
 * every 300 ms - and records them while the car is on, ten rows a second. The
 * node (HomeNode.cpp, all of it) hears it while it is there and fetches its
 * drives when it is parked, <speed> times as fast as it would be. Each message
 * for the broker is printed as
 *   M <retain> <topic> <length>\n<payload>\n
 * (the first as W: the last will), and lines on stdin are what Home Assistant
 * sends: "S <topic> <payload>", "B" for its birth message, "Q" to stop.
 */
#include <poll.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include "HomeNode.h"
#include "air_master.h"

namespace {
struct Out : MqttSink {
    std::string topic, text;
    bool keep = false;
    bool publish(const char *t, const char *x, bool r) override {
        std::printf("M %d %s %zu\n%s\n", r ? 1 : 0, t, std::strlen(x), x);
        return true;
    }
    bool begin(const char *t, size_t, bool r) override { topic = t; keep = r; text.clear(); return true; }
    void write(const char *d, size_t n) override { text.append(d, n); }
    bool end() override { return publish(topic.c_str(), text.c_str(), keep); }
};
enum What : uint8_t { VALUE, GONE, AWAY, HOME };
struct Line { uint32_t ms; uint16_t id; What what; float v; };
struct Sent { float v = 0, shown = 0; uint32_t ms = 0; bool gone = false, ever = false; };

/** What the owner's master is set to record (nodes/home-assistant/README.md). */
const std::vector<uint16_t> RECORDED = {
    METRIC_ID_RPM, METRIC_ID_SPEED, METRIC_ID_MAF, METRIC_ID_THROTTLE, METRIC_ID_COOLANT_TEMP, METRIC_ID_FUEL_RATE,
    METRIC_ID_SSM_AF_LEARN, METRIC_ID_SSM_AF_CORR, METRIC_ID_SSM_FINE_KNOCK, METRIC_ID_SSM_ROUGH_C1, METRIC_ID_SSM_ROUGH_C2,
    METRIC_ID_SSM_ROUGH_C3, METRIC_ID_SSM_ROUGH_C4, METRIC_ID_YAW_RATE, METRIC_ID_LAT_ACCEL, METRIC_ID_LON_ACCEL, METRIC_ID_ATF_TEMP,
    METRIC_ID_BATT_VOLTAGE, METRIC_ID_FUEL_LEVEL};
}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    std::vector<Line> lines;
    FILE *f = std::fopen(argv[1], "r");
    if (!f) return 2;
    char b[256];
    while (std::fgets(b, sizeof b, f)) {
        unsigned long ms;
        unsigned id;
        char v[64];
        if (std::sscanf(b, "%lu %x %63s", &ms, &id, v) == 3)
            lines.push_back({(uint32_t)ms, (uint16_t)id, v[0] == '-' && !v[1] ? GONE : VALUE, (float)std::atof(v)});
        else if (std::sscanf(b, "%lu > %63s", &ms, v) == 2)
            lines.push_back({(uint32_t)ms, 0, v[0] == 'a' ? AWAY : HOME, 0});
    }
    std::fclose(f);
    const double speed = std::atof(argv[2]);
    const int64_t start = std::atoll(argv[3]);

    HomeNode node("test");
    node.cfg.set("device", "Legacy");
    node.cfg.set("currency", "EUR");
    node.begin(nullptr, nullptr, 0);
    node.figures.wifi = -61;
    node.figures.heapKb = 172;
    std::snprintf(node.figures.ip, sizeof node.figures.ip, "192.168.1.20");
    char will[80];
    linkText(false, false, false, will, sizeof will);
    std::printf("W 1 cartelem/car/link %zu\n%s\n", std::strlen(will), will);
    node.connected(true);

    AirMaster master;
    master.files["/api/config"] = "{\"signals\":[{\"metric\":12307,\"name\":\"Engine running\"}]}";
    std::vector<std::pair<int, Tape>> tapes;
    tapes.reserve(64);
    bool recording = false, home = true;
    uint32_t tapeFrom = 0;
    constexpr uint32_t UP = 40000000;                          // the master has been on for half a day
    const uint8_t mac[6] = {0x34, 0x85, 0x18, 1, 2, 3};
    OnAir at;
    at.joined = at.same = true;

    Out out;
    std::map<uint16_t, Sent> now;
    size_t next = 0;
    uint32_t seq = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t ms = 10;; ms += 10) {
        const int64_t unix_now = start + ms / 1000;
        std::vector<std::vector<uint8_t>> in;
        in.swap(master.toNode);
        for (auto &m : in) node.heard(mac, m.data(), (int)m.size(), -79, ms, unix_now);
        if (node.busy()) node.step(master, ms, unix_now);
        if (ms % 100) continue;

        while (next < lines.size() && lines[next].ms <= ms) {
            const Line &l = lines[next++];
            if (l.what == AWAY || l.what == HOME) { home = master.there = l.what == HOME; continue; }
            Sent &s = now[l.id];
            s.gone = l.what == GONE;
            if (!s.gone) s.v = l.v;
        }
        /* The master's recording: a file a time the car is on. */
        const bool on = now[METRIC_ID_MASTER_CAN_RX].v > 0;
        if (on && !recording) {
            tapes.push_back({(int)tapes.size() + 1, Tape(RECORDED, (uint32_t)tapes.size() + 1, UP + ms)});
            tapeFrom = ms;
        }
        if (on) {
            std::map<uint16_t, float> row;
            for (auto &kv : now) if (!kv.second.gone) row[kv.first] = kv.second.v;
            tapes.back().second.row(ms - tapeFrom, row);
        }
        if (on != recording) {
            std::vector<std::pair<int, const Tape *>> l;
            for (auto &t : tapes) if (!on || &t != &tapes.back()) l.push_back({t.first, &t.second});
            master.list(l);
        }
        recording = on;
        /* ...and its messages. */
        MasterTelemetryPacket p;
        std::memset(&p, 0, sizeof p);
        auto flush = [&] {
            if (!p.metric_count) return;
            p.sequence_id = seq++;
            p.timestamp_ms = UP + ms;
            if (home) node.heard(mac, (const uint8_t *)&p, (int)TELEMETRY_PACKET_SIZE(p.metric_count), -79, ms, unix_now);
            p.metric_count = 0;
        };
        for (auto &kv : now) {
            Sent &s = kv.second;
            if (s.gone || (s.ever && s.v == s.shown && ms - s.ms < 300)) continue;
            p.metrics[p.metric_count].metric_id = kv.first;
            p.metrics[p.metric_count].value = s.v;
            p.metrics[p.metric_count++].flags = METRIC_FLAG_VALID;
            s.shown = s.v; s.ms = ms; s.ever = true;
            if (p.metric_count == TELEMETRY_MAX_METRICS) flush();
        }
        flush();
        node.radio(at, ms);
        node.step(master, ms, unix_now);
        for (int i = 0; i < 40 && node.publish(out, false, ms, unix_now); i++) {}
        std::fflush(stdout);

        std::this_thread::sleep_until(t0 + std::chrono::microseconds((long long)(ms * 1000.0 / speed)));
        struct pollfd pin = {0, POLLIN, 0};
        while (poll(&pin, 1, 0) > 0 && (pin.revents & (POLLIN | POLLHUP))) {
            std::string l;
            char c;
            ssize_t r;
            while ((r = read(0, &c, 1)) == 1 && c != '\n') l += c;
            if (l == "Q" || (r <= 0 && l.empty())) return 0;
            if (l == "B") node.connected(true);
            if (l.rfind("S ", 0) == 0) {
                const size_t sp = l.find(' ', 2);
                node.command(l.substr(2, sp - 2).c_str(), l.substr(sp + 1).c_str(), ms);
            }
        }
    }
}
