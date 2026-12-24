/** @file AirClient.cpp  See AirClient.h. */
#include "AirClient.h"

#include <stdio.h>
#include <string.h>

void AirClient::get(const char *path, Taker *to, uint32_t now, uint32_t until, uint32_t from) {
    snprintf(_path, sizeof _path, "%s", path);
    _to = to;
    _tag = (uint16_t)(_tag + 0x9E37u + (now & 0xFF));      // another one than the last few
    if (!_tag) _tag = 1;
    _state = State::Asking;
    _status = 0;
    _next = from;
    _total = 0;
    _until = until;
    _lastMs = now;
    _patience = PATIENCE_MS;
    _askNow = true;
    _any = false;
    for (Kept &k : _kept) k.used = false;
}

/** The piece that comes next: hand it on. @return false when that ended it. */
bool AirClient::give(const AirPiece &p, size_t len) {
    _total = p.total;
    if (!_to->take(p, len)) { _state = State::Done; return false; }
    _next = p.at + p.count;
    if (_next >= _total || (_until && _next >= _until)) { _state = State::Done; return false; }
    return true;
}

bool AirClient::heard(const uint8_t *data, int len, uint32_t now) {
    if (_state != State::Asking || airType(data, len) != AIR_PIECE) return false;
    AirPiece p;
    memcpy(&p, data, (size_t)len);
    if (p.head.tag != _tag) return false;                  // late, of a question before
    const size_t n = (size_t)len - AIR_PIECE_HEAD;
    _lastMs = _askMs = now;
    _patience = PATIENCE_MS;
    _any = true;
    if (p.status != 200) {
        _status = p.status;
        _state = State::Refused;
        return true;
    }
    if (!p.count) {                                        // nothing from there on
        if (p.at <= _next) { _total = p.total; _state = State::Done; }
        return true;
    }
    if (!p.more) _askNow = true;                           // the last of the burst: on with the next
    if (p.at + p.count <= _next) return true;              // had that
    if (p.at > _next) {                                    // one before it was lost: kept until that has come
        Kept *free = nullptr;
        for (Kept &k : _kept) {
            if (k.used && k.p.at == p.at) return true;
            if (!k.used) free = &k;
        }
        if (free) { free->used = true; free->len = (uint8_t)n; free->p = p; }
    } else {
        if (p.at < _next) return true;                     // cut another way than before: the rest is asked for
        if (!give(p, n)) return true;
        for (bool more = true; more;) {                    // ...and what was kept behind it
            more = false;
            for (Kept &k : _kept) {
                if (!k.used) continue;
                if (k.p.at < _next) { k.used = false; continue; }
                if (k.p.at != _next) continue;
                k.used = false;
                if (!give(k.p, k.len)) return true;
                more = true;
            }
        }
    }
    return true;
}

void AirClient::ask(Radio &radio, uint32_t now) {
    AirAsk a;
    memset(&a, 0, sizeof a);
    airHead(a.head, AIR_ASK, _tag);
    a.at = _next;
    a.until = _until;
    a.pieces = AIR_BURST;
    for (const Kept &k : _kept)                            // only what is missing before the first one kept
        if (k.used && (!a.until || k.p.at < a.until)) a.until = k.p.at;
    snprintf(a.path, sizeof a.path, "%s", _path);
    _askMs = now;
    _askNow = false;
    _asks++;
    radio.send((const uint8_t *)&a, AIR_ASK_HEAD + strlen(a.path) + 1);
}

void AirClient::step(Radio &radio, uint32_t now) {
    if (_state != State::Asking) return;
    if (now - _lastMs >= (_any ? LOST_MS : MUTE_MS)) { _state = State::Lost; return; }
    if (_askNow) {
        ask(radio, now);
    } else if (now - _askMs >= _patience) {
        if (_patience < PATIENT_MS) _patience *= 2;
        ask(radio, now);
    }
}
