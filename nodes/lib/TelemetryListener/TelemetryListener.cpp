/**
 * @file TelemetryListener.cpp
 * @brief See TelemetryListener.h.
 */
#include "TelemetryListener.h"

#include <string.h>

const TelemetryListener::Slot *TelemetryListener::find(uint16_t id) const {
    for (size_t i = 0; i < _n; i++)
        if (_slot[i].id == id) return &_slot[i];
    return nullptr;
}

bool TelemetryListener::ingest(const uint8_t *data, int len, uint32_t nowMs) {
    if (!data || len < (int)TELEMETRY_HEADER_SIZE || len > (int)sizeof(MasterTelemetryPacket)) {
        _bad++;
        return false;
    }
    MasterTelemetryPacket pkt;
    memset(&pkt, 0, sizeof pkt);
    memcpy(&pkt, data, (size_t)len);
    if (!telemetry_packet_valid(&pkt, len)) {
        _bad++;
        return false;
    }
    // Frames lost on the air between two that arrived; a sequence that goes
    // back is the master starting again, not a loss.
    const uint32_t seq = pkt.sequence_id;
    if (_haveSeq && seq > _lastSeq + 1) _gaps += seq - _lastSeq - 1;
    _lastSeq = seq;
    _haveSeq = true;
    for (uint8_t i = 0; i < pkt.metric_count; i++) {
        const uint16_t id = pkt.metrics[i].metric_id;
        Slot *s = const_cast<Slot *>(find(id));
        if (!s) {
            if (_n >= MAX_METRICS) continue;
            s = &_slot[_n++];
            s->id = id;
        }
        s->value = pkt.metrics[i].value;
        s->flags = pkt.metrics[i].flags;
        s->atMs  = nowMs;
    }
    _frames++;
    _lastFrameMs = nowMs;
    _heard = true;
    return true;
}

bool TelemetryListener::get(uint16_t id, float &value, uint32_t nowMs, uint32_t maxAgeMs) const {
    const Slot *s = find(id);
    if (!s || !(s->flags & METRIC_FLAG_VALID) || nowMs - s->atMs > maxAgeMs) return false;
    value = s->value;
    return true;
}

bool TelemetryListener::last(uint16_t id, float &value, uint32_t *atMs) const {
    const Slot *s = find(id);
    if (!s || !(s->flags & METRIC_FLAG_VALID)) return false;
    value = s->value;
    if (atMs) *atMs = s->atMs;
    return true;
}
