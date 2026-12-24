/**
 * @file TelemetryStore.cpp
 * @ingroup telemetry
 * @brief Implementation of the smoothed, thread-safe metric cache.
 */
#include "TelemetryStore.h"

TelemetryStore Telemetry;

void TelemetryStore::begin(float emaAlpha, uint32_t staleTimeoutMs) {
    _alpha   = constrain(emaAlpha, 0.01f, 1.0f);
    _staleMs = staleTimeoutMs;
}

TelemetryStore::Slot *TelemetryStore::find(uint16_t id) {
    if (_used && _slots[0].id == id) return &_slots[0];
    for (size_t p = placeOf(id);; p = (p + 1) % PLACES) {     // half of them are free: it ends
        const uint8_t i = _where[p];
        if (!i) return nullptr;
        if (_slots[i].id == id) return &_slots[i];
    }
}

TelemetryStore::Slot *TelemetryStore::findOrAlloc(uint16_t id) {
    Slot *slot = find(id);
    if (slot) return slot;
    if (_used >= MAX_SLOTS) return nullptr;    // every slot in use — ignore extras
    Slot &s = _slots[_used];
    s = Slot{};
    s.used    = true;
    s.id      = id;
    // Unset, so the first valid value seeds the average. Slot{} left
    // it at 0, which made every gauge glide up from zero on first
    // contact: 90 degrees of coolant read 31 at first.
    s.ema     = NAN;
    s.display = NAN;   // first sample() snaps straight to the EMA
    s.peak    = -INFINITY;
    if (_used) {
        size_t p = placeOf(id);
        while (_where[p]) p = (p + 1) % PLACES;
        _where[p] = (uint8_t)_used;
    }
    _used++;
    return &s;
}

void TelemetryStore::ingestRaw(const uint8_t *mac, const uint8_t *data, int len) {
    const MasterTelemetryPacket *pkt =
        reinterpret_cast<const MasterTelemetryPacket *>(data);
    if (!telemetry_packet_valid(pkt, len)) return;

    const uint32_t now = millis();
    bool night = false;

    portENTER_CRITICAL(&_mux);

    if (mac) {
        memcpy(_peerMac, mac, 6);
        _peerKnown = true;
    }

    // ---- link statistics ----------------------------------------------------
    if (_stats.packetsReceived > 0 &&
        pkt->sequence_id > _stats.lastSequenceId + 1) {
        _stats.packetsDropped += pkt->sequence_id - _stats.lastSequenceId - 1;
    }
    if (_stats.packetsReceived && now - _stats.lastRxMs > DRIVE_GAP_MS)
        for (uint16_t i = 0; i < _used; i++) _slots[i].counted = 0;
    _stats.lastSequenceId = pkt->sequence_id;
    _stats.packetsReceived++;
    _stats.lastRxMs = now;
    _windowCount++;
    if (now - _windowStartMs >= 1000) {
        const uint32_t span = now - _windowStartMs;
        _stats.packetsPerSecond = _windowCount * 1000.0f / (float)(span ? span : 1u);
        _windowStartMs = now;
        _windowCount   = 0;
    }
    portEXIT_CRITICAL(&_mux);

    // ---- metric ingestion ---------------------------------------------------
    for (uint8_t i = 0; i < pkt->metric_count; i++) {
        const MetricEntry &e = pkt->metrics[i];
        // Not a number, or infinite: no value at all. An infinity would stick
        // as the peak for good (a peak only rises) and poison the average.
        if (!isfinite(e.value)) continue;
        portENTER_CRITICAL(&_mux);
        Slot *s = findOrAlloc(e.metric_id);
        if (!s) { portEXIT_CRITICAL(&_mux); continue; }

        s->flags        = e.flags;
        s->lastUpdateMs = now;
        s->srcMs        = pkt->timestamp_ms;
        if (e.flags & METRIC_FLAG_VALID) {
            // As a counter: what it went up by, or - lower than it was: begun
            // anew - what it has counted since.
            if (e.value > s->raw)      s->counted += e.value - s->raw;
            else if (e.value < s->raw && e.value > 0) s->counted += e.value;
            s->raw = e.value;
            // Exponential moving average at packet rate
            s->ema = isnan(s->ema) ? e.value
                                   : s->ema + _alpha * (e.value - s->ema);
            if (e.value > s->peak) s->peak = e.value;
            if (e.flags & METRIC_FLAG_NIGHT) night = true;
        }
        portEXIT_CRITICAL(&_mux);
    }
    _night = night;
}

bool TelemetryStore::sample(uint16_t id, float lerpFactor, MetricSample &out, uint8_t tick) {
    bool found = false;

    portENTER_CRITICAL(&_mux);
    const uint32_t now = millis();             // under the lock. Read before it, a packet
                                               // that came in between was "newer than now":
                                               // 49 days old, and the gauge "--" for a tick
    Slot *s = find(id);
    if (s) {
        // Linear interpolation toward the EMA target, one UI tick's worth.
        if (!tick || tick != s->tick) {
            s->tick = tick;
            if (isnan(s->display)) s->display = s->ema;
            else if (s->display != s->ema) s->display += (s->ema - s->display) * lerpFactor;
        }

        out.value = s->display;
        out.raw   = s->raw;
        out.peak  = s->peak;
        out.counted = s->counted;
        out.flags = s->flags;
        out.stale = (now - s->lastUpdateMs) > _staleMs;
        found = true;
    }
    portEXIT_CRITICAL(&_mux);
    return found;
}

bool TelemetryStore::peek(uint16_t id, MetricSample &out) {
    bool found = false;

    portENTER_CRITICAL(&_mux);
    const uint32_t now = millis();             // under the lock. Read before it, a packet
                                               // that came in between was "newer than now":
                                               // 49 days old, and the gauge "--" for a tick
    Slot *s = find(id);
    if (s) {
        out.value = isnan(s->display) ? s->ema : s->display;
        out.raw   = s->raw;
        out.peak  = s->peak;
        out.counted = s->counted;
        out.flags = s->flags;
        out.stale = (now - s->lastUpdateMs) > _staleMs;
        found = true;
    }
    portEXIT_CRITICAL(&_mux);
    return found;
}

bool TelemetryStore::stamped(uint16_t id, float &raw, uint32_t &masterMs) {
    bool ok = false;
    portENTER_CRITICAL(&_mux);
    const uint32_t now = millis();
    Slot *s = find(id);
    if (s && (s->flags & METRIC_FLAG_VALID) && now - s->lastUpdateMs <= _staleMs) {
        raw      = s->raw;
        masterMs = s->srcMs;
        ok = true;
    }
    portEXIT_CRITICAL(&_mux);
    return ok;
}

uint32_t TelemetryStore::ageOf(uint16_t id) {
    uint32_t age = UINT32_MAX;
    portENTER_CRITICAL(&_mux);
    const uint32_t now = millis();
    if (const Slot *s = find(id)) age = now - s->lastUpdateMs;
    portEXIT_CRITICAL(&_mux);
    return age;
}

void TelemetryStore::put(uint16_t id, float value) {
    portENTER_CRITICAL(&_mux);
    if (Slot *s = findOrAlloc(id)) {
        s->flags = METRIC_FLAG_VALID;
        s->lastUpdateMs = millis();
        if (value > s->raw) s->counted += value - s->raw;
        s->raw = s->ema = value;
        if (value > s->peak) s->peak = value;
    }
    portEXIT_CRITICAL(&_mux);
}

size_t TelemetryStore::snapshot(MetricView *out, size_t max) {
    size_t n = 0;
    portENTER_CRITICAL(&_mux);
    const uint32_t now = millis();
    for (uint16_t i = 0; i < _used && n < max; i++) {
        const Slot &s = _slots[i];
        out[n].id    = s.id;
        out[n].raw   = s.raw;
        out[n].peak  = s.peak;
        out[n].flags = s.flags;
        out[n].ageMs = now - s.lastUpdateMs;
        n++;
    }
    portEXIT_CRITICAL(&_mux);
    return n;
}

void TelemetryStore::resetPeaks() {
    portENTER_CRITICAL(&_mux);
    for (uint16_t i = 0; i < _used; i++) _slots[i].peak = _slots[i].raw;
    portEXIT_CRITICAL(&_mux);
}

bool TelemetryStore::linkUp() const {
    const uint32_t at = _stats.lastRxMs;       // the stamp, then the clock
    return _stats.packetsReceived > 0 && millis() - at < _staleMs;
}

String TelemetryStore::peerMac() {
    uint8_t m[6];
    bool known;
    portENTER_CRITICAL(&_mux);
    known = _peerKnown;
    memcpy(m, _peerMac, 6);
    portEXIT_CRITICAL(&_mux);

    if (!known) return String();
    char buf[18];
    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
             m[0], m[1], m[2], m[3], m[4], m[5]);
    return String(buf);
}

LinkStats TelemetryStore::stats() {
    portENTER_CRITICAL(&_mux);
    LinkStats copy = _stats;
    portEXIT_CRITICAL(&_mux);
    return copy;
}
