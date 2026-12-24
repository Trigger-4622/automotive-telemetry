#pragma once
#include "Arduino.h"
struct DNSServer { bool on = false; void start(int, const char *, IPAddress) { on = true; } void stop() { on = false; } void processNextRequest() {} };
