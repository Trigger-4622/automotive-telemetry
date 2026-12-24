#pragma once
/**
 * @file air_master.h
 * @brief A master to test the Home Assistant node with on a PC: recordings as
 *        the master writes them, and its side of the API by radio. The real
 *        one's is master/src/AirApi.cpp, tested with the same node in
 *        master/test_host (air_*).
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "AirClient.h"
#include "MasterApi.h"

/** A recording as the master writes it: these values, ten rows a second. */
struct Tape {
    std::string file;
    std::vector<uint16_t> ids;
    uint32_t rows = 0;
    Tape(std::vector<uint16_t> which, uint32_t session, uint32_t startMs) : ids(std::move(which)) {
        file = std::string("TLG1") + char(1) + char(10) + char(ids.size()) + char(0);
        put(session);
        put(startMs);
        for (uint16_t id : ids) { file += char(id & 255); file += char(id >> 8); }
    }
    void put(uint32_t v) { for (int i = 0; i < 4; i++) file += char(v >> (8 * i) & 255); }
    void row(uint32_t ms, const std::map<uint16_t, float> &v) {
        put(ms);
        for (uint16_t id : ids) {
            const float f = v.count(id) ? v.at(id) : NAN;
            uint32_t u;
            std::memcpy(&u, &f, 4);
            put(u);
        }
        rows++;
    }
    bool play(Recording &r, size_t piece) const {
        for (size_t i = 0; i < file.size(); i += piece)
            if (!r.feed((const uint8_t *)file.data() + i, std::min(piece, file.size() - i))) return false;
        return true;
    }
};

/** The master's side of AirPacket.h, as short as it gets (the real one:
 *  master/src/AirApi.cpp, tested with this node in master/test_host). */
struct AirMaster : AirClient::Radio {
    std::map<std::string, std::string> files;                  ///< path -> what GET answers
    bool reads = true, there = true;                           ///< It lets this node read; it is in reach.
    double loss = 0;
    int status = 0;                                            ///< Refuse everything with this.
    std::vector<std::string> asked;                            ///< Each new question's path.
    std::vector<std::vector<uint8_t>> toNode;
    size_t pieces = 0;
    int breakAfter = -1;                                       ///< Out of reach after so many pieces more.
    std::mt19937 rng{7};
    uint16_t tag = 0;
    bool lost() { return loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < loss; }
    void send(const uint8_t *d, size_t n) override {
        AirAsk a = {};
        if (airType(d, (int)n) != AIR_ASK) { std::printf("  FAIL a question that is none\n"); std::abort(); }
        if (!reads || !there || lost()) return;
        std::memcpy(&a, d, n);
        if (a.head.tag != tag) { tag = a.head.tag; asked.push_back(a.path); }
        std::string path = a.path;
        const bool rows = path.size() > 7 && path.compare(path.size() - 7, 7, "&rows=1") == 0;
        if (rows) path.resize(path.size() - 7);
        const uint16_t say = status ? (uint16_t)status : files.count(path) ? 200 : 404;
        const std::string none, &f = say == 200 ? files[path] : none;
        const uint8_t cols = rows && f.size() > 16 ? (uint8_t)f[6] : 0;
        const size_t head = 16 + 2 * cols, row = 4 + 4 * cols;
        uint32_t total = (uint32_t)(rows && cols ? (f.size() - head) / row : f.size());
        const uint32_t end = a.until && a.until < total ? a.until : total;
        AirRows pack;
        for (int left = a.pieces; left > 0; left--) {
            AirPiece p;
            airHead(p.head, AIR_PIECE, a.head.tag);
            p.status = say;
            p.at = a.at;
            p.total = total;
            p.count = 0;
            size_t k = 0;
            if (cols) {
                pack.begin(cols, (uint8_t)f[5]);
                while (a.at + p.count < end && p.count < 255) {
                    const uint8_t *r = (const uint8_t *)f.data() + head + (a.at + p.count) * row;
                    const size_t w = pack.pack((uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24, r + 4, p.data + k, AIR_DATA - k);
                    if (!w) break;
                    k += w;
                    p.count++;
                }
            } else if (a.at < end) {
                k = std::min<size_t>(AIR_DATA, end - a.at);
                std::memcpy(p.data, f.data() + a.at, k);
                p.count = (uint8_t)k;
            }
            a.at += p.count;
            p.more = p.count && left > 1 && a.at < end;
            pieces++;
            if (breakAfter > 0 && !--breakAfter) there = false;
            if (there && !lost()) toNode.push_back(std::vector<uint8_t>((uint8_t *)&p, (uint8_t *)&p + AIR_PIECE_HEAD + k));
            if (!p.more) break;
        }
    }
    void list(const std::vector<std::pair<int, const Tape *>> &drives, const char *more = "") {
        std::string l = "{\"on\":true,\"rec\":false,\"files\":[";
        for (auto &d : drives) {
            char b[160], name[40];
            std::snprintf(b, sizeof b, "%s{\"name\":\"%05d.tlg\",\"bytes\":%zu,\"rows\":%u,\"secs\":%u,\"hz\":10,\"cols\":%zu,\"rec\":false}",
                          l.back() == '[' ? "" : ",", d.first, d.second->file.size(), d.second->rows, d.second->rows / 10, d.second->ids.size());
            l += b;
            std::snprintf(name, sizeof name, "/api/log?f=%05d.tlg", d.first);
            files[name] = d.second->file;
        }
        files["/api/logs"] = l + more + "]}";
        if (!files.count("/api/config")) files["/api/config"] = "{\"signals\":[]}";
    }
};
