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
using Frame = EspNowFeed::Heard;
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

void take(const uint8_t *mac, const uint8_t *data, int len, int rssi) {
    if (s_filtered && mac && memcmp(mac, s_filter, 6) != 0) return;
    if (!s_q || !data || len <= 0 || len > 250) return;
    Frame f;
    f.atMs = millis();
    if (mac) memcpy(f.mac, mac, 6);
    f.rssi = rssi < 0 && rssi > -120 ? (int8_t)rssi : 0;
    f.len = (uint8_t)len;
    memcpy(f.data, data, (size_t)len);
    if (xQueueSend(s_q, &f, 0) != pdTRUE) s_dropped++;
}

// The callback's signature changed in Arduino-ESP32 core 3 (platformio.ini
// pins 2.0.17, as the screens do).
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    take(info ? info->src_addr : nullptr, data, len, info && info->rx_ctrl ? info->rx_ctrl->rssi : 0);
}
#else
// The payload stands in the driver's own buffer, 39 bytes of vendor action
// frame and the receive control block before it: how loud it was is in there
// (Espressif's esp-now component reads it so on ESP-IDF 4).
void onRecv(const uint8_t *mac, const uint8_t *data, int len) {
    const wifi_pkt_rx_ctrl_t *rx = (const wifi_pkt_rx_ctrl_t *)(data - 39 - sizeof(wifi_pkt_rx_ctrl_t));
    take(mac, data, len, rx->rssi);
}
#endif
}  // namespace

namespace EspNowFeed {

bool start(const char *masterMac, size_t depth) {
    if (!s_q) s_q = xQueueCreate(depth, sizeof(Frame));
    s_filtered = parseMac(masterMac, s_filter);
    if (esp_now_init() != ESP_OK) {
        log_e("esp_now_init failed - nothing will be heard");
        return false;
    }
    esp_now_register_recv_cb(onRecv);
    return true;
}

bool begin(uint8_t channel, const char *masterMac, size_t depth) {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, true);              // no network: the frames only
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (!start(masterMac, depth)) return false;
    log_i("listening on channel %u, %s", channel, s_filtered ? masterMac : "any master");
    return true;
}

bool next(Heard &h) { return s_q && xQueueReceive(s_q, &h, 0) == pdTRUE; }

bool next(uint8_t *buf, int &len) {
    Frame f;
    if (!next(f)) return false;
    memcpy(buf, f.data, (size_t)f.len);
    len = f.len;
    return true;
}

bool send(const uint8_t mac[6], const uint8_t *data, size_t n) {
    if (!esp_now_is_peer_exist(mac)) {
        esp_now_peer_info_t p = {};
        memcpy(p.peer_addr, mac, 6);
        p.channel = 0;                         // whatever it is on
        p.ifidx = WIFI_IF_STA;
        if (esp_now_add_peer(&p) != ESP_OK) return false;
    }
    return esp_now_send(mac, data, n) == ESP_OK;
}

uint32_t dropped() { return s_dropped; }

void retune(uint8_t channel) { esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE); }

}  // namespace EspNowFeed
#endif
