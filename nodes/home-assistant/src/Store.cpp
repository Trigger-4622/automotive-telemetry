/** @file Store.cpp  See Store.h. */
#include "Store.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <memory>

namespace {
const char *const SETTINGS = "/settings.txt", *const BOOK = "/book.bin", *const NEW = "/new";

bool replace(const char *path, const char *how, std::initializer_list<std::pair<const void *, size_t>> parts) {
    File f = LittleFS.open(NEW, "w");
    if (!f) { log_e("%s: cannot be written", how); return false; }
    bool ok = true;
    for (const auto &p : parts) ok = ok && f.write((const uint8_t *)p.first, p.second) == p.second;
    f.close();
    if (!ok) { log_e("%s: the flash took only a part of it - the old one stays", how); LittleFS.remove(NEW); return false; }
    return LittleFS.rename(NEW, path);
}
uint32_t sum(const void *p, size_t n, uint32_t h = 2166136261u) {
    for (const uint8_t *b = (const uint8_t *)p; n--; b++) h = (h ^ *b) * 16777619u;
    return h;
}
}  // namespace

bool Store::begin() { return LittleFS.begin(true, "/littlefs", 5, "spiffs"); }

void Store::load(Settings &s) {
    File f = LittleFS.open(SETTINGS, "r");
    if (!f) return;
    s.load(f.readString().c_str());
}

bool Store::save(const Settings &s) {
    std::unique_ptr<char[]> text(new (std::nothrow) char[4096]);
    if (!text) return false;
    const size_t n = s.save(text.get(), 4096);
    return n && replace(SETTINGS, "settings", {{text.get(), n}});
}

bool Store::load(BookState &book, Track &track) {
    File f = LittleFS.open(BOOK, "r");
    uint32_t check = 0;
    if (!f || f.size() != sizeof book + sizeof track + sizeof check) return false;
    if (f.read((uint8_t *)&book, sizeof book) != sizeof book || f.read((uint8_t *)&track, sizeof track) != sizeof track ||
        f.read((uint8_t *)&check, sizeof check) != sizeof check) return false;
    if (check == sum(&track, sizeof track, sum(&book, sizeof book))) return true;
    log_w("log book: damaged - starting a new one");
    return false;
}

bool Store::save(const BookState &book, const Track &track) {
    const uint32_t check = sum(&track, sizeof track, sum(&book, sizeof book));
    return replace(BOOK, "log book", {{&book, sizeof book}, {&track, sizeof track}, {&check, sizeof check}});
}
