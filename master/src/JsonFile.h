/**
 * @file JsonFile.h
 * @brief ArduinoJson to and from a LittleFS file a block at a time.
 *
 * Given a File (a Stream), ArduinoJson writes each character with its own
 * write() and reads each with its own readBytes(c, 1): every one a call
 * through the VFS into the file system, its lock and its timeout. The car's
 * settings are 20-36 KB - as many calls for a save, a boot's load and a
 * settings upload, and the save's 600,000 in the simulator's learning drive
 * were 6 % of everything it did (callgrind, 2026-12-04). These hand
 * ArduinoJson the same bytes through a small buffer.
 *
 * Writer: what reached the file is written(), after flush() - a short write
 * (the partition full) still shows as fewer bytes than measureJson() said.
 */
#pragma once
#include <LittleFS.h>             // File (FS.h on the board, the mock here)
#include <stdint.h>
#include <stddef.h>

class JsonFileWriter {
public:
    explicit JsonFileWriter(File &f) : _f(f) {}
    ~JsonFileWriter() { flush(); }
    size_t write(uint8_t c) {
        _b[_n++] = c;
        if (_n == sizeof _b) flush();
        return 1;
    }
    size_t write(const uint8_t *s, size_t len) {
        for (size_t i = 0; i < len; i++) write(s[i]);
        return len;
    }
    void flush() {
        if (!_n) return;
        if (!_short) {
            const size_t w = _f.write(_b, _n);
            _out += w;
            if (w != _n) _short = true;          // nothing after a short write
        }
        _n = 0;
    }
    /** Bytes the file took (call flush() first). */
    size_t written() const { return _out; }
private:
    File    &_f;
    size_t   _n = 0, _out = 0;
    bool     _short = false;
    uint8_t  _b[128];
};

class JsonFileReader {
public:
    explicit JsonFileReader(File &f) : _f(f) {}
    int read() {
        if (_at == _n) {
            const int got = _f.read(_b, sizeof _b);
            _n = got > 0 ? (size_t)got : 0;
            _at = 0;
            if (!_n) return -1;
        }
        return _b[_at++];
    }
    size_t readBytes(char *s, size_t len) {
        size_t k = 0;
        for (; k < len; k++) {
            const int c = read();
            if (c < 0) break;
            s[k] = (char)c;
        }
        return k;
    }
private:
    File    &_f;
    size_t   _n = 0, _at = 0;
    uint8_t  _b[128];
};
