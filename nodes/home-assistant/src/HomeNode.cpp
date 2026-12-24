/** @file HomeNode.cpp  See HomeNode.h. */
#include "HomeNode.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace {
constexpr uint32_t BOOK_MS = 100, RATE_MS = 10000, SAVE_MS = 600000;
constexpr int BUDGET = 8;                      ///< Messages to the broker in one go.
const Settings *s_names = nullptr;             ///< Names::extraName is a plain function.
const char *extraName(uint16_t id) { return s_names ? s_names->extraName(id) : nullptr; }
}

void HomeNode::begin(const BookState *saved, const Track *track, uint32_t now) {
    book.begin(saved, track);
    _bookMs = _saveMs = _rateMs = now;
}

BookSettings HomeNode::bookSettings() const {
    BookSettings b;
    b.tankLitres = cfg.tankLitres;
    b.price = cfg.price;
    b.recorded = cfg.drives && fetch.recorded();
    return b;
}

Names HomeNode::names() const {
    s_names = &cfg;
    Names n;
    n.node = cfg.node;
    n.device = cfg.device;
    n.currency = cfg.currency;
    n.version = _version;
    n.extraName = extraName;
    return n;
}

bool HomeNode::heard(const uint8_t mac[6], const uint8_t *data, int len, int rssi, uint32_t now, int64_t epoch) {
    if (airType(data, len) == AIR_PIECE) { fetch.heard(data, len, now); return true; }
    if (cfg.master[0]) {
        char text[18];
        snprintf(text, sizeof text, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        if (strcasecmp(text, cfg.master)) return false;
    }
    if (!car.ingest(data, len, now)) return false;
    memcpy(_mac, mac, 6);
    _macKnown = true;
    uint32_t masterMs;
    memcpy(&masterMs, data + offsetof(MasterTelemetryPacket, timestamp_ms), sizeof masterMs);
    book.clock(masterMs, epoch);
    if (rssi) _rssi = _rssi != 0 ? _rssi + ((float)rssi - _rssi) * 0.05f : (float)rssi;
    return true;
}

bool HomeNode::master(uint8_t mac[6]) const {
    memcpy(mac, _mac, 6);
    return _macKnown;
}

void HomeNode::step(AirClient::Radio &radio, uint32_t now, int64_t epoch) {
    if (fetch.busy()) {
        fetch.step(radio, book, cfg, bookSettings(), now, epoch);
        if (fetch.takeNames()) { _newSettings = true; out.renamed(car); }
        if (!fetch.busy()) plan.fetched(fetch.all(), now, !fetch.allowed());
    }
    if (now - _bookMs < BOOK_MS) return;
    _bookMs = now;
    book.update(car, now, epoch, bookSettings());

    figures.price = cfg.price;
    figures.tankLitres = cfg.tankLitres;
    figures.paceS = cfg.paceS;
    figures.now = epoch;
    if (!figures.startedAt && epoch) figures.startedAt = epoch - now / 1000;
    figures.values = (int)car.size();
    figures.carSignal = (int)(_rssi - 0.5f);
    if (now - _rateMs >= RATE_MS) {
        const uint32_t got = car.frames() - _framesAt, gone = car.seqGaps() - _gapsAt;
        figures.frames = (float)got * 1000.0f / (float)(now - _rateMs);
        figures.lost = got ? 100.0f * (float)gone / (float)(got + gone) : 0;
        _framesAt = car.frames();
        _gapsAt = car.seqGaps();
        _rateMs = now;
    }
}

RadioDo HomeNode::radio(const OnAir &at, uint32_t now) {
    book.deaf(at.away);
    figures.sameChannel = at.joined && at.same;
    RadioSeen s;
    s.joined = at.joined;
    s.sameChannel = at.same;
    s.stay = at.stay;
    s.heard = book.car().heard && !at.away;
    s.awake = book.car().awake;
    s.waiting = book.firstEvent() != nullptr;
    s.nothingMore = at.joined && !_more;
    s.drives = cfg.drives && _macKnown;
    s.fetching = fetch.busy();
    const RadioDo what = plan.next(s, now);
    if (what != RadioDo::Fetch) return what;
    fetch.start(now);
    return RadioDo::Nothing;
}

bool HomeNode::publish(MqttSink &to, bool visit, uint32_t now, int64_t epoch) {
    figures.now = epoch;
    char page[32] = "";
    if (figures.ip[0]) snprintf(page, sizeof page, "http://%s", figures.ip);
    Names n = names();
    n.page = page;
    out.step(to, car, book, figures, n, now, BUDGET, visit, _more);
    return _more;
}

uint16_t HomeNode::command(const char *topic, const char *text, uint32_t now) {
    float v = 0;
    const uint16_t what = commandOf(cfg.node, topic, text, v);
    switch (what) {
        case OWN_SET_PRICE: cfg.price = v; break;
        case OWN_SET_TANK:  cfg.tankLitres = v; break;
        case OWN_SET_PACE:  cfg.paceS = (uint8_t)v; break;
        case OWN_DO_TRIP:
            book.resetTrip(now);
            fetch.again();
            return 0;
        case OWN_DO_SEND:
            out.connected(true);
            plan.fetchAgain();
            return 0;
        default: return what;
    }
    fetch.again();
    _newSettings = true;
    return 0;
}

bool HomeNode::takeSave(uint32_t now) {
    const bool urgent = book.takeUrgent();
    if (!urgent && (now - _saveMs < SAVE_MS || !book.car().awake)) return false;
    _saveMs = now;
    return true;
}

void HomeNode::drivesText(char *t, size_t cap) const {
    if (!cfg.drives)                          snprintf(t, cap, "Not fetched (switched off below)");
    else if (fetch.fetching())                snprintf(t, cap, "Fetching drive %u: %d %%", (unsigned)fetch.fetching(), fetch.percent());
    else if (fetch.busy())                    snprintf(t, cap, "Asking the car for its drives");
    else if (!_macKnown)                      snprintf(t, cap, "The car has not been heard yet");
    else if (!fetch.allowed())                snprintf(t, cap, "The car does not answer yet: allow this node on the master's page (Settings, The node at home)");
    else if (!fetch.recorded())               snprintf(t, cap, "The master does not record drives (Car, Drive Logs)");
    else if (fetch.waiting())                 snprintf(t, cap, "%u fetched, %u still to come", (unsigned)fetch.drives(), (unsigned)fetch.waiting());
    else                                      snprintf(t, cap, "All fetched (%u since the node's start)", (unsigned)fetch.drives());
}
