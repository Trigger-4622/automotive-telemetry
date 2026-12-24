#pragma once
/**
 * @file Store.h
 * @brief The node's flash: its settings and its log book, each written beside
 *        the old one and put in its place, so that a power cut leaves the old
 *        one or the new one. LittleFS on the 128 KB "spiffs" partition.
 */
#include "LogBook.h"
#include "Settings.h"

namespace Store {
bool begin();
void load(Settings &s);
bool save(const Settings &s);
/** The saved log book. @return false when there is none that reads. */
bool load(BookState &book, Track &track);
bool save(const BookState &book, const Track &track);
}
