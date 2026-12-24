/**
 * @file board_tests.cpp
 * @brief The Home Assistant node's firmware - main.cpp, NodePage.cpp,
 *        Store.cpp and all under them - on a stand-in board (board/): a car
 *        with its master on a radio channel, a home network on the same or
 *        another, a broker, a flash, a phone at the page. Each test is one
 *        boot, in a process of its own (run.py).
 */
#include <Arduino.h>
#include <LittleFS.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

#include <cmath>

#include "Own.h"
#include "TelemetryListener.h"
#include "air_master.h"
#include "board/world.h"

void setup();
void loop();

namespace {
int s_checks = 0, s_fails = 0;
void check(bool ok, const char *what, const std::string &detail = "") {
    s_checks++;
    s_fails += !ok;
    std::printf("  %s %s   %s\n", ok ? "ok  " : "FAIL", what, detail.c_str());
}
std::string num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.1f", v); return b; }
double now() { return board::ms / 1000.0; }

/** The car, with its master's messages and recordings. */
struct Car {
    AirMaster master;
    std::map<uint16_t, float> values;
    bool here = true;
    int  channel = 1, rssi = -78;
    uint32_t seq = 0;
    size_t said = 0, heard = 0;             ///< Times it spoke; ...while the node's radio was with it.
    void begin() {
        off();
        board::toMaster = [this](const uint8_t *, const uint8_t *d, size_t n) { if (here && board::channel == channel) master.send(d, n); };
        board::tick = [this] { step(); };
    }
    void off() { values = {{METRIC_ID_MASTER_CAN_RX, 0}, {METRIC_ID_MASTER_UPTIME, 1}}; }
    void engine() { values = {{METRIC_ID_MASTER_CAN_RX, 1200}, {METRIC_ID_RPM, 800}, {METRIC_ID_SPEED, 0}, {METRIC_ID_COOLANT_TEMP, 85}, {METRIC_ID_GEAR_LEVER, 'P'}, {METRIC_ID_FUEL_LEVEL, 50}}; }
    void step() {
        static const uint8_t MAC[6] = {0x34, 0x85, 0x18, 1, 2, 3};
        for (auto &m : master.toNode) board::toNode(MAC, m.data(), m.size(), channel, rssi);
        master.toNode.clear();
        master.there = here;
        if (board::ms % 100 || !here) return;
        said++;
        heard += board::channel == channel;
        MasterTelemetryPacket p;
        std::memset(&p, 0, sizeof p);
        p.sequence_id = ++seq;
        p.timestamp_ms = 50000000 + board::ms;
        for (auto &v : values) {
            p.metrics[p.metric_count].metric_id = v.first;
            p.metrics[p.metric_count].value = v.second + (v.first == METRIC_ID_RPM ? (float)(seq % 30) : 0);
            p.metrics[p.metric_count++].flags = METRIC_FLAG_VALID;
        }
        board::toNode(MAC, (const uint8_t *)&p, (size_t)TELEMETRY_PACKET_SIZE(p.metric_count), channel, rssi);
    }
};
Car s_car;

void run(double seconds) {
    const uint32_t end = board::ms + (uint32_t)(seconds * 1000);
    while ((int32_t)(end - board::ms) > 0 && !board::restarted) loop();
}
std::string kept(const char *object) {
    const auto it = board::kept.find(std::string("cartelem/car/") + object);
    return it == board::kept.end() ? "-" : it->second;
}
int ask(HTTPMethod m, const char *path, std::vector<std::pair<std::string, std::string>> a = {}) { return WebServer::self->ask(m, path, std::move(a)); }
std::string answer() { return WebServer::self->body; }
bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }
void home(int channel, int dbm = -58) { board::aps.push_back({"Home", "secret", channel, dbm, (uint8_t)(board::aps.size() + 1)}); }
void setUp(const char *more = "") {
    board::files["/settings.txt"] = std::string("wifi=Home\nwifi_pass=secret\nbroker=192.168.1.5\nport=1883\nuser=car\npass=mqtt\n") + more;
    board::user = "car";
    board::pass = "mqtt";
}
/** Two drives the master has recorded. */
void drives() {
    static std::vector<Tape> tapes;
    tapes.reserve(8);
    for (int k = 0; k < 2; k++) {
        Tape t({METRIC_ID_RPM, METRIC_ID_SPEED, METRIC_ID_FUEL_RATE, METRIC_ID_YAW_RATE, METRIC_ID_FUEL_LEVEL}, 1, 40000000 + k * 3000000);
        for (int i = 0; i < 6000; i++)
            t.row(i * 100, {{METRIC_ID_RPM, 1500 + (float)(i * 7 % 50)}, {METRIC_ID_SPEED, i > 50 && i < 5900 ? 60 : 0}, {METRIC_ID_FUEL_RATE, 5}, {METRIC_ID_YAW_RATE, (float)(i % 3)}, {METRIC_ID_FUEL_LEVEL, 50}});
        tapes.push_back(t);
    }
    s_car.master.list({{7, &tapes[0]}, {8, &tapes[1]}});
}

/* ── the tests ── */

void firstStart() {
    s_car.channel = 6;
    board::aps = {{"Home", "secret", 6, -58, 1}, {"Neighbour", "x", 11, -80, 2}};
    setup();
    check(board::ownAp && board::ownApChannel == 6 && now() < 8, "new: its own Wi-Fi, on the channel the car was found on", num(now()) + " s");
    run(3);
    check(ask(HTTP_GET, "/") == 200 && answer().compare(0, 2, "\x1f\x8b") == 0 && WebServer::self->head["Content-Encoding"] == "gzip", "the page", num((double)answer().size()) + " bytes");
    check(ask(HTTP_GET, "/generate_204") == 302 && WebServer::self->head["Location"] == "http://192.168.4.1/", "a phone looking for the internet lands on it");
    ask(HTTP_GET, "/api/state");
    check(has(answer(), "\"set_up\":false") && has(answer(), "\"address\":\"24:6F:28:0A:1B:2C\"") && has(answer(), "\"channel\":6") && has(answer(), "\"allowed\":false"),
          "it says how it stands", answer().substr(0, 120));
    ask(HTTP_GET, "/api/wifi");
    run(3);
    check(ask(HTTP_GET, "/api/wifi") == 200 && has(answer(), "\"name\":\"Home\"") && has(answer(), "Neighbour"), "the networks in the air", answer());
    check(ask(HTTP_POST, "/api/settings", {{"wifi", "Home"}, {"port", "99999"}}) == 400 && has(answer(), "port"), "what cannot be is refused, and says what", answer());
    check(!board::files.count("/settings.txt") && !board::restarted, "...and nothing of it is taken");
    check(ask(HTTP_POST, "/api/settings", {{"wifi", "Home"}, {"wifi_pass", "secret"}, {"broker", "192.168.1.5"}, {"user", "car"}, {"pass", "mqtt"}, {"price", "7.35"}, {"plain", "x"}}) == 200 &&
              has(answer(), "\"restart\":true"), "set up on the page", answer());
    const std::string f = board::files["/settings.txt"];
    check(has(f, "wifi_pass=secret\n") && has(f, "price=7.350\n") && has(f, "broker=192.168.1.5\n"), "...kept");
    run(3);
    check(board::restarted, "...and it starts anew");
}

void live() {
    home(1);
    setUp("price=1.8\ncurrency=EUR\n");
    drives();
    setup();
    check(!board::ownAp, "set up: no Wi-Fi of its own");
    run(20);
    check(kept("link") == "{\"node\":\"online\",\"live\":\"offline\",\"car\":\"home\"}" && !WiFi.sleeps && !board::cleanSession, "on the home network, told Home Assistant, its radio awake", kept("link"));
    check(has(board::will, "cartelem/car/link {\"node\":\"offline\""), "...with a last will", board::will);
    int configs = 0;
    for (auto &k : board::kept) configs += k.first.compare(0, 14, "homeassistant/") == 0;
    check(configs > 80, "...every value announced", num(configs));
    run(40);
    check(kept("drives") == "2" && kept("drive_distance") == "9.7" && has(kept("drive_picture"), "<svg"), "the car parked: its two drives are in", kept("drives") + ", " + kept("drive_distance") + " km");
    check(has(kept("drives/attributes"), "2026-12-24T"), "...with their times", kept("drives/attributes").substr(0, 100));
    check(board::files.count("/book.bin") && board::connects == 1 && board::dropped == 0, "...kept in the flash, on one connection, no message dropped", num((double)board::files["/book.bin"].size()) + " bytes");
    s_car.engine();
    run(20);
    check(kept("status") == "Engine on" && kept("rpm") != "-" && has(kept("link"), "\"live\":\"online\"") && kept("lever") == "P", "the engine on: live", kept("rpm") + " rpm");
    const size_t before = board::told.size();
    board::forNode = {{"cartelem/car/set/fuel_price", "1.95"}, {"homeassistant/status", "online"}};
    run(8);
    check(kept("fuel_price") == "1.950" && has(board::files["/settings.txt"], "price=1.950\n"), "a price set in Home Assistant is kept");
    check(board::told.size() - before > 140, "Home Assistant started: everything again", num((double)(board::told.size() - before)));
    const int writes = board::writes;
    run(1200);
    check(board::connects == 1 && board::joins == 1 && board::writes - writes <= 4, "twenty minutes of engine: one connection, and little written to the flash", num(board::writes - writes) + " writes");
    check(board::proven, "a new firmware that has run a minute stays");
    ask(HTTP_GET, "/api/state");
    check(has(answer(), "\"same\":true") && has(answer(), "\"ip\":\"192.168.1.20\"") && has(answer(), "All fetched"), "the page on the home network", answer().substr(200, 200));
    board::forNode = {{"cartelem/car/set/restart", "PRESS"}};
    run(5);
    check(board::restarted, "its restart button in Home Assistant");
}

void visits() {
    home(11);
    setUp();
    drives();
    s_car.engine();
    setup();
    run(170);
    check(kept("status") == "Engine on" && WiFi.status() == WL_CONNECTED && board::connects == 1, "another channel: on the home network for its first three minutes, for the page", kept("status"));
    check(kept("live") == "OFF", "...and says that it is no live link");
    run(60);
    s_car.said = s_car.heard = 0;
    const int before = board::connects;
    board::forNode = {{"cartelem/car/set/tank_size", "60"}};
    run(600);
    const double share = 100.0 * s_car.heard / s_car.said;
    check(board::connects - before >= 14 && board::connects - before <= 21, "then a visit every half a minute", num(board::connects - before) + " in ten minutes");
    check(share > 75, "...and the rest of the time with the car", num(share) + " %");
    check(board::scans <= 2, "...without looking for the network each time", num(board::scans));
    check(kept("status") == "Engine on" && has(kept("link"), "\"live\":\"online\"") && has(kept("link"), "home\""), "...the car is not taken for gone or off meanwhile", kept("link"));
    check(kept("rpm") != "-" && kept("rpm") != "None" && kept("lever") == "P", "...its values brought along", kept("rpm"));
    check(kept("tank_size") == "60" && has(board::files["/settings.txt"], "tank=60\n"), "what was set in between waited at the broker");
    s_car.off();
    run(90);
    check(kept("status") == "Parked" && kept("drives") == "2", "switched off: told at once, and the drives fetched on the car's channel", kept("status") + ", " + kept("drives"));
    const int c = board::connects;
    run(3600);
    check(board::connects - c >= 10 && board::connects - c <= 14, "parked: every five minutes", num(board::connects - c) + " in an hour");
    for (int i = 0; i < 40000 && WiFi.status() != WL_CONNECTED; i++) run(0.01);
    const double t0 = now();
    while (WiFi.status() == WL_CONNECTED && now() - t0 < 120) { ask(HTTP_GET, "/api/state"); run(5); }
    check(now() - t0 >= 120, "somebody at its page: it stays for them");
    run(75);
    check(WiFi.status() != WL_CONNECTED, "...and goes back when they are gone");
}

void twoAccessPoints() {
    home(6, -48);
    home(1, -72);
    setUp();
    setup();
    run(15);
    check(board::channel == 1 && WiFi.status() == WL_CONNECTED, "two access points at home: the one on the car's channel, though the other is louder", num(board::channel));
}

void weakAccessPoint() {
    home(6, -48);
    home(1, -86);
    setUp();
    setup();
    run(15);
    check(board::channel == 6 && WiFi.status() == WL_CONNECTED, "...but not when it hardly gets through", num(board::channel));
}

void brokerDown() {
    home(1);
    setUp();
    board::brokerUp = false;
    s_car.engine();
    setup();
    run(600);
    check(WiFi.status() == WL_CONNECTED && board::joins == 1 && board::connects >= 4 && board::connects <= 9, "the broker away: on the home network all the same, asking less and less often",
          num(board::connects) + " tries in ten minutes");
    ask(HTTP_GET, "/api/state");
    check(has(answer(), "nothing answers at that address"), "...and the page says why", answer().substr(answer().find("\"broker\""), 90));
    board::brokerUp = true;
    run(310);
    check(kept("status") == "Engine on", "back: told");
    board::pass = "changed";
    board::brokerUp = false;
    run(2);
    board::brokerUp = true;
    run(40);
    ask(HTTP_GET, "/api/state");
    check(has(answer(), "wrong user name or password"), "another password there: said so");
}

void brokerDownElsewhere() {
    home(11);
    setUp();
    board::brokerUp = false;
    s_car.engine();
    setup();
    run(200);
    s_car.said = s_car.heard = 0;
    run(600);
    check(100.0 * s_car.heard / s_car.said > 85, "the broker away, another channel: with the car nearly all the time", num(100.0 * s_car.heard / s_car.said) + " %");
}

void wrongPassword() {
    home(1);
    setUp("wifi_pass=wrong\n");
    s_car.engine();
    setup();
    run(120);
    s_car.said = s_car.heard = 0;
    const int before = board::joins;
    run(3600);
    check(board::joins - before >= 6 && board::joins - before <= 26, "a password that is not right: tried ever less often", num(board::joins - before) + " times in an hour");
    check(100.0 * s_car.heard / s_car.said > 90, "...the car heard meanwhile", num(100.0 * s_car.heard / s_car.said) + " %");
    board::button = true;
    run(2);
    check(!board::ownAp, "BOOT held for two seconds: nothing yet");
    run(2);
    board::button = false;
    check(board::ownAp && board::ownApChannel == 1, "three: its own Wi-Fi, to put it right");
    board::onOwnAp = 1;
    run(900);
    check(board::ownAp, "a phone on it: it stays up");
    ask(HTTP_POST, "/api/settings", {{"wifi_pass", "secret"}});
    run(3);
    check(board::restarted && has(board::files["/settings.txt"], "wifi_pass=secret\n"), "...and the password put right starts it anew");
}

void ownWifiAgain() {
    home(1);
    setUp();
    setup();
    run(200);
    board::button = true;
    run(4);
    board::button = false;
    check(board::ownAp && WiFi.status() != WL_CONNECTED, "BOOT on a node that works: its own Wi-Fi");
    run(610);
    check(!board::ownAp && WiFi.status() == WL_CONNECTED && has(kept("link"), "online"), "nobody on it for ten minutes: home again", num(now()));
}

void wifiLost() {
    home(1);
    setUp();
    s_car.engine();
    setup();
    run(30);
    const std::vector<board::Ap> was = board::aps;
    board::aps.clear();
    WiFi.lose();
    run(300);
    s_car.said = s_car.heard = 0;
    run(300);
    check(100.0 * s_car.heard / s_car.said > 80, "the home network gone: the car heard meanwhile", num(100.0 * s_car.heard / s_car.said) + " %");
    board::aps = {{"Home", "secret", 11, -60, 9}};
    run(400);
    check(WiFi.status() == WL_CONNECTED || board::connects > 1, "back on another channel (a router that chooses its own): found", num(board::connects));
    ask(HTTP_GET, "/api/state");
    check(has(answer(), "\"channel\":11"), "...and known", answer().substr(answer().find("\"wifi\""), 80));
}

void flash() {
    home(1);
    setUp();
    drives();
    setup();
    run(60);
    const std::string book = board::files["/book.bin"];
    check(book.size() > 4000, "the log book in the flash", num((double)book.size()));
    board::flashRoom = 1000;
    s_car.engine();
    run(30);
    s_car.off();
    run(30);
    check(board::files["/book.bin"] == book && !board::files.count("/new"), "the flash full: the old one stays whole");
    board::flashRoom = -1;
    s_car.engine();
    run(30);
    s_car.off();
    run(30);
    check(board::files["/book.bin"] != book && board::files["/book.bin"].size() == book.size(), "room again: the new one");
}

void restarted() {
    home(1);
    setUp();
    drives();
    setup();
    run(100);
    check(kept("drives") == "2" && kept("total_distance") == "19.5", "two drives in the book", kept("total_distance"));
    std::printf("  files:\n");                       // for the next boot (run.py hands them on)
    FILE *f = std::fopen(std::getenv("BOARD_FILES"), "wb");
    const std::string &b = board::files["/book.bin"];
    std::fwrite(b.data(), 1, b.size(), f);
    std::fclose(f);
}
void restartedAgain() {
    home(1);
    setUp();
    drives();
    FILE *f = std::fopen(std::getenv("BOARD_FILES"), "rb");
    char b[1024];
    std::string all;
    for (size_t n; f && (n = std::fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
    if (f) std::fclose(f);
    board::files["/book.bin"] = all;
    setup();
    run(60);
    check(kept("drives") == "2" && kept("drive_distance") == "9.7" && has(kept("drive_picture"), "<path"), "the next boot: the same book, the picture with it", kept("drives"));
    check(s_car.master.asked.size() == 2, "...and no drive fetched twice", num((double)s_car.master.asked.size()));
}
void damaged() {
    home(1);
    setUp();
    drives();
    FILE *f = std::fopen(std::getenv("BOARD_FILES"), "rb");
    char b[1024];
    std::string all;
    for (size_t n; f && (n = std::fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
    if (f) std::fclose(f);
    all[all.size() / 2] ^= 0x10;
    board::files["/book.bin"] = all;
    setup();
    run(60);
    check(kept("drives") == "2", "a damaged book is not believed: a new one, and the drives fetched again", kept("drives"));
}

void update() {
    home(1);
    setUp("page_pass=mine\n");
    setup();
    run(20);
    check(ask(HTTP_GET, "/") == 401 && ask(HTTP_POST, "/api/do", {{"what", "restart"}}) == 401 && !board::restarted, "a password on the page: asked for");
    std::string image(300000, '\xE9');
    WebServer &w = *WebServer::self;
    w.ask(HTTP_POST, "/api/update", {}, &image);
    check(!Update.taken && !board::restarted, "...for an update too");
    w.user = "car";
    w.pass = "mine";
    check(ask(HTTP_GET, "/") == 200, "given: the page");
    check(w.ask(HTTP_POST, "/api/update", {}, &image) == 400 && !Update.taken && has(answer(), "no firmware of this node"), "a file that is another firmware is refused", answer());
    const std::string mark = "cartelem/home-node/firmware";
    image.replace(1430, mark.size(), mark);                      // across two pieces
    check(w.ask(HTTP_POST, "/api/update", {}, &image) == 200 && Update.taken && Update.image == image, "its own is taken");
    run(3);
    check(board::restarted, "...and started");
}

void clockWrap() {
    home(11);
    setUp();
    board::ms = 0xFFFFFFFFu - 400000;
    board::epochAt0 = 1798113600 - (int64_t)(board::ms / 1000);
    s_car.engine();
    setup();
    run(380);
    const int before = board::connects;
    run(600);
    check(board::connects - before >= 12 && board::connects - before <= 21 && kept("status") == "Engine on", "its clock goes over after 49.7 days: the visits go on",
          num(board::connects - before));
}

const struct { const char *name; void (*run)(); } TESTS[] = {
    {"first_start", firstStart}, {"live", live}, {"visits", visits}, {"two_access_points", twoAccessPoints}, {"weak_access_point", weakAccessPoint},
    {"broker_down", brokerDown}, {"broker_down_elsewhere", brokerDownElsewhere}, {"wrong_password", wrongPassword}, {"own_wifi_again", ownWifiAgain},
    {"wifi_lost", wifiLost}, {"flash", flash}, {"restarted", restarted}, {"restarted_again", restartedAgain}, {"damaged", damaged},
    {"update", update}, {"clock_wrap", clockWrap}};
}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        for (auto &t : TESTS) std::printf("%s\n", t.name);
        return 0;
    }
    for (auto &t : TESTS) {
        if (std::strcmp(t.name, argv[1])) continue;
        s_car.begin();
        t.run();
        if (s_fails) for (size_t i = board::log.size() > 25 ? board::log.size() - 25 : 0; i < board::log.size(); i++) std::printf("      %s\n", board::log[i].c_str());
        std::printf("%d %d\n", s_checks, s_fails);
        std::fflush(stdout);
        std::_Exit(s_fails ? 1 : 0);
    }
    return 2;
}
