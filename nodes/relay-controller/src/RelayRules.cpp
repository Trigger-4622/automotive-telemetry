/**
 * @file RelayRules.cpp
 * @brief See RelayRules.h.
 */
#include "RelayRules.h"

namespace {
bool latch(const RelayCond &c, bool was, float v) {
    if (c.above) return was ? !(v < c.off) : v > c.on;
    return was ? !(v > c.off) : v < c.on;
}
}  // namespace

uint8_t relayEvaluate(const RelayRule &r, RelayState &s, const TelemetryListener &car, uint32_t nowMs) {
    float v[3] = {0, 0, 0}, pv = 0;
    bool known = true;
    for (uint8_t i = 0; i < r.nCond && i < 3; i++) known &= car.get(r.cond[i].metric, v[i], nowMs);
    if (r.kind == RELAY_PWM) known &= car.get(r.pwmMetric, pv, nowMs);
    if (!known) {                               // the safe state, and start again from scratch
        s = RelayState{};
        s.stale = true;
        s.on = r.staleOn;
        return r.staleOn ? 100 : 0;
    }
    if (s.stale) {                              // known again: from scratch, not from the safe state
        s = RelayState{};
        s.stale = false;
    }
    bool all = true;
    for (uint8_t i = 0; i < r.nCond && i < 3; i++) {
        s.latched[i] = latch(r.cond[i], s.latched[i], v[i]);
        all &= s.latched[i];
    }
    switch (r.kind) {
        case RELAY_SWITCH:
            if (all && !s.on) { s.on = true; s.onAt = nowMs; }
            else if (!all && s.on && nowMs - s.onAt >= r.minOnMs) s.on = false;
            return s.on ? 100 : 0;
        case RELAY_PULSE:
            if (all && !s.wasTrue) { s.pulsing = true; s.pulseAt = nowMs; }
            s.wasTrue = all;
            if (s.pulsing && nowMs - s.pulseAt >= r.pulseMs) s.pulsing = false;
            s.on = s.pulsing;
            return s.on ? 100 : 0;
        case RELAY_PWM: {
            if (!all) { s.on = false; return 0; }
            s.on = true;
            const float span = r.pwmTo - r.pwmFrom;
            float f = span != 0 ? (pv - r.pwmFrom) / span : 1.0f;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            return (uint8_t)(r.dutyMin + f * (float)(r.dutyMax - r.dutyMin) + 0.5f);
        }
    }
    return 0;
}
