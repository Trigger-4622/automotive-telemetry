/** @file DNSServer.h — host mock: the portal answers every name with itself. */
#pragma once
#include "WiFi.h"

class DNSServer {
public:
    bool start(uint16_t, const char *, const IPAddress &) { return true; }
    void processNextRequest() {}
    void stop() {}
};
