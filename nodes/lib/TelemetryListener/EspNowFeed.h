#pragma once
/**
 * @file EspNowFeed.h
 * @brief The master's ESP-NOW frames, from the radio's callback into a queue
 *        the node's loop drains into its TelemetryListener.
 *
 * The callback runs in the Wi-Fi task: it only copies the frame (and drops
 * it, counted, when the queue is full). A listener never joins the master's
 * network; it only needs to sit on the master's channel (MasterPacket.h:
 * TELEMETRY_WIFI_CHANNEL, the master's portal can move it). Only the Home
 * Assistant node ever transmits: its questions to the master (send()).
 */
#ifdef ARDUINO
#include <stddef.h>
#include <stdint.h>

namespace EspNowFeed {
/** One message received. */
struct Heard {
    uint32_t atMs;            ///< millis() when it came.
    uint8_t  mac[6];          ///< From whom...
    int8_t   rssi;            ///< ...and how loud, dBm; 0 = not known.
    uint8_t  len;
    uint8_t  data[250];
};
/** Listen on @p channel; @p masterMac "AA:BB:CC:DD:EE:FF" to take only that
 *  master's frames, "" for any. @p depth: how many wait for the loop at most.
 *  @return false when ESP-NOW did not start. */
bool begin(uint8_t channel, const char *masterMac, size_t depth = 16);
/** ESP-NOW alone, with the Wi-Fi already set up the caller's way. */
bool start(const char *masterMac, size_t depth);
/** The next frame received, if any, copied into @p buf (at least 250 bytes). */
bool next(uint8_t *buf, int &len);
bool next(Heard &h);
/** To one station, on whatever channel the radio is on. @return false: it did not go. */
bool send(const uint8_t mac[6], const uint8_t *data, size_t n);
/** Frames the queue had no room for. */
uint32_t dropped();
/** Back on @p channel, after the radio was on another (a home network's). */
void retune(uint8_t channel);
}  // namespace EspNowFeed
#endif
