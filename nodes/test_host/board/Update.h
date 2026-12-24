/** @file Update.h  The other app slot (Arduino.h). */
#pragma once
#include "Arduino.h"
#define UPDATE_SIZE_UNKNOWN 0xFFFFFFFF
struct UpdateMock {
    std::string image;
    bool taken = false, going = false;
    bool begin(size_t) { image.clear(); going = true; taken = false; return true; }
    size_t write(uint8_t *d, size_t n) { image.append((const char *)d, n); return n; }
    void abort() { going = false; image.clear(); }
    bool end(bool) { taken = going; going = false; return taken; }
    const char *errorString() { return "Not Enough Space"; }
};
extern UpdateMock Update;
