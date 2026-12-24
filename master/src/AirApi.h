/**
 * @file AirApi.h
 * @brief The web portal's API over ESP-NOW, for the owner's node at home.
 *
 * The node (nodes/home-assistant) sits by a window, too far from the parked
 * car for the master's Wi-Fi. It asks as the page does - "/api/logs",
 * "/api/log?f=00012.tlg", "/api/live" - and gets what the page would get, in
 * ESP-NOW messages (AirPacket.h). The master only reads out what it has:
 * nothing is worked out for the node, nothing it sends can change a setting
 * or reach the car, and nothing is sent to anybody unless the owner has
 * allowed that one node (air_node; none out of the box).
 *
 * All of it runs in loop(), like the web server and never beside it. Recorded
 * drives are handed over only while the car stands or is off.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

struct AirApiStatus {
    char     asking[18] = "";  /**< The node that asked last ("AA:BB:CC:DD:EE:FF"), "" = none did. */
    uint32_t agoS = 0;         /**< ...so long ago.                                                */
    bool     allowed = false;  /**< ...and it is the one allowed.                                  */
    uint32_t asks = 0;         /**< Questions answered since the start...                          */
    uint32_t pieces = 0;       /**< ...in so many messages.                                        */
    char     path[48] = "";    /**< The last of them.                                              */
};

/** @brief An ESP-NOW message has come in (the Wi-Fi task: only kept for loop()). */
void airApiHeard(const uint8_t *mac, const uint8_t *data, int len);
/** @brief One of ours to the node has gone out; @p taken: it has it (the Wi-Fi task). */
void airApiSent(bool taken);
/** @brief From loop(). @return true while an answer is going out: come back soon. */
bool airApiLoop();
/** @brief The node has asked within the last seconds: not the moment to sleep. */
bool airApiBusy();
void airApiStatus(AirApiStatus &out);

/** @brief One message to the node, over the radio the displays are on (main.cpp).
 *  @return false when the radio takes no more just now. */
bool masterAirSend(const uint8_t mac[6], const uint8_t *data, size_t len);
