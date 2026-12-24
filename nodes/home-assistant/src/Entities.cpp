/**
 * @file Entities.cpp
 * @brief See Entities.h. The one file of the project with DtcText.h.
 */
#include "Entities.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "DtcText.h"
#include "SelfTests.h"
#include "Texts.h"

const Row *catalogueFind(uint16_t id) {
    size_t lo = 0, hi = CATALOGUE_N;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (CATALOGUE[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < CATALOGUE_N && CATALOGUE[lo].id == id ? &CATALOGUE[lo] : nullptr;
}

const char *const BOOK_EVENT_NAMES[EV_TYPES] = {
    "", "drive_started", "drive_finished", "refuelled", "trouble_code", "codes_cleared",
    "check_engine_on", "check_engine_off", "misfire", "overheating", "self_tests_done"
};

uint16_t sameValueAs(uint16_t id) { return id == METRIC_ID_SSM_ODOMETER ? METRIC_ID_ODOMETER : id; }

const Row &rowOf(uint16_t id, const Names &n, MadeRow &made) {
    const Row *r = catalogueFind(id);
    const char *given = id >= 0x3000 && n.extraName ? n.extraName(id) : nullptr;
    if (r && !(given && *given)) return *r;
    made.row = Row{id, Kind::Number, Group::Extra, Pace::Fast, 2, 0, 'm', 0.01f, made.object, made.name, "", "", "", nullptr};
    snprintf(made.object, sizeof made.object, "extra_%04x", id);
    if (given && *given) snprintf(made.name, sizeof made.name, "%s", given);
    else                 snprintf(made.name, sizeof made.name, "Value 0x%04X", id);
    return made.row;
}

namespace {
const char *component(Kind k) {
    switch (k) {
        case Kind::Binary:    return "binary_sensor";
        case Kind::Tracker:   return "device_tracker";
        case Kind::Picture:   return "image";
        case Kind::Event:     return "event";
        case Kind::SetNumber: return "number";
        case Kind::Button:    return "button";
        default:              return "sensor";
    }
}
struct GroupName { const char *id, *name; };
const GroupName GROUPS[(size_t)Group::COUNT] = {
    {"", ""}, {"_engine", " engine"}, {"_gearbox", " gearbox"}, {"_chassis", " chassis"}, {"_body", " body"},
    {"_health", " health"}, {"_drives", " drives"}, {"_link", " link"}, {"_extra", " extra signals"}
};
const char *const LEVERS[] = {"P", "R", "N", "D", "M", "S", "L", "B", "1", "2", "3", "4"};
const char *const GEARS[] = {"R", "N", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10"};
const char *const STATUS[] = {"Driving", "Engine on", "Ignition on", "Parked", "Away"};

template <size_t N> void options(TextOut &o, const char *const (&list)[N]) {
    o.add(",\"ops\":[");
    for (size_t i = 0; i < N; i++) { if (i) o.add(","); o.quoted(list[i]); }
    o.add("]");
}
template <size_t N> bool among(const char *t, const char *const (&list)[N]) {
    for (const char *s : list) if (!strcmp(s, t)) return true;
    return false;
}
int minutes(uint32_t ms) { return (int)((ms + 30000) / 60000); }
bool per100(float litres, float km, float least, char *out, size_t cap) {
    return km >= least && numberText(litres / km * 100.0f, 1, out, cap);
}
}  // namespace

bool entityConfig(const Row &r, const Names &n, char *topic, size_t tcap, char *json, size_t jcap) {
    const char *comp = component(r.kind);
    TextOut t(topic, tcap), o(json, jcap);
    t.add("homeassistant/%s/%s/%s/config", comp, n.node, r.object);
    // "~" is the topic everything of this node starts with; the short keys are Home Assistant's own.
    o.add("{\"~\":\"cartelem/%s\",\"name\":", n.node).quoted(r.name);
    o.add(",\"uniq_id\":\"cartelem_%s_%s\"", n.node, r.object);
    // The entity's id, for old and new versions (object_id goes in 2026.4).
    o.add(",\"obj_id\":\"%s_%s\",\"def_ent_id\":\"%s.%s_%s\"", n.node, r.object, comp, n.node, r.object);
    if (*r.icon) o.add(",\"ic\":\"%s\"", r.icon);
    const char *unit = !strcmp(r.unit, "*") ? n.currency : r.unit;
    switch (r.kind) {
        case Kind::Tracker:
            o.add(",\"stat_t\":\"~/link\",\"val_tpl\":\"{{value_json.car}}\",\"src_type\":\"router\"");
            break;
        case Kind::Picture:
            o.add(",\"img_t\":\"~/%s\",\"cont_type\":\"image/svg+xml\"", r.object);
            break;
        case Kind::Event:
            o.add(",\"stat_t\":\"~/%s\",\"evt_typ\":[", r.object);
            for (int i = 1; i < EV_TYPES; i++) o.add("%s\"%s\"", i > 1 ? "," : "", BOOK_EVENT_NAMES[i]);
            o.add("]");
            break;
        case Kind::Button:
            o.add(",\"cmd_t\":\"~/set/%s\"", r.object);
            break;
        case Kind::SetNumber:
            o.add(",\"cmd_t\":\"~/set/%s\",\"stat_t\":\"~/%s\",\"ret\":true,\"mode\":\"box\"", r.object, r.object);
            if (r.id == OWN_SET_PRICE)     o.add(",\"min\":0,\"max\":1000,\"step\":0.001");
            else if (r.id == OWN_SET_TANK) o.add(",\"min\":10,\"max\":200,\"step\":1");
            else                           o.add(",\"min\":1,\"max\":60,\"step\":1");
            break;
        default:
            if (r.id == OWN_NODE) o.add(",\"stat_t\":\"~/link\",\"val_tpl\":\"{{'ON' if value_json.node=='online' else 'OFF'}}\"");
            else                  o.add(",\"stat_t\":\"~/%s\"", r.object);
            break;
    }
    if (*unit) o.add(",\"unit_of_meas\":").quoted(unit);
    if (*r.deviceClass) o.add(",\"dev_cla\":\"%s\"", r.deviceClass);
    if (r.kind == Kind::Number) {
        if (r.history) o.add(",\"stat_cla\":\"%s\"", r.history == 'i' ? "total_increasing" : r.history == 't' ? "total" : "measurement");
        if (r.group != Group::Extra) o.add(",\"sug_dsp_prc\":%u", r.decimals);
    }
    if (r.kind == Kind::Texts) {
        o.add(",\"dev_cla\":\"enum\",\"ops\":[");
        for (const ValueText *v = r.texts; v && v->text; v++) { if (v != r.texts) o.add(","); o.quoted(v->text); }
        o.add("]");
    }
    if (r.kind == Kind::Lever) { o.add(",\"dev_cla\":\"enum\""); options(o, LEVERS); }
    if (r.kind == Kind::Gear)  { o.add(",\"dev_cla\":\"enum\""); options(o, GEARS); }
    if (r.id == OWN_STATUS)    options(o, STATUS);
    if (r.id == METRIC_ID_DTC_TOTAL || r.id == OWN_DRIVES) o.add(",\"json_attr_t\":\"~/%s/attributes\"", r.object);
    if (r.flags & ROW_DIAG)   o.add(",\"ent_cat\":\"diagnostic\"");
    if (r.flags & ROW_CONFIG) o.add(",\"ent_cat\":\"config\"");
    // Live values are greyed out with the car off, the node's own with the node away.
    if (r.id < OWN_FIRST && !(r.flags & ROW_KEPT))                   o.add(",\"avty_t\":\"~/link\",\"avty_tpl\":\"{{value_json.live}}\"");
    else if (r.group == Group::Link && r.id != OWN_NODE && r.id != OWN_UPDATED)
        o.add(",\"avty_t\":\"~/link\",\"avty_tpl\":\"{{value_json.node}}\"");
    const GroupName &g = GROUPS[(size_t)r.group];
    char name[64];
    snprintf(name, sizeof name, "%s%s", n.device, g.name);
    o.add(",\"dev\":{\"ids\":\"cartelem_%s%s\",\"name\":", n.node, g.id).quoted(name);
    o.add(",\"mf\":\"automotive-telemetry\"");
    if (r.group == Group::Link) {
        o.add(",\"mdl\":\"Home Assistant node\",\"sw\":").quoted(n.version);
        if (*n.page) o.add(",\"cu\":").quoted(n.page);
    }
    if (*g.id) o.add(",\"via_device\":\"cartelem_%s\"", n.node);
    o.add("},\"o\":{\"name\":\"automotive-telemetry\",\"sw\":").quoted(n.version).add("}}");
    return t.ok() && o.ok();
}

bool valueText(const Row &r, float v, char *out, size_t cap) {
    if (!isfinite(v)) return false;
    switch (r.kind) {
        case Kind::Binary:
            snprintf(out, cap, "%s", v != 0.0f ? "ON" : "OFF");
            return true;
        case Kind::Texts: {
            const int k = (int)lroundf(v);
            for (const ValueText *t = r.texts; t && t->text; t++)
                if (t->value == k) { snprintf(out, cap, "%s", t->text); return true; }
            return false;
        }
        case Kind::Lever:
            if (v < 33 || v > 126) return false;
            snprintf(out, cap, "%c", (char)lroundf(v));
            return among(out, LEVERS);
        case Kind::Gear: {
            const int k = (int)lroundf(v);
            if (k < -1 || k > 10) return false;
            if (k == -1) snprintf(out, cap, "R");
            else if (!k) snprintf(out, cap, "N");
            else         snprintf(out, cap, "%d", k);
            return true;
        }
        case Kind::Number:
            return numberText(v, r.decimals, out, cap, r.group == Group::Extra);
        default:
            return false;
    }
}

bool ownWanted(const Row &r, const NodeFigures &f) {
    return strcmp(r.unit, "*") || f.price > 0 || r.id == OWN_SET_PRICE;
}

bool ownText(const Row &r, const LogBook &book, const NodeFigures &f, const Names &n, uint32_t now, char *out, size_t cap) {
    const BookState &s = book.state();
    const CarNow &c = book.car();
    const Drive &d = s.now;
    const bool some = d.engineMs > 0 || d.km > 0;                       // there has been a drive
    const bool fuel = some && (d.flags & Drive::FUEL_KNOWN) && !(d.flags & Drive::BLIND);
    const bool heardAll = some && !(d.flags & Drive::BLIND);
    auto num = [&](double v, bool known = true) { return known && numberText((float)v, r.decimals, out, cap); };
    auto when = [&](const Stamp &t) { return timeText(t.at, out, cap); };
    auto yes = [&](bool on) { snprintf(out, cap, "%s", on ? "ON" : "OFF"); return true; };
    auto text = [&](const char *t) { snprintf(out, cap, "%s", t); return *t != '\0'; };
    switch (r.id) {
        case OWN_STATUS:
            return text(c.engine && c.heard ? (c.moving ? STATUS[0] : STATUS[1]) : c.awake ? STATUS[2]
                        : s.home ? STATUS[3] : STATUS[4]);
        case OWN_AWAKE:         return yes(c.awake);
        case OWN_ENGINE:        return yes(c.engine);
        case OWN_MOVING:        return yes(c.moving);
        case OWN_ENGINE_SINCE:  return when(s.engineAt);
        case OWN_ENGINE_MIN:    return c.engine && s.engineAt.ms ? num((now - s.engineAt.ms) / 60000) : num(0, !c.engine);
        case OWN_PARKED_SINCE:  return !c.engine && when(s.parkedAt);
        case OWN_LEFT:          return when(s.leftAt);
        case OWN_ARRIVED:       return when(s.arrivedAt);
        case OWN_HEARD:         return when(s.heardAt);
        case OWN_CODES_TEXT:    if (!s.codesKnown) return false; codesText(s, out, cap); return true;
        case OWN_TESTS_TEXT:    if (!s.tests) return false; testsText(s.tests, out, cap); return true;
        case OWN_TESTS_LEFT:    return num(selfTestsOpen(s.tests), s.tests != 0);

        case OWN_DRIVE_START:   return some && when(d.started);
        case OWN_DRIVE_END:     return some && !s.driving && when(d.ended);
        case OWN_DRIVE_KM:      return num(d.km, some);
        case OWN_DRIVE_MIN:     return num(minutes(d.engineMs), some);
        case OWN_DRIVE_MOVING:  return num(minutes(d.movingMs), heardAll);
        case OWN_DRIVE_STANDING:return num(minutes(d.engineMs > d.movingMs ? d.engineMs - d.movingMs : 0), heardAll);
        case OWN_DRIVE_L:       return num(d.litres, fuel);
        case OWN_DRIVE_AVG:     return fuel && per100(d.litres, d.km, 0.3f, out, cap);
        case OWN_DRIVE_COST:    return num(d.cost, fuel);
        case OWN_DRIVE_KMH:     return num(d.engineMs ? d.km / (d.engineMs / 3600000.0f) : 0, heardAll && d.engineMs > 30000);
        case OWN_DRIVE_TOP:     return num(d.topKmh, heardAll);
        case OWN_DRIVE_RPM:     return num(d.topRpm, heardAll && d.topRpm);
        case OWN_DRIVE_COOLANT: return num(d.hotCoolant, some && d.hotCoolant > -99);
        case OWN_DRIVE_GEARBOX: return num(d.hotGearbox, some && d.hotGearbox > -99);
        case OWN_DRIVE_VOLT:    return num(d.lowVolt, some && d.lowVolt > 0);
        case OWN_DRIVE_BRAKES:  return num(d.brakes, heardAll && (d.flags & Drive::G_KNOWN));
        case OWN_DRIVE_STARTS:  return num(d.starts, heardAll && (d.flags & Drive::G_KNOWN));
        case OWN_DRIVE_CORNERS: return num(d.corners, heardAll && (d.flags & Drive::G_KNOWN));
        case OWN_DRIVE_G:       return num(d.topG, heardAll && (d.flags & Drive::G_KNOWN));
        case OWN_DRIVE_MISFIRES:return num(d.misfires, heardAll && (d.flags & Drive::MISFIRE_KNOWN));
        case OWN_DRIVE_KNOCK:   return num(-d.knock, heardAll && (d.flags & Drive::KNOCK_KNOWN));
        case OWN_DRIVE_COAST:   return num(d.movingMs ? 100.0f * d.coastMs / d.movingMs : 0, heardAll && d.movingMs > 60000);
        case OWN_DRIVE_WARMUP:  return num(minutes(d.warmMs), heardAll && d.hotCoolant > -99);

        case OWN_DRIVES:        return num(s.drives);
        case OWN_KM:            return num(s.km);
        case OWN_LITRES:        return num(s.litres);
        case OWN_COST:          return num(s.cost);
        case OWN_ENGINE_H:      return num(s.engineS / 3600.0);
        case OWN_IDLE_H:        return num(s.idleS / 3600.0);
        case OWN_STARTS:        return num(s.starts);
        case OWN_CO2:           return num(s.litres * (double)LogBook::CO2_PER_LITRE);

        case OWN_TANK_LEFT:     return num(s.tankL, s.tankL >= 0);
        case OWN_RANGE:         return num(book.rangeKm(), s.tankL >= 0);
        case OWN_TANK_KM:       return num(s.tankKm);
        case OWN_TANK_USED:     return num(s.tankUsed);
        case OWN_TANK_AVG:      return per100(s.tankUsed, s.tankKm, 2, out, cap);
        case OWN_TANK_COST:     return num(s.tankCost);
        case OWN_FILLED_AT:     return s.filledL > 0 && when(s.filledAt);
        case OWN_FILLED_L:      return num(s.filledL, s.filledL > 0);
        case OWN_LAST_TANK_KM:  return num(s.prevTankKm, s.prevTankKm > 0);
        case OWN_LAST_TANK_AVG: return per100(s.prevTankUsed, s.prevTankKm, 2, out, cap);
        case OWN_LAST_TANK_KNOCK: return num(-s.prevTankKnock, s.prevTankKm > 0);

        case OWN_TRIP_KM:       return num(s.tripKm);
        case OWN_TRIP_L:        return num(s.tripL);
        case OWN_TRIP_AVG:      return per100(s.tripL, s.tripKm, 0.3f, out, cap);
        case OWN_TRIP_MIN:      return num(s.tripS / 60);
        case OWN_TRIP_SINCE:    return when(s.tripSince);

        case OWN_SAME_CHANNEL:  return yes(f.sameChannel);
        case OWN_SIGNAL:        return num(f.carSignal, f.carSignal != 0 && c.heard);
        case OWN_FRAMES:        return num(f.frames);
        case OWN_LOST:          return num(f.lost);
        case OWN_VALUES:        return num(f.values);
        case OWN_WIFI:          return num(f.wifi, f.wifi != 0);
        case OWN_STARTED:       return timeText(f.startedAt, out, cap);
        case OWN_UPDATED:       return timeText(f.now, out, cap);
        case OWN_IP:            return text(f.ip);
        case OWN_HEAP:          return num(f.heapKb, f.heapKb > 0);
        case OWN_VERSION:       return text(n.version);
        case OWN_WAITING:       return num(s.eventCount);
        case OWN_SET_PRICE:     return num(f.price);
        case OWN_SET_TANK:      return num(f.tankLitres);
        case OWN_SET_PACE:      return num(f.paceS);
        default:                return false;
    }
}

void linkText(bool node, bool live, bool home, char *out, size_t cap) {
    snprintf(out, cap, "{\"node\":\"%s\",\"live\":\"%s\",\"car\":\"%s\"}", node ? "online" : "offline",
             node && live ? "online" : "offline", !node ? "None" : home ? "home" : "not_home");
}

namespace {
void codeParts(uint32_t packed, char code[6], char *name, size_t cap, uint8_t &kind, uint8_t &module) {
    uint16_t raw;
    dtcUnpack((float)packed, raw, kind, module);
    dtcCode(raw, code);
    snprintf(name, cap, "%s", dtcText(raw));
}
void codeJson(TextOut &o, uint32_t packed) {
    char code[6], name[96];
    uint8_t kind, module;
    codeParts(packed, code, name, sizeof name, kind, module);
    o.add("\"code\":\"%s\",\"name\":", code).quoted(name);
    o.add(",\"computer\":\"%s\",\"kind\":\"%s\"", dtcModuleName(module), DTC_KIND_NAME[kind < 3 ? kind : 0]);
}
}  // namespace

void codesText(const BookState &s, char *out, size_t cap) {
    TextOut o(out, cap);
    for (uint8_t i = 0; i < s.codes; i++) {
        char code[6], name[96];
        uint8_t kind, module;
        codeParts(s.code[i], code, name, sizeof name, kind, module);
        o.add("%s%s", i ? ", " : "", code);
    }
    if (!s.codes) o.add("No codes");
}

void testsText(uint32_t tests, char *out, size_t cap) {
    TextOut o(out, cap);
    const int there = selfTestsThere(tests), open = selfTestsOpen(tests);
    if (!open) { o.add("All %d done", there); return; }
    o.add("%d of %d done, open: ", there - open, there);
    const char *between = "";
    for (int i = 0; i < SELF_TESTS; i++) {
        if (!selfTestOpen(i, tests)) continue;
        o.add("%s%s", between, selfTest(i, tests).name);
        between = ", ";
    }
}

bool codesAttributes(const BookState &s, char *out, size_t cap) {
    TextOut o(out, cap);
    o.add("{\"codes\":[");
    for (uint8_t i = 0; i < s.codes; i++) {
        o.add("%s{", i ? "," : "");
        codeJson(o, s.code[i]);
        o.add("}");
    }
    o.add("]}");
    return o.ok();
}

bool driveJson(const Drive &d, char *out, size_t cap) {
    TextOut o(out, cap);
    char t[32];
    const bool all = !(d.flags & Drive::BLIND);
    o.add("{\"start\":");
    if (timeText(d.started.at, t, sizeof t)) o.quoted(t); else o.add("null");
    o.add(",\"end\":");
    if (timeText(d.ended.at, t, sizeof t)) o.quoted(t); else o.add("null");
    o.add(",\"km\":%.1f,\"minutes\":%d", (double)d.km, minutes(d.engineMs));
    if (all) o.add(",\"standing\":%d,\"top_speed\":%.0f", minutes(d.engineMs > d.movingMs ? d.engineMs - d.movingMs : 0), (double)d.topKmh);
    if (all && (d.flags & Drive::FUEL_KNOWN)) {
        o.add(",\"litres\":%.2f", (double)d.litres);
        if (d.km >= 0.3f) o.add(",\"average\":%.1f", (double)(d.litres / d.km * 100.0f));
        if (d.cost > 0) o.add(",\"cost\":%.2f", (double)d.cost);
    }
    if (all && (d.flags & Drive::MISFIRE_KNOWN)) o.add(",\"misfires\":%u", d.misfires);
    o.add("}");
    return o.ok();
}

bool eventText(const BookEvent &e, char *out, size_t cap) {
    if (e.type == EV_NONE || e.type >= EV_TYPES) return false;
    TextOut o(out, cap);
    char t[32];
    o.add("{\"event_type\":\"%s\"", BOOK_EVENT_NAMES[e.type]);
    if (timeText(e.at.at, t, sizeof t)) o.add(",\"at\":\"%s\"", t);
    switch (e.type) {
        case EV_DRIVE_FINISHED:
            o.add(",\"km\":%.1f,\"minutes\":%.0f,\"top_speed\":%.0f", (double)e.a, (double)e.b, (double)e.d);
            if (e.c > 0) {
                o.add(",\"litres\":%.2f", (double)e.c);
                if (e.a >= 0.3f) o.add(",\"average\":%.1f", (double)(e.c / e.a * 100.0f));
            }
            break;
        case EV_REFUELLED:
            o.add(",\"litres\":%.0f,\"tank_before_km\":%.0f", (double)e.a, (double)e.b);
            if (e.c > 0) o.add(",\"tank_before_average\":%.1f", (double)e.c);
            break;
        case EV_TROUBLE_CODE:
            o.add(",");
            codeJson(o, e.code);
            break;
        case EV_CODES_CLEARED:
            o.add(",\"there_were\":%.0f", (double)e.a);
            break;
        case EV_MISFIRE:
            o.add(",\"cylinder\":%.0f,\"this_drive\":%.0f,\"rpm\":%.0f,\"speed\":%.0f", (double)e.a, (double)e.b, (double)e.c, (double)e.d);
            break;
        case EV_OVERHEATING:
            o.add(",\"coolant\":%.0f", (double)e.a);
            break;
        case EV_TESTS_DONE:
            o.add(",\"tests\":%.0f", (double)e.a);
            break;
        default: break;
    }
    o.add("}");
    return o.ok();
}

uint16_t commandOf(const char *node, const char *topic, const char *text, float &value) {
    char start[64];
    snprintf(start, sizeof start, "cartelem/%s/set/", node);
    const size_t len = strlen(start);
    if (strncmp(topic, start, len)) return 0;
    for (size_t i = 0; i < OWN_N; i++) {
        const Row &r = OWN[i];
        if (strcmp(topic + len, r.object)) continue;
        if (r.kind == Kind::Button) { value = 1; return r.id; }
        if (r.kind != Kind::SetNumber) return 0;
        char *end = nullptr;
        value = strtof(text, &end);
        if (end == text || !isfinite(value)) return 0;
        const float lo = r.id == OWN_SET_PRICE ? 0 : r.id == OWN_SET_TANK ? 10 : 1;
        const float hi = r.id == OWN_SET_PRICE ? 1000 : r.id == OWN_SET_TANK ? 200 : 60;
        return value >= lo && value <= hi ? r.id : 0;
    }
    return 0;
}
