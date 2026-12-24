#pragma once
/**
 * @file Publisher.h
 * @brief What goes to Home Assistant next: announcements, states that changed,
 *        events, the last drives and the picture. Plain C++.
 *
 * step() sends up to a budget of messages and says whether more is waiting,
 * so the caller keeps its loop going while it is on the home network, and
 * knows when a visit there is over. Every value is announced before its
 * first state. A number goes out when it moved by its row's step, no more
 * often than its pace; a switch, a text or a time when it changes. Every state
 * stays with the broker (retained): Home Assistant only starts to listen to a
 * new value a moment after its announcement, and one that then stands still -
 * the lever in P - would be unknown until it moved. Events do not.
 */
#include "Entities.h"
#include "TelemetryListener.h"

/** Where the messages go: the MQTT client on the board, a list in the tests. */
struct MqttSink {
    virtual ~MqttSink() {}
    /** @return false when it did not go (not connected). */
    virtual bool publish(const char *topic, const char *text, bool retain) = 0;
    /** A long one, a piece at a time: its length first. */
    virtual bool begin(const char *topic, size_t len, bool retain) = 0;
    virtual void write(const char *data, size_t n) = 0;
    virtual bool end() = 0;
};

class Publisher {
public:
    /** Connected (again): the link and the live values are sent anew - with
     *  @p everything the announcements and the kept values too. */
    void connected(bool everything);
    /** @p visit: only here for a moment - whatever changed goes, whatever its pace. */
    int step(MqttSink &out, const TelemetryListener &car, LogBook &book, const NodeFigures &f, const Names &n,
             uint32_t nowMs, int budget, bool visit, bool &more);
    /** The car's own values have got their names: those are announced anew. */
    void renamed(const TelemetryListener &car);
    /** The picture and the list of drives are out of date. */
    void newDrive() { _drivesSent = _pictureSent = false; }
    uint32_t sent() const { return _count; }
    static constexpr size_t OWN_ROWS = 96;      ///< At least OWN_N (checked in the tests).

private:
    struct State {
        uint32_t hash = 0;       ///< Of the text last sent, 0 = nothing sent yet.
        float    value = 0;      ///< A number's.
        uint32_t atMs = 0;
        bool     announced = false;
    };
    bool announce(MqttSink &out, const Row &r, const Names &n, State &s);
    bool state(MqttSink &out, const Row &r, const Names &n, const char *text, State &s, uint32_t now);
    bool drives(MqttSink &out, const BookState &b, const Names &n);
    bool picture(MqttSink &out, const LogBook &book, const Names &n);
    static uint32_t paceMs(const Row &r, const NodeFigures &f);

    State    _car[TelemetryListener::MAX_METRICS];   ///< By the listener's slot.
    State    _own[OWN_ROWS];
    uint32_t _linkHash = 0, _codesHash = 0;
    bool     _drivesSent = false, _pictureSent = false;
    uint32_t _count = 0;
    char     _topic[96], _text[1100];
};
