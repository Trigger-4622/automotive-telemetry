/**
 * @file HomePublish.cpp
 * @brief See HomePublish.h. The one file of the project with DtcText.h.
 */
#include "HomePublish.h"

#include <stdio.h>
#include <string.h>

#include "DtcText.h"

/* What a parked car is worth knowing at home. The odometer is OBD-II's
 * (PID A6) or, on a Subaru, SSM2's. */
const HomeSensor HOME_SENSORS[] = {
    { METRIC_ID_FUEL_LEVEL,   0, "fuel",       "Fuel level",         "%",    "",            "measurement",      0, false },
    { METRIC_ID_BATT_VOLTAGE, 0, "battery",    "Battery",            "V",    "voltage",     "measurement",      2, false },
    { METRIC_ID_COOLANT_TEMP, 0, "coolant",    "Coolant",            "°C",   "temperature", "measurement",      0, false },
    { METRIC_ID_AMBIENT_TEMP, 0, "outside",    "Outside",            "°C",   "temperature", "measurement",      0, false },
    { METRIC_ID_ODOMETER, METRIC_ID_SSM_ODOMETER,
                                 "odometer",   "Odometer",           "km",   "distance",    "total_increasing", 0, false },
    { METRIC_ID_SERVICE_KM,   0, "oil_due",    "Oil change due in",  "km",   "distance",    "measurement",      0, false },
    { METRIC_ID_DTC_TOTAL,    0, "codes",      "Trouble codes",      "",     "",            "measurement",      0, false },
    { METRIC_ID_MIL,          0, "mil",        "Check engine light", "",     "problem",     "",                 0, true  },
    { METRIC_ID_DOOR_OPEN,    0, "door",       "Door open",          "",     "door",        "",                 0, true  },
};
const size_t HOME_SENSOR_COUNT = sizeof(HOME_SENSORS) / sizeof(HOME_SENSORS[0]);

void homeDiscovery(const HomeSensor &s, const char *node, const char *device,
                   char *topic, size_t tlen, char *payload, size_t plen) {
    snprintf(topic, tlen, "homeassistant/%s/%s/%s/config", s.binary ? "binary_sensor" : "sensor", node, s.object);
    char extra[256] = "";
    size_t n = 0;
    if (*s.unit)        n += (size_t)snprintf(extra + n, sizeof extra - n, "\"unit_of_measurement\":\"%s\",", s.unit);
    if (*s.deviceClass && n < sizeof extra)
        n += (size_t)snprintf(extra + n, sizeof extra - n, "\"device_class\":\"%s\",", s.deviceClass);
    if (*s.stateClass && n < sizeof extra)
        n += (size_t)snprintf(extra + n, sizeof extra - n, "\"state_class\":\"%s\",", s.stateClass);
    if (s.binary && n < sizeof extra)
        n += (size_t)snprintf(extra + n, sizeof extra - n, "\"payload_on\":\"ON\",\"payload_off\":\"OFF\",");
    if (s.metric == METRIC_ID_DTC_TOTAL && n < sizeof extra)
        snprintf(extra + n, sizeof extra - n, "\"json_attributes_topic\":\"cartelem/%s/codes/attributes\",", node);
    snprintf(payload, plen,
             "{\"name\":\"%s\",\"unique_id\":\"cartelem_%s_%s\",\"state_topic\":\"cartelem/%s/%s\","
             "\"availability_topic\":\"cartelem/%s/status\",%s"
             "\"device\":{\"identifiers\":[\"cartelem_%s\"],\"name\":\"%s\","
             "\"manufacturer\":\"automotive-telemetry\",\"model\":\"home-station\"}}",
             s.name, node, s.object, node, s.object, node, extra, node, device);
}

bool homeState(const HomeSensor &s, const TelemetryListener &car, const char *node,
               char *topic, size_t tlen, char *value, size_t vlen) {
    float v = 0;
    if (!s.metric || !(car.last(s.metric, v) || (s.alt && car.last(s.alt, v)))) return false;
    snprintf(topic, tlen, "cartelem/%s/%s", node, s.object);
    if (s.binary) snprintf(value, vlen, "%s", v != 0.0f ? "ON" : "OFF");
    else          snprintf(value, vlen, "%.*f", (int)s.decimals, (double)v);
    return true;
}

size_t homeCodes(const TelemetryListener &car, char *out, size_t len) {
    size_t n = (size_t)snprintf(out, len, "{\"codes\":[");
    float total = 0;
    const int count = car.last(METRIC_ID_DTC_TOTAL, total) ? (int)(total + 0.5f) : 0;
    bool first = true;
    for (int i = 0; i < count && i < 8 && n < len; i++) {
        float v = 0;
        if (!car.last((uint16_t)(METRIC_ID_DTC_1 + i), v) || v <= 0) continue;
        uint16_t raw; uint8_t kind, module;
        dtcUnpack(v, raw, kind, module);
        char code[6];
        dtcCode(raw, code);
        char name[96];
        snprintf(name, sizeof name, "%s", dtcText(raw));
        for (char *c = name; *c; c++) if (*c == '"' || *c == '\\') *c = '\'';
        n += (size_t)snprintf(out + n, len - n, "%s{\"code\":\"%s\",\"name\":\"%s\",\"computer\":\"%s\",\"kind\":\"%s\"}",
                              first ? "" : ",", code, name, dtcModuleName(module), DTC_KIND_NAME[kind < 3 ? kind : 0]);
        first = false;
    }
    if (n < len) n += (size_t)snprintf(out + n, len - n, "]}");
    return n < len ? n : len - 1;
}

uint32_t homeAlertSig(const TelemetryListener &car, float fuelLowPct) {
    uint32_t h = 2166136261u;
    auto mix = [&h](uint32_t x) { for (int i = 0; i < 4; i++) { h ^= (x >> (8 * i)) & 0xFF; h *= 16777619u; } };
    float v = 0;
    mix(car.last(METRIC_ID_MIL, v) && v != 0.0f ? 1 : 0);
    const int count = car.last(METRIC_ID_DTC_TOTAL, v) ? (int)(v + 0.5f) : 0;
    mix((uint32_t)count);
    for (int i = 0; i < count && i < 8; i++)
        mix(car.last((uint16_t)(METRIC_ID_DTC_1 + i), v) ? (uint32_t)(v + 0.5f) : 0);
    mix(car.last(METRIC_ID_FUEL_LEVEL, v) && v < fuelLowPct ? 1 : 0);
    return h;
}

HomeWhy homeDue(HomePlan &p, const TelemetryListener &car, uint32_t nowMs, const HomeTiming &t) {
    if (!car.heard()) return HOME_NOT_NOW;                       // nothing to tell yet
    if (!p.everPublished)                                        // the first: at once
        return car.heardWithin(nowMs, t.quietMs) ? HOME_PERIODIC : HOME_PARKED;
    const uint32_t since = nowMs - p.lastPublishMs;
    const bool alert = homeAlertSig(car, t.fuelLowPct) != p.alertSig;
    if (p.sameChannel) {                                         // on the car's channel all along
        if (alert && since >= 5000) return HOME_ALERT;
        return since >= t.sameChannelMs ? HOME_PERIODIC : HOME_NOT_NOW;
    }
    if (!car.heardWithin(nowMs, t.quietMs)) {                    // parked: this stop's values, once
        if (!p.parkedDone) return HOME_PARKED;
        return (alert && since >= t.alertMs) ? HOME_ALERT : HOME_NOT_NOW;
    }
    p.parkedDone = false;                                        // driving: the next stop goes out
    if (alert && since >= t.alertMs) return HOME_ALERT;
    return since >= t.drivingMs ? HOME_PERIODIC : HOME_NOT_NOW;
}

void homePublished(HomePlan &p, const TelemetryListener &car, uint32_t nowMs, const HomeTiming &t) {
    p.everPublished = true;
    p.lastPublishMs = nowMs;
    p.alertSig = homeAlertSig(car, t.fuelLowPct);
    if (!car.heardWithin(nowMs, t.quietMs)) p.parkedDone = true;
}
