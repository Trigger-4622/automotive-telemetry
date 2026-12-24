/** @file Settings.cpp  See Settings.h. */
#include "Settings.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
const char *const KEYS[] = {"wifi", "wifi_pass", "broker", "port", "user", "pass", "device", "node", "drives", "channel",
                            "master", "price", "currency", "tank", "pace", "page_pass"};
constexpr size_t KEYS_N = sizeof KEYS / sizeof KEYS[0];

template <size_t N> bool text(char (&to)[N], const char *v, size_t least = 0) {
    const size_t n = strlen(v);
    if (n >= N || n < least) return false;
    memcpy(to, v, n + 1);
    return true;
}
bool number(const char *v, double lo, double hi, double &out) {
    char *end = nullptr;
    out = strtod(v, &end);
    while (end && *end == ' ') end++;
    return end != v && end && !*end && isfinite(out) && out >= lo && out <= hi;
}
bool macText(const char *v) {
    for (int i = 0; i < 17; i++) if (i % 3 == 2 ? v[i] != ':' : !isxdigit((unsigned char)v[i])) return false;
    return v[17] == '\0';
}
}  // namespace

const char *Settings::extraName(uint16_t id) const {
    for (const ExtraName &e : extra) if (e.id == id && e.name[0]) return e.name;
    return nullptr;
}

bool Settings::setExtra(uint16_t id, const char *name) {
    ExtraName *free = nullptr;
    for (ExtraName &e : extra) {
        if (e.id == id) { free = &e; break; }
        if (!e.id && !free) free = &e;
    }
    if (!free) return false;
    if (!*name) { *free = ExtraName(); return true; }
    free->id = id;
    size_t n = strlen(name);
    if (n >= sizeof free->name) {                              // cut between letters, not inside one (UTF-8)
        n = sizeof free->name - 1;
        while (n && ((uint8_t)name[n] & 0xC0) == 0x80) n--;
    }
    memcpy(free->name, name, n);
    free->name[n] = '\0';
    return true;
}

bool Settings::set(const char *key, const char *v) {
    double d;
    if (!strncmp(key, "name_", 5)) {                           // name_3013=Engine running
        const long id = strtol(key + 5, nullptr, 16);
        return id >= 0x3000 && id <= 0xEFFF && setExtra((uint16_t)id, v);
    }
    if (!strcmp(key, "wifi"))      return text(wifi, v);
    if (!strcmp(key, "wifi_pass")) return text(wifiPass, v);
    if (!strcmp(key, "broker"))    return text(broker, v);
    if (!strcmp(key, "user"))      return text(user, v);
    if (!strcmp(key, "pass"))      return text(pass, v);
    if (!strcmp(key, "device"))    return text(device, v, 1);
    if (!strcmp(key, "page_pass")) return text(pagePass, v);
    if (!strcmp(key, "currency"))  return text(currency, v);
    if (!strcmp(key, "node")) {
        for (const char *c = v; *c; c++) if (!(islower((unsigned char)*c) || isdigit((unsigned char)*c) || *c == '_')) return false;
        return text(node, v, 1);
    }
    if (!strcmp(key, "master")) {
        if (*v && !macText(v)) return false;
        return text(master, v);
    }
    if (!strcmp(key, "port"))    { if (!number(v, 1, 65535, d)) return false; port = (uint16_t)d; return true; }
    if (!strcmp(key, "drives"))  { if (!number(v, 0, 1, d)) return false; drives = (uint8_t)d; return true; }
    if (!strcmp(key, "channel")) { if (!number(v, 0, 13, d)) return false; channel = (uint8_t)d; return true; }
    if (!strcmp(key, "price"))   { if (!number(v, 0, 1000, d)) return false; price = (float)d; return true; }
    if (!strcmp(key, "tank"))    { if (!number(v, 10, 200, d)) return false; tankLitres = (float)d; return true; }
    if (!strcmp(key, "pace"))    { if (!number(v, 1, 60, d)) return false; paceS = (uint8_t)d; return true; }
    return false;
}

bool Settings::get(size_t i, const char *&key, char *out, size_t cap) const {
    if (i >= KEYS_N) return false;
    key = KEYS[i];
    switch (i) {
        case 0:  snprintf(out, cap, "%s", wifi); break;
        case 1:  snprintf(out, cap, "%s", wifiPass); break;
        case 2:  snprintf(out, cap, "%s", broker); break;
        case 3:  snprintf(out, cap, "%u", port); break;
        case 4:  snprintf(out, cap, "%s", user); break;
        case 5:  snprintf(out, cap, "%s", pass); break;
        case 6:  snprintf(out, cap, "%s", device); break;
        case 7:  snprintf(out, cap, "%s", node); break;
        case 8:  snprintf(out, cap, "%u", drives); break;
        case 9:  snprintf(out, cap, "%u", channel); break;
        case 10: snprintf(out, cap, "%s", master); break;
        case 11: snprintf(out, cap, "%.3f", (double)price); break;
        case 12: snprintf(out, cap, "%s", currency); break;
        case 13: snprintf(out, cap, "%.0f", (double)tankLitres); break;
        case 14: snprintf(out, cap, "%u", paceS); break;
        default: snprintf(out, cap, "%s", pagePass); break;
    }
    return true;
}

size_t Settings::save(char *out, size_t cap) const {
    size_t n = 0;
    char v[80];
    const char *key;
    for (size_t i = 0; get(i, key, v, sizeof v); i++) {
        const int w = snprintf(out + n, cap - n, "%s=%s\n", key, v);
        if (w < 0 || (size_t)w >= cap - n) return 0;
        n += (size_t)w;
    }
    for (const ExtraName &e : extra) {
        if (!e.id) continue;
        const int w = snprintf(out + n, cap - n, "name_%04x=%s\n", e.id, e.name);
        if (w < 0 || (size_t)w >= cap - n) return 0;
        n += (size_t)w;
    }
    return n;
}

void Settings::load(const char *t) {
    char line[128];
    while (*t) {
        const char *end = strchr(t, '\n');
        const size_t n = end ? (size_t)(end - t) : strlen(t);
        if (n && n < sizeof line) {
            memcpy(line, t, n);
            line[n] = '\0';
            if (line[n - 1] == '\r') line[n - 1] = '\0';
            char *eq = strchr(line, '=');
            if (eq) { *eq = '\0'; set(line, eq + 1); }
        }
        if (!end) return;
        t = end + 1;
    }
}
