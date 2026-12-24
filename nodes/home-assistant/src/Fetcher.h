#pragma once
/**
 * @file Fetcher.h
 * @brief Brings the drives the car has recorded into the log book: asks the
 *        master's API over ESP-NOW (AirClient.h) for its list, then for each
 *        drive the book does not have yet, the oldest first. Plain C++,
 *        tested against the master's own code (master/test_host, air_*).
 *
 * A drive counts once it has come whole. One that breaks off - the car drives
 * away, somebody shuts the garage - goes on where it was the next time.
 */
#include <memory>

#include "AirClient.h"
#include "MasterApi.h"
#include "Settings.h"

class Fetcher : AirClient::Taker {
public:
    /** Look for drives the book does not have. */
    void start(uint32_t now);
    bool busy() const { return _step != Step::Idle; }
    /** The book is another one than when the drive in hand was begun (the trip
     *  meter reset, another price): that one from its start again. */
    void again();
    /** Often while busy(): asks, and puts what has come whole into the book. */
    void step(AirClient::Radio &radio, LogBook &book, Settings &settings, const BookSettings &cfg, uint32_t now, int64_t epoch);
    /** A message from the master. @return true when it was an answer. */
    bool heard(const uint8_t *data, int len, uint32_t now) { return _client.heard(data, len, now); }

    /** The last look brought everything there was. */
    bool all() const { return _all; }
    /** The master records its drives, as far as it has said. */
    bool recorded() const { return _recorded; }
    /** It has answered since the node started: this node may read. */
    bool allowed() const { return _answered; }
    /** Names of the car's own values have come that were not there before. */
    bool takeNames() { const bool n = _newNames; _newNames = false; return n; }

    /* For the page and Home Assistant. */
    uint32_t drives() const { return _drives; }           ///< Brought home since the node started.
    uint32_t fetching() const { return _step == Step::Rows ? _which.number : 0; }
    int      percent() const;                             ///< ...of that one.
    uint32_t waiting() const { return _waiting; }         ///< Still on the master, as of the last list.

private:
    enum class Step : uint8_t { Idle, Names, List, Head, Rows };
    bool take(const AirPiece &p, size_t len) override;
    void end(bool all);
    void next(LogBook &book, const BookSettings &cfg, uint32_t now);

    AirClient _client;
    Step      _step = Step::Idle;
    struct List { MasterDrives drives; MasterRecords records; };
    std::unique_ptr<List>        _list;                   ///< Only while they are needed: 1 KB and 9 KB.
    std::unique_ptr<Recording>   _rec;
    std::unique_ptr<MasterNames> _names;
    Recorded  _which;                                     ///< What _rec is of...
    uint32_t  _row = 0;                                   ///< ...and how far it has come.
    size_t    _i = 0;
    uint32_t  _drives = 0, _waiting = 0;
    uint32_t  _skip = 0;                                  ///< One that does not read: not again until the list is another one.
    bool      _all = false, _recorded = true, _answered = false, _named = false, _newNames = false, _bad = false;
};
