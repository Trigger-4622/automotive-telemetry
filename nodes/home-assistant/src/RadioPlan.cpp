/** @file RadioPlan.cpp  See RadioPlan.h. */
#include "RadioPlan.h"

void RadioPlan::joined(bool ok, uint32_t now) {
    if (ok) {
        _everJoined = true;
        _joinMs = _visitMs = now;
        _fails = 0;
        _offDue = false;
    } else {
        _failMs = now;
        if (_fails < 6) _fails++;
    }
}

void RadioPlan::left(uint32_t now) { _visitMs = now; }

void RadioPlan::fetched(bool all, uint32_t now, bool mute) {
    _tryMs = now;
    if (all) { _due = false; _tries = 0; }
    else if (_tries < (mute ? 1 : 4)) _tries++;
}

RadioDo RadioPlan::next(const RadioSeen &s, uint32_t now) {
    if (s.awake) {
        _offSeen = false;
        if (!_wasAwake) { _due = true; _tries = 0; }           // there will be a new drive
    } else if (!_offSeen) {
        _offSeen = true;
        _offMs = now;
        if (_wasAwake) _offDue = true;                         // switched off: its last values go out now
    }
    if (_offDue && now - _offMs > PARKED_MS) _offDue = false;
    _wasAwake = s.awake;

    /* The drives: parked and heard, on the car's channel. */
    static const uint32_t AGAIN[5] = {0, 60000, 300000, 900000, 3600000};
    if (s.fetching) return RadioDo::Nothing;
    if (s.drives && _due && !s.awake && now - _offMs >= SETTLE_MS && s.heard && (!s.joined || s.sameChannel) &&
        (!_tries || now - _tryMs >= AGAIN[_tries])) return RadioDo::Fetch;

    if (s.joined) {
        if (s.sameChannel || s.stay) return RadioDo::Nothing;  // live: for good
        return s.nothingMore || now - _joinMs >= VISIT_LONGEST_MS ? RadioDo::Leave : RadioDo::Nothing;
    }
    /* A network that would not have us: again in 30 s, 1, 2, 4, 5 minutes. */
    if (_fails) {
        uint32_t wait = 15000u << _fails;
        if (wait > PARKED_MS) wait = PARKED_MS;
        if (now - _failMs < wait) return RadioDo::Nothing;
    }
    const uint32_t since = now - _visitMs;
    const bool due = !_everJoined || s.sameChannel || _offDue || (s.waiting && since >= EVENT_MS) ||
                     since >= (s.awake ? VISIT_MS : PARKED_MS);
    return due ? RadioDo::Join : RadioDo::Nothing;
}
