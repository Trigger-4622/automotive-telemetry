#pragma once
/**
 * @file NodePage.h
 * @brief The node's own web page: setting it up on its own Wi-Fi, how it
 *        stands and its settings on the home network, a firmware update, the
 *        dashboard and the alerts for Home Assistant to copy. page/index.html
 *        and for-home-assistant/ go into Page.h (tools/embed_page.py).
 */
#include "HomeNode.h"

namespace NodePage {
constexpr const char *WIFI_NAME = "Car home node";
struct State {
    const char *version = "";
    bool     setUp = false, ownWifi = false, same = false, broker = false;
    uint8_t  carChannel = 0, home = 0, homeChannel = 0;    ///< home: 0 off, 1 on the way there, 2 on it.
    int      brokerState = 0;                              ///< PubSubClient's.
    int64_t  now = 0;
    uint32_t sent = 0, dropped = 0;
};
enum class Do : uint8_t { Settings, Restart, Fetch, Trip };

void begin(HomeNode &node, void (*state)(State &), void (*act)(Do));
/** The node's own Wi-Fi is up: every name leads to the page. */
void ownWifi(bool on);
void loop();
bool usedWithin(uint32_t ms);
}
