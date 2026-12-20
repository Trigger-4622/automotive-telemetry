/**
 * @file main.cpp
 * @brief The relay controller: an ESP32 that drives relays and PWM outputs
 *        from the car's values (rules.h) - an intercooler sprayer, a fan, an
 *        exhaust valve, a camera - by listening to the master's ESP-NOW
 *        broadcasts. It never transmits.
 *
 * Every output starts in its off state before anything else, and goes to its
 * safe state whenever a value its rule needs has not been heard for 1.5 s
 * (RelayRules.h). See nodes/README.md.
 */
#include <Arduino.h>

#include "EspNowFeed.h"
#include "RelayRules.h"
#include "TelemetryListener.h"
#include "rules.h"

namespace {
constexpr size_t N = sizeof(RULES) / sizeof(RULES[0]);
static_assert(N <= 16, "the ESP32's LEDC has 16 PWM channels");
TelemetryListener s_car;
RelayState s_state[N];
uint8_t s_out[N];

/** One output to @p duty per cent, the board's way round. */
void drive(size_t i, uint8_t duty) {
    const RelayRule &r = RULES[i];
    if (r.kind == RELAY_PWM) {
        const uint32_t level = (uint32_t)duty * 255 / 100;
        ledcWrite((uint8_t)i, r.activeLow ? 255 - level : level);
    } else {
        digitalWrite(r.pin, (duty >= 50) != r.activeLow ? HIGH : LOW);
    }
}
}  // namespace

void setup() {
    // The outputs off first - before the radio, before anything can be late.
    for (size_t i = 0; i < N; i++) {
        const RelayRule &r = RULES[i];
        if (r.kind == RELAY_PWM) {
            ledcSetup((uint8_t)i, 25000, 8);      // 25 kHz: above hearing, as fans want
            ledcAttachPin(r.pin, (uint8_t)i);
        } else {
            digitalWrite(r.pin, r.activeLow ? HIGH : LOW);
            pinMode(r.pin, OUTPUT);
        }
        drive(i, 0);
        s_out[i] = 0;
    }
    Serial.begin(115200);
    EspNowFeed::begin(CAR_CHANNEL, MASTER_MAC);
}

void loop() {
    static uint8_t buf[250];
    int len = 0;
    while (EspNowFeed::next(buf, len)) s_car.ingest(buf, len, millis());
    const uint32_t now = millis();
    for (size_t i = 0; i < N; i++) {
        const uint8_t duty = relayEvaluate(RULES[i], s_state[i], s_car, now);
        if (duty != s_out[i]) {
            log_i("%s: %u%%%s", RULES[i].name, duty, s_state[i].stale ? " (a value it needs is not known)" : "");
            s_out[i] = duty;
        }
        drive(i, duty);
    }
    delay(RELAY_PERIOD_MS);
}
