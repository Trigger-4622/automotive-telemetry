/** @file NodePage.cpp  See NodePage.h. */
#include "NodePage.h"

#include <Arduino.h>
#include <DNSServer.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "Page.h"
#include "Texts.h"

namespace {
/** In every firmware of this node, and in no other of this project's: what the page takes for an update. */
const char MARK[] __attribute__((used)) = "cartelem/home-node/firmware";

WebServer  s_server(80);
DNSServer  s_dns;
HomeNode  *s_node = nullptr;
void (*s_state)(NodePage::State &) = nullptr;
void (*s_do)(NodePage::Do) = nullptr;
bool       s_ownWifi = false;
uint32_t   s_usedMs = 0;
bool       s_used = false;
String     s_why;                       ///< Why an update was refused.
size_t     s_markAt = 0;                ///< So much of MARK has come, running.
bool       s_markSeen = false;

bool allowed() {
    s_usedMs = millis();
    s_used = true;
    const char *pass = s_node->cfg.pagePass;
    if (!pass[0] || s_ownWifi || s_server.authenticate("car", pass)) return true;
    s_server.requestAuthentication(BASIC_AUTH, "Car home node", "User name: car");
    return false;
}
void json(const TextOut &o) {
    if (o.ok()) s_server.send(200, "application/json", o.text());
    else        s_server.send(500, "application/json", "{\"error\":\"the answer did not fit\"}");
}
void refuse(const char *why) {
    char b[200];
    TextOut o(b, sizeof b);
    o.add("{\"error\":").quoted(why).add("}");
    s_server.send(400, "application/json", b);
}
void page(const uint8_t *data, size_t n, const char *type) {
    if (!allowed()) return;
    s_server.sendHeader("Content-Encoding", "gzip");
    s_server.sendHeader("Cache-Control", "no-cache");
    s_server.send_P(200, type, (const char *)data, n);
}

/** PubSubClient's state(), in words. */
const char *brokerText(int state) {
    switch (state) {
        case 0:  return "connected";
        case -1: return "not connected yet";
        case -2: return "nothing answers at that address";
        case -3: return "the connection was lost";
        case -4: return "it does not answer in time";
        case 4:  return "wrong user name or password";
        case 5:  return "this user may not connect";
        default: return "it refused the connection";
    }
}

void sendState() {
    if (!allowed()) return;
    static char b[1400];
    NodePage::State s;
    s_state(s);
    const CarNow &c = s_node->book.car();
    const BookState &k = s_node->book.state();
    char drives[160], status[24];
    s_node->drivesText(drives, sizeof drives);
    const Names n = s_node->names();
    static const Row STATUS = {OWN_STATUS, Kind::Text, Group::Car, Pace::Fast, 0, 0, 0, 0, "", "", "", "", "", nullptr};
    if (!ownText(STATUS, s_node->book, s_node->figures, n, millis(), status, sizeof status)) status[0] = '\0';
    TextOut o(b, sizeof b);
    o.add("{\"version\":").quoted(s.version).add(",\"address\":").quoted(WiFi.macAddress().c_str());
    o.add(",\"set_up\":%s,\"own_wifi\":%s,\"now\":%lld", s.setUp ? "true" : "false", s.ownWifi ? "true" : "false", (long long)s.now);
    o.add(",\"car\":{\"status\":").quoted(status);
    o.add(",\"heard_s\":%ld,\"signal\":%d,\"channel\":%u,\"values\":%u", s_node->car.heard() ? (long)((millis() - s_node->car.lastFrameMs()) / 1000) : -1L,
          s_node->figures.carSignal, s.carChannel, (unsigned)s_node->car.size());
    o.add(",\"on\":%s,\"lost\":%.1f,\"dropped\":%u}", c.awake ? "true" : "false", (double)s_node->figures.lost, (unsigned)s.dropped);
    o.add(",\"drives\":").quoted(drives);
    o.add(",\"allowed\":%s,\"count\":%u,\"fetching\":%d", s_node->fetch.allowed() ? "true" : "false", (unsigned)k.drives, s_node->fetch.fetching() ? s_node->fetch.percent() : -1);
    o.add(",\"wifi\":{\"on\":%u,\"name\":", s.home).quoted(s_node->cfg.wifi);
    o.add(",\"channel\":%u,\"same\":%s,\"dbm\":%d,\"ip\":\"%s\"}", s.homeChannel, s.same ? "true" : "false", s.home == 2 ? (int)WiFi.RSSI() : 0,
          s.home == 2 ? s_node->figures.ip : "");
    o.add(",\"broker\":{\"on\":%s,\"say\":", s.broker ? "true" : "false").quoted(brokerText(s.brokerState));
    o.add(",\"sent\":%u},\"free_kb\":%d,\"node\":", (unsigned)s.sent, s_node->figures.heapKb).quoted(s_node->cfg.node).add("}");
    json(o);
}

/** The passwords are never sent back, only whether there is one. */
bool secret(const char *key) { return strstr(key, "pass") != nullptr; }

void sendSettings() {
    if (!allowed()) return;
    static char b[1400];
    TextOut o(b, sizeof b);
    o.add("{");
    const char *key;
    char v[80];
    for (size_t i = 0; s_node->cfg.get(i, key, v, sizeof v); i++) {
        o.add("%s\"%s\":", i ? "," : "", key);
        if (secret(key)) o.add(v[0] ? "true" : "false");
        else             o.quoted(v);
    }
    o.add("}");
    json(o);
}

void takeSettings() {
    if (!allowed()) return;
    Settings n = s_node->cfg;                              // all of it or nothing
    for (int i = 0; i < s_server.args(); i++) {
        const String k = s_server.argName(i);
        if (k == "plain" || k.startsWith("name_")) continue;
        if (n.set(k.c_str(), s_server.arg(i).c_str())) continue;
        char why[80];
        snprintf(why, sizeof why, "%s cannot be \"%.30s\"", k.c_str(), secret(k.c_str()) ? "..." : s_server.arg(i).c_str());
        refuse(why);
        return;
    }
    const Settings &o = s_node->cfg;
    const bool restart = strcmp(o.wifi, n.wifi) || strcmp(o.wifiPass, n.wifiPass) || strcmp(o.broker, n.broker) || o.port != n.port ||
                         strcmp(o.user, n.user) || strcmp(o.pass, n.pass) || strcmp(o.node, n.node) || strcmp(o.device, n.device) ||
                         o.channel != n.channel || strcmp(o.master, n.master) || strcmp(o.currency, n.currency);
    s_node->cfg = n;
    s_do(NodePage::Do::Settings);
    s_server.send(200, "application/json", restart ? "{\"ok\":true,\"restart\":true}" : "{\"ok\":true,\"restart\":false}");
    if (restart) s_do(NodePage::Do::Restart);
}

/** The networks in the air: asked for once, then until the list is there. */
void sendNetworks() {
    if (!allowed()) return;
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) { s_server.send(200, "application/json", "{\"busy\":true}"); return; }
    if (n < 0) { WiFi.scanNetworks(true); s_server.send(200, "application/json", "{\"busy\":true}"); return; }
    static char b[1600];
    TextOut o(b, sizeof b);
    o.add("{\"list\":[");
    for (int i = 0, k = 0; i < n && k < 16; i++) {
        if (!WiFi.SSID(i).length()) continue;
        o.add("%s{\"name\":", k++ ? "," : "").quoted(WiFi.SSID(i).c_str());
        o.add(",\"dbm\":%d,\"channel\":%d}", (int)WiFi.RSSI(i), (int)WiFi.channel(i));
    }
    o.add("]}");
    WiFi.scanDelete();
    json(o);
}

void act() {
    if (!allowed()) return;
    const String what = s_server.arg("what");
    if (what == "restart")    s_do(NodePage::Do::Restart);
    else if (what == "fetch") s_do(NodePage::Do::Fetch);
    else if (what == "trip")  s_do(NodePage::Do::Trip);
    else { refuse("no such thing to do"); return; }
    s_server.send(200, "application/json", "{\"ok\":true}");
}

void lookForMark(const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n && !s_markSeen; i++) {
        s_markAt = d[i] == (uint8_t)MARK[s_markAt] ? s_markAt + 1 : d[i] == (uint8_t)MARK[0] ? 1 : 0;
        if (s_markAt == sizeof MARK - 1) s_markSeen = true;
    }
}
void updatePiece() {
    HTTPUpload &u = s_server.upload();
    if (u.status == UPLOAD_FILE_START) {
        s_why = "";
        s_markAt = 0;
        s_markSeen = false;
        if (s_node->cfg.pagePass[0] && !s_ownWifi && !s_server.authenticate("car", s_node->cfg.pagePass)) s_why = "the page's password";
        else if (!Update.begin(UPDATE_SIZE_UNKNOWN)) s_why = Update.errorString();
    } else if (u.status == UPLOAD_FILE_WRITE) {
        if (s_why.length()) return;
        lookForMark(u.buf, u.currentSize);
        if (Update.write(u.buf, u.currentSize) != u.currentSize) s_why = Update.errorString();
    } else if (u.status == UPLOAD_FILE_END) {
        if (!s_why.length() && !s_markSeen) s_why = "that is no firmware of this node";
        if (s_why.length()) Update.abort();
        else if (!Update.end(true)) s_why = Update.errorString();
    } else if (u.status == UPLOAD_FILE_ABORTED) {
        s_why = "the upload broke off";
        Update.abort();
    }
}
void updateDone() {
    if (!allowed()) return;
    if (s_why.length()) { refuse(s_why.c_str()); return; }
    s_server.send(200, "application/json", "{\"ok\":true}");
    s_do(NodePage::Do::Restart);
}
}  // namespace

void NodePage::begin(HomeNode &node, void (*state)(State &), void (*act_)(Do)) {
    s_node = &node;
    s_state = state;
    s_do = act_;
    s_server.on("/", HTTP_GET, [] { page(PAGE_INDEX, PAGE_INDEX_N, "text/html"); });
    s_server.on("/dashboard.yaml", HTTP_GET, [] { page(PAGE_DASHBOARD, PAGE_DASHBOARD_N, "text/plain; charset=utf-8"); });
    s_server.on("/car_alerts.yaml", HTTP_GET, [] { page(PAGE_ALERTS, PAGE_ALERTS_N, "text/plain; charset=utf-8"); });
    s_server.on("/api/state", HTTP_GET, sendState);
    s_server.on("/api/settings", HTTP_GET, sendSettings);
    s_server.on("/api/settings", HTTP_POST, takeSettings);
    s_server.on("/api/wifi", HTTP_GET, sendNetworks);
    s_server.on("/api/do", HTTP_POST, act);
    s_server.on("/api/update", HTTP_POST, updateDone, updatePiece);
    s_server.onNotFound([] {                               // a phone's own question for the internet: here is the page
        s_server.sendHeader("Location", s_ownWifi ? "http://192.168.4.1/" : "/");
        s_server.send(302, "text/plain", "");
    });
    s_server.begin();
}

void NodePage::ownWifi(bool on) {
    s_ownWifi = on;
    if (on) s_dns.start(53, "*", IPAddress(192, 168, 4, 1));
    else    s_dns.stop();
}

void NodePage::loop() {
    if (s_ownWifi) s_dns.processNextRequest();
    s_server.handleClient();
}

bool NodePage::usedWithin(uint32_t ms) { return s_used && millis() - s_usedMs < ms; }
