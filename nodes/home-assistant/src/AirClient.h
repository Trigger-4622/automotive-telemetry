#pragma once
/**
 * @file AirClient.h
 * @brief Asks the master's API over ESP-NOW (AirPacket.h): one question at a
 *        time, its answer handed on in order, whatever got lost asked for
 *        again. Plain C++, tested on a PC against the master's own code
 *        (master/test_host, air_api).
 */
#include <stddef.h>
#include <stdint.h>

#include "AirPacket.h"

class AirClient {
public:
    /** Sends an ESP-NOW message to the master. */
    struct Radio {
        virtual ~Radio() {}
        virtual void send(const uint8_t *data, size_t n) = 0;
    };
    /** Takes the answer, in order: bytes of it, or whole pieces of rows. */
    struct Taker {
        virtual ~Taker() {}
        /** @return false: no more of it is wanted. */
        virtual bool take(const AirPiece &p, size_t len) = 0;
    };
    enum class State : uint8_t { Idle, Asking, Done, Refused, Lost };

    /** Ask for @p path, from byte (row) @p from on. @p until: up to this one, 0 = all. */
    void get(const char *path, Taker *to, uint32_t now, uint32_t until = 0, uint32_t from = 0);
    /** A message from the master. @return true when it was a piece of this answer. */
    bool heard(const uint8_t *data, int len, uint32_t now);
    /** Often: asks, and asks again when nothing comes. */
    void step(Radio &radio, uint32_t now);
    void stop() { _state = State::Idle; }

    State    state() const { return _state; }
    bool     busy() const { return _state == State::Asking; }
    uint16_t status() const { return _status; }        ///< The master's, when it refused.
    uint32_t place() const { return _next; }           ///< So far in order...
    uint32_t total() const { return _total; }          ///< ...of so much, 0 = not known yet.
    uint32_t asked() const { return _asks; }

    static constexpr uint32_t PATIENCE_MS = 80;        ///< Nothing for this long: ask again, then after twice that...
    static constexpr uint32_t PATIENT_MS = 640;        ///< ...up to this.
    static constexpr uint32_t LOST_MS = 20000;         ///< Nothing any more for this long: out of reach...
    static constexpr uint32_t MUTE_MS = 5000;          ///< ...nor to begin with: not there, or it lets nobody read.
    static constexpr uint8_t  KEEP = 12;               ///< Pieces that came ahead of a lost one, kept.

private:
    bool give(const AirPiece &p, size_t len);
    void ask(Radio &radio, uint32_t now);
    char     _path[AIR_PATH] = "";
    Taker   *_to = nullptr;
    State    _state = State::Idle;
    uint16_t _tag = 0, _status = 0;
    uint32_t _next = 0, _total = 0, _until = 0;
    uint32_t _lastMs = 0, _askMs = 0, _asks = 0, _patience = PATIENCE_MS;
    bool     _askNow = false, _any = false;
    struct Kept { bool used = false; uint8_t len = 0; AirPiece p; };
    Kept     _kept[KEEP];
};
