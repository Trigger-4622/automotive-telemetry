/** @file board.cpp  The stand-in board's insides (Arduino.h beside it). */
#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

#include <algorithm>
#include <ctime>
#include <deque>

#include "EspNowFeed.h"
#include "world.h"

namespace board {
uint32_t ms = 0;
int64_t  epochAt0 = 1798113600;             // 2026-12-24 12:00 UTC
bool     button = false, restarted = false, proven = false;
std::vector<std::string> log;
std::function<void()> tick;
std::vector<Ap> aps;
int  channel = 0, joins = 0, scans = 0, ownApChannel = 0, onOwnAp = 0;
bool ownAp = false;
bool brokerUp = true, cleanSession = true;
std::vector<Told> told;
std::map<std::string, std::string> kept;
std::string user, pass, will, clientId;
int  connects = 0;
std::vector<std::pair<std::string, std::string>> forNode;
std::map<std::string, std::string> files;
int  writes = 0;
long flashRoom = -1;

std::function<void(const uint8_t *, const uint8_t *, size_t)> toMaster;
size_t depth = 0, dropped = 0;
std::deque<EspNowFeed::Heard> queue;

void line(char level, const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    char t[300];
    std::snprintf(t, sizeof t, "%8.2f %c %s", ms / 1000.0, level, b);
    log.push_back(t);
}
void toNode(const uint8_t mac[6], const uint8_t *data, size_t n, int onChannel, int rssi) {
    if (channel != onChannel) return;       // the radio is elsewhere
    if (queue.size() >= depth) { dropped++; return; }
    EspNowFeed::Heard h;
    h.atMs = ms;
    std::memcpy(h.mac, mac, 6);
    h.rssi = (int8_t)rssi;
    h.len = (uint8_t)n;
    std::memcpy(h.data, data, n);
    queue.push_back(h);
}
}  // namespace board

SerialMock Serial;
EspMock ESP;
WiFiMock WiFi;
LittleFSMock LittleFS;
MDNSMock MDNS;
UpdateMock Update;
WebServer *WebServer::self = nullptr;

uint32_t millis() { return board::ms; }
void delay(uint32_t n) {
    for (; n; n--) { board::ms++; if (board::tick) board::tick(); }
}
static bool s_clock = false;
static uint32_t s_clockMs = 0;
void configTime(long, int, const char *, const char *, const char *) { s_clock = true; s_clockMs = board::ms; }
extern "C" time_t __wrap_time(time_t *t) {
    const bool known = s_clock && board::ms - s_clockMs > 700;           // the answer takes a moment
    const time_t now = known ? (time_t)(board::epochAt0 + board::ms / 1000) : (time_t)(board::ms / 1000);
    if (t) *t = now;
    return now;
}

/* ── Wi-Fi ── */
void WiFiMock::begin(const char *ssid, const char *pass, int32_t channel, const uint8_t *bssid) {
    board::joins++;
    _on = _want = -1;
    for (size_t i = 0; i < board::aps.size(); i++) {
        const board::Ap &a = board::aps[i];
        if (a.name == ssid && a.pass == pass && (!bssid || a.mac == bssid[5]) && (!channel || a.channel == channel)) _want = (int)i;
    }
    _doneMs = board::ms + 1800;
    board::channel = channel;                                            // on the way there
}
void WiFiMock::disconnect(bool, bool) { _on = _want = -1; }
wl_status_t WiFiMock::status() {
    if (_want >= 0 && (int32_t)(board::ms - _doneMs) >= 0) { _on = _want; _want = -1; board::channel = board::aps[_on].channel; }
    if (_on >= 0 && (size_t)_on >= board::aps.size()) _on = -1;
    return _on >= 0 ? WL_CONNECTED : WL_DISCONNECTED;
}
int16_t WiFiMock::scanNetworks(bool) {
    board::scans++;
    _scan = WIFI_SCAN_RUNNING;
    _scanMs = board::ms;
    if (!board::ownAp && _on < 0) board::channel = 0;
    return _scan;
}
int16_t WiFiMock::scanComplete() {
    if (_scan == WIFI_SCAN_RUNNING && board::ms - _scanMs >= 2200) _scan = (int)board::aps.size();
    return (int16_t)_scan;
}
void WiFiMock::scanDelete() { _scan = WIFI_SCAN_FAILED; }
bool WiFiMock::softAP(const char *, const char *, int channel) { board::ownAp = true; board::ownApChannel = board::channel = channel; return true; }
bool WiFiMock::softAPdisconnect(bool) { board::ownAp = false; return true; }

/* ── the broker ── */
static WiFiMock &wifi() { return WiFi; }
bool PubSubClient::connected() { return _on && board::brokerUp && wifi().status() == WL_CONNECTED; }
bool PubSubClient::connect(const char *id, const char *user, const char *pass, const char *willTopic, uint8_t, bool, const char *will, bool clean) {
    board::connects++;
    if (wifi().status() != WL_CONNECTED || !board::brokerUp) { delay(3000); _on = false; _state = -2; return false; }
    delay(40);
    board::clientId = id;
    if ((user ? user : "") != board::user || (pass ? pass : "") != board::pass) { _on = false; _state = 4; return false; }
    board::will = std::string(willTopic) + " " + will;
    board::cleanSession = clean;
    subscribed.clear();
    _on = true;
    return true;
}
bool PubSubClient::loop() {
    if (!connected()) return false;
    std::vector<std::pair<std::string, std::string>> in;
    in.swap(board::forNode);
    for (auto &m : in) _heard(&m.first[0], (uint8_t *)&m.second[0], (unsigned)m.second.size());
    return true;
}
static void take(const std::string &topic, const std::string &text, bool retained) {
    board::told.push_back({topic, text, retained});
    if (retained) board::kept[topic] = text;
}
bool PubSubClient::publish(const char *topic, const char *text, bool retained) {
    if (!connected() || std::strlen(topic) + std::strlen(text) + 7 > _buffer) return false;     // as the real one
    take(topic, text, retained);
    return true;
}
int PubSubClient::endPublish() {
    if (_text.size() != _len) { std::printf("  FAIL a message of %zu bytes was announced as %zu\n", _text.size(), _len); std::exit(1); }
    take(_topic, _text, _retained);
    return 1;
}

/* ── the radio ── */
namespace EspNowFeed {
bool start(const char *, size_t depth) { board::depth = depth; return true; }
bool next(Heard &h) {
    if (board::queue.empty()) return false;
    h = board::queue.front();
    board::queue.pop_front();
    return true;
}
bool send(const uint8_t mac[6], const uint8_t *data, size_t n) { if (board::toMaster) board::toMaster(mac, data, n); return true; }
uint32_t dropped() { return (uint32_t)board::dropped; }
void retune(uint8_t channel) {
    if (WiFi.status() == WL_CONNECTED) { std::printf("  FAIL the channel changed under a joined network\n"); std::exit(1); }
    board::channel = channel;
}
}  // namespace EspNowFeed

/* ── the page ── */
int WebServer::ask(HTTPMethod m, const std::string &path, std::vector<std::pair<std::string, std::string>> args, const std::string *file) {
    code = 0;
    type.clear();
    body.clear();
    head.clear();
    _args = std::move(args);
    const auto it = _r.find({path, m});
    if (it == _r.end()) { if (_none) _none(); return code; }
    if (file && it->second.up) {
        _up.status = UPLOAD_FILE_START;
        _up.currentSize = 0;
        it->second.up();
        for (size_t at = 0; at < file->size(); at += _up.currentSize) {
            _up.status = UPLOAD_FILE_WRITE;
            _up.currentSize = std::min(sizeof _up.buf, file->size() - at);
            std::memcpy(_up.buf, file->data() + at, _up.currentSize);
            it->second.up();
        }
        _up.status = UPLOAD_FILE_END;
        it->second.up();
    }
    it->second.f();
    return code;
}
