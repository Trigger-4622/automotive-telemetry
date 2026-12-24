#pragma once
/**
 * @file RadioPlan.h
 * @brief One radio, two networks: when to listen to the car, when to be on the
 *        home network, when to fetch the car's drives. Plain C++, tested on a PC.
 *
 * The radio is on one channel at a time. With the home network on the car's
 * channel the node joins it and stays: everything is live. Otherwise it
 * listens to the car and goes home on visits - every VISIT_MS while the car
 * is on, at once when it is switched off or something happened, every
 * PARKED_MS after that.
 *
 * The drives are fetched by ESP-NOW, on the car's channel, once the car has
 * been off for SETTLE_MS and is heard: after every time it was on, and once
 * after the node's start. What did not come through is tried again a minute
 * later, then ever less often.
 */
#include <stdint.h>

enum class RadioDo : uint8_t { Nothing, Join, Leave, Fetch };

struct RadioSeen {
    bool joined = false;         ///< On the home network, the broker connected.
    bool sameChannel = false;    ///< ...and that is the car's channel (as last seen).
    bool heard = false;          ///< The master, within the last seconds.
    bool awake = false;          ///< The car is on.
    bool waiting = false;        ///< An event to deliver.
    bool nothingMore = false;    ///< Joined, and all has been said...
    bool stay = false;           ///< ...but somebody is at the node's page.
    bool drives = true;          ///< Drives are to be fetched...
    bool fetching = false;       ///< ...and are being.
};

class RadioPlan {
public:
    static constexpr uint32_t VISIT_MS = 30000, PARKED_MS = 300000, EVENT_MS = 5000, VISIT_LONGEST_MS = 10000;
    static constexpr uint32_t SETTLE_MS = 15000;

    RadioDo next(const RadioSeen &s, uint32_t now);
    /** Joining went well, or not. */
    void joined(bool ok, uint32_t now);
    /** Off the home network again, on purpose or not. */
    void left(uint32_t now);
    /** Every drive there was has been fetched, or not. @p mute: the master did
     *  not answer at all - it lets this node read any moment, perhaps. */
    void fetched(bool all, uint32_t now, bool mute = false);
    /** Look for drives again at the next chance (the page's button). */
    void fetchAgain() { _due = true; _tries = 0; }

private:
    uint32_t _visitMs = 0, _joinMs = 0, _failMs = 0, _offMs = 0, _tryMs = 0;
    uint8_t  _fails = 0, _tries = 0;
    bool     _everJoined = false, _wasAwake = false, _offDue = false, _offSeen = false, _due = true;
};
