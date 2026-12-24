/** @file WiFi.h  A Wi-Fi with access points on channels (Arduino.h). */
#pragma once
#include "Arduino.h"

enum wl_status_t { WL_IDLE_STATUS = 0, WL_NO_SSID_AVAIL = 1, WL_CONNECTED = 3, WL_CONNECT_FAILED = 4, WL_DISCONNECTED = 6 };
enum wifi_mode_t { WIFI_OFF, WIFI_STA, WIFI_AP, WIFI_AP_STA };
constexpr int WIFI_SCAN_RUNNING = -1, WIFI_SCAN_FAILED = -2;

namespace board {
struct Ap { std::string name, pass; int channel, dbm; uint8_t mac; };
extern std::vector<Ap> aps;                 ///< In the air at home.
extern int  channel;                        ///< Where the radio is now, 0 = between two (scanning, joining).
extern int  joins, scans;
extern bool ownAp;
extern int  ownApChannel, onOwnAp;          ///< onOwnAp: phones on it.
}

class WiFiMock {
public:
    void persistent(bool) {}
    void setAutoReconnect(bool) {}
    void setHostname(const char *) {}
    void setSleep(bool on) { sleeps = on; }
    bool mode(wifi_mode_t m) { _mode = m; return true; }
    void begin(const char *ssid, const char *pass, int32_t channel = 0, const uint8_t *bssid = nullptr);
    void disconnect(bool = false, bool = false);
    wl_status_t status();
    int16_t scanNetworks(bool async = false);
    int16_t scanComplete();
    void scanDelete();
    String SSID(int i) { return String(board::aps[i].name); }
    int32_t RSSI(int i) { return board::aps[i].dbm; }
    int32_t channel(int i) { return board::aps[i].channel; }
    uint8_t *BSSID(int i) { static uint8_t m[6]; std::memset(m, 0, 6); m[5] = board::aps[i].mac; return m; }
    int32_t RSSI() { return _on >= 0 ? board::aps[_on].dbm : 0; }
    IPAddress localIP() { return IPAddress(192, 168, 1, 20); }
    String macAddress() { return String("24:6F:28:0A:1B:2C"); }
    bool softAP(const char *, const char *, int channel);
    bool softAPdisconnect(bool);
    int softAPgetStationNum() { return board::ownAp ? board::onOwnAp : 0; }
    void lose() { _on = -1; }               ///< The access point is gone.
    bool sleeps = true;
private:
    wifi_mode_t _mode = WIFI_OFF;
    int _want = -1, _on = -1;
    uint32_t _doneMs = 0, _scanMs = 0;
    int _scan = WIFI_SCAN_FAILED;
};
extern WiFiMock WiFi;
class WiFiClient {};
