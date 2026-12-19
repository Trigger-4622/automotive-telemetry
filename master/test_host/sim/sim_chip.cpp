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
#include <string>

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

extern "C" bool chipSerialStart(int, int, uint32_t baud) { chip.wired = true; chip.masterBaud = baud; return true; }
extern "C" void chipSerialWrite(const uint8_t *data, size_t len) {
    if (!chip.present || chip.masterBaud != chip.baud) return;   // nobody there, or garbage
    for (size_t i = 0; i < len; i++) {
        const char ch = (char)data[i];
        if (ch == '\r') { const std::string c = s_line; s_line.clear(); if (!c.empty()) command(c); continue; }
        if (ch != '\n' && ch != ' ') s_line += ch;
    }
}
extern "C" size_t chipSerialRead(uint8_t *data, size_t max, uint32_t waitMs) {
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
