#pragma once
/**
 * @file EspNowFeed.h
 * @brief The master's ESP-NOW frames, from the radio's callback into a queue
 *        the node's loop drains into its TelemetryListener.
 *
 * The callback runs in the Wi-Fi task: it only copies the frame (and drops
 * it, counted, when the queue is full). A listener never transmits and never
 * joins the master's network; it only needs to sit on the master's channel
 * (MasterPacket.h: TELEMETRY_WIFI_CHANNEL, the master's portal can move it).
 */
#ifdef ARDUINO
#include <stdint.h>

namespace EspNowFeed {
/** Listen on @p channel; @p masterMac "AA:BB:CC:DD:EE:FF" to take only that
 *  master's frames, "" for any. @return false when ESP-NOW did not start. */
bool begin(uint8_t channel, const char *masterMac);
/** The next frame received, if any, copied into @p buf (at least 250 bytes). */
bool next(uint8_t *buf, int &len);
/** Frames the queue had no room for. */
uint32_t dropped();
/** Back on @p channel, after the radio was on another (a home network's). */
void retune(uint8_t channel);
}  // namespace EspNowFeed
#endif
