/*
 * An ELM327-compatible chip on the master's UART2, with a car behind it that
 * has no CAN on its OBD port (sim::chip): what master/src/ObdChip.cpp talks to.
 *
 * The chip answers its AT commands as an ELM327 v1.5 does (echo on until ATE0,
 * every answer ending in the '>' prompt); the car answers on one protocol
 * (chip.carProto: 3 ISO 9141-2 by default) and nothing on the others - a K-line
 * protocol tried on a car that is not on it says "BUS INIT: ...ERROR", a J1850
 * one "NO DATA". The engine computer is the simulator's own (sim::ecmPidAnswer:
 * the same PIDs and values as the CAN car's), its VIN ecu.vin, its stored codes
 * ecu.ecmStored. Answers become readable after the K-line's time: an init the
 * first time a protocol is used (5-baud 2.5 s, fast init 0.3 s), each answer
 * chip.answerMs after the request.
 */
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "sim.h"
#include "sim_rtos.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace sim { Chip chip; }
using sim::chip;

static std::string s_line;       // the command being typed
static std::string s_out;        // the answer on its way
static uint64_t    s_readyAt = 0;

static void answer(const std::string &text, uint32_t afterMs) {
    s_out += text;
    s_readyAt = simrtos::nowUs() + (uint64_t)afterMs * 1000;
}

static std::string hex2(unsigned v) { char b[4]; std::snprintf(b, sizeof b, "%02X", v & 0xFF); return b; }
/** A hex number, or -1 (a malformed command must not throw). */
static long hexNum(const std::string &s) {
    if (s.empty()) return -1;
    long v = 0;
    for (char ch : s) {
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

/** The car's answer to an OBD-II request on the protocol in use, or "" (none). */
static std::string carAnswer(const std::string &c) {
    if (!chip.carOn) return "";
    const long svc = hexNum(c.substr(0, 2));
    if (svc == 0x01 && c.size() >= 4) {
        const long pid = hexNum(c.substr(2, 2));
        if (pid < 0) return "";
        uint8_t d[8];
        const int n = sim::ecmPidAnswer((uint8_t)pid, d);
        if (n < 0) return "";
        std::string s = "41" + hex2(pid);
        for (int i = 0; i < n; i++) s += hex2(d[i]);
        return s + "\r";
    }
    if (svc == 0x09 && c == "0902") {                // five messages of four bytes on the K-line
        std::string v = sim::ecu.vin;
        while (v.size() < 20) v = std::string(1, '\0') + v;
        std::string s;
        for (int m = 0; m < 5; m++) {
            s += "4902" + hex2(m + 1);
            for (int k = 0; k < 4; k++) s += hex2((uint8_t)v[m * 4 + k]);
            s += "\r";
        }
        return s;
    }
    if (svc == 0x03 && c == "03") {
        const auto &codes = sim::ecu.ecmStored;
        if (codes.empty()) return "NO DATA\r";
        std::string s;
        for (size_t i = 0; i < codes.size(); i += 3) {
            s += "43";
            for (size_t k = i; k < i + 3; k++) s += k < codes.size() ? hex2(codes[k] >> 8) + hex2(codes[k]) : "0000";
            s += "\r";
        }
        return s;
    }
    return "";
}

static void command(std::string c) {
    chip.commands++;
    for (auto &ch : c) ch = (char)toupper((unsigned char)ch);
    std::string pre = chip.echo ? c + "\r" : "";
    if (c == "ATZ") {
        chip.echo = true; chip.proto = 0; chip.inited = false;
        answer(c + "\r\rELM327 v1.5\r\r>", 600);
        return;
    }
    if (c == "ATE0") { chip.echo = false; answer(pre + "OK\r\r>", 5); return; }
    if (c == "ATE1") { chip.echo = true;  answer(pre + "OK\r\r>", 5); return; }
    if (c == "ATL0" || c == "ATL1" || c == "ATS0" || c == "ATS1" || c == "ATH0" || c == "ATH1" || c == "ATAT1") {
        answer(pre + "OK\r\r>", 5);
        return;
    }
    if (c.rfind("ATSP", 0) == 0 && c.size() == 5) {
        const long p = hexNum(c.substr(4));
        if (p < 0) { answer(pre + "?\r\r>", 5); return; }
        chip.proto = (uint8_t)p;
        chip.inited = false;
        chip.protosTried |= 1u << chip.proto;
        answer(pre + "OK\r\r>", 5);
        return;
    }
    if (c == "ATDPN") { answer(pre + std::to_string(chip.proto) + "\r\r>", 5); return; }
    if (c.size() >= 2 && c[0] != 'A') {               // an OBD-II request
        if (chip.proto >= 6) { chip.canRequests++; answer(pre + "CAN ERROR\r\r>", 50); return; }
        const bool kline = chip.proto >= 3 && chip.proto <= 5;
        uint32_t ms = chip.answerMs;
        std::string init;
        if (!chip.inited) {
            if (kline) {
                const bool ok = chip.carOn && chip.proto == chip.carProto;
                const uint32_t t = chip.proto == 5 ? 300 : 2500;
                if (!ok) { answer(pre + "BUS INIT: ...ERROR\r\r>", t); return; }
                init = "BUS INIT: ...OK\r";
                ms += t;
            }
            chip.inited = true;
        }
        if (!chip.carOn || chip.proto != chip.carProto) { answer(pre + init + "NO DATA\r\r>", ms + 100); return; }
        const std::string a = carAnswer(c);
        answer(pre + init + (a.empty() ? "NO DATA\r" : a) + "\r>", ms);
        return;
    }
    answer(pre + "?\r\r>", 5);
}

/* ── a K-line transceiver instead (chip.kline): the line, and the computer ── *
 *
 * The master drives the protocol itself (ObdChip.cpp). Every byte it sends
 * comes back from the transceiver (with chip.present: the transceiver wired);
 * the computer answers only at 10400 baud. Its wake-ups are read off the TX
 * pin's levels (chipTxDrive) on the virtual clock: 25 ms low after 300 ms
 * idle is KWP's fast init, a falling edge then eight 200 ms bits the address
 * at 5 baud. Its answers: 0x55 and the keywords (ISO 08 08, KWP E9 8F) 60 ms
 * after the stop bit, the inverted address 30 ms after the tester's inverted
 * keyword; a request's answers 30 ms after it (P2), one message after another;
 * no request for 5 s ends the session (P3). */
namespace {
struct KlByte { uint8_t b; uint64_t at; };
std::deque<KlByte> s_klRx;                        // what the master's UART receives, each from its time
std::vector<std::pair<uint64_t, int>> s_klEdges;  // the TX pin as a GPIO: (time, level)
std::vector<uint8_t> s_klReq;                     // the request coming in
uint64_t s_klFastEnd = 0;                         // a fast-init pulse ended here (0: none)
bool     s_klAwaitInv = false;                    // waiting for the inverted keyword...
uint8_t  s_klInv = 0;                             // ...this one
uint64_t s_klLastUs = 0;                          // the computer's last byte or request (P3)
constexpr uint64_t KL_BYTE_US = 962;              // ten bits at 10400 baud

void klPut(const std::vector<uint8_t> &b, uint64_t at) {
    for (uint8_t x : b) { s_klRx.push_back({x, at}); at += KL_BYTE_US; }
    s_klLastUs = at;
}
std::vector<uint8_t> klFrame(const std::vector<uint8_t> &data) {
    std::vector<uint8_t> f;
    if (chip.klSession == 3) f = {0x48, 0x6B, 0x10};
    else f = {(uint8_t)(0x80 | data.size()), 0xF1, 0x10};
    f.insert(f.end(), data.begin(), data.end());
    uint8_t s = 0;
    for (uint8_t x : f) s = (uint8_t)(s + x);
    f.push_back(s);
    return f;
}
int levelAt(uint64_t t) {                         // the TX pin's level at @p t (1 before any edge)
    int lv = 1;
    for (const auto &e : s_klEdges) { if (e.first > t) break; lv = e.second; }
    return lv;
}
/** The UART back on the pin: what the levels before it were. */
void klReadEdges() {
    for (size_t i = 1; i + 1 < s_klEdges.size(); i++) {
        const auto &prev = s_klEdges[i - 1], &fall = s_klEdges[i];
        if (prev.second != 1 || fall.second != 0 || fall.first - prev.first < 290000) continue;
        const auto &next = s_klEdges[i + 1];
        const uint64_t low = next.first - fall.first;
        if (next.second == 1 && low >= 22000 && low <= 28000 && i + 2 == s_klEdges.size()) {
            chip.klFastInits++;
            s_klFastEnd = next.first;                 // StartCommunication is due 25 ms on
            break;
        }
        const uint64_t t0 = fall.first, stop = s_klEdges.back().first;
        if (s_klEdges.back().second == 1 && stop >= t0 + 1750000 && stop <= t0 + 1850000) {
            unsigned addr = 0;
            for (int b = 0; b < 8; b++) addr |= (unsigned)levelAt(t0 + 300000 + 200000ull * b) << b;
            chip.klSlowInits++;
            chip.kl5BaudAddr = (int)addr;
            if (addr == 0x33 && chip.carOn && (chip.carProto == 3 || chip.carProto == 4) && chip.masterBaud == 10400) {
                const uint8_t kb1 = chip.carProto == 3 ? 0x08 : 0xE9, kb2 = chip.carProto == 3 ? 0x08 : 0x8F;
                const uint64_t at = stop + 200000 + 60000;        // W1 after the stop bit's end
                s_klRx.push_back({0x55, at});
                s_klRx.push_back({kb1, at + 6000});
                s_klRx.push_back({kb2, at + 12000});
                s_klLastUs = at + 12000;
                s_klAwaitInv = true;
                s_klInv = (uint8_t)~kb2;
            }
            break;
        }
    }
    s_klEdges.clear();
}
/** One request the computer has taken whole: its answers. */
void klAnswer(const std::vector<uint8_t> &d, uint64_t now) {
    chip.klRequests++;
    std::vector<std::vector<uint8_t>> msgs;
    if (d.size() >= 2 && d[0] == 0x01) {
        uint8_t v[8];
        const int n = sim::ecmPidAnswer(d[1], v);
        if (n >= 0) {
            std::vector<uint8_t> m = {0x41, d[1]};
            m.insert(m.end(), v, v + n);
            msgs.push_back(m);
        }
    } else if (d.size() >= 2 && d[0] == 0x09 && d[1] == 0x02) {
        std::string vin = sim::ecu.vin;
        while (vin.size() < 20) vin = std::string(1, '\0') + vin;
        for (int k = 0; k < 5; k++) {
            std::vector<uint8_t> m = {0x49, 0x02, (uint8_t)(k + 1)};
            for (int j = 0; j < 4; j++) m.push_back((uint8_t)vin[k * 4 + j]);
            msgs.push_back(m);
        }
    } else if (d.size() == 1 && d[0] == 0x03) {
        const auto &codes = sim::ecu.ecmStored;
        for (size_t i = 0; i == 0 || i < codes.size(); i += 3) {
            std::vector<uint8_t> m = {0x43};
            for (size_t k = i; k < i + 3; k++) {
                const uint16_t c = k < codes.size() ? codes[k] : 0;
                m.push_back((uint8_t)(c >> 8));
                m.push_back((uint8_t)c);
            }
            msgs.push_back(m);
        }
    }
    uint64_t at = now + 30000;                        // P2
    for (const auto &m : msgs) {
        const auto f = klFrame(m);
        klPut(f, at);
        at += f.size() * KL_BYTE_US + 30000;
    }
    if (msgs.empty()) s_klLastUs = now;
}
void klWrite(const uint8_t *data, size_t len) {
    const uint64_t now = simrtos::nowUs();
    for (size_t i = 0; i < len; i++) {
        if (chip.present) s_klRx.push_back({data[i], now + KL_BYTE_US});   // the echo
        if (!chip.carOn || chip.masterBaud != 10400) continue;              // the computer hears nothing
        const uint8_t b = data[i];
        if (s_klAwaitInv) {                           // the 5-baud init's last step
            s_klAwaitInv = false;
            if (b == s_klInv) {
                s_klRx.push_back({(uint8_t)~0x33, now + 30000});
                chip.klSession = chip.carProto;
                s_klLastUs = now + 30000;
            }
            continue;
        }
        if (chip.klSession && now > s_klLastUs + 5000000) {   // P3: the session ended (the stamp may lie ahead)
            chip.klSession = 0;
            chip.klSessionDrops++;
        }
        s_klReq.push_back(b);
        if (!chip.klSession) {
            static const uint8_t START[] = {0xC1, 0x33, 0xF1, 0x81, 0x66};
            const bool fast = s_klFastEnd && now - s_klFastEnd < 200000;
            if (!fast || s_klReq.size() > 5 || s_klReq.back() != START[s_klReq.size() - 1]) { s_klReq.clear(); continue; }
            if (s_klReq.size() < 5) continue;
            s_klReq.clear();
            s_klFastEnd = 0;
            if (chip.carProto != 5) continue;
            chip.klSession = 5;
            const std::vector<uint8_t> ok = {0x83, 0xF1, 0x10, 0xC1, 0xE9, 0x8F};
            std::vector<uint8_t> f = ok;
            uint8_t s = 0;
            for (uint8_t x : f) s = (uint8_t)(s + x);
            f.push_back(s);
            klPut(f, now + 30000);
            continue;
        }
        // A request, whole: ISO 9141-2 at its checksum, KWP at its length.
        const size_t n = s_klReq.size();
        size_t want = 0;
        if (chip.klSession == 3) {
            if (s_klReq[0] != 0x68) { s_klReq.clear(); continue; }
            uint8_t s = 0;
            for (size_t k = 0; k + 1 < n; k++) s = (uint8_t)(s + s_klReq[k]);
            if (n >= 5 && s == s_klReq.back()) want = n;
        } else {
            if ((s_klReq[0] & 0xC0) != 0xC0) { s_klReq.clear(); continue; }
            want = 3 + (s_klReq[0] & 0x3F) + 1;
        }
        if (!want || n < want) continue;
        if (now < s_klLastUs + 55000) chip.klBadTiming++;   // within P3 of its last answer, or over it
        s_klLastUs = now;
        const std::vector<uint8_t> dataPart(s_klReq.begin() + 3, s_klReq.end() - 1);
        s_klReq.clear();
        klAnswer(dataPart, now);
    }
}
size_t klRead(uint8_t *data, size_t max, uint32_t waitMs) {
    const uint64_t until = simrtos::nowUs() + (uint64_t)waitMs * 1000;
    for (;;) {
        size_t n = 0;
        while (n < max && !s_klRx.empty() && s_klRx.front().at <= simrtos::nowUs()) {
            data[n++] = s_klRx.front().b;
            s_klRx.pop_front();
        }
        if (n || simrtos::nowUs() >= until) return n;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}
}  // namespace

extern "C" void chipTxDrive(int, int level) { s_klEdges.push_back({simrtos::nowUs(), level ? 1 : 0}); }

extern "C" bool chipSerialStart(int, int, uint32_t baud) {
    chip.wired = true;
    chip.masterBaud = baud;
    if (chip.kline && !s_klEdges.empty()) klReadEdges();
    return true;
}
extern "C" void chipSerialWrite(const uint8_t *data, size_t len) {
    if (chip.kline) { klWrite(data, len); return; }
    if (!chip.present || chip.masterBaud != chip.baud) return;   // nobody there, or garbage
    for (size_t i = 0; i < len; i++) {
        const char ch = (char)data[i];
        if (ch == '\r') { const std::string c = s_line; s_line.clear(); if (!c.empty()) command(c); continue; }
        if (ch != '\n' && ch != ' ') s_line += ch;
    }
}
extern "C" size_t chipSerialRead(uint8_t *data, size_t max, uint32_t waitMs) {
    if (chip.kline) return klRead(data, max, waitMs);
    const uint64_t until = simrtos::nowUs() + (uint64_t)waitMs * 1000;
    while (s_out.empty() || simrtos::nowUs() < s_readyAt) {
        if (simrtos::nowUs() >= until) return 0;
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    const size_t n = s_out.size() < max ? s_out.size() : max;
    std::memcpy(data, s_out.data(), n);
    s_out.erase(0, n);
    return n;
}
