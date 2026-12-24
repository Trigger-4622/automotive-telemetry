/**
 * @file WiFi.h
 * @brief Host mock of the Wi-Fi library: the access point, and the TCP side
 *        of it as the portal's web server uses it (sim_http.cpp).
 */
#pragma once
#include <functional>
#include <memory>

#include "Arduino.h"

typedef enum { WIFI_OFF = 0, WIFI_STA = 1, WIFI_AP = 2, WIFI_AP_STA = 3 } wifi_mode_t;

class IPAddress {
public:
    IPAddress(uint8_t a = 0, uint8_t b = 0, uint8_t c = 0, uint8_t d = 0) : _a{a, b, c, d} {}
    String toString() const {
        char t[16];
        std::snprintf(t, sizeof t, "%u.%u.%u.%u", _a[0], _a[1], _a[2], _a[3]);
        return String(t);
    }
private:
    uint8_t _a[4];
};

class WiFiClassMock {
public:
    bool mode(wifi_mode_t m) { _mode = m; return true; }
    bool disconnect(bool = false, bool = false) { return true; }
    bool softAP(const char *ssid, const char *pass = nullptr, int channel = 1) {
        if (apRefuse > 0) { apRefuse--; return false; }
        apSsid = ssid; apPass = pass ? pass : ""; apChannel = channel;
        return true;
    }
    IPAddress softAPIP() { return IPAddress(192, 168, 4, 1); }
    uint8_t softAPgetStationNum() { return stations; }
    String softAPmacAddress() { return "16:C1:9F:22:74:6C"; }
    String macAddress() { return "14:C1:9F:22:74:6C"; }
    uint8_t stations = 0;
    wifi_mode_t _mode = WIFI_OFF;
    int apRefuse = 0;                 ///< softAP() calls that fail before one works.
    std::string apSsid, apPass;       ///< The access point as it came up.
    int apChannel = 0;
};
extern WiFiClassMock WiFi;

namespace sim { struct HttpConn; }

/** The core's WiFiClient (2.0.17) as far as the portal and the web server use
 *  it: what the reads, the writes and connected() do when the phone at the
 *  other end is slow, closes, or is simply gone. */
class WiFiClient : public Stream {
public:
    WiFiClient() {}
    explicit WiFiClient(std::shared_ptr<sim::HttpConn> c) : _c(std::move(c)), _connected(true) {}
    WiFiClient(const WiFiClient &) = default;
    /** Takes the connection over, not the Stream's timeout - as the core's. */
    WiFiClient &operator=(const WiFiClient &o) { _c = o._c; _connected = o._connected; return *this; }
    explicit operator bool() { return connected(); }
    bool connected();
    int available();
    int read();
    size_t readBytes(uint8_t *buf, size_t n);
    String readStringUntil(char end);
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t *buf, size_t n) override;
    void flush();
    void stop() { _c.reset(); _connected = false; }
    int fd() const;
    int setNoDelay(bool) { return 0; }
    int setTimeout(uint32_t seconds) { Stream::setTimeout(seconds * 1000); return 0; }   // the core's: seconds
    int setOption(int option, int *value);
private:
    int timedRead();
    std::shared_ptr<sim::HttpConn> _c;
    bool _connected = false;
};

class WiFiServer {
public:
    explicit WiFiServer(int) {}
    void begin() { _listening = true; }
    void close() { _listening = false; }
    bool hasClient();
    WiFiClient available();
private:
    bool _listening = false;
};
