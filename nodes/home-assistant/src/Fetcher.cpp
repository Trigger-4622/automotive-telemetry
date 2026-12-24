/** @file Fetcher.cpp  See Fetcher.h. */
#include "Fetcher.h"

#include <stdio.h>
#include <string.h>

#include <new>

void Fetcher::start(uint32_t now) {
    if (busy()) return;
    _all = false;
    _i = 0;
    _step = Step::List;
    _list.reset(new (std::nothrow) List());
    if (!_list) { end(false); return; }
    _client.get("/api/logs", this, now);
}

void Fetcher::end(bool all) {
    _all = all;
    _step = Step::Idle;
    _client.stop();
    _list.reset();
    _names.reset();
    if (all) { _rec.reset(); _waiting = 0; }
}

void Fetcher::again() {
    if (busy()) end(false);
    _rec.reset();
    _row = 0;
}

int Fetcher::percent() const { return _which.rows ? (int)(100ull * _row / _which.rows) : 0; }

bool Fetcher::take(const AirPiece &p, size_t len) {
    _answered = true;
    switch (_step) {
        case Step::Names:
            _names->feed((const char *)p.data, len);
            return true;
        case Step::List:
            _list->drives.feed((const char *)p.data, len);
            _list->records.feed((const char *)p.data, len);
            return true;
        case Step::Head:
            if (!_rec->feed(p.data, len)) { _bad = true; return false; }
            return !_rec->headRead();
        case Step::Rows:
            if (!_rec->feed(p, len)) { _bad = true; return false; }
            _row = p.at + p.count;
            return true;
        default:
            return false;
    }
}

/** The next drive that is not in the book; none: done. */
void Fetcher::next(LogBook &book, const BookSettings &cfg, uint32_t now) {
    const MasterDrives &l = _list->drives;
    auto wanted = [&](const Recorded &r) {
        const uint32_t m = LogBook::mark(r.number, r.bytes);
        return !book.fetched(m) && m != _skip;
    };
    _waiting = 0;
    for (size_t i = _i; i < l.count(); i++) _waiting += wanted(l[i]);
    while (_i < l.count() && !wanted(l[_i])) _i++;
    if (_i >= l.count()) {
        book.caughtUp();
        // One that is still being written is for later.
        if (_named || l.recording()) { end(!l.recording()); return; }
        _names.reset();
        _step = Step::Names;                               // what the car's own values are called: once
        return;
    }
    const Recorded &r = l[_i];
    char path[AIR_PATH];
    if (_rec && _which.number == r.number && _which.bytes == r.bytes && _row) {
        _step = Step::Rows;                                // it broke off: on from there
        snprintf(path, sizeof path, "/api/log?f=%05u.tlg&rows=1", (unsigned)r.number);
        _client.get(path, this, now, 0, _row);
        return;
    }
    if (!_rec) _rec.reset(new (std::nothrow) Recording());
    if (!_rec) { end(false); return; }
    _which = r;
    _row = 0;
    _bad = false;
    _rec->begin(book.state(), r, cfg);
    _step = Step::Head;
    snprintf(path, sizeof path, "/api/log?f=%05u.tlg", (unsigned)r.number);
    _client.get(path, this, now, Recording::HEAD_MOST);
}

void Fetcher::step(AirClient::Radio &radio, LogBook &book, Settings &settings, const BookSettings &cfg, uint32_t now, int64_t epoch) {
    if (!busy()) return;
    if (_step == Step::Names && !_names) {
        _names.reset(new (std::nothrow) MasterNames(settings));
        if (!_names) { end(true); return; }
        _client.get("/api/config", this, now);
    }
    _client.step(radio, now);
    if (_client.busy()) return;

    const AirClient::State how = _client.state();
    if (how == AirClient::State::Lost) { end(false); return; }      // the drive in hand is kept for the next time
    const bool refused = how == AirClient::State::Refused;
    switch (_step) {
        case Step::List:
            if (refused || !_list->drives.found()) { end(false); return; }
            _recorded = _list->records.on() || _list->drives.count();
            next(book, cfg, now);
            return;
        case Step::Names:
            _named = !refused;                             // else at the next look
            _newNames = _names->changed();
            end(true);
            return;
        case Step::Head: {
            if (refused && _client.status() != 404) { end(false); return; }     // not now: it is moving
            if (refused || _bad || !_rec->headRead()) {
                _skip = LogBook::mark(_which.number, _which.bytes);
                _rec.reset();
                next(book, cfg, now);
                return;
            }
            const BookState &b = book.state();
            _rec->startedAt(b.clock.when(_rec->startMs(), _which.seconds, b.lastCount ? b.last[0].ended.at : 0, b.engineAt.at, epoch));
            _step = Step::Rows;
            char path[AIR_PATH];
            snprintf(path, sizeof path, "/api/log?f=%05u.tlg&rows=1", (unsigned)_which.number);
            _client.get(path, this, now);
            return;
        }
        case Step::Rows:
            if (refused && _client.status() != 404) { end(false); return; }
            if (refused || _bad || !_rec->rows()) {
                _skip = LogBook::mark(_which.number, _which.bytes);
            } else {
                // What happened in it is news - but for the last one, not what a new node finds.
                _rec->adopt(book, book.state().caughtUp || _i + 1 == _list->drives.count());
                _drives++;
            }
            _rec.reset();
            _row = 0;
            next(book, cfg, now);
            return;
        default:
            end(false);
    }
}
