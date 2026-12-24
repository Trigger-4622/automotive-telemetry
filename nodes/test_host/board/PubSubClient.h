/** @file PubSubClient.h  A broker on the home network (Arduino.h). */
#pragma once
#include "WiFi.h"

namespace board {
struct Told { std::string topic, text; bool retained; };
extern bool brokerUp;
extern std::vector<Told> told;              ///< Every message it has got.
extern std::map<std::string, std::string> kept;
extern std::string user, pass, will, clientId;
extern int  connects;
extern bool cleanSession;
extern std::vector<std::pair<std::string, std::string>> forNode;   ///< Commands waiting for it.
}
class PubSubClient {
public:
    explicit PubSubClient(WiFiClient &) {}
    void setServer(const char *h, uint16_t p) { host = h; port = p; }
    void setCallback(std::function<void(char *, uint8_t *, unsigned int)> f) { _heard = std::move(f); }
    bool setBufferSize(uint16_t n) { _buffer = n; return true; }
    void setKeepAlive(uint16_t) {}
    void setSocketTimeout(uint16_t) {}
    bool connect(const char *id, const char *user, const char *pass, const char *willTopic, uint8_t, bool, const char *will, bool clean);
    bool connected();
    void disconnect() { _on = false; _state = -1; }
    bool loop();
    int  state() { return connected() ? 0 : _state; }
    bool subscribe(const char *topic, uint8_t = 0) { subscribed.push_back(topic); return true; }
    bool publish(const char *topic, const char *text, bool retained);
    bool beginPublish(const char *topic, unsigned int len, bool retained) { _topic = topic; _text.clear(); _len = len; _retained = retained; return connected(); }
    size_t write(const uint8_t *d, size_t n) { _text.append((const char *)d, n); return n; }
    int  endPublish();
    std::string host;
    uint16_t port = 0;
    std::vector<std::string> subscribed;
private:
    std::function<void(char *, uint8_t *, unsigned int)> _heard;
    std::string _topic, _text;
    size_t _len = 0, _buffer = 256;
    bool _retained = false, _on = false;
    int  _state = -1;
};
