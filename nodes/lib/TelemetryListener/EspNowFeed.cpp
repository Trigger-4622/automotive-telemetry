/**
 * @file EspNowFeed.cpp
 * @brief See EspNowFeed.h.
 */
#ifdef ARDUINO
#include "EspNowFeed.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string.h>

namespace {
struct Frame { int16_t len; uint8_t data[250]; };
QueueHandle_t s_q = nullptr;
volatile uint32_t s_dropped = 0;
uint8_t s_filter[6] = {0};
bool s_filtered = false;

bool parseMac(const char *text, uint8_t out[6]) {
    if (!text || strlen(text) < 17) return false;
    unsigned v[6];
    if (sscanf(text, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out[i] = (uint8_t)v[i];
    return true;
}

void take(const uint8_t *mac, const uint8_t *data, int len) {
    if (s_filtered && mac && memcmp(mac, s_filter, 6) != 0) return;
    if (!s_q || !data || len <= 0 || len > 250) return;
    Frame f;
    f.len = (int16_t)len;
    memcpy(f.data, data, (size_t)len);
    if (xQueueSend(s_q, &f, 0) != pdTRUE) s_dropped++;
}

// The callback's signature changed in Arduino-ESP32 core 3 (platformio.ini
// pins 2.0.17, as the screens do).
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    take(info ? info->src_addr : nullptr, data, len);
}
#else
void onRecv(const uint8_t *mac, const uint8_t *data, int len) { take(mac, data, len); }
#endif
}  // namespace

namespace EspNowFeed {

bool begin(uint8_t channel, const char *masterMac) {
    if (!s_q) s_q = xQueueCreate(16, sizeof(Frame));
    s_filtered = parseMac(masterMac, s_filter);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, true);              // no network: the frames only
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (esp_now_init() != ESP_OK) {
        log_e("esp_now_init failed - nothing will be heard");
        return false;
    }
    esp_now_register_recv_cb(onRecv);
    log_i("listening on channel %u, %s", channel, s_filtered ? masterMac : "any master");
    return true;
}

bool next(uint8_t *buf, int &len) {
    Frame f;
    if (!s_q || xQueueReceive(s_q, &f, 0) != pdTRUE) return false;
    memcpy(buf, f.data, (size_t)f.len);
    len = f.len;
    return true;
}

uint32_t dropped() { return s_dropped; }

void retune(uint8_t channel) { esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE); }

}  // namespace EspNowFeed
#endif
