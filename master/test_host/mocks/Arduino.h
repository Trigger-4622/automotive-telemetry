/**
 * @file Arduino.h
 * @brief Host mock of the Arduino-ESP32 core: just what the master uses, with
 *        time taken from the virtual clock (sim_rtos).
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "sim_rtos.h"

using std::max;
using std::min;
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#define IRAM_ATTR
#define DRAM_ATTR
#define PROGMEM
#define SET_LOOP_TASK_STACK_SIZE(sz)

inline uint32_t millis() {
    const uint32_t t = (uint32_t)(simrtos::nowUs() / 1000u);
    if (simrtos::g_afterMillis) simrtos::g_afterMillis();   // a test's preemption point
    return t;
}
inline uint32_t micros() { return (uint32_t)simrtos::nowUs(); }
inline void delay(uint32_t ms) { vTaskDelay(ms); }
inline void delayMicroseconds(uint32_t us) { simrtos::sleepUs(us); }
inline void yield() { simrtos::yield(); }

size_t strlcpy(char *dst, const char *src, size_t size);

/* Logging: every line goes to the simulation log with its virtual time, and
 * the format string is checked against its arguments at compile time. */
void simLog(char level, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
#define log_e(fmt, ...) simLog('E', fmt, ##__VA_ARGS__)
#define log_w(fmt, ...) simLog('W', fmt, ##__VA_ARGS__)
#define log_i(fmt, ...) simLog('I', fmt, ##__VA_ARGS__)
#define log_d(fmt, ...) simLog('D', fmt, ##__VA_ARGS__)

/** Just enough of Arduino's String for the master (and ArduinoJson: concat). */
class String {
public:
    String() {}
    String(const char *s) : _s(s ? s : "") {}
    String(const std::string &s) : _s(s) {}
    String(char c) : _s(1, c) {}
    String(int v) : _s(std::to_string(v)) {}
    String(unsigned v) : _s(std::to_string(v)) {}
    String(long v) : _s(std::to_string(v)) {}
    String(unsigned long v) : _s(std::to_string(v)) {}
    String(float v) : _s(std::to_string(v)) {}
    const char *c_str() const { return _s.c_str(); }
    size_t length() const { return _s.size(); }
    long toInt() const { return std::strtol(_s.c_str(), nullptr, 10); }
    bool concat(const char *s) { if (s) _s += s; return true; }
    bool startsWith(const String &o) const { return _s.compare(0, o._s.size(), o._s) == 0; }
    int indexOf(char c, unsigned from = 0) const {
        const size_t p = from <= _s.size() ? _s.find(c, from) : std::string::npos;
        return p == std::string::npos ? -1 : (int)p;
    }
    /** From @p from up to, not including, @p to: swapped when the wrong way
     *  round and cut at the end, as the core's. */
    String substring(unsigned from, unsigned to) const {
        if (from > to) std::swap(from, to);
        if (from >= _s.size()) return String();
        return String(_s.substr(from, std::min<size_t>(to, _s.size()) - from));
    }
    String substring(unsigned from) const { return substring(from, (unsigned)_s.size()); }
    String &operator+=(const String &o) { _s += o._s; return *this; }
    friend String operator+(String a, const String &b) { a._s += b._s; return a; }
    friend String operator+(String a, const char *b) { a._s += b; return a; }
    friend String operator+(String a, int v) { a._s += std::to_string(v); return a; }
    friend String operator+(String a, unsigned v) { a._s += std::to_string(v); return a; }
    friend String operator+(String a, unsigned long v) { a._s += std::to_string(v); return a; }
    bool operator==(const char *o) const { return _s == o; }
private:
    std::string _s;
};

/** What ArduinoJson writes a document into (the portal's answers). */
class Print {
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t b) = 0;
    virtual size_t write(const uint8_t *p, size_t n) {
        size_t k = 0;
        while (k < n && write(p[k])) k++;
        return k;
    }
};
class Stream : public Print {
public:
    void setTimeout(unsigned long ms) { _timeout = ms; }   ///< How long a read waits for the next byte.
protected:
    unsigned long _timeout = 1000;
};

class HardwareSerialMock {
public:
    void setTxBufferSize(size_t) {}
    void begin(unsigned long) {}
    void flush() {}
    size_t printf(const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
    size_t println(const char *s);
    size_t print(const char *s);
};
extern HardwareSerialMock Serial;

class EspClassMock {
public:
    uint32_t getFreeHeap();
    uint32_t getMinFreeHeap();
    uint32_t getMaxAllocHeap();
    void restart();
};
extern EspClassMock ESP;

int analogRead(uint8_t pin);
uint32_t analogReadMilliVolts(uint8_t pin);
inline void analogReadResolution(uint8_t) {}

/* Digital IO — only what the CAN-TX recessive hold uses. The mock records the
 * TX pin's driven level (sim::txDrivenHigh) so the tests can check it. */
#define INPUT        0x01
#define OUTPUT       0x03
#define INPUT_PULLUP 0x05
#define INPUT_PULLDOWN 0x09
#ifndef LOW
#define LOW  0
#define HIGH 1
#endif
void pinMode(uint8_t pin, uint8_t mode);
void digitalWrite(uint8_t pin, uint8_t val);
int  digitalRead(uint8_t pin);
