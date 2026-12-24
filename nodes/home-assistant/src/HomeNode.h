#pragma once
/**
 * @file HomeNode.h
 * @brief All of the node but its radio, its Wi-Fi, its flash and its page
 *        (main.cpp): messages in, what Home Assistant is told out. Plain C++,
 *        so that the tests run the same node the board does - on a made-up
 *        car (nodes/test_host), with a real Home Assistant (nodes/test_ha) and
 *        against the master's own code (master/test_host, air_*).
 */
#include "Entities.h"
#include "Fetcher.h"
#include "LogBook.h"
#include "Publisher.h"
#include "RadioPlan.h"
#include "Settings.h"
#include "TelemetryListener.h"

/** Where the node's radio is. */
struct OnAir {
    bool joined = false;       ///< On the home network, and the broker connected.
    bool same = false;         ///< The home network is on the car's channel.
    bool away = false;         ///< Not on the car's channel now: on a visit, or on the way there.
    bool stay = false;         ///< Somebody is at the node's page: no hurry to leave.
};

class HomeNode {
public:
    Settings          cfg;
    TelemetryListener car;
    LogBook           book;
    Publisher         out;
    Fetcher           fetch;
    RadioPlan         plan;
    NodeFigures       figures;                 ///< The board fills in what only it knows: wifi, heapKb, ip.

    explicit HomeNode(const char *version) : _version(version) {}
    /** Carry on from what was saved, if anything was. */
    void begin(const BookState *saved, const Track *track, uint32_t now);

    /** A message by ESP-NOW. @return true when it was from the car. */
    bool heard(const uint8_t mac[6], const uint8_t *data, int len, int rssi, uint32_t now, int64_t epoch);
    /** Ten times a second at least; every few milliseconds while busy(). */
    void step(AirClient::Radio &radio, uint32_t now, int64_t epoch);
    bool busy() const { return fetch.busy(); }
    /** Whether to go onto the home network, or off it. */
    RadioDo radio(const OnAir &at, uint32_t now);
    /** The master's address, for the radio. @return false: not heard yet. */
    bool master(uint8_t mac[6]) const;

    /** On the home network, connected to the broker: @p visit, only for a
     *  moment. @return true while there is more to say. */
    bool publish(MqttSink &to, bool visit, uint32_t now, int64_t epoch);
    /** Connected (again); @p everything: Home Assistant is new, or asks for it. */
    void connected(bool everything) { out.connected(everything); }
    /** A message from Home Assistant. @return OWN_DO_RESTART when that is what it wants, else 0. */
    uint16_t command(const char *topic, const char *text, uint32_t now);

    /** The settings are other ones than the saved. */
    bool takeSettings() { const bool n = _newSettings; _newSettings = false; return n; }
    /** The log book is worth writing to the flash now. */
    bool takeSave(uint32_t now);

    /** One line on how it stands with the drives, for the page. */
    void drivesText(char *text, size_t cap) const;
    BookSettings bookSettings() const;
    Names names() const;

private:
    const char *_version;
    uint8_t  _mac[6] = {0};
    bool     _macKnown = false, _newSettings = false, _more = false;
    uint32_t _bookMs = 0, _saveMs = 0, _rateMs = 0, _framesAt = 0, _gapsAt = 0;
    float    _rssi = 0;
};
