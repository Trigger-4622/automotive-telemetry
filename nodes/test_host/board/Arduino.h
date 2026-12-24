/**
 * @file Arduino.h
 * @brief The board under the Home Assistant node's main.cpp, NodePage.cpp and
 *        Store.cpp, on a PC (nodes/test_host/board_tests.cpp): a clock that
 *        only delay() moves, a Wi-Fi with channels, a broker, a flash. No more
 *        of the Arduino core than those three files use.
 */
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#define PROGMEM
#define INPUT_PULLUP 5
#define CONFIG_IDF_TARGET_ESP32 1

namespace board {
extern uint32_t ms;                         ///< millis()
extern int64_t  epochAt0;                   ///< Unix time at ms 0, what the internet's clocks say.
extern bool     button;                     ///< BOOT is held.
extern bool     restarted;
extern std::vector<std::string> log;
extern std::function<void()> tick;          ///< Called every time the clock has moved.
void line(char level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
}
uint32_t millis();
void     delay(uint32_t ms);
inline void pinMode(int, int) {}
inline int  digitalRead(int) { return board::button ? 0 : 1; }
void configTime(long, int, const char *, const char * = nullptr, const char * = nullptr);
#define log_i(...) board::line('I', __VA_ARGS__)
#define log_w(...) board::line('W', __VA_ARGS__)
#define log_e(...) board::line('E', __VA_ARGS__)

class String {
public:
    String(const char *t = "") : _s(t ? t : "") {}
    String(const std::string &t) : _s(t) {}
    const char *c_str() const { return _s.c_str(); }
    size_t length() const { return _s.size(); }
    bool startsWith(const char *t) const { return _s.compare(0, std::strlen(t), t) == 0; }
    bool operator==(const char *t) const { return _s == t; }
    bool operator!=(const char *t) const { return _s != t; }
private:
    std::string _s;
};
struct IPAddress {
    uint8_t b[4];
    IPAddress(uint8_t a, uint8_t b1, uint8_t c, uint8_t d) : b{a, b1, c, d} {}
    String toString() const { char t[20]; std::snprintf(t, sizeof t, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); return String(t); }
};
struct SerialMock { void begin(long) {} };
extern SerialMock Serial;
struct EspMock {
    uint64_t getEfuseMac() { return 0x2C1B0A286F24ull; }
    uint32_t getFreeHeap() { return 170 * 1024; }
    void restart() { board::restarted = true; }
};
extern EspMock ESP;
