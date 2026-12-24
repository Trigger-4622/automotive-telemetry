/**
 * @file main.cpp
 * @brief The Home Assistant node on its board: the radio, the home network,
 *        the broker, the flash and the time of day around HomeNode, which is
 *        all the rest (HomeNode.h). nodes/home-assistant/README.md.
 *
 * One radio, on one channel at a time. With the home network on the car's
 * channel both are there at once; otherwise the node listens on the car's and
 * goes onto the home network for some seconds at a time (RadioPlan.h).
 */
#include <Arduino.h>
#include <ESPmDNS.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_wifi.h>
#include <time.h>

#include <memory>

#include "EspNowFeed.h"
#include "HomeNode.h"
#include "NodePage.h"
#include "Store.h"

#ifndef NODE_VERSION
#define NODE_VERSION "1.0"
#endif

namespace {
constexpr uint8_t  CAR_CHANNEL = TELEMETRY_WIFI_CHANNEL;   ///< Until the car has been heard on another.
constexpr uint32_t JOIN_MS = 15000, SCAN_MS = 8000, HOP_MS = 450, SEARCH_EVERY_MS = 3600000;
constexpr uint32_t LISTEN_MS = 5000;     ///< To the car first, if it is there: something to tell on the first visit.
constexpr uint32_t PAGE_MS = 180000;     ///< On the home network this long after the start, whatever its channel: for the page.
constexpr uint32_t OWN_WIFI_MS = 600000; ///< The BOOT button held 3 s: the node's own Wi-Fi for so long.
constexpr const char *NAME = "car-home-node";   ///< On the home network: http://car-home-node.local
constexpr uint32_t ALL_AGAIN_MS = 86400000;     ///< Everything announced anew once a day: a broker can have lost it.
constexpr uint32_t PROVEN_MS = 60000;    ///< A new firmware has run this long: it stays.
constexpr int8_t   GOOD_ENOUGH = -78;    ///< An access point on the car's channel is taken before a louder one if it is this loud.
#if CONFIG_IDF_TARGET_ESP32C3
constexpr int BUTTON = 9;
#else
constexpr int BUTTON = 0;
#endif

HomeNode     s_node(NODE_VERSION);
WiFiClient   s_net;
PubSubClient s_mqtt(s_net);

enum class Home : uint8_t { Off, Scanning, Joining, On };
Home     s_home = Home::Off;
uint32_t s_homeMs = 0;                   ///< Since when.
uint8_t  s_bssid[6], s_apChannel = 0;    ///< The access point chosen, 0 = none yet.
uint8_t  s_channel = CAR_CHANNEL;        ///< The car's.
bool     s_ownWifi = false;
uint32_t s_ownWifiMs = 0;
/** A moment and whether there has been one: a clock of 0 is a time like any other. */
struct When {
    bool     set = false;
    uint32_t ms = 0;
    void now() { set = true; ms = millis(); }
    /** So long ago, or more. */
    bool past(uint32_t long_) const { return set && millis() - ms >= long_; }
};
When     s_restart;                      ///< Asked to start anew.
When     s_all;                          ///< The broker was last told everything.
uint32_t s_lastSearchMs = 0;

int64_t epoch() {
    const time_t t = time(nullptr);
    return t > 1700000000 ? (int64_t)t : 0;
}
bool sameChannel() { return s_apChannel == s_channel; }
/** Off the car's channel: what the car says now is not heard. */
bool away() { return s_home == Home::Scanning || (s_home != Home::Off && !sameChannel()); }

/* ── the radio ─────────────────────────────────────────────────────────────── */

struct ToMaster : AirClient::Radio {
    void send(const uint8_t *data, size_t n) override {
        uint8_t mac[6];
        if (s_node.master(mac)) EspNowFeed::send(mac, data, n);
    }
} s_radio;

void receive() {
    static EspNowFeed::Heard h;
    while (EspNowFeed::next(h)) {
        const bool car = s_node.heard(h.mac, h.data, h.len, h.rssi, h.atMs, epoch());
        if (car && !away()) s_node.book.channel(s_channel);
    }
}

void retune() { if (s_home == Home::Off && !s_ownWifi) EspNowFeed::retune(s_channel); }

/** Which channel the car is on: each for a moment, until it is heard. */
void search() {
    s_lastSearchMs = millis();
    const uint32_t before = s_node.car.frames();
    for (uint8_t i = 0; i < 13; i++) {
        const uint8_t ch = (uint8_t)((s_channel - 1 + i) % 13 + 1);        // the likeliest first
        EspNowFeed::retune(ch);
        for (const uint32_t t0 = millis(); millis() - t0 < HOP_MS; delay(5)) receive();
        if (s_node.car.frames() == before) continue;
        s_channel = ch;
        s_node.book.channel(ch);
        log_i("the car is heard on channel %u", ch);
        break;
    }
    retune();
}

/* ── the home network and the broker ───────────────────────────────────────── */

void leaveHome() {
    if (s_mqtt.connected()) s_mqtt.disconnect();
    WiFi.disconnect(false, true);
    if (s_home != Home::Off) s_node.plan.left(millis());
    s_home = Home::Off;
    retune();
}

void beginJoin() {
    s_homeMs = millis();
    if (s_apChannel) {                                      // the one of last time
        WiFi.begin(s_node.cfg.wifi, s_node.cfg.wifiPass, s_apChannel, s_bssid);
        s_home = Home::Joining;
    } else {
        WiFi.scanNetworks(true);
        s_home = Home::Scanning;
    }
}

/** Among the home network's access points: one on the car's channel if it will do, else the loudest. */
bool choose() {
    int best = -1;
    bool bestSame = false;
    const int n = WiFi.scanComplete();
    for (int i = 0; i < n; i++) {
        if (WiFi.SSID(i) != s_node.cfg.wifi) continue;
        const bool same = WiFi.channel(i) == s_channel && WiFi.RSSI(i) >= GOOD_ENOUGH;
        if (best < 0 || (same && !bestSame) || (same == bestSame && WiFi.RSSI(i) > WiFi.RSSI(best))) { best = i; bestSame = same; }
    }
    if (best >= 0) {
        memcpy(s_bssid, WiFi.BSSID(best), 6);
        s_apChannel = (uint8_t)WiFi.channel(best);
    }
    WiFi.scanDelete();
    return best >= 0;
}

void onCommand(char *topic, uint8_t *data, unsigned int n) {
    char text[32];
    n = n < sizeof text - 1 ? n : sizeof text - 1;
    memcpy(text, data, n);
    text[n] = '\0';
    if (!strcmp(topic, "homeassistant/status")) {           // Home Assistant has started: it wants all of it
        if (!strcmp(text, "online")) s_node.connected(true);
        return;
    }
    if (s_node.command(topic, text, millis()) == OWN_DO_RESTART) s_restart.now();
}

bool toBroker() {
    const Settings &c = s_node.cfg;
    char will[80], topic[64], id[40];
    linkText(false, false, false, will, sizeof will);
    snprintf(topic, sizeof topic, "cartelem/%s/link", c.node);
    snprintf(id, sizeof id, "cartelem-%s-%06x", c.node, (unsigned)(ESP.getEfuseMac() >> 24));
    s_mqtt.setServer(c.broker, c.port);
    // A session of its own: what Home Assistant asks for between two visits waits at the broker.
    const bool ok = s_mqtt.connect(id, c.user[0] ? c.user : nullptr, c.user[0] ? c.pass : nullptr, topic, 0, true, will, false);
    log_i("broker %s:%u: %s (%d)", c.broker, c.port, ok ? "connected" : "no", s_mqtt.state());
    if (!ok) return false;
    snprintf(topic, sizeof topic, "cartelem/%s/set/#", c.node);
    s_mqtt.subscribe(topic, 1);
    s_mqtt.subscribe("homeassistant/status");
    const bool all = !s_all.set || s_all.past(ALL_AGAIN_MS);
    if (all) s_all.now();
    s_node.connected(all);
    return true;
}

void homeIsOn() {
    s_home = Home::On;
    s_homeMs = millis();
    WiFi.setSleep(false);                                   // asleep between beacons it would miss the car
    snprintf(s_node.figures.ip, sizeof s_node.figures.ip, "%s", WiFi.localIP().toString().c_str());
    static bool clock = false;
    if (!clock) configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
    clock = true;
    if (MDNS.begin(NAME)) MDNS.addService("http", "tcp", 80);
    log_i("on %s, channel %u%s, http://%s", s_node.cfg.wifi, s_apChannel, sameChannel() ? " - the car's too" : "", s_node.figures.ip);
}

void network(uint32_t now) {
    s_node.book.deaf(away());                               // looking for the network and joining it, too
    if (s_ownWifi || !s_node.cfg.ready()) return;
    if (now < LISTEN_MS && s_node.car.heard()) return;
    switch (s_home) {
        case Home::Scanning:
            if (WiFi.scanComplete() == WIFI_SCAN_RUNNING && now - s_homeMs < SCAN_MS) return;
            if (!choose()) {
                log_w("%s is not in the air here", s_node.cfg.wifi);
                s_node.plan.joined(false, now);
                leaveHome();
                return;
            }
            beginJoin();
            return;
        case Home::Joining:
            if (WiFi.status() == WL_CONNECTED) {
                homeIsOn();
                s_node.plan.joined(toBroker(), millis());
            } else if (now - s_homeMs >= JOIN_MS) {
                log_w("%s would not have us (%d)", s_node.cfg.wifi, (int)WiFi.status());
                s_apChannel = 0;                            // look around the next time
                s_node.plan.joined(false, now);
                leaveHome();
            }
            return;
        case Home::On:
            if (WiFi.status() != WL_CONNECTED) { log_w("home network lost"); leaveHome(); return; }
            s_node.figures.wifi = WiFi.RSSI();
            break;
        default:
            break;
    }
    static bool was = false;
    const bool broker = s_home == Home::On && s_mqtt.connected();
    if (was && !broker && s_home == Home::On) s_node.plan.left(now);
    was = broker;
    OnAir at;
    at.joined = broker;
    at.same = s_apChannel && sameChannel();
    at.away = away();
    at.stay = now < PAGE_MS || NodePage::usedWithin(60000);
    const RadioDo what = s_node.radio(at, now);
    if (what == RadioDo::Leave) leaveHome();
    else if (what == RadioDo::Join && s_home == Home::Off) beginJoin();
    else if (what == RadioDo::Join) s_node.plan.joined(toBroker(), millis());
    else if (s_home == Home::On && !broker && !at.same && !at.stay) leaveHome();   // the broker away: back to the car
}

/* ── its own Wi-Fi, for its page ───────────────────────────────────────────── */

void ownWifi(bool on) {
    if (on == s_ownWifi) return;
    s_ownWifi = on;
    s_ownWifiMs = millis();
    if (on) {
        leaveHome();
        WiFi.mode(WIFI_AP_STA);
        WiFi.softAP(NodePage::WIFI_NAME, nullptr, s_channel);
        log_i("own Wi-Fi \"%s\" on channel %u: http://192.168.4.1", NodePage::WIFI_NAME, s_channel);
    } else {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        retune();
    }
    NodePage::ownWifi(on);
}

void button() {
    static When down;
    if (digitalRead(BUTTON)) { down.set = false; return; }
    if (!down.set) down.now();
    if (down.past(3000) && !s_ownWifi) ownWifi(true);
}

struct Sink : MqttSink {
    uint8_t held[512];                                      // a picture comes in some hundred crumbs
    size_t n = 0;
    void flush() { if (n) s_mqtt.write(held, n); n = 0; }
    bool publish(const char *topic, const char *text, bool retain) override { return s_mqtt.publish(topic, text, retain); }
    bool begin(const char *topic, size_t len, bool retain) override { n = 0; return s_mqtt.beginPublish(topic, len, retain); }
    void write(const char *data, size_t len) override {
        while (len) {
            const size_t k = len < sizeof held - n ? len : sizeof held - n;
            memcpy(held + n, data, k);
            n += k;
            data += k;
            len -= k;
            if (n == sizeof held) flush();
        }
    }
    bool end() override { flush(); return s_mqtt.endPublish(); }
} s_sink;

/* ── what the page shows and does ──────────────────────────────────────────── */

void pageState(NodePage::State &s) {
    s.version = NODE_VERSION;
    s.setUp = s_node.cfg.ready();
    s.ownWifi = s_ownWifi;
    s.carChannel = s_channel;
    s.home = s_home == Home::On ? 2 : s_home == Home::Off ? 0 : 1;
    s.homeChannel = s_apChannel;
    s.same = s_apChannel && sameChannel();
    s.broker = s_mqtt.connected();
    s.brokerState = s_mqtt.state();
    s.now = epoch();
    s.sent = s_node.out.sent();
    s.dropped = EspNowFeed::dropped();
}
void pageDo(NodePage::Do what) {
    switch (what) {
        case NodePage::Do::Settings:                        // the network ones only take a fresh start
            Store::save(s_node.cfg);
            s_node.fetch.again();
            break;
        case NodePage::Do::Restart: s_restart.now(); break;
        case NodePage::Do::Fetch:   s_node.plan.fetchAgain(); break;
        case NodePage::Do::Trip:    s_node.book.resetTrip(millis()); s_node.fetch.again(); break;
    }
}
}  // namespace

/** Arduino's core: a new firmware is not taken as good at once, but when it has run a while (loop()). */
extern "C" bool verifyRollbackLater() { return true; }

void setup() {
    Serial.begin(115200);
    pinMode(BUTTON, INPUT_PULLUP);
    if (!Store::begin()) log_e("the flash cannot be read: nothing will be kept");
    Store::load(s_node.cfg);
    {
        std::unique_ptr<BookState> book(new (std::nothrow) BookState);
        std::unique_ptr<Track> track(new (std::nothrow) Track);
        const bool have = book && track && Store::load(*book, *track);
        s_node.begin(have ? book.get() : nullptr, have ? track.get() : nullptr, millis());
    }
    s_channel = s_node.cfg.channel ? s_node.cfg.channel : s_node.book.state().channel ? s_node.book.state().channel : CAR_CHANNEL;
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setHostname(NAME);
    WiFi.mode(WIFI_STA);
    // Enough for a burst of the car's answer (AIR_BURST) and what it says to the displays meanwhile.
    EspNowFeed::start("", 48);
    retune();
    log_i("Home Assistant node %s, address %s", NODE_VERSION, WiFi.macAddress().c_str());
    s_mqtt.setCallback(onCommand);
    s_mqtt.setBufferSize(1400);
    s_mqtt.setKeepAlive(30);
    s_mqtt.setSocketTimeout(5);
    NodePage::begin(s_node, pageState, pageDo);
    if (!s_node.cfg.channel) search();
    if (!s_node.cfg.ready()) ownWifi(true);
}

void loop() {
    receive();
    const uint32_t now = millis();                          // after them: no message is younger than now
    s_node.step(s_radio, now, epoch());
    s_node.figures.heapKb = (int)(ESP.getFreeHeap() / 1024);
    button();
    network(now);
    if (s_mqtt.connected()) {
        s_mqtt.loop();
        s_node.publish(s_sink, !sameChannel(), now, epoch());
    }
    NodePage::loop();

    if (s_node.takeSettings()) Store::save(s_node.cfg);
    if (s_node.takeSave(now)) Store::save(s_node.book.state(), s_node.book.track());

    // Its own Wi-Fi goes off again by itself, unless somebody is on it or there is no other yet.
    if (s_ownWifi && s_node.cfg.ready() && now - s_ownWifiMs >= OWN_WIFI_MS && !WiFi.softAPgetStationNum()) ownWifi(false);
    // Never heard, or not for a day: perhaps the car's channel is another one now.
    const bool quiet = !s_node.car.heard() || now - s_node.car.lastFrameMs() > 86400000;
    if (quiet && !s_node.cfg.channel && s_home == Home::Off && !s_ownWifi && now - s_lastSearchMs >= SEARCH_EVERY_MS) search();

    static bool proven = false;
    if (!proven && now >= PROVEN_MS) { proven = true; esp_ota_mark_app_valid_cancel_rollback(); }
    if (s_restart.past(800)) {                              // the page has its answer by now
        Store::save(s_node.book.state(), s_node.book.track());
        leaveHome();
        ESP.restart();
    }
    delay(s_node.busy() ? 1 : 5);
}
