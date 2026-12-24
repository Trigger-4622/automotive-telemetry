#pragma once
/**
 * @file MasterApi.h
 * @brief What the node reads from the master's API (AirClient.h) - the
 *        answers its portal page gets: the list of recorded drives
 *        (/api/logs), a drive (/api/log?f=00012.tlg) and the names of the
 *        car's custom values (/api/config). Read a piece at a time as it
 *        comes, never kept whole. Plain C++.
 */
#include <stddef.h>
#include <stdint.h>

#include "AirPacket.h"
#include "LogBook.h"
#include "Settings.h"
#include "TelemetryListener.h"

/**
 * The flat objects of one list in a JSON document: {"files":[{"name":"a",...},
 * ...]}. The wanted keys' values land in their fields as text ("" when the
 * object has none), and item() is called at each object's end. With no list
 * named, the document itself is the one object.
 */
class JsonList {
public:
    struct Field { const char *key; char *to; size_t cap; };
    JsonList(const char *list, const Field *fields, size_t n) : _list(list), _field(fields), _n(n) { clear(); }
    virtual ~JsonList() {}
    void feed(const char *data, size_t n);
    bool found() const { return _found; }         ///< There was such a list (or a document).
protected:
    virtual void item() = 0;
private:
    void clear();
    void value();
    const char  *_list;
    const Field *_field;
    size_t _n;
    char   _text[64], _key[24];
    uint8_t _len = 0;
    int    _depth = 0, _at = 0;                   ///< _at: how deep the wanted objects' own keys are, 0 = not in one.
    bool   _string = false, _escape = false, _isString = false, _found = false;
};

/** Names for the car's own custom values (0x3000 and up) out of /api/config, or a settings file. */
class MasterNames : public JsonList {
public:
    explicit MasterNames(Settings &to) : JsonList("signals", _f, 2), _to(to) {}
    int  named() const { return _count; }
    bool changed() const { return _changed; }     ///< One of them is new, or another than before.
private:
    void item() override;
    Settings &_to;
    char  _metric[8] = "", _name[48] = "";
    const Field _f[2] = {{"metric", _metric, sizeof _metric}, {"name", _name, sizeof _name}};
    int   _count = 0;
    bool  _changed = false;
};

/** One recorded drive, as /api/logs lists it. */
struct Recorded { uint32_t number = 0, bytes = 0, rows = 0, seconds = 0; };

/** /api/logs: the drives that are over and hold something, oldest first. */
class MasterDrives : public JsonList {
public:
    static constexpr size_t MOST = 64;            ///< The master lists no more.
    MasterDrives() : JsonList("files", _f, 5) {}
    size_t count() const { return _n; }
    const Recorded &operator[](size_t i) const { return _d[i]; }
    /** One is being recorded just now. */
    bool recording() const { return _open; }
private:
    void item() override;
    char _name[16] = "", _bytes[12] = "", _rows[12] = "", _rec[8] = "", _secs[16] = "";
    const Field _f[5] = {{"name", _name, sizeof _name}, {"bytes", _bytes, sizeof _bytes}, {"rows", _rows, sizeof _rows},
                         {"rec", _rec, sizeof _rec}, {"secs", _secs, sizeof _secs}};
    Recorded _d[MOST];
    size_t   _n = 0;
    bool     _open = false;
};

/** /api/logs' own two words: whether it records drives at all. */
class MasterRecords : public JsonList {
public:
    MasterRecords() : JsonList(nullptr, _f, 1) {}
    bool on() const { return _on[0] != 'f'; }     ///< Not "false".
private:
    void item() override {}
    char _on[8] = "";
    const Field _f[1] = {{"on", _on, sizeof _on}};
};

/**
 * A drive as the master recorded it (master/src/DriveLog.h: "TLG1", a header,
 * then rows of values), run through a log book of its own as it comes in.
 * adopt() takes the outcome over; dropped half way, nothing has happened.
 */
class Recording {
public:
    void begin(const BookState &live, const Recorded &which, const BookSettings &cfg);
    /** The file as it is. @return false when it is no recording. */
    bool feed(const uint8_t *data, size_t n);
    /** Rows of it as they come by radio (AirRows), after its head. @return false: they do not read. */
    bool feed(const AirPiece &p, size_t n);
    /** Its head - the header and which values it has - is in; so many bytes at the most. */
    bool headRead() const { return _idsRead; }
    static constexpr size_t HEADER = 16, HEAD_MOST = HEADER + 2 * AirRows::COLUMNS;
    /** Its clocks, once the header is in: the master's uptime at its start. */
    bool headerRead() const { return _columns > 0; }
    uint32_t startMs() const { return _startMs; }
    uint32_t session() const { return _session; }
    /** When it began, where that can be told: before its rows. */
    void startedAt(int64_t unixTime) { _startAt = unixTime; }
    uint32_t rows() const { return _rows; }
    /** The file has come whole: into the book. */
    void adopt(LogBook &live, bool news);

private:
    void row(uint32_t ms, const uint8_t *values);
    static constexpr size_t COLUMNS = AirRows::COLUMNS;
    LogBook           _book;
    TelemetryListener _car;
    BookSettings      _cfg;
    Recorded          _which;
    int64_t  _startAt = 0;
    uint32_t _startMs = 0, _session = 0, _rows = 0, _lastMs = 0;
    uint16_t _id[COLUMNS] = {0};
    uint8_t  _columns = 0, _hz = 10;
    uint8_t  _buf[4 + 4 * COLUMNS];
    size_t   _have = 0;
    bool     _idsRead = false, _bad = false;
};
