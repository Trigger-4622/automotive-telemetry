/** @file air_home.cpp  See air_home.h. Compiled with the node's includes, not the master's (run.py). */
#include "air_home.h"

#include <memory>

#include "HomeNode.h"

namespace {
struct Told : MqttSink {
    std::map<std::string, std::string> last;
    std::string topic, text;
    bool publish(const char *t, const char *s, bool) override { last[t] = s; return true; }
    bool begin(const char *t, size_t, bool) override { topic = t; text.clear(); return true; }
    void write(const char *d, size_t n) override { text.append(d, n); }
    bool end() override { last[topic] = text; return true; }
} s_told;
struct Air : AirClient::Radio {
    void (*to)(const uint8_t *, size_t) = nullptr;
    void send(const uint8_t *d, size_t n) override { to(d, n); }
} s_air;
std::unique_ptr<HomeNode> s_node;
int64_t s_epoch = 0;
int64_t at(uint32_t ms) { return s_epoch + ms / 1000; }
}

void airhome::begin(int64_t epoch, void (*send)(const uint8_t *, size_t)) {
    s_epoch = epoch;
    s_air.to = send;
    s_node.reset(new HomeNode("sim"));
    s_node->begin(nullptr, nullptr, 0);
    s_node->connected(true);
}
void airhome::heard(const uint8_t *d, size_t n, uint32_t ms) {
    static const uint8_t master[6] = {0x34, 0x85, 0x18, 1, 2, 3};
    if (s_node) s_node->heard(master, d, (int)n, -84, ms, at(ms));
}
void airhome::step(uint32_t ms) {
    if (!s_node) return;
    OnAir where;
    where.joined = where.same = true;
    s_node->radio(where, ms);
    s_node->step(s_air, ms, at(ms));
    s_node->publish(s_told, false, ms, at(ms));
}
bool airhome::busy() { return s_node && s_node->busy(); }
std::vector<airhome::OneDrive> airhome::drives() {
    std::vector<OneDrive> v;
    const BookState &b = s_node->book.state();
    for (int i = 0; i < b.lastCount; i++) {
        const Drive &d = b.last[i];
        v.push_back({d.km, d.litres, d.engineMs / 60000.0, d.topKmh, d.started.at, d.ended.at, d.file});
    }
    return v;
}
bool airhome::allowed() { return s_node->fetch.allowed(); }
int airhome::values() { return (int)s_node->car.size(); }
std::string airhome::says() { char b[160]; s_node->drivesText(b, sizeof b); return b; }
size_t airhome::track() { return s_node->book.track().n; }
const std::map<std::string, std::string> &airhome::told() { return s_told.last; }
