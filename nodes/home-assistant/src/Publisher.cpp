/** @file Publisher.cpp  See Publisher.h. */
#include "Publisher.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Picture.h"
#include "Texts.h"

void Publisher::connected(bool everything) {
    _linkHash = 0;
    for (State &s : _car) { s.hash = 0; if (everything) s.announced = false; }
    if (!everything) return;
    for (State &s : _own) s = State();
    _codesHash = 0;
    _drivesSent = _pictureSent = false;
}

void Publisher::renamed(const TelemetryListener &car) {
    uint16_t id;
    float v;
    uint32_t at;
    for (size_t i = 0; i < car.size(); i++) {
        car.slot(i, id, v, at);
        if (id >= 0x3000) _car[i].announced = false;
    }
}

uint32_t Publisher::paceMs(const Row &r, const NodeFigures &f) {
    if (r.kind != Kind::Number && r.kind != Kind::Time) return 0;
    if (r.pace == Pace::Fast) return (uint32_t)(f.paceS > 0 ? f.paceS : 1) * 1000u;
    return r.pace == Pace::Mid ? 10000 : 60000;
}

bool Publisher::announce(MqttSink &out, const Row &r, const Names &n, State &s) {
    if (!entityConfig(r, n, _topic, sizeof _topic, _text, sizeof _text)) { s.announced = true; return true; }
    if (!out.publish(_topic, _text, true)) return false;
    s.announced = true;
    _count++;
    return true;
}

bool Publisher::state(MqttSink &out, const Row &r, const Names &n, const char *text, bool retain, State &s, uint32_t now) {
    snprintf(_topic, sizeof _topic, "cartelem/%s/%s", n.node, r.object);
    if (!out.publish(_topic, text, retain)) return false;
    s.hash = textHash(text);
    s.atMs = now;
    _count++;
    return true;
}

bool Publisher::drives(MqttSink &out, const BookState &b, const Names &n) {
    snprintf(_topic, sizeof _topic, "cartelem/%s/drives/attributes", n.node);
    char one[320];
    size_t len = strlen("{\"drives\":[") + strlen("]}");
    int k = 0;
    for (uint8_t i = 0; i < b.lastCount; i++) if (driveJson(b.last[i], one, sizeof one)) len += strlen(one) + (k++ ? 1 : 0);
    if (!out.begin(_topic, len, true)) return false;
    out.write("{\"drives\":[", 11);
    k = 0;
    for (uint8_t i = 0; i < b.lastCount; i++) {
        if (!driveJson(b.last[i], one, sizeof one)) continue;
        if (k++) out.write(",", 1);
        out.write(one, strlen(one));
    }
    out.write("]}", 2);
    if (!out.end()) return false;
    _count++;
    return true;
}

bool Publisher::picture(MqttSink &out, const LogBook &book, const Names &n) {
    struct ToMqtt : PictureSink {
        MqttSink &m;
        explicit ToMqtt(MqttSink &s) : m(s) {}
        void write(const char *d, size_t len) override { m.write(d, len); }
    } to(out);
    snprintf(_topic, sizeof _topic, "cartelem/%s/drive_picture", n.node);
    if (!out.begin(_topic, drawPicture(book.track(), book.state().now, nullptr), true)) return false;
    drawPicture(book.track(), book.state().now, &to);
    if (!out.end()) return false;
    _count++;
    return true;
}

int Publisher::step(MqttSink &out, const TelemetryListener &car, LogBook &book, const NodeFigures &f, const Names &n,
                    uint32_t now, int budget, bool visit, bool &more) {
    int done = 0;
    more = false;
    const BookState &b = book.state();
    const CarNow &c = book.car();
    char value[96];

    /* Whether the node is here, the car on, and where it is: first. */
    linkText(true, c.awake, b.home != 0, _text, sizeof _text);
    if (textHash(_text) != _linkHash) {
        const uint32_t h = textHash(_text);
        snprintf(_topic, sizeof _topic, "cartelem/%s/link", n.node);
        if (!out.publish(_topic, _text, true)) return done;
        _linkHash = h;
        _count++;
        done++;
    }

    /* The node's own: announced first, so that an event finds its entity. */
    for (size_t i = 0; i < OWN_N && i < OWN_ROWS; i++) {
        const Row &r = OWN[i];
        State &s = _own[i];
        if (!ownWanted(r, f)) continue;
        if (!s.announced) {
            if (done >= budget) { more = true; break; }
            if (!announce(out, r, n, s)) return done;
            done++;
        }
        if (r.kind == Kind::Tracker || r.kind == Kind::Picture || r.kind == Kind::Event || r.kind == Kind::Button ||
            r.id == OWN_NODE) continue;
        const uint32_t since = now - s.atMs;
        // A time that moves by itself (last heard, last update) keeps to its pace; one that was set goes at once.
        const bool moving = r.kind == Kind::Number || r.pace == Pace::Slow || r.id == OWN_HEARD;
        uint32_t pace = r.id == OWN_HEARD ? 60000 : paceMs(r, f);
        // With the car off nothing is in a hurry: no need to fill Home Assistant's history.
        if (r.id == OWN_UPDATED || (!c.awake && (r.group == Group::Link || r.id == OWN_HEARD))) pace = 300000;
        if (s.hash && moving && !visit && since < pace) continue;
        if (!ownText(r, book, f, n, now, value, sizeof value)) {
            if (!s.hash) continue;                     // never known: nothing to take back
            snprintf(value, sizeof value, "None");
        }
        if (textHash(value) == s.hash) continue;
        const float number = r.kind == Kind::Number ? strtof(value, nullptr) : 0;
        if (s.hash && r.kind == Kind::Number && strcmp(value, "None") && s.hash != textHash("None") &&
            fabsf(number - s.value) < r.step * 0.999f) continue;
        if (done >= budget) { more = true; break; }
        if (!state(out, r, n, value, true, s, now)) return done;
        s.value = number;
        done++;
    }
    if (more) return done;

    /* What happened. */
    while (const BookEvent *e = book.firstEvent()) {
        if (done >= budget) { more = true; return done; }
        if (eventText(*e, _text, sizeof _text)) {
            snprintf(_topic, sizeof _topic, "cartelem/%s/event", n.node);
            if (!out.publish(_topic, _text, false)) return done;
            _count++;
            done++;
        }
        book.eventDelivered();
    }
    if (book.takeNewPicture()) newDrive();
    if (!_drivesSent) {
        if (done >= budget) { more = true; return done; }
        if (!drives(out, b, n)) return done;
        _drivesSent = true;
        done++;
    }
    if (!_pictureSent && !b.driving && book.track().speeds) {
        if (done >= budget) { more = true; return done; }
        if (!picture(out, book, n)) return done;
        _pictureSent = true;
        done++;
    }
    if (b.codesKnown && codesAttributes(b, _text, sizeof _text) && textHash(_text) != _codesHash) {
        const uint32_t h = textHash(_text);
        if (done >= budget) { more = true; return done; }
        snprintf(_topic, sizeof _topic, "cartelem/%s/codes/attributes", n.node);
        if (!out.publish(_topic, _text, true)) return done;
        _codesHash = h;
        _count++;
        done++;
    }

    /* The car's values, in the order they were first heard. */
    for (size_t i = 0; i < car.size(); i++) {
        uint16_t id;
        float v;
        uint32_t at;
        const bool known = car.slot(i, id, v, at);
        const uint16_t shown = sameValueAs(id);
        if (shown != id && car.last(shown, v)) continue;     // the same value under its first number
        MadeRow made;
        const Row &r = rowOf(shown, n, made);
        if (r.kind == Kind::Hidden) continue;
        State &s = _car[i];
        if (!s.announced) {
            if (!known) continue;
            if (done >= budget) { more = true; return done; }
            if (!announce(out, r, n, s)) return done;
            done++;
        }
        const bool kept = r.flags & ROW_KEPT;
        if (!kept && !c.awake && r.group != Group::Link) continue;    // greyed out: nothing to say
        const uint32_t age = now - at;
        // On a visit the values are from before it: nothing was heard since.
        const bool fresh = known && (age <= (visit ? 60000u : 15000u) || age > 0x80000000u);
        if (!fresh && !(kept && known && !s.hash)) {
            // Not heard any more with the car on: unknown. A kept one stays as it was.
            if (!kept && s.hash && s.hash != textHash("None")) {
                if (done >= budget) { more = true; return done; }
                if (!state(out, r, n, "None", false, s, now)) return done;
                done++;
            }
            continue;
        }
        const bool number = r.kind == Kind::Number;
        if (s.hash && number && s.hash != textHash("None")) {
            if (fabsf(v - s.value) < r.step * 0.999f) continue;
            if (!visit && now - s.atMs < paceMs(r, f)) continue;
        }
        if (!valueText(r, v, value, sizeof value)) snprintf(value, sizeof value, "None");
        if (textHash(value) == s.hash) continue;
        if (done >= budget) { more = true; return done; }
        if (!state(out, r, n, value, kept, s, now)) return done;
        s.value = v;
        done++;
    }
    return done;
}
