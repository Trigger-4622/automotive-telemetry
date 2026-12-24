/** @file MasterApi.cpp  See MasterApi.h. */
#include "MasterApi.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── JSON, a piece at a time ───────────────────────────────────────────────── */

void JsonList::clear() {
    _len = 0;
    _text[0] = _key[0] = '\0';
    _isString = false;
}

void JsonList::value() {
    if (_at && _depth == _at && _key[0] && (_len || _isString))
        for (size_t i = 0; i < _n; i++)
            if (!strcmp(_field[i].key, _key)) snprintf(_field[i].to, _field[i].cap, "%s", _text);
    clear();
}

void JsonList::feed(const char *data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const char c = data[i];
        if (_string) {
            if (_escape) {
                _escape = false;
                if (c == 'u') continue;                    // the four digits stay: nobody names a signal so
                if (_len < sizeof _text - 1) _text[_len++] = c == 'n' || c == 't' || c == 'r' ? ' ' : c;
            } else if (c == '\\') {
                _escape = true;
            } else if (c == '"') {
                _string = false;
                _isString = true;
            } else if (_len < sizeof _text - 1) {
                _text[_len++] = c;
            }
            _text[_len] = '\0';
            continue;
        }
        switch (c) {
            case '"':
                _string = true;
                _len = 0;
                _text[0] = '\0';
                break;
            case ':':
                snprintf(_key, sizeof _key, "%.*s", (int)sizeof _key - 1, _text);
                _len = 0;
                _text[0] = '\0';
                _isString = false;
                break;
            case '{':
            case '[':
                _depth++;
                if (c == '{' && !_list && _depth == 1) { _at = 1; _found = true; }
                if (c == '[' && _list && _depth == 2 && !strcmp(_key, _list)) { _at = -3; _found = true; }   // its objects are at 3
                if (c == '{' && _at == -3 && _depth == 3) {
                    _at = 3;
                    for (size_t k = 0; k < _n; k++) _field[k].to[0] = '\0';
                }
                clear();
                break;
            case ',':
                value();
                break;
            case '}':
            case ']':
                value();
                if (c == '}' && _at > 0 && _depth == _at) {
                    item();
                    _at = _list ? -3 : 0;
                }
                if (c == ']' && _at == -3 && _depth == 2) _at = 0;
                _depth--;
                break;
            default:
                if (!isspace((unsigned char)c) && _len < sizeof _text - 1) { _text[_len++] = c; _text[_len] = '\0'; }
                break;
        }
    }
}

void MasterNames::item() {
    const long id = strtol(_metric, nullptr, 10);
    if (id < 0x3000 || id > 0xEFFF || !_name[0]) return;
    char was[sizeof(ExtraName::name)] = "";
    if (const char *n = _to.extraName((uint16_t)id)) snprintf(was, sizeof was, "%s", n);
    if (!_to.setExtra((uint16_t)id, _name)) return;
    _count++;
    if (strcmp(was, _to.extraName((uint16_t)id))) _changed = true;
}

void MasterDrives::item() {
    if (!strcmp(_rec, "true")) { _open = true; return; }
    char *end = nullptr;
    Recorded r;
    r.number = (uint32_t)strtoul(_name, &end, 10);
    r.bytes = (uint32_t)strtoul(_bytes, nullptr, 10);
    r.rows = (uint32_t)strtoul(_rows, nullptr, 10);
    r.seconds = (uint32_t)strtoul(_secs, nullptr, 10);
    if (end == _name || strcmp(end, ".tlg") || !r.rows || _n >= MOST) return;
    size_t at = _n++;                                      // by number, whatever order they came in
    while (at && _d[at - 1].number > r.number) { _d[at] = _d[at - 1]; at--; }
    _d[at] = r;
}

/* ── A recorded drive ──────────────────────────────────────────────────────── */

namespace {
uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
}

void Recording::begin(const BookState &live, const Recorded &which, const BookSettings &cfg) {
    _book.replay(live, which.number);
    _car = TelemetryListener();
    _cfg = cfg;
    _cfg.recorded = true;
    _which = which;
    _startAt = 0;
    _startMs = _session = _rows = _lastMs = 0;
    _columns = 0;
    _have = 0;
    _idsRead = _bad = false;
}

bool Recording::feed(const uint8_t *d, size_t n) {
    while (n && !_bad) {
        const size_t want = !_columns ? HEADER : !_idsRead ? 2u * _columns : 4u + 4u * _columns;
        const size_t k = n < want - _have ? n : want - _have;
        memcpy(_buf + _have, d, k);
        _have += k;
        d += k;
        n -= k;
        if (_have < want) break;
        _have = 0;
        if (!_columns) {
            if (memcmp(_buf, "TLG1", 4) || _buf[4] != 1 || !_buf[6] || _buf[6] > COLUMNS) { _bad = true; break; }
            _columns = _buf[6];
            _hz = _buf[5];
            _session = le32(_buf + 8);
            _startMs = le32(_buf + 12);
        } else if (!_idsRead) {
            for (uint8_t i = 0; i < _columns; i++) _id[i] = (uint16_t)(_buf[2 * i] | _buf[2 * i + 1] << 8);
            _idsRead = true;
        } else {
            row(le32(_buf), _buf + 4);
        }
    }
    return !_bad;
}

bool Recording::feed(const AirPiece &p, size_t n) {
    if (!_idsRead || _bad) return false;
    if (!AirRows::unpack(p.data, n, p.count, _columns, _hz, [this](uint32_t ms, const uint8_t *v) { row(ms, v); })) _bad = true;
    return !_bad;
}

void Recording::row(uint32_t ms, const uint8_t *values) {
    if (_rows && ms < _lastMs) return;                     // never back in time
    _rows++;
    _lastMs = ms;
    const uint32_t now = ms + 1000;
    for (uint8_t i = 0; i < _columns; i++) {
        float v;
        memcpy(&v, values + 4 * i, 4);
        if (isfinite(v)) _car.set(_id[i], v, now);         // NaN: the car had not said
    }
    _book.update(_car, now, _startAt ? _startAt + ms / 1000 : 0, _cfg);
}

void Recording::adopt(LogBook &live, bool news) {
    _book.finish(_lastMs + 1000, _startAt ? _startAt + _lastMs / 1000 : 0);
    live.adopt(_book, LogBook::mark(_which.number, _which.bytes), news);
}
