/**
 * @file main.cpp
 * @brief The home station: an ESP32 in the garage that listens to the car's
 *        master and tells Home Assistant over MQTT - fuel, battery, the
 *        odometer, the oil change, the check-engine light and its codes.
 *
 * It never joins the car's network. The radio is on one channel at a time:
 * it listens on the car's (config.h, CAR_CHANNEL) and goes over to the home
 * network only to publish (HomePublish.h says when) - unless the home
 * network is on the car's channel too, when it stays joined. Settings:
 * config.h, yours in config_local.h. See nodes/README.md.
 */
#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <time.h>

#include "EspNowFeed.h"
#include "HomePublish.h"
#include "TelemetryListener.h"
#include "config.h"

namespace {
TelemetryListener s_car;
HomePlan s_plan;
const HomeTiming TIMING = {SAME_CHANNEL_S * 1000UL, QUIET_S * 1000UL, DRIVING_S * 1000UL, ALERT_S * 1000UL,
                           (float)FUEL_LOW_PCT};
const HomeSensor LAST_HEARD = {0, 0, "last_heard", "Last heard", "", "timestamp", "", 0, false};
WiFiClient s_net;
PubSubClient s_mqtt(s_net);
bool s_announced = false;
bool s_clock = false;
bool s_failed = false;     ///< The last try failed...
uint32_t s_failMs = 0;     ///< ...at this time: wait a minute before the next.

/** Every frame the radio has handed over, into the store. */
void feed() {
    static uint8_t buf[250];
    int len = 0;
    while (EspNowFeed::next(buf, len)) s_car.ingest(buf, len, millis());
}

/** Off the home network and back on the car's channel - unless they are one. */
void leaveHome() {
    if (s_plan.sameChannel && WiFi.status() == WL_CONNECTED) return;
    s_mqtt.disconnect();
    WiFi.disconnect(false, true);
    EspNowFeed::retune(CAR_CHANNEL);
}

bool joinHome() {
    if (WiFi.status() == WL_CONNECTED) return true;
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    const uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
        feed();
        delay(50);
    }
    if (WiFi.status() != WL_CONNECTED) {
        log_w("home network \"%s\" not joined", WIFI_SSID);
        s_plan.sameChannel = false;
        leaveHome();
        return false;
    }
    s_plan.sameChannel = WiFi.channel() == CAR_CHANNEL;
    if (!s_clock) {
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        s_clock = true;
    }
    log_i("home network on channel %d%s", WiFi.channel(),
          s_plan.sameChannel ? " - the car's: staying on it" : " - publishing, then back to the car");
    return true;
}

/** When the car was last heard, as Home Assistant's timestamps read. */
bool lastHeardText(char *out, size_t len) {
    const time_t now = time(nullptr);
    if (now < 1700000000 || !s_car.heard()) return false;   // no clock yet, or no car
    const time_t at = now - (time_t)((millis() - s_car.lastFrameMs()) / 1000);
    struct tm tmv;
    gmtime_r(&at, &tmv);
    strftime(out, len, "%Y-%m-%dT%H:%M:%S+00:00", &tmv);
    return true;
}

bool publish(HomeWhy why) {
    if (!joinHome()) return false;
    char topic[112], payload[900];
    s_mqtt.setServer(MQTT_HOST, MQTT_PORT);
    s_mqtt.setBufferSize(sizeof payload + 128);
    if (!s_mqtt.connected()) {
        snprintf(topic, sizeof topic, "cartelem/%s/status", NODE_ID);
        const char *id = "cartelem-" NODE_ID;
        const bool ok = *MQTT_USER ? s_mqtt.connect(id, MQTT_USER, MQTT_PASS, topic, 0, true, "offline")
                                   : s_mqtt.connect(id, topic, 0, true, "offline");
        if (!ok) {
            log_w("MQTT %s:%d refused (state %d)", MQTT_HOST, MQTT_PORT, s_mqtt.state());
            leaveHome();
            return false;
        }
        s_mqtt.publish(topic, "online", true);
    }
    if (!s_announced) {                     // Home Assistant's discovery, once a boot
        for (size_t i = 0; i < HOME_SENSOR_COUNT; i++) {
            homeDiscovery(HOME_SENSORS[i], NODE_ID, DEVICE_NAME, topic, sizeof topic, payload, sizeof payload);
            s_mqtt.publish(topic, payload, true);
        }
        homeDiscovery(LAST_HEARD, NODE_ID, DEVICE_NAME, topic, sizeof topic, payload, sizeof payload);
        s_mqtt.publish(topic, payload, true);
        s_announced = true;
    }
    char value[32];
    for (size_t i = 0; i < HOME_SENSOR_COUNT; i++)
        if (homeState(HOME_SENSORS[i], s_car, NODE_ID, topic, sizeof topic, value, sizeof value))
            s_mqtt.publish(topic, value, true);
    homeCodes(s_car, payload, sizeof payload);
    snprintf(topic, sizeof topic, "cartelem/%s/codes/attributes", NODE_ID);
    s_mqtt.publish(topic, payload, true);
    if (lastHeardText(value, sizeof value)) {
        snprintf(topic, sizeof topic, "cartelem/%s/last_heard", NODE_ID);
        s_mqtt.publish(topic, value, true);
    }
    s_mqtt.loop();
    homePublished(s_plan, s_car, millis(), TIMING);
    static const char *const WHY[] = {"", "parked", "periodic", "alert"};
    log_i("published (%s): %u frames heard, %u lost, %u dropped", WHY[why], (unsigned)s_car.frames(),
          (unsigned)s_car.seqGaps(), (unsigned)EspNowFeed::dropped());
    leaveHome();
    return true;
}
}  // namespace

void setup() {
    Serial.begin(115200);
    EspNowFeed::begin(CAR_CHANNEL, MASTER_MAC);
}

void loop() {
    feed();
    const uint32_t now = millis();
    if (!s_failed || now - s_failMs >= 60000) {
        const HomeWhy why = homeDue(s_plan, s_car, now, TIMING);
        if (why != HOME_NOT_NOW) {
            s_failed = !publish(why);
            if (s_failed) s_failMs = millis();
        }
    }
    if (s_plan.sameChannel && s_mqtt.connected()) s_mqtt.loop();
    delay(20);
}
