/** @file LittleFS.h  Files that outlive a restart (Arduino.h). */
#pragma once
#include "Arduino.h"

namespace board {
extern std::map<std::string, std::string> files;
extern int writes;                          ///< Files written.
extern long flashRoom;                      ///< Bytes a write may still take, -1 = enough.
}
class File {
public:
    File() {}
    File(const std::string &path, bool write) : _path(path), _open(true), _write(write) { if (write) board::files[path].clear(); }
    explicit operator bool() const { return _open; }
    size_t size() const { return board::files[_path].size(); }
    size_t write(const uint8_t *d, size_t n) {
        if (board::flashRoom >= 0 && (long)n > board::flashRoom) n = (size_t)board::flashRoom;
        if (board::flashRoom >= 0) board::flashRoom -= (long)n;
        board::files[_path].append((const char *)d, n);
        return n;
    }
    size_t read(uint8_t *d, size_t n) {
        const std::string &f = board::files[_path];
        n = std::min(n, f.size() - _at);
        std::memcpy(d, f.data() + _at, n);
        _at += n;
        return n;
    }
    String readString() { return String(board::files[_path]); }
    void close() { if (_open && _write) board::writes++; _open = false; }
private:
    std::string _path;
    bool _open = false, _write = false;
    size_t _at = 0;
};
class LittleFSMock {
public:
    bool begin(bool, const char *, uint8_t, const char *) { return true; }
    File open(const char *p, const char *how) { return *how == 'r' && !board::files.count(p) ? File() : File(p, *how == 'w'); }
    bool rename(const char *a, const char *b) { board::files[b] = board::files[a]; board::files.erase(a); return true; }
    bool remove(const char *p) { return board::files.erase(p) > 0; }
};
extern LittleFSMock LittleFS;
