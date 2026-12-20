/*
 * What the master did that anything outside it could see: every CAN frame it
 * sent and every ESP-NOW packet it broadcast, in order and on the virtual
 * clock. scripts/owner_car_unchanged.py runs each scenario on two builds (this
 * branch and a reference such as main) and compares these, so a change meant
 * for other cars is shown to leave the owner's car exactly as it was.
 *
 * Written only when SIM_TRACE names a file: one line per scenario,
 *   <scenario> fails=<n> can=<count>:<hash> radio=<count>:<hash> fork=<key>
 * and with SIM_TRACE_FULL set, every frame and packet as text after it (for
 * finding the first difference). The hash is FNV-1a 64 over the bytes. The
 * fork is the car type the scenario ran as (vehicleSelect): one that is not
 * the owner's drives another car, and the script does not count it as his.
 *
 * This file is copied as it is into the reference build by the script, with
 * two one-line hooks (esp_now_send, the end of mainTask): keep it free of
 * anything the reference's harness may not have - it reads only
 * sim::transmitted, which every version of the harness keeps, and the fork
 * where the reference has forks at all.
 */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "sim.h"
#include "sim_rtos.h"

#if __has_include("Vehicle.h")
#include "Vehicle.h"
static const char *traceFork() { return vehicle().key; }
#else
/* A reference from before the forks: every scenario drove the owner's car. */
static const char *traceFork() { return "subaru/legacy-bm-2010"; }
#endif

namespace {
struct Fnv {
    uint64_t h = 1469598103934665603ULL;
    void add(const void *p, size_t n) {
        const uint8_t *b = (const uint8_t *)p;
        for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    }
    template <class T> void addv(T v) { add(&v, sizeof v); }
};
Fnv s_radio;
uint64_t s_radioN = 0;
std::vector<std::string> s_radioText;
bool fullWanted() { const char *f = std::getenv("SIM_TRACE_FULL"); return f && *f && *f != '0'; }
}

/** esp_now_send's hook: every packet the master broadcast, valid or not. */
void simTraceRadio(const uint8_t *data, size_t len) {
    if (!std::getenv("SIM_TRACE")) return;
    const uint64_t t = simrtos::nowUs();
    s_radio.addv(t);
    s_radio.addv((uint32_t)len);
    s_radio.add(data, len);
    s_radioN++;
    if (fullWanted()) {
        std::string line = "R " + std::to_string(t) + " ";
        char hx[4];
        for (size_t i = 0; i < len; i++) { std::snprintf(hx, sizeof hx, "%02X", data[i]); line += hx; }
        s_radioText.push_back(line);
    }
}

/** The end of a scenario: append its line (and, if wanted, its frames). */
void simTraceWrite(const char *scenario, int fails) {
    const char *path = std::getenv("SIM_TRACE");
    if (!path || !*path) return;
    Fnv can;
    for (const auto &r : sim::transmitted) {
        can.addv(r.tUs);
        can.addv((uint32_t)r.msg.identifier);
        can.addv((uint8_t)(r.msg.extd ? 1 : 0));
        can.addv((uint8_t)(r.msg.rtr ? 1 : 0));
        can.addv((uint8_t)r.msg.data_length_code);
        can.add(r.msg.data, r.msg.data_length_code > 8 ? 8 : r.msg.data_length_code);
    }
    FILE *f = std::fopen(path, "a");
    if (!f) return;
    std::fprintf(f, "%s fails=%d can=%zu:%016llx radio=%llu:%016llx fork=%s\n", scenario, fails,
                 sim::transmitted.size(), (unsigned long long)can.h,
                 (unsigned long long)s_radioN, (unsigned long long)s_radio.h, traceFork());
    if (fullWanted()) {
        for (const auto &r : sim::transmitted) {
            std::fprintf(f, "T %llu %s%X %u", (unsigned long long)r.tUs, r.msg.extd ? "x" : "",
                         (unsigned)r.msg.identifier, (unsigned)r.msg.data_length_code);
            for (int i = 0; i < (r.msg.data_length_code > 8 ? 8 : r.msg.data_length_code); i++)
                std::fprintf(f, " %02X", r.msg.data[i]);
            std::fprintf(f, "\n");
        }
        for (const auto &l : s_radioText) std::fprintf(f, "%s\n", l.c_str());
    }
    std::fclose(f);
}
