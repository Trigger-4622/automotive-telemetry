/**
 * @file scenarios.cpp
 * @brief End-to-end scenarios: the unmodified master firmware (setup/loop and
 *        all its tasks) running in the simulated car. Usage: sim <scenario>
 *        [-v]. Exit code 0 = every check passed.
 */
#include <ArduinoJson.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Arduino.h"
#include "LittleFS.h"
#include "DiagCodes.h"
#include "FwUpdate.h"
#include "esp_ota_ops.h"
#include "DriveLog.h"
#include "Mem.h"
#include "PhoneLink.h"
#include "RawRec.h"
#include "Elm327.h"
#include "ObdChip.h"
#include "esp_sleep.h"
#include "Biu.h"
#include "Computers.h"
#include <array>
#include "DtcText.h"
#include "FrameBits.h"
#include "LastSecond.h"
#include "Learner.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "../../../nodes/home-assistant/src/AirClient.h"
#include "AirApi.h"
#include "air_home.h"
#include "MsClock.h"
#include "Ssm2.h"
#include "hal/twai_ll.h"
#include "sim.h"
#include "WebServer.h"
#include "WiFi.h"
#include "esp_wifi.h"
#include <map>
#include <random>

/* ───────────────────────────── check plumbing ─────────────────────────── */

static int s_fails = 0, s_checks = 0;
static void check(bool ok, const char *what, const std::string &info = "") {
    s_checks++;
    if (!ok) s_fails++;
    std::printf("  %s %-62s %s\n", ok ? "ok  " : "FAIL", what, info.c_str());
}
static std::string fmt(const char *f, ...) __attribute__((format(gnu_printf, 1, 2)));
static std::string fmt(const char *f, ...) {
    char b[256]; va_list ap; va_start(ap, f); std::vsnprintf(b, sizeof(b), f, ap); va_end(ap);
    return b;
}
static double tNow() { return sim::elapsedS(); }
static uint64_t s_t0 = 0;     // virtual time at boot (the clock may not start at 0)
static double tOf(uint64_t us) { return (us - s_t0) / 1e6; }

/**
 * The settle wait (start_delay_s, BUS_SETTLE_S by default) keeps the master
 * listen-only for its first seconds on the bus. The scenarios written before
 * it time their checks from the moment the bus comes up, so boot() turns it
 * off for them - the way a user would, in the stored file. Scenarios about
 * the wait itself, and the real device's file, set s_keepSettle first.
 */
static bool s_keepSettle = false;
static void settleOff() {
    const char *path = simfs::files.count("/config.json") ? "/config.json"
                     : simfs::files.count("/config.tmp")  ? "/config.tmp" : nullptr;
    if (!path) {
        simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"start_delay_s":0})",
                                           (int)MasterConfig::CFG_VERSION);
        return;
    }
    std::string &t = simfs::files[path];
    const size_t brace = t.find('{');
    if (brace == std::string::npos || t.find("\"start_delay_s\"") != std::string::npos) return;
    const size_t next = t.find_first_not_of(" \t\r\n", brace + 1);
    t.insert(brace + 1, next != std::string::npos && t[next] == '}' ? "\"start_delay_s\":0"
                                                                     : "\"start_delay_s\":0,");
}

/** Start the car and boot the firmware (after any presets). */
static void boot() {
    if (!s_keepSettle) settleOff();
    s_t0 = simrtos::nowUs(); sim::start(); setup();
}

/** Run the Arduino loop until virtual time @p untilS. */
static void runUntil(double untilS) {
    while (tNow() < untilS && !sim::sleepEntered) loop();
}

/** Merge settings into the stored config file before boot, as if they had
 *  been saved from the portal on an earlier drive. */
static void portalPostBeforeBoot(const char *json) {
    JsonDocument cfg, add;
    deserializeJson(cfg, simfs::files["/config.json"]);
    deserializeJson(add, json);
    for (JsonPairConst kv : add.as<JsonObjectConst>()) cfg[kv.key()] = kv.value();
    std::string out;
    serializeJson(cfg, out);
    simfs::files["/config.json"] = out;
}

/** Store a settings upload as the portal's POST handler does: written to the
 *  flash as it arrives, in the server's 1436-byte pieces. */
static void portalStore(const std::string &body) {
    File f = LittleFS.open(MasterConfig::UPLOAD_PATH, "w");
    for (size_t at = 0; at < body.size(); at += 1436)
        f.write((const uint8_t *)body.data() + at, std::min<size_t>(1436, body.size() - at));
    f.close();
}

/** Apply a settings change exactly as the portal's POST handler does. */
static bool portalPost(const char *json, std::string *why = nullptr) {
    portalStore(json);
    char w[120] = "";
    const bool ok = Cfg.applyFile(MasterConfig::UPLOAD_PATH, w, sizeof w);
    if (why) *why = w;
    return ok;
}

static uint64_t txCount(std::function<bool(const twai_message_t &)> f, double fromS, double toS = 1e9) {
    uint64_t n = 0;
    for (const auto &r : sim::transmitted)
        if (tOf(r.tUs) >= fromS && tOf(r.tUs) < toS && f(r.msg)) n++;
    return n;
}
static bool isObd(const twai_message_t &m, int pid = -1) {
    if (m.identifier != 0x7E0 && m.identifier != 0x7DF) return false;
    if ((m.data[0] & 0xF0) != 0x00 || m.data[1] != 0x01) return false;
    const uint8_t n = m.data[0] & 0x0F;
    if (n < 2 || n > 7) return false;
    if (pid < 0) return true;
    for (uint8_t k = 2; k <= n; k++)
        if (m.data[k] == pid) return true;
    return false;
}
static bool isObdReq(const twai_message_t &m) { return isObd(m); }   // any PID, for txCount
/** A request of the OBD-II services carried by ISO-TP - trouble codes (03 07
 *  0A), clear (04), vehicle information (09) - to the ECM, the TCM or all. */
static bool isObdIso(const twai_message_t &m) {
    if (m.identifier != 0x7E0 && m.identifier != 0x7E1 && m.identifier != 0x7DF) return false;
    if ((m.data[0] & 0xF0) != 0x00) return false;
    const uint8_t s = m.data[1];
    return s == 0x03 || s == 0x04 || s == 0x07 || s == 0x0A || s == 0x09;
}
/** An SSM2 request frame (single, first or consecutive; not our flow control,
 *  which answers whichever service the ECU is replying to). */
static bool isSsm(const twai_message_t &m) {
    return m.identifier == 0x7E0 && !isObd(m) && !isObdIso(m) && (m.data[0] & 0xF0) != 0x30;
}
static bool anyFrame(const twai_message_t &) { return true; }

static const sim::Shown *shown(uint16_t id) {
    auto it = sim::displayed.find(id);
    return it == sim::displayed.end() ? nullptr : &it->second;
}
static bool freshNear(uint16_t id, double want, double tol, std::string &info) {
    const sim::Shown *s = shown(id);
    if (!s) { info = "never shown"; return false; }
    const double age = (simrtos::nowUs() - s->tUs) / 1e3;
    info = fmt("shown %.2f (truth %.2f), %.0f ms old", s->value, want, age);
    return age < 1500 && std::fabs(s->value - want) <= tol;
}

static int sourceOf(uint16_t id) {
    static MetricViewM mv[192];
    const size_t n = masterGetMetrics(mv, 192);
    for (size_t i = 0; i < n; i++) if (mv[i].id == id) return mv[i].source;
    return -1;
}

struct SigInfo { bool found; RtSignal s; };
static SigInfo learnedFor(uint16_t metric) {
    Cfg.lock();
    SigInfo r = {false, {}};
    for (const auto &s : Cfg.signals) if (s.metricId == metric) { r = {true, s}; break; }
    Cfg.unlock();
    return r;
}
static std::string sigStr(const SigInfo &si) {
    if (!si.found) return "none";
    return fmt("0x%03X start %u len %u %s x%.4f %+.2f mode %u", si.s.canId, si.s.startBit,
               si.s.bitLength, si.s.bigEndian ? "BE" : "LE", si.s.scale, si.s.offset, si.s.mode);
}

static int simBugs() {
    int n = 0;
    for (const auto &l : sim::logLines) if (l.find("SIM-BUG") != std::string::npos) n++;
    return n;
}
/** @param allowedErr An error line containing this is expected (the scenario's own subject). */
static void commonChecks(const char *allowedErr = nullptr) {
    MasterStats st; masterGetStats(st);
    check(simBugs() == 0, "no misuse of RTOS/driver detected by the simulator", fmt("%d", simBugs()));
    check(sim::bugUninstallWhileWaiting == 0, "driver never uninstalled under a waiting task");
    check(sim::espBadPackets == 0, "every ESP-NOW packet valid for the displays",
          fmt("%llu bad", (unsigned long long)sim::espBadPackets));
    check(sim::espSeqGaps == 0, "ESP-NOW sequence has no gaps", fmt("%llu", (unsigned long long)sim::espSeqGaps));
    check(sim::espPackets > 0, "the displays received packets", fmt("%llu", (unsigned long long)sim::espPackets));
    std::vector<std::string> errs;
    for (const auto &l : sim::logLines)
        if (l.find("] E ") != std::string::npos && (!allowedErr || l.find(allowedErr) == std::string::npos))
            errs.push_back(l);
    check(errs.empty(), "no error lines in the firmware log", errs.empty() ? "" : errs[0]);
    // A fit better than perfect means the regression lost its precision.
    double worst = 0;
    for (const auto &l : sim::logLines) {
        const size_t p = l.find("(r2 ");
        if (p != std::string::npos) worst = std::max(worst, std::atof(l.c_str() + p + 4));
    }
    check(worst <= 1.0, "every learner fit is a valid r2 (<= 1)", fmt("worst %.5f", worst));
}

/* ─────────────────────────────── scenarios ────────────────────────────── */

using namespace sim;

/** Default config, a drive: listen → OBD → SSM, learning takes over. */
static void scAuto() {
    boot();
    runUntil(6);
    auto c = controller();
    check(c.installed && c.mode == TWAI_MODE_NORMAL, "controller up in normal mode");
    check(masterPidSupported(0x0C) && masterPidSupported(0x42), "OBD-II bitmaps read, incl. range 0x40");
    MasterStats st; masterGetStats(st);
    check(st.obdPhysical, "OBD-II uses physical addressing (0x7E0)");

    runUntil(30);
    std::string info;
    const Truth tr = truth();
    check(freshNear(METRIC_ID_COOLANT_TEMP, tr.coolant, 3, info), "coolant reaches the displays", info);
    check(freshNear(METRIC_ID_RPM, tr.rpm, 400, info), "RPM reaches the displays", info);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.responses > 10, "SSM2 initialised and answering",
          fmt("init %d, %u ok, %u err, last '%s'", ss.initOk, ss.responses, ss.errors, ss.lastErr));
    check(ss.errors == 0, "no failed SSM2 exchanges", fmt("%u", ss.errors));
    check(shown(METRIC_ID_SSM_KNOCK_CORR) != nullptr, "SSM2-only value (knock correction) shown");
    check(txCount([](const twai_message_t &m) { return isSsm(m) && m.data[0] == 0x10; }, 10) > 0,
          "SSM2 sends multi-frame reads (ISO-TP)");

    runUntil(150);
    const SigInfo rpm = learnedFor(METRIC_ID_RPM), spd = learnedFor(METRIC_ID_SPEED),
                  thr = learnedFor(METRIC_ID_THROTTLE);
    check(rpm.found && rpm.s.canId == 0x231 && rpm.s.startBit == 16 && rpm.s.bitLength == 16 &&
          !rpm.s.bigEndian && std::fabs(rpm.s.scale - 0.25f) < 0.01f, "RPM learned: 0x231 bytes 2-3", sigStr(rpm));
    check(rpm.found && rpm.s.mode == SIG_VERIFIED, "RPM signal verified", sigStr(rpm));
    check(spd.found && spd.s.canId == 0x252 && spd.s.bigEndian, "speed learned: 0x252 Motorola", sigStr(spd));
    check(thr.found && thr.s.canId == 0x232 && thr.s.startBit == 0 && thr.s.bitLength == 8,
          "throttle learned: 0x232 byte 0", sigStr(thr));
    const SigInfo brk = learnedFor(METRIC_ID_SW_BRAKE);
    check(brk.found && brk.s.canId == 0x3B1 && brk.s.startBit == 42, "brake switch learned: 0x3B1 bit 42", sigStr(brk));
    check(sourceOf(METRIC_ID_RPM) == SRC_RAW, "RPM now read from the bus", fmt("source %d", sourceOf(METRIC_ID_RPM)));

    runUntil(200);
    // (Asked once every learn_recheck_s, 30 s, to check the learned signal.)
    check(txCount([](const twai_message_t &m) { return isObd(m, 0x0C); }, 185, 200) <= 1,
          "RPM no longer requested over OBD-II once learned (a re-check at most)");
    check(freshNear(METRIC_ID_RPM, truth().rpm, 250, info), "RPM from the bus tracks the engine", info);
    // Requests stay within their design pacing: SSM2 at most one exchange per
    // 100 ms, and OBD-II only the PIDs nothing better covers.
    const double ssmX = txCount([](const twai_message_t &m) {
        return isSsm(m) && ((m.data[0] & 0xF0) == 0x10 || (m.data[0] & 0xF0) == 0x00); }, 190, 200) / 10.0;
    check(ssmX <= 10.5, "SSM2 exchanges paced to <= 10/s", fmt("%.1f/s", ssmX));
    const double obdR = txCount([](const twai_message_t &m) { return isObd(m); }, 190, 200) / 10.0;
    check(obdR < 80, "OBD-II request rate bounded", fmt("%.1f/s", obdR));
    for (int pid : {0x0C, 0x0D, 0x11})
        check(txCount([pid](const twai_message_t &m) { return isObd(m, pid); }, 185, 200) <= 1,
              fmt("PID %02X not requested once learned from the bus (a re-check at most)", pid).c_str());
    bool fieldDup = false;
    Cfg.lock();
    for (size_t i = 0; i < Cfg.signals.size(); i++)
        for (size_t j = i + 1; j < Cfg.signals.size(); j++) {
            const auto &a = Cfg.signals[i], &b = Cfg.signals[j];
            if (a.publishes() && b.publishes() && a.canId == b.canId &&
                a.startBit == b.startBit && a.bitLength == b.bitLength && a.metricId != b.metricId)
                fieldDup = true;
        }
    Cfg.unlock();
    check(!fieldDup, "no two metrics learned onto the same (can_id, start, len)");
    masterGetStats(st);
    check(st.guardTrips == 0, "bus guard never tripped on a clean bus");
    check(st.errWhileTx == 0 && st.errIdle == 0, "no bus errors counted");
    std::vector<LearnView> lv(128); const size_t nl = learnerStatus(lv.data(), 128);
    int learnedN = 0; for (size_t i = 0; i < nl; i++) if (lv[i].state == LS_LEARNED) learnedN++;
    check(learnedN >= 5, "the portal lists every distinct value read from the bus", fmt("%d", learnedN));
    commonChecks();
}

/** Listen-only from boot with a mapped signal: nothing may be transmitted. */
static void scSilent() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":4,"signals":[
        {"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,"scale":0.25,
         "offset":0,"metric":268,"mode":3,"ref":268,"learned":true,"name":"learned 010C"}]})";
    boot();
    runUntil(60);
    auto c = controller();
    check(c.installed && c.mode == TWAI_MODE_LISTEN_ONLY, "controller is listen-only");
    check(transmitted.empty(), "not one frame transmitted", fmt("%zu", transmitted.size()));
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 250, info), "RPM from the mapped frame reaches the displays", info);
    check(learnedFor(METRIC_ID_RPM).found, "the mapped signal survived boot");
    commonChecks();
}

/** SILENT and back, live from the portal. */
static void scModeSwitch() {
    boot();
    runUntil(20);
    check(controller().mode == TWAI_MODE_NORMAL && reinstalls == 1, "starts in normal mode");
    portalPost(R"({"diag_mode":4})");
    runUntil(25);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "SILENT switches the controller to listen-only live",
          fmt("reinstalls %d", reinstalls));
    check(txCount(anyFrame, 24, 40) == 0, "nothing transmitted while silent");
    runUntil(40);
    portalPost(R"({"diag_mode":0})");
    runUntil(50);
    check(controller().mode == TWAI_MODE_NORMAL, "AUTO switches it back");
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 45, 50) > 0, "OBD-II requests resume");
    commonChecks();
}

/** Errors on every other frame we send: pause, pause, listen-only, resume. */
static void scGuard() {
    boot();
    runUntil(20);
    faults.errorPerOwnFrame = 0.5;
    runUntil(30);
    MasterStats st; masterGetStats(st);
    check(st.guardTrips == 1 && st.guardPauseMs > 0, "first trip pauses requests",
          fmt("trips %u, pause %u ms, errTx %u", st.guardTrips, st.guardPauseMs, st.errWhileTx));
    check(txCount(anyFrame, 22, 30) < 10, "nothing (or next to nothing) sent while paused",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 22, 30)));
    runUntil(160);
    masterGetStats(st);
    check(st.guardTrips >= 3 && st.guardSilent, "third trip forces listen-only", fmt("trips %u", st.guardTrips));
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "controller really is listen-only");
    const double tSilent = tNow();
    runUntil(tSilent + 20);
    check(txCount(anyFrame, tSilent + 1, tSilent + 20) == 0, "silence holds");
    faults.errorPerOwnFrame = 0;
    diagGuardReset();
    runUntil(tNow() + 10);
    check(controller().mode == TWAI_MODE_NORMAL, "Resume puts the controller back to normal");
    check(txCount([](const twai_message_t &m) { return isObd(m); }, tNow() - 5) > 0, "requests resume");
    check(bugUninstallWhileWaiting == 0, "no reinstall while a task waited in the driver");
    // The injected errors are expected; the firmware's own error lines about them are too.
    int unexpected = 0;
    for (const auto &l : logLines)
        if (l.find("] E ") != std::string::npos && l.find("bus guard") == std::string::npos) unexpected++;
    check(unexpected == 0 && simBugs() == 0, "no other errors", fmt("%d", unexpected));
}

/** Both guards switched off: the user accepted the risk, requests continue
 *  through errors on our frames and even through bus-off. (With only the
 *  transmit guard off, a bus-off latches listen-only: busoff_guard_off.) */
static void scGuardOff() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"guard":false,"rx_guard":false})";
    boot();
    runUntil(20);
    faults.errorPerOwnFrame = 0.08;
    runUntil(60);
    MasterStats st; masterGetStats(st);
    check(st.guardTrips == 0 && !st.busOffStorm, "no trips with the guard off (below bus-off storm)");
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 50, 60) > 20, "requests keep going");
    check(st.errWhileTx > 0, "errors still counted for the portal", fmt("%u", st.errWhileTx));
}

/** Errors that have nothing to do with us must not trip the guard. */
static void scIdleErrors() {
    boot();
    runUntil(10);
    faults.idleErrorsPerSec = 2;
    runUntil(130);
    MasterStats st; masterGetStats(st);
    check(st.errIdle > 50, "idle errors seen", fmt("idle %u, ours %u", st.errIdle, st.errWhileTx));
    check(st.guardTrips == 0, "guard not tripped by errors that are not ours",
          fmt("trips %u, counted as ours %u", st.guardTrips, st.errWhileTx));
}

/** Bus-off: recover, trip the guard once, resume after the pause. */
static void scBusOff() {
    boot();
    runUntil(20);
    faults.busOffNow = true;
    runUntil(22);
    MasterStats st; masterGetStats(st);
    check(controller().state == TWAI_STATE_RUNNING, "controller recovered from bus-off",
          fmt("state %d", controller().state));
    check(st.guardTrips == 1, "bus-off counted as a guard trip", fmt("%u", st.guardTrips));
    check(txCount(anyFrame, 21, 45) < 5, "requests paused after bus-off");
    runUntil(60);
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 55, 60) > 0, "requests resume after the pause");
}

/** SSM2 only, with one address the ECU refuses. */
static void scSsmBadAddress() {
    ecu.ssmBadAddress = 0x000113;       // oil temperature
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(40);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.refused == 1, "the refused address was found and dropped", fmt("refused %u, nrc %u", ss.refused, ss.nrcs));
    const uint64_t bad = ssmReadsWithBad;
    runUntil(80);
    check(ssmReadsWithBad == bad, "never asked again", fmt("%llu then %llu",
          (unsigned long long)bad, (unsigned long long)ssmReadsWithBad));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "slow values still read (coolant)", info);
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "RPM read over SSM2", info);
    check(ss.errors == 0, "no failed exchanges", fmt("%u", ss.errors));
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 1) == 0, "SSM-only mode sends no OBD-II");
    commonChecks();
}

/** The power steering pressure switch (SSM2 0x62 bit 3, supported on this car:
 *  capability byte 13 is 0xCE) is published as METRIC_ID_SW_PWR_STEER - on the
 *  car it closes at full lock while parking (2026-11-28 drive: 0x451 bit 49
 *  matched it 106 of 106). */
static void scSsmPowerSteer() {
    ecu.ssmPartialCaps = true;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":0})";
    boot();
    runUntil(30);
    float v = -1; uint32_t age = 0; uint8_t src = 0;
    bool have = metricLookup(METRIC_ID_SW_PWR_STEER, v, age, src);
    check(have && v == 0 && src == SRC_SSM && age < 2000, "power steering switch read, open",
          fmt("%.0f, %u ms, source %u", v, (unsigned)age, (unsigned)src));
    ecu.psSwitch = true;
    runUntil(tNow() + 3);
    have = metricLookup(METRIC_ID_SW_PWR_STEER, v, age, src);
    check(have && v == 1, "closed at full lock", fmt("%.0f", v));
    ecu.psSwitch = false;
    runUntil(tNow() + 3);
    have = metricLookup(METRIC_ID_SW_PWR_STEER, v, age, src);
    check(have && v == 0, "open again", fmt("%.0f", v));
    commonChecks();
}

/** SSM2 only, ECU refuses reads of more than 12 addresses. */
static void scSsmSizeLimit() {
    ecu.ssmMaxAddrs = 12;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(60);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.refused == 0, "no address wrongly refused", fmt("%u", ss.refused));
    check(ss.batch <= 12, "request size came down to the ECU's limit", fmt("batch %u", ss.batch));
    const uint32_t nrc = ss.nrcs;
    runUntil(120);
    ssm2GetStatus(ss);
    check(ss.nrcs == nrc, "no refusal loop afterwards", fmt("%u then %u", nrc, ss.nrcs));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "slow values still read (coolant)", info);
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "fast values still read (RPM)", info);
    check(shown(METRIC_ID_SW_BRAKE) != nullptr, "switch bytes still read");
    commonChecks();
}

/** ECU ignores physical OBD-II requests: fall back to 0x7DF; TCM answers too. */
static void scObdFunctional() {
    ecu.obdPhysical = false;
    boot();
    runUntil(30);
    MasterStats st; masterGetStats(st);
    check(!st.obdPhysical, "fell back to functional addressing");
    check(masterPidSupported(0x42) && masterPidSupported(0x4C), "engine ECU's range 0x40 read");
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "values flow", info);
    commonChecks();
}

/* ── other cars: 29-bit OBD-II, other makes, other bitrates ─────────────── */

/** An OBD-II request (service 01) in the 29-bit form: 0x18DB33F1 to all, or
 *  0x18DAxxF1 to one computer. */
static bool isObd29(const twai_message_t &m) {
    return m.extd && (m.identifier == 0x18DB33F1 || (m.identifier & 0xFFFF00FFu) == 0x18DA00F1) &&
           (m.data[0] & 0xF0) == 0x00 && m.data[1] == 0x01;
}
/** Anything of OBD-II's in the 11-bit form: service 01, or the ISO-TP ones. */
static bool isObd11(const twai_message_t &m) { return !m.extd && (isObd(m) || isObdIso(m)); }
/** SSM2's init (AA), Subaru's own protocol. */
static bool isSsmInit(const twai_message_t &m) {
    return !m.extd && m.identifier == 0x7E0 && m.data[0] == 0x01 && m.data[1] == 0xAA;
}
/** Run until @p cond first holds (or @p untilS): the time it did, or -1. */
static double runUntilTrue(double untilS, std::function<bool()> cond) {
    while (tNow() < untilS && !sim::sleepEntered) {
        loop();
        if (cond()) return tNow();
    }
    return -1;
}
/** Run to @p untilS, noting when @p cond first held (-1: never). */
static double runWatching(double untilS, std::function<bool()> cond) {
    double at = -1;
    while (tNow() < untilS && !sim::sleepEntered) {
        loop();
        if (at < 0 && cond()) at = tNow();
    }
    return at;
}

/** A car that speaks OBD-II on 29-bit identifiers only (ISO 15765-4: 0x18DB33F1
 *  to all, 0x18DA10F1 to the engine, answers on 0x18DAF1xx), and is no Subaru:
 *  found by itself after the 11-bit form went unanswered, then every request
 *  in its form - values, trouble codes, the VIN - and the learner learns from
 *  it as from any car. SSM2 is Subaru's: asked at most three times, never once
 *  the VIN names another make. */
static void scObd29Car() {
    vehicleSelect(VEH_GENERIC);
    ecu.obd29 = true;
    ecu.vin = "WVWZZZ3CZAE000123";          // a Volkswagen
    boot();
    const double found = runWatching(200, [] { return obdIds29(); });
    check(found >= 0 && found < 60, "the 29-bit form found by itself", fmt("at %.1f s", found));
    check(masterPidSupported(0x0C) && masterPidSupported(0x05), "its PID bitmaps read");
    const double from = found >= 0 ? found + 1 : 200;
    check(txCount(isObd11, from) == 0, "not one 11-bit OBD-II request after that",
          fmt("%llu", (unsigned long long)txCount(isObd11, from)));
    check(txCount(isObd29, 150, 200) > 50, "OBD-II polled in the 29-bit form",
          fmt("%.1f/s", txCount(isObd29, 150, 200) / 50.0));
    check(sim::obd29Requests > 100, "the car heard them as its own", fmt("%d", sim::obd29Requests));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "coolant reaches the displays", info);
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "RPM reaches the displays", info);
    check(std::string(Cfg.vin) == ecu.vin, "its VIN read (a multi-frame answer on 0x18DAF110)", Cfg.vin);
    check(!std::strcmp(vehicleMake(), "Volkswagen") && !vehicleIsSubaru(), "named a Volkswagen by its VIN",
          vehicleMake());
    const uint64_t codes29 = txCount([](const twai_message_t &m) {
        return m.extd && (m.data[0] & 0xF0) == 0 && (m.data[1] == 0x03 || m.data[1] == 0x07); }, 0);
    check(codes29 > 0 && sim::isoRequests[(0x7E0 << 8) | 0x03] + sim::isoRequests[(0x7DF << 8) | 0x03] > 0,
          "trouble codes read in the 29-bit form", fmt("%llu requests", (unsigned long long)codes29));
    check(txCount(isSsmInit, 0) <= 3, "SSM2 asked at most three times",
          fmt("%llu", (unsigned long long)txCount(isSsmInit, 0)));
    check(txCount(isSsm, 60) == 0, "and never again once the VIN said Volkswagen",
          fmt("%llu", (unsigned long long)txCount(isSsm, 60)));
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.canId == 0x231, "the learner learns engine speed from the bus", sigStr(rpm));
    commonChecks();
}

/** obd_id_bits 29: the 29-bit form from the first request, no 11-bit tries. */
static void scObd29Set() {
    vehicleSelect(VEH_GENERIC);
    ecu.obd29 = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_id_bits":29})", (int)MasterConfig::CFG_VERSION);
    boot();
    const double found = runWatching(40, [] { return masterPidSupported(0x0C); });
    check(found >= 0 && found < 5, "the car answers at once", fmt("PID 0C known at %.1f s", found));
    check(obdIds29(), "29-bit identifiers");
    check(txCount(isObd11, 0) == 0, "not one 11-bit OBD-II request", fmt("%llu", (unsigned long long)txCount(isObd11, 0)));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    commonChecks();
}

/** The owner's car (11-bit) on Auto: never a 29-bit request. */
static void scObd11NoTry29() {
    boot();
    runUntil(90);
    check(!obdIds29(), "11-bit identifiers");
    check(txCount([](const twai_message_t &m) { return m.extd; }, 0) == 0, "not one 29-bit frame sent",
          fmt("%llu", (unsigned long long)txCount([](const twai_message_t &m) { return m.extd; }, 0)));
    check(!std::strcmp(vehicleMake(), "Subaru") && vehicleIsSubaru(), "named a Subaru by its VIN", vehicleMake());
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.responses > 10, "SSM2 answers as before", fmt("%u", ss.responses));
    commonChecks();
}

/** Another make on 11-bit identifiers (a Toyota) whose engine computer refuses
 *  SSM2's init: OBD-II as on any car, SSM2 stops at the refusal. */
static void scOtherMakeSsmRefused() {
    vehicleSelect(VEH_GENERIC);
    ecu.vin = "JTDKB20U093000123";
    ecu.ssmEnabled = false;
    ecu.ssmRefuse = true;
    boot();
    runUntil(120);
    check(!std::strcmp(vehicleMake(), "Toyota") && !vehicleIsSubaru(), "named a Toyota by its VIN", vehicleMake());
    check(sim::ssmInits <= 1, "SSM2's init sent at most once", fmt("%d", sim::ssmInits));
    check(txCount(isSsm, 30) == 0, "nothing of SSM2's after that", fmt("%llu", (unsigned long long)txCount(isSsm, 30)));
    check(diagSsmGated(), "the portal says SSM2 is not asked of it");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow from OBD-II", info);
    check(learnedFor(METRIC_ID_RPM).found, "the learner learns from the bus", sigStr(learnedFor(METRIC_ID_RPM)));
    commonChecks();
}

/** No VIN (service 09 unanswered) and an engine computer silent to SSM2: three
 *  inits unanswered, and SSM2 stops for the drive. */
static void scNoVinSsmSilent() {
    vehicleSelect(VEH_GENERIC);
    ecu.vehicleInfo = false;
    ecu.ssmEnabled = false;
    boot();
    runUntil(180);
    check(!vehicleMake()[0], "make not known");
    const uint64_t inits = txCount(isSsmInit, 0);
    check(inits >= 1 && inits <= 3, "SSM2's init tried at most three times", fmt("%llu", (unsigned long long)inits));
    double last = -1;
    for (const auto &r : sim::transmitted) if (isSsmInit(r.msg)) last = tOf(r.tUs);
    check(txCount(isSsm, last + 1) == 0, "nothing of SSM2's after the last",
          fmt("last init at %.1f s", last));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow from OBD-II", info);
    commonChecks();
}

/** A generic master on a Subaru (by the VIN its file holds) whose engine
 *  computer is silent to SSM2: kept trying, as the master always has. */
static void scSubaruSsmKeepsTrying() {
    vehicleSelect(VEH_GENERIC);              // a Subaru by its VIN, not by its fork
    ecu.ssmEnabled = false;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"vin":"JF1BM5LC0AG000000"})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(180);
    check(vehicleIsSubaru(), "a Subaru by its VIN", vehicleMake());
    const uint64_t inits = txCount(isSsmInit, 0);
    check(inits > 3, "SSM2's init still tried", fmt("%llu", (unsigned long long)inits));
    check(txCount(isSsmInit, 120) > 0, "still at the end", fmt("%llu", (unsigned long long)txCount(isSsmInit, 120)));
}

/** bitrate_kbps 0 on a 250 kbit/s bus: listened for at 500 first, found, and
 *  remembered - without one error flag or frame of ours at the wrong rate. */
static void scBitrateFind250() {
    vehicleSelect(VEH_GENERIC);
    sim::busKbps = 250;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"bitrate_kbps":0})", (int)MasterConfig::CFG_VERSION);
    boot();
    check(!masterBitrateFound() && masterBitrateKbps() == 500, "starts listening at 500 kbit/s",
          fmt("%u", masterBitrateKbps()));
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only while it finds the rate");
    const double found = runWatching(60, [] { return masterBitrateFound(); });
    check(found >= 0 && found < 5 && masterBitrateKbps() == 250, "250 kbit/s found",
          fmt("%u kbit/s at %.2f s", masterBitrateKbps(), found));
    check(sim::wrongRateFlags == 0, "not one of the car's frames destroyed meanwhile", fmt("%d", sim::wrongRateFlags));
    check(sim::wrongRateTx == 0, "nothing sent at the wrong rate", fmt("%d", sim::wrongRateTx));
    check(txCount(anyFrame, 0, found) == 0, "nothing sent before it was found");
    check(controller().mode == TWAI_MODE_NORMAL, "then normal mode");
    check(sim::nvs.count("can/rate") && sim::nvs["can/rate"] == 1, "remembered for the next boot",
          fmt("%d", sim::nvs.count("can/rate") ? sim::nvs["can/rate"] : -1));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    MasterStats st; masterGetStats(st);
    check(st.bitrate == 250, "the stats say 250", fmt("%u", (unsigned)st.bitrate));
    commonChecks();
}

/** The rate found before is tried first: no wrong rate, no errors. */
static void scBitrateRemembered() {
    vehicleSelect(VEH_GENERIC);
    sim::busKbps = 250;
    sim::nvs["can/rate"] = 1;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"bitrate_kbps":0})", (int)MasterConfig::CFG_VERSION);
    boot();
    check(masterBitrateKbps() == 250, "starts at the remembered 250 kbit/s", fmt("%u", masterBitrateKbps()));
    const double found = runWatching(30, [] { return masterBitrateFound(); });
    check(found >= 0 && found < 1, "found at once", fmt("%.2f s", found));
    bool tried = false;
    for (const auto &l : sim::logLines) if (l.find("CAN bitrate:") != std::string::npos && l.find("trying") != std::string::npos) tried = true;
    check(!tried, "no other rate tried");
    check(sim::nvsWrites == 0, "nothing written to NVS again", fmt("%llu", (unsigned long long)sim::nvsWrites));
    commonChecks();
}

/** The master moved to a 500 kbit/s car from a 250 one: the remembered rate
 *  fails, the rest are tried in turn, 500 found and remembered. With errors
 *  not let pass (tx_passive off) a normal-mode controller at a wrong rate
 *  would flag every frame of the car's until error-passive: listen-only with
 *  the pad off is what keeps them whole. */
static void scBitrateMovedCar() {
    vehicleSelect(VEH_GENERIC);
    sim::busKbps = 500;
    sim::nvs["can/rate"] = 1;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"bitrate_kbps":0,"tx_passive":false})",
                                       (int)MasterConfig::CFG_VERSION);
    boot();
    const double found = runWatching(60, [] { return masterBitrateFound(); });
    check(found >= 0 && found < 8 && masterBitrateKbps() == 500, "500 kbit/s found after 250, 125 and 1000",
          fmt("%u at %.2f s", masterBitrateKbps(), found));
    check(sim::wrongRateFlags == 0 && sim::wrongRateTx == 0, "the car's bus untouched meanwhile",
          fmt("%d flags, %d frames", sim::wrongRateFlags, sim::wrongRateTx));
    check(sim::nvs["can/rate"] == 0, "500 remembered", fmt("%d", sim::nvs["can/rate"]));
    runUntil(40);
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "values flow", info);
    commonChecks();
}

/** A file from an older master has no bitrate_kbps: it ran at 500, and so it
 *  still does, from the first moment - nothing found, nothing written. A new
 *  master with no file finds its rate (scBitrateNewMaster). */
static void scBitrateOldFile() {
    vehicleSelect(VEH_GENERIC);              // even a generic master keeps an old file's 500
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":0})", (int)MasterConfig::CFG_VERSION);
    boot();
    check(Cfg.bitrateKbps == 500 && masterBitrateFound() && masterBitrateKbps() == 500, "500 kbit/s, set",
          fmt("%u", (unsigned)Cfg.bitrateKbps));
    runUntil(20);
    check(sim::nvsWrites == 0, "no rate written to NVS", fmt("%llu", (unsigned long long)sim::nvsWrites));
    check(controller().mode == TWAI_MODE_NORMAL, "normal mode");
    commonChecks();
}

/** A new generic master (no settings file at all) finds its bitrate. */
static void scBitrateNewMaster() {
    vehicleSelect(VEH_GENERIC);
    s_keepSettle = true;                    // no file at all: the defaults
    boot();
    check(Cfg.bitrateKbps == 0, "a new generic master's bitrate is Auto", fmt("%u", (unsigned)Cfg.bitrateKbps));
    const double found = runWatching(30, [] { return masterBitrateFound(); });
    check(found >= 0 && found < 2 && masterBitrateKbps() == 500, "500 kbit/s found",
          fmt("%u at %.2f s", masterBitrateKbps(), found));
    check(sim::nvs.count("can/rate") && sim::nvs["can/rate"] == 0, "remembered");
    runUntil(30);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow after the settle wait", info);
    commonChecks();
}

/* ── the forks: generic -> subaru -> subaru/legacy-bm-2010 ─────────────────── */

static bool logHas(const char *text);

static bool toBuiltInBodyComputer(const twai_message_t &m) {
    if (m.extd) return false;
    for (uint32_t id : {0x750u, 0x7B0u, 0x746u, 0x780u, 0x7C0u, 0x7C4u})
        if (m.identifier == id) return true;
    return false;
}

/** The owner's fork, a new master (no settings file at all): every default is
 *  the one his master always had - 500 kbit/s set, 11-bit OBD-II, SSM2 asked
 *  without a VIN and never given up on, the BM Legacy's body computers asked
 *  for codes - and with the engine computer silent, not one 29-bit frame. */
static void scForkOwnerDefaults() {
    s_keepSettle = true;                    // no file: the fork's defaults
    ecu.vehicleInfo = false;                // no VIN to go by
    ecu.ssmEnabled = false;                 // SSM2 unanswered
    ecu.obdEnabled = false;                 // OBD-II unanswered too, at first
    boot();
    check(!std::strcmp(vehicle().key, "subaru/legacy-bm-2010") && vehicleIs(VEH_SUBARU) && vehicleIs(VEH_GENERIC),
          "the build is the owner's fork, a fork of subaru and of generic", vehicle().key);
    char chain[64]; vehicleChain(chain, sizeof chain);
    check(logHas("boot: firmware for 2010 Subaru Legacy B4 (BM) (subaru/legacy-bm-2010 < subaru < generic)"),
          "the boot log says which", chain);
    check(Cfg.bitrateKbps == 500 && masterBitrateFound() && masterBitrateKbps() == 500,
          "500 kbit/s, set - nothing searched", fmt("%u", (unsigned)Cfg.bitrateKbps));
    check(Cfg.obdIdBits == 11, "11-bit OBD-II", fmt("%u", (unsigned)Cfg.obdIdBits));
    check(vehicleIsSubaru() && !std::strcmp(vehicleMake(), "Subaru"), "a Subaru without a VIN", vehicleMake());
    runUntil(120);
    check(txCount([](const twai_message_t &m) { return m.extd; }, 0) == 0, "not one 29-bit frame with the ECU silent",
          fmt("%llu", (unsigned long long)txCount([](const twai_message_t &m) { return m.extd; }, 0)));
    check(txCount(isSsmInit, 0) > 3 && txCount(isSsmInit, 90) > 0, "SSM2 never given up on",
          fmt("%llu inits", (unsigned long long)txCount(isSsmInit, 0)));
    check(!diagSsmGated(), "and never shown as left out");
    ecu.obdEnabled = true;
    runUntil(150);
    codesRequestRead(true);                 // every computer, as the portal's "all"
    runUntil(200);
    check(txCount(toBuiltInBodyComputer, 150) > 0, "the BM Legacy's body computers asked for codes",
          fmt("%llu frames", (unsigned long long)txCount(toBuiltInBodyComputer, 150)));
}

/** The Subaru fork: SSM2 and 11-bit OBD-II as the owner's, but the BM
 *  Legacy's body-computer addresses are his car's alone - not asked. */
static void scForkSubaru() {
    vehicleSelect(VEH_SUBARU);
    s_keepSettle = true;
    ecu.vehicleInfo = false;
    boot();
    check(!std::strcmp(vehicle().key, "subaru") && !vehicleIs(VEH_SUBARU_LEGACY_BM), "the Subaru fork", vehicle().key);
    check(Cfg.bitrateKbps == 500 && Cfg.obdIdBits == 11, "500 kbit/s and 11-bit OBD-II",
          fmt("%u, %u", (unsigned)Cfg.bitrateKbps, (unsigned)Cfg.obdIdBits));
    runUntil(40);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.responses > 10, "SSM2 without a VIN", fmt("%u", ss.responses));
    codesRequestRead(true);
    runUntil(80);
    check(txCount(toBuiltInBodyComputer, 0) == 0, "no built-in body-computer address asked",
          fmt("%llu frames", (unsigned long long)txCount(toBuiltInBodyComputer, 0)));
    CodesStatus cs; codesGetStatus(cs);
    check(cs.haveRead && cs.list[0][0] == LIST_ANSWERED, "the engine's codes read", cs.note);
    commonChecks();
}

/** The generic fork on the simulator's Subaru: it finds the rate, reads the
 *  VIN, names the make and asks SSM2 because the VIN says Subaru; the BM
 *  Legacy's built-in addresses stay its own. */
static void scForkGenericOnSubaru() {
    vehicleSelect(VEH_GENERIC);
    s_keepSettle = true;
    boot();
    check(!std::strcmp(vehicle().key, "generic") && !vehicleIs(VEH_SUBARU), "the generic fork", vehicle().key);
    check(Cfg.bitrateKbps == 0 && Cfg.obdIdBits == 0, "Auto bitrate and identifiers",
          fmt("%u, %u", (unsigned)Cfg.bitrateKbps, (unsigned)Cfg.obdIdBits));
    runUntil(60);
    check(masterBitrateFound() && masterBitrateKbps() == 500, "500 kbit/s found", fmt("%u", masterBitrateKbps()));
    check(!std::strcmp(vehicleMake(), "Subaru") && vehicleIsSubaru(), "a Subaru by its VIN", vehicleMake());
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.responses > 10, "SSM2 asked of it", fmt("%u", ss.responses));
    codesRequestRead(true);
    runUntil(100);
    check(txCount(toBuiltInBodyComputer, 0) == 0, "no built-in body-computer address asked",
          fmt("%llu frames", (unsigned long long)txCount(toBuiltInBodyComputer, 0)));
    commonChecks();
}

/* ── a quiet OBD port: gateway cars (obd_wake) ───────────────────────────── */

static bool isObdAny(const twai_message_t &m) { return isObd(m) || isObd29(m); }

/** A gateway car with obd_wake at its default (0): its port says nothing, so
 *  nothing is sent - "Off means off", as the master always was. */
static void scGatewayOffMeansOff() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    boot();
    runUntil(60);
    check(txCount(anyFrame, 0) == 0, "not one frame sent to a quiet port",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 0)));
    check(shown(METRIC_ID_COOLANT_TEMP) == nullptr && !masterQuietPortOn(), "and nothing of the car's to show");
    commonChecks();
}

/** obd_wake 1: a gateway car, asked only while the supply on vbat_pin says the
 *  engine runs. Parked (12.4 V) nothing; started (14.2 V) asked within the
 *  2 s the voltage must hold, and polled; stopped, the asking ends 10 s after
 *  the supply falls, and the master sleeps with a timer to look again. */
static void scGatewayByVoltage() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    sim::vbatPin = 7;
    sim::supplyV = 12.4f;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":1,"vbat_pin":7,"sleep_idle_s":20})",
                                       (int)MasterConfig::CFG_VERSION);
    boot();
    check(masterBitrateFound() && masterBitrateKbps() == 500, "a quiet port and Auto bitrate: 500 kbit/s, set",
          fmt("%u", masterBitrateKbps()));
    runUntil(15);
    check(txCount(anyFrame, 0) == 0, "nothing sent with the engine off (12.4 V)",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 0)));
    check(std::fabs(masterSupplyV() - 12.4f) < 0.15f && !masterEngineByVolts(), "the supply read",
          fmt("%.2f V", masterSupplyV()));
    sim::supplyV = 14.2f;                          // the engine starts
    const double on = runWatching(40, [] { return masterQuietPortOn(); });
    check(on >= 15 && on < 18.5, "the engine seen running from the supply", fmt("at %.2f s", on));
    runUntil(45);
    check(masterPidSupported(0x0C), "the engine computer found behind the gateway");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    check(txCount(isObdAny, 40, 45) > 20, "and are polled",
          fmt("%.1f/s", txCount(isObdAny, 40, 45) / 5.0));
    ecu.obdEnabled = ecu.tcmEnabled = ecu.ssmEnabled = false;   // the car is switched off
    sim::supplyV = 12.3f;
    const double off = runWatching(80, [] { return !masterQuietPortOn(); });
    check(off > 55 && off < 58, "asking stopped 10 s after the supply fell", fmt("at %.2f s", off));
    check(txCount(anyFrame, off + 1, 80) == 0, "nothing sent after that",
          fmt("%llu", (unsigned long long)txCount(anyFrame, off + 1, 80)));
    runUntil(130);
    check(sleepEntered, "then sleeps");
    check(sim::sleepTimerUs == 30000000ULL, "with a timer to look at the supply every 30 s",
          fmt("%llu us", (unsigned long long)sim::sleepTimerUs));
    commonChecks();
}

static volatile bool s_setupDone = false;
/** setup() on a task of its own: a boot that goes straight back to sleep never
 *  returns, and the scenario looks on from the main task. */
static void bootInTask() {
    if (!s_keepSettle) settleOff();
    s_t0 = simrtos::nowUs();
    sim::start();
    xTaskCreatePinnedToCore([](void *) { setup(); s_setupDone = true; for (;;) vTaskDelay(pdMS_TO_TICKS(1000)); },
                            "setup", 12288, nullptr, 1, nullptr, 0);
}

/** obd_wake 1, woken by the timer with the engine still off: back to sleep in
 *  setup(), before the radio or the CAN controller start - nothing sent. */
static void scGatewayTimerWakeOff() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    sim::vbatPin = 7;
    sim::supplyV = 12.4f;
    sim::wakeCause = ESP_SLEEP_WAKEUP_TIMER;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":1,"vbat_pin":7})", (int)MasterConfig::CFG_VERSION);
    bootInTask();
    for (int i = 0; i < 300 && !sleepEntered; i++) vTaskDelay(pdMS_TO_TICKS(10));
    check(sleepEntered && !s_setupDone, "straight back to sleep from setup()", fmt("after %.2f s", tNow()));
    check(sim::sleepTimerUs == 30000000ULL, "the timer armed again",
          fmt("%llu us", (unsigned long long)sim::sleepTimerUs));
    check(txCount(anyFrame, 0) == 0 && sim::espPackets == 0 && !controller().installed,
          "nothing sent, no radio, no CAN controller");
    check(logHas("supply 12.4 V: the engine is off - sleeping again"), "the log says why");
}

/** The same wake with the engine running: it starts and asks as usual. */
static void scGatewayTimerWakeRunning() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    sim::vbatPin = 7;
    sim::supplyV = 14.1f;
    sim::wakeCause = ESP_SLEEP_WAKEUP_TIMER;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":1,"vbat_pin":7})", (int)MasterConfig::CFG_VERSION);
    boot();
    check(!sleepEntered && logHas("supply 14.1 V: the engine runs - starting"), "starts");
    runUntil(20);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "and asks", info);
    commonChecks();
}

/** obd_wake 2, a master on a switched supply: asked from the start, no
 *  voltage needed; it never sleeps (its power goes with the car's), and an
 *  engine computer that stops answering is asked only every 10 s. */
static void scGatewaySwitchedSupply() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2,"sleep_idle_s":20})",
                                       (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(30);
    check(masterQuietPortOn() && masterPidSupported(0x0C), "asked from the start");
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "values flow", info);
    ecu.obdEnabled = ecu.tcmEnabled = ecu.ssmEnabled = false;
    runUntil(150);
    check(!sleepEntered, "never sleeps on a switched supply");
    check(txCount(isObdAny, 110, 150) <= 8, "a silent engine computer asked only now and then",
          fmt("%llu in 40 s", (unsigned long long)txCount(isObdAny, 110, 150)));
    commonChecks();
}

/** A quiet port with the settle wait at its default (10 s): nothing sent for
 *  10 s after asking came on - the wait counts from then, not from the first
 *  answer (which would stop the asking that keeps the answers coming) - and
 *  the controller listen-only meanwhile. */
static void scGatewaySettleWait() {
    vehicleSelect(VEH_GENERIC);
    s_keepSettle = true;
    ecu.gateway = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    const double on = runWatching(5, [] { return masterQuietPortOn(); });
    runUntil(on + 9.5);
    check(on >= 0 && on < 1, "asking allowed at once (a switched supply)", fmt("at %.2f s", on));
    check(txCount(anyFrame, 0) == 0 && controller().mode == TWAI_MODE_LISTEN_ONLY,
          "nothing sent in the 10 s settle wait, listen-only",
          fmt("%llu frames", (unsigned long long)txCount(anyFrame, 0)));
    runUntil(on + 30);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdAny, on + 10, on + 30) > 100,
          "then asked steadily - the first answer starts no new wait",
          fmt("%llu requests", (unsigned long long)txCount(isObdAny, on + 10, on + 30)));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    commonChecks();
}

/** The settings' rules: the supply on a free ADC1 GPIO only; obd_wake 0-2. */
static void scQuietPortRules() {
    boot();
    check(Cfg.obdWake == 0 && Cfg.vbatPin == -1, "off and not wired by default");
    for (int bad : {4, 5, 3, 6, 12, 0, 21}) {          // the CAN pair, strapping, LDR, ADC2, BOOT
        portalPost(fmt(R"({"vbat_pin":%d})", bad).c_str());
        check(Cfg.vbatPin == -1, fmt("GPIO %d refused", bad).c_str(), fmt("took %d", (int)Cfg.vbatPin));
    }
    portalPost(R"({"vbat_pin":7})");
    check(Cfg.vbatPin == 7, "GPIO 7 taken");
    portalPost(R"({"can_xcvr":1,"can_slnt":7})");
    check(Cfg.canSlntPin == -1, "SLNT cannot take it");
    portalPost(R"({"can_tx":7,"can_rx":4})");
    check(Cfg.canTxPin == 5, "nor the CAN pair");
    portalPost(R"({"obd_wake":2})");
    portalPost(R"({"obd_wake":5})");
    check(Cfg.obdWake == 2, "obd_wake out of range: left as it was", fmt("%u", (unsigned)Cfg.obdWake));
    portalPost(R"({"vbat_div":0.2,"vbat_run_v":20})");
    check(std::fabs(Cfg.vbatDiv - 1.0f) < 1e-4f && std::fabs(Cfg.vbatRunV - 15.0f) < 1e-4f, "ratio and voltage held to range",
          fmt("%.2f, %.2f", Cfg.vbatDiv, Cfg.vbatRunV));
    Cfg.loadBusDefaults();
    check(Cfg.obdWake == 2 && Cfg.vbatPin == 7, "Safe bus settings keep them (wiring and car type)");
}

/* ── a car without CAN: an ELM327-type chip on UART2 (ObdChip.cpp) ────────── */

/** A car with no CAN on its OBD port - the K-line or J1850 - and an ELM327
 *  chip wired to the master: the master's own CAN controller hears nothing. */
static void kLineCar() {
    vehicleSelect(VEH_GENERIC);
    ecu.gateway = true;
    ecu.obdEnabled = ecu.tcmEnabled = ecu.ssmEnabled = false;
    sim::chip.present = true;
}

/** A K-line car (ISO 9141-2) on a switched supply: after 15 s with no CAN the
 *  chip finds the protocol and the car's PIDs, and they are read at their
 *  periods, decoded as CAN answers are; the VIN names the make; the stored
 *  code is read; the CAN poller stands down; never a CAN protocol asked. */
static void scChipKLineCar() {
    kLineCar();
    ecu.vin = "VF1BB05CF22000123";                   // a Renault
    ecu.ecmStored = {0x0301};                        // P0301
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2,"chip_on":true})", (int)MasterConfig::CFG_VERSION);
    boot();
    const double reading = runUntilTrue(90, [] { return obdChipReading(); });
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(reading > 15 && reading < 40, "reading the car through the chip, after 15 s without CAN",
          fmt("at %.1f s", reading));
    check(cs.proto == 3 && !std::strcmp(cs.version, "ELM327 v1.5"), "ISO 9141-2, through an ELM327 v1.5",
          fmt("%u, '%s'", (unsigned)cs.proto, cs.version));
    check(cs.pids > 10, "the car's PIDs read", fmt("%u", (unsigned)cs.pids));
    if (reading < 0) return;
    runUntil(reading + 25);
    // The K-line answers in about 60 ms a PID, so a fast-changing value is a
    // moment behind: engine speed is compared at a steady 2400 rpm.
    sim::rpmOverride = [](double) { return 2400.0; };
    runUntil(reading + 30);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "coolant through the chip", info);
    check(freshNear(METRIC_ID_RPM, 2400, 50, info), "engine speed through the chip", info);
    check(std::string(Cfg.vin) == ecu.vin && !std::strcmp(vehicleMake(), "Renault"), "the VIN read: a Renault",
          Cfg.vin);
    const sim::Shown *dtc = shown(METRIC_ID_DTC_TOTAL);
    check(dtc && dtc->value == 1, "its stored code read", fmt("%.0f", dtc ? dtc->value : -1.0));
    check(txCount(anyFrame, reading + 1, reading + 30) == 0, "not one CAN frame while the chip reads the car",
          fmt("%llu", (unsigned long long)txCount(anyFrame, reading + 1, reading + 30)));
    check(sim::chip.canRequests == 0 && !(sim::chip.protosTried & 0x3C0u), "never a CAN protocol through the chip",
          fmt("tried 0x%X", (unsigned)sim::chip.protosTried));
    obdChipGetStatus(cs);
    check(cs.answers > 60, "answers decoded", fmt("%u in 30 s", (unsigned)cs.answers));
    commonChecks();
}

/** A J1850 VPW car: the search tries the three K-line protocols and J1850 PWM
 *  first, each refusing, then finds VPW. */
static void scChipJ1850Search() {
    kLineCar();
    sim::chip.carProto = 2;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2,"chip_on":true})", (int)MasterConfig::CFG_VERSION);
    boot();
    const double reading = runUntilTrue(120, [] { return obdChipReading(); });
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(reading > 15 && cs.proto == 2, "J1850 VPW found", fmt("protocol %u at %.1f s", (unsigned)cs.proto, reading));
    check((sim::chip.protosTried & 0x3E) == 0x3E, "after ISO 9141-2, both KWP inits and J1850 PWM",
          fmt("tried 0x%X", (unsigned)sim::chip.protosTried));
    runUntil(reading + 20);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
}

/** chip_on on a CAN car: CAN is heard, so the chip is never even reset - the
 *  master reads the car its own way. */
static void scChipCanCar() {
    vehicleSelect(VEH_GENERIC);
    sim::chip.present = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2,"chip_on":true})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(60);
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(cs.state == CHIP_CAN_CAR && sim::chip.commands == 0, "the chip left alone on a CAN car",
          fmt("state %u, %d commands", (unsigned)cs.state, sim::chip.commands));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "the master reads it over CAN", info);
    commonChecks();
}

/** chip_on with no chip answering (not wired, or the wrong baud rate): said
 *  in words, tried again every 10 s, nothing else disturbed. */
static void scChipAbsent() {
    kLineCar();
    sim::chip.baud = 9600;                           // an STN1110 at its own default
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":2,"chip_on":true})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(60);
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(cs.state == CHIP_NO_CHIP && std::strstr(cs.why, "no answer from the chip (RX GPIO 16, TX GPIO 15, 38400 baud)"),
          "no chip answers: said, with its pins and rate", cs.why);
    check(!obdChipReading(), "nothing read");
    commonChecks();
}

/** A K-line car on a supply that says the engine is off: nothing asked of the
 *  chip until the engine runs, then read. */
static void scChipCarOff() {
    kLineCar();
    sim::vbatPin = 7;
    sim::supplyV = 12.4f;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"obd_wake":1,"vbat_pin":7,"chip_on":true,"sleep_idle_s":600})",
                                       (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(60);
    check(sim::chip.commands == 0 && txCount(anyFrame, 0) == 0, "the engine off: not a word to the chip or the bus",
          fmt("%d commands, %llu frames", sim::chip.commands, (unsigned long long)txCount(anyFrame, 0)));
    sim::supplyV = 14.1f;
    const double reading = runUntilTrue(130, [] { return obdChipReading(); });
    check(reading > 75 && reading < 100, "the engine started: read through the chip", fmt("at %.1f s", reading));
}

/** The chip's pins: free GPIOs, not the CAN pair's, the supply's or the
 *  HC-05's; and they are taken from the others only while chip_on. */
static void scChipRules() {
    boot();
    check(!Cfg.chipOn && Cfg.chipRxPin == 16 && Cfg.chipTxPin == 15 && Cfg.chipBaud == 38400 && Cfg.chipProto == 0,
          "off by default: GPIO 16/15, 38400 baud, the search");
    portalPost(R"({"can_tx":16,"can_rx":4})");
    check(Cfg.canTxPin == 16, "while off, its pins are anyone's", fmt("CAN TX %d", (int)Cfg.canTxPin));
    portalPost(R"({"can_tx":5,"can_rx":4})");
    portalPost(R"({"chip_on":true})");
    portalPost(R"({"can_tx":16,"can_rx":4})");
    check(Cfg.canTxPin == 5, "while on, not the CAN pair's", fmt("CAN TX %d", (int)Cfg.canTxPin));
    for (const auto &b : {std::pair<int, int>{4, 15}, {16, 18}, {0, 15}, {16, 16}, {6, 15}}) {
        portalPost(fmt(R"({"chip_rx":%d,"chip_tx":%d})", b.first, b.second).c_str());
        check(Cfg.chipRxPin == 16 && Cfg.chipTxPin == 15, fmt("GPIO %d/%d refused", b.first, b.second).c_str(),
              fmt("took %d/%d", (int)Cfg.chipRxPin, (int)Cfg.chipTxPin));
    }
    portalPost(R"({"chip_rx":13,"chip_tx":14,"chip_baud":9600,"chip_proto":5})");
    check(Cfg.chipRxPin == 13 && Cfg.chipTxPin == 14 && Cfg.chipBaud == 9600 && Cfg.chipProto == 5, "13/14, 9600, KWP fast");
    portalPost(R"({"chip_baud":12345,"chip_proto":12})");
    check(Cfg.chipBaud == 9600 && Cfg.chipProto == 5, "a rate or protocol it cannot take: left as it was");
}

/* ── a K-line transceiver: the master speaks the K-line itself (chip_kind 1) ── */

/** A K-line car with a transceiver (L9637D) where the chip would be. */
static void kLineTransceiver(uint8_t proto) {
    kLineCar();
    sim::chip.kline = true;
    sim::chip.carProto = proto;
    sim::rpmOverride = [](double) { return 2400.0; };    // a K-line value is a moment behind: a steady one
}
static std::string klConfig(const char *extra = "") {
    return fmt(R"({"cfg_ver":%d,"obd_wake":2,"chip_on":true,"chip_kind":1%s})", (int)MasterConfig::CFG_VERSION, extra);
}

/** ISO 9141-2: fast init first - no answer - then the address 0x33 at 5 baud,
 *  the keywords 08 08, the handshake; the car's PIDs, values, VIN and code
 *  read as through the chip, the line's timing kept, not one CAN frame. */
static void scKlineIso9141() {
    kLineTransceiver(3);
    ecu.vin = "WVWZZZ1JZ3W000123";                   // a Volkswagen
    ecu.ecmStored = {0x0420};                        // P0420
    simfs::files["/config.json"] = klConfig();
    boot();
    const double reading = runUntilTrue(90, [] { return obdChipReading(); });
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(reading > 15 && reading < 45, "reading the car through the transceiver, after 15 s without CAN",
          fmt("at %.1f s", reading));
    check(cs.proto == 3 && !std::strcmp(cs.version, "K-line transceiver"), "ISO 9141-2",
          fmt("%u, '%s'", (unsigned)cs.proto, cs.version));
    check(sim::chip.klFastInits >= 1 && sim::chip.klSlowInits >= 1 && sim::chip.kl5BaudAddr == 0x33,
          "fast init tried first, then the address 0x33 at 5 baud, read off the line as sent",
          fmt("%d fast, %d slow, address 0x%X", sim::chip.klFastInits, sim::chip.klSlowInits, sim::chip.kl5BaudAddr));
    check(cs.pids > 10, "the car's PIDs read", fmt("%u", (unsigned)cs.pids));
    if (reading < 0) return;
    runUntil(reading + 40);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "coolant over the K-line", info);
    check(freshNear(METRIC_ID_RPM, 2400, 50, info), "engine speed over the K-line", info);
    check(std::string(Cfg.vin) == ecu.vin && !std::strcmp(vehicleMake(), "Volkswagen"), "the VIN in five messages: a VW",
          Cfg.vin);
    const sim::Shown *dtc = shown(METRIC_ID_DTC_TOTAL);
    check(dtc && dtc->value == 1, "its stored code read", fmt("%.0f", dtc ? dtc->value : -1.0));
    check(sim::chip.klBadTiming == 0 && sim::chip.klSessionDrops == 0,
          "every request 55 ms or more after the line went quiet, and the session never let lapse",
          fmt("%d early, %d dropped of %d requests", sim::chip.klBadTiming, sim::chip.klSessionDrops,
              sim::chip.klRequests));
    check(txCount(anyFrame, reading + 1, reading + 40) == 0, "not one CAN frame while it reads the car");
    obdChipGetStatus(cs);
    check(cs.answers > 60, "answers decoded", fmt("%u in 40 s", (unsigned)cs.answers));
    sim::rpmOverride = nullptr;
    commonChecks();
}

/** KWP2000 with fast init: StartCommunication answered at once, the requests
 *  framed C0+n 33 F1, the answers 80+n F1 10 - no 5-baud init at all. */
static void scKlineKwpFast() {
    kLineTransceiver(5);
    simfs::files["/config.json"] = klConfig();
    boot();
    const double reading = runUntilTrue(60, [] { return obdChipReading(); });
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(reading > 15 && cs.proto == 5 && sim::chip.klSlowInits == 0, "KWP2000, fast init, the first thing tried",
          fmt("protocol %u at %.1f s, %d slow inits", (unsigned)cs.proto, reading, sim::chip.klSlowInits));
    if (reading < 0) return;
    runUntil(reading + 30);
    std::string info;
    check(freshNear(METRIC_ID_RPM, 2400, 50, info), "engine speed over KWP2000", info);
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "...coolant", info);
    check(sim::chip.klBadTiming == 0 && sim::chip.klSessionDrops == 0, "the line's timing kept",
          fmt("%d early, %d dropped", sim::chip.klBadTiming, sim::chip.klSessionDrops));
    sim::rpmOverride = nullptr;
    commonChecks();
}

/** KWP2000 after a 5-baud init: fast init unanswered, the keywords E9 8F
 *  say KWP - framed as KWP from then on. */
static void scKlineKwpSlow() {
    kLineTransceiver(4);
    simfs::files["/config.json"] = klConfig();
    boot();
    const double reading = runUntilTrue(90, [] { return obdChipReading(); });
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(reading > 15 && cs.proto == 4, "KWP2000 by its keywords after the 5-baud init",
          fmt("protocol %u at %.1f s", (unsigned)cs.proto, reading));
    if (reading < 0) return;
    runUntil(reading + 30);
    std::string info;
    check(freshNear(METRIC_ID_RPM, 2400, 50, info), "engine speed over KWP2000", info);
    sim::rpmOverride = nullptr;
    commonChecks();
}

/** What goes wrong: no transceiver (no echo), the car off (nothing wakes),
 *  a J1850 protocol asked of a transceiver; and chip_kind's own rule. */
static void scKlineRules() {
    {
        kLineTransceiver(3);
        sim::chip.present = false;                   // nothing on the line: not even an echo
        simfs::files["/config.json"] = klConfig();
        boot();
        runUntil(45);
        ObdChipStatus cs; obdChipGetStatus(cs);
        check(cs.state == CHIP_NO_CHIP && std::strstr(cs.why, "no echo on the K-line"),
              "no transceiver: no echo, said in words", cs.why);
        check(sim::chip.klRequests == 0, "the car never asked");
    }
    sim::rpmOverride = nullptr;
    portalPost(R"({"chip_kind":0})");
    portalPost(R"({"chip_kind":7})");
    check(Cfg.chipKind == 0, "chip_kind 7: left as it was", fmt("%u", (unsigned)Cfg.chipKind));
    portalPost(R"({"chip_kind":1})");
    check(Cfg.chipKind == 1, "chip_kind 1 taken");
}

/** The car off: the wake-ups go unanswered, nothing is read, and the search
 *  waits 10 s between tries rather than shouting on the line. */
static void scKlineCarOff() {
    kLineTransceiver(3);
    sim::chip.carOn = false;
    simfs::files["/config.json"] = klConfig();
    boot();
    runUntil(90);
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(cs.state == CHIP_NO_CAR && !obdChipReading(), "nothing answers: no car, said", cs.why);
    check(sim::chip.klFastInits >= 1 && sim::chip.klFastInits <= 7, "tried, then every 10 s or so - not without end",
          fmt("%d fast inits in 90 s", sim::chip.klFastInits));
    check(sim::chip.klRequests == 0, "no request ever taken");
    sim::rpmOverride = nullptr;
}

/** J1850 asked of a transceiver: it cannot (J1850 is the chip's). */
static void scKlineJ1850Refused() {
    kLineTransceiver(3);
    simfs::files["/config.json"] = klConfig(R"(,"chip_proto":2)");
    boot();
    runUntil(45);
    ObdChipStatus cs; obdChipGetStatus(cs);
    check(cs.state == CHIP_NO_CAR && std::strstr(cs.why, "J1850 and CAN need an ELM327-type chip"),
          "J1850 with a K-line transceiver: refused, said why", cs.why);
    check(sim::chip.klFastInits == 0 && sim::chip.klSlowInits == 0, "nothing sent on the line");
    sim::rpmOverride = nullptr;
}

/** Every third OBD-II reply lost. */
static void scObdDrops() {
    ecu.dropReplyEveryN = 3;
    boot();
    runUntil(60);
    check(masterPidSupported(0x42), "bitmaps complete despite lost replies");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
}

/** A version-4 file with learned signals and SSM edits (the upgrade path). */
static void scConfigMigration() {
    simfs::files["/config.json"] = R"({"cfg_ver":4,"diag_mode":0,"broadcast_ms":40,
      "ssm":[{"addr":14,"bytes":2,"signed":false,"scale":0.25,"offset":0,"metric":268,"enabled":false,
              "period":0,"cap_byte":1,"cap_bit":1,"name":"Engine speed"}],
      "signals":[{"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,"scale":0.25,
         "offset":0,"metric":268,"mode":3,"ref":268,"learned":true,"name":"learned 010C"},
        {"can_id":562,"ext":false,"start":0,"len":8,"be":false,"signed":false,"scale":0.392,
         "offset":0,"metric":273,"mode":3,"ref":273,"learned":true,"name":"learned 0111"}]})";
    boot();
    runUntil(3);
    Cfg.lock();
    const size_t nsig = Cfg.signals.size();
    bool rpmOff = false;
    for (const auto &e : Cfg.ssm) if (e.address == 0x0E) rpmOff = !e.enabled;
    Cfg.unlock();
    check(nsig == 2, "learned signals survive the upgrade", fmt("%zu signals", nsig));
    check(rpmOff, "an SSM2 edit survives the upgrade");
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check((d["cfg_ver"] | 0) == MasterConfig::CFG_VERSION, "file re-saved at the current version",
          fmt("%d", d["cfg_ver"] | 0));
}

/** Flash full during a save, a save interrupted before the rename, and a
 *  filesystem that will not rename over a file. */
static void scConfigFaults() {
    boot();
    runUntil(3);
    const std::string good = simfs::files["/config.json"];
    check(!good.empty(), "boot wrote a config");
    simfs::writeBudget = 100;                       // flash fills after 100 bytes
    portalPost(R"({"broadcast_ms":55})");
    check(simfs::files["/config.json"] == good, "a short write never replaces the good file");
    check(!simfs::files.count("/config.tmp"), "the partial file is removed");
    simfs::writeBudget = -1;
    simfs::renameOverwrites = false;
    portalPost(R"({"broadcast_ms":60})");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check((d["broadcast_ms"] | 0) == 60, "saves work where rename cannot overwrite", fmt("%d", d["broadcast_ms"] | 0));
    // Deleted SSM2 row stays deleted (tombstone), JSON with typos is clamped.
    portalPost(R"({"ssm":[{"addr":14,"bytes":3,"metric":268,"cap_byte":1,"cap_bit":0}],
                   "signals":[{"can_id":561,"start":70,"len":40,"metric":268}]})");
    Cfg.lock();
    const size_t nssm = Cfg.ssm.size(), nrem = Cfg.ssmRemoved.size();
    const RtSignal s0 = Cfg.signals.empty() ? RtSignal() : Cfg.signals[0];
    const uint8_t bytes0 = Cfg.ssm.empty() ? 0 : Cfg.ssm[0].bytes;
    Cfg.unlock();
    check(nssm == 1 && bytes0 == 1, "out-of-range SSM row kept and clamped", fmt("%zu rows, bytes %u", nssm, bytes0));
    check(nrem > 50, "deleted seed rows remembered", fmt("%zu", nrem));
    check(s0.startBit == 63 && s0.bitLength == 1, "out-of-range signal clamped into the payload",
          fmt("start %u len %u", s0.startBit, s0.bitLength));
    Cfg.mergeNewDefaults();
    Cfg.lock(); const size_t after = Cfg.ssm.size(); Cfg.unlock();
    check(after == 1, "merge does not bring deleted rows back", fmt("%zu", after));
    // Out-of-range numbers must not wrap round into other valid values.
    portalPost(R"({"pids":[{"pid":300,"enabled":true,"period":100},{"pid":12,"enabled":true,"period":70000}],
                   "signals":[{"can_id":561,"start":16,"len":16,"metric":70000},{"can_id":561,"start":16,"len":16,"metric":268,"mode":260}]})");
    Cfg.lock();
    const size_t npid = Cfg.pids.size();
    const uint8_t pid0 = npid ? Cfg.pids[0].pid : 0;
    const uint16_t per0 = npid ? Cfg.pids[0].periodMs : 0;
    const size_t nsig = Cfg.signals.size();
    const uint8_t mode0 = nsig ? Cfg.signals[0].mode : 99;
    Cfg.unlock();
    check(npid == 1 && pid0 == 12, "PID 300 is dropped, not read as PID 44", fmt("%zu pids, first %u", npid, pid0));
    check(per0 == 60000, "a 70000 ms period is clamped, not wrapped to 4464", fmt("%u", per0));
    check(nsig == 1, "metric 70000 is dropped, not wrapped to 4464", fmt("%zu signals", nsig));
    check(mode0 == SIG_REJECTED, "mode 260 is clamped, not wrapped to 4", fmt("%u", mode0));
}

static void loadCarConfig();

/** An allocator that runs out after @p limit bytes, as a tight heap does. */
class TightAllocator : public ArduinoJson::Allocator {
public:
    explicit TightAllocator(size_t limit) : _left(limit) {}
    void *allocate(size_t n) override { if (n > _left) return nullptr; _left -= n; return malloc(n); }
    void deallocate(void *p) override { free(p); }
    void *reallocate(void *p, size_t n) override {
        if (n > _left) return nullptr;
        _left -= n;
        return realloc(p, n);
    }
private:
    size_t _left;
};

/**
 * A save that runs out of memory part way through building the settings
 * document: ArduinoJson drops what does not fit without a word, and the
 * truncated document used to be written as if it were whole - one save on a
 * tight heap could cost every learned signal. It must fail and leave the
 * stored settings as they were.
 */
static void scConfigSaveOutOfMemory() {
    loadCarConfig();                                // the car's file: 18 signals, 72 SSM, 66 PIDs
    boot();
    runUntil(3);
    const std::string before = simfs::files["/config.json"];
    TightAllocator tight(8 * 1024);                 // far less than the whole document needs
    Cfg.jsonAlloc = &tight;
    portalPost(R"({"broadcast_ms":41})");           // fromJson, then save, as the portal does
    Cfg.jsonAlloc = nullptr;
    check(simfs::files["/config.json"] == before, "out of memory: the stored settings are untouched",
          fmt("%zu bytes before, %zu after", before.size(), simfs::files["/config.json"].size()));
    check(Cfg.save(), "the next save, with memory to spare, succeeds");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check(d["signals"].size() == 18 && d["ssm"].size() == 72 && d["broadcast_ms"] == 41,
          "with every signal, every SSM parameter and the new value",
          fmt("%zu signals, %zu ssm", d["signals"].size(), d["ssm"].size()));
    commonChecks("config:");
}

/**
 * The settings document is a copy of the settings, not a view of them.
 * ArduinoJson 7 takes a const char array for a string literal and keeps only
 * its address - and in toJson() (const) every name, the Wi-Fi name and
 * password, the VIN and the ECU's IDs are const arrays. The save measures the
 * document and writes it after toJson() has let the table go, and the learner
 * renames, adds and drops signals meanwhile (QEMU, the car's settings of
 * 2026-11-17: "wrote 24650 of 24659 bytes - keeping the previous settings",
 * a save lost; with names of the same length it would have written the wrong
 * ones). The portal's GET sends the document over the Wi-Fi the same way.
 */
static void scConfigDocSnapshot() {
    loadCarConfig();
    boot();
    runUntil(3);
    Cfg.lock();
    if (Cfg.ssm.size()) strlcpy(Cfg.ssm[0].name, "Coolant", sizeof Cfg.ssm[0].name);
    strlcpy(Cfg.vin, "JF1BM9KL0AG000000", sizeof Cfg.vin);
    strlcpy(Cfg.ecuId, "5B443C4107", sizeof Cfg.ecuId);
    const bool haveSig = !Cfg.signals.empty();
    if (haveSig) strlcpy(Cfg.signals[0].name, "Engine speed", sizeof Cfg.signals[0].name);
    Cfg.unlock();
    check(haveSig, "the car's settings have signals");
    JsonDocument d;
    Cfg.toJson(d);
    std::string before;
    serializeJson(d, before);
    // What the other tasks do between toJson() and the write: rename, and
    // grow the table (it moves; the old storage is freed).
    Cfg.lock();
    for (auto &x : Cfg.signals) strlcpy(x.name, "renamed", sizeof x.name);
    for (auto &x : Cfg.ssm) strlcpy(x.name, "renamed", sizeof x.name);
    strlcpy(Cfg.vin, "XXXXXXXXXXXXXXXXX", sizeof Cfg.vin);
    strlcpy(Cfg.ecuId, "XXXXXXXXXX", sizeof Cfg.ecuId);
    strlcpy(Cfg.apSsid, "Changed-meanwhile", sizeof Cfg.apSsid);
    Cfg.signals.reserve(Cfg.signals.capacity() * 2 + 8);
    Cfg.unlock();
    std::string after;
    serializeJson(d, after);
    check(after == before, "the document still says what it said when it was made",
          after == before ? std::string() : fmt("%zu bytes then, %zu now", before.size(), after.size()));
    check(measureJson(d) == after.size(), "and measures as it is written",
          fmt("%zu measured, %zu written", measureJson(d), after.size()));
    check(before.find("\"Engine speed\"") != std::string::npos && before.find("JF1BM9KL0AG000000") != std::string::npos,
          "with the names and IDs it was made from");
}

/** A settings file read off the car, from the fixtures beside DEVICE_CONFIG. */
static std::string readFixture(const char *name) {
    std::string dir = std::getenv("DEVICE_CONFIG") ? std::getenv("DEVICE_CONFIG") : "";
    dir = dir.substr(0, dir.find_last_of('/') + 1);
    std::string text;
    if (FILE *f = std::fopen((dir + name).c_str(), "rb")) {
        char buf[4096]; size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    return text;
}

/** The simulated car's transceiver on the pins this settings file says it is
 *  on (the owner's: a CAN Pal, TX on GPIO 4, RX on 5, SLNT on 16). */
static void wireAs(const std::string &settings) {
    JsonDocument d;
    if (deserializeJson(d, settings)) return;
    sim::canTxPin = d["can_tx"] | (int)CAN_TX_GPIO;
    sim::canRxPin = d["can_rx"] | (int)CAN_RX_GPIO;
    sim::xcvrSlntPin = (d["can_xcvr"] | 0) == 1 ? (d["can_slnt"] | -1) : -1;
}

/**
 * A whole settings file uploaded from the portal. The owner's of 2026-11-17
 * (45 signals, 36 KB) would not save: "Save failed". The server held the
 * request's body twice while reading it, the handler a third copy for the
 * parse (arg() returns one), beside the parsed document - more than the heap
 * the learner leaves. The body now goes to the flash as it arrives and is
 * parsed from there (MasterConfig::applyFile); what does not parse, or does
 * not save, leaves the stored settings as they were, and says why.
 */
static void scConfigUploadFile() {
    simfs::files[MasterConfig::UPLOAD_PATH] = R"({"broadcast_ms":9,"sig)";   // a power cut mid-upload
    loadCarConfig();
    boot();
    runUntil(3);
    check(!simfs::files.count(MasterConfig::UPLOAD_PATH), "an upload a power cut left is removed at boot");
    check(Cfg.broadcastMs != 9, "and never applied", fmt("broadcast_ms %u", Cfg.broadcastMs));

    // The newest file read off the car, grown to the owner's 45 signals.
    std::string text = readFixture("car_config_2026-11-14.json");
    check(!text.empty(), "the 2026-11-14 settings file is there");
    JsonDocument up;
    deserializeJson(up, text);
    JsonArray sigs = up["signals"].as<JsonArray>();
    const size_t had = sigs.size();
    for (size_t i = 0; sigs.size() < 45 && i < had; i++) {
        JsonObject c = sigs.add<JsonObject>();
        c.set(sigs[i].as<JsonObjectConst>());
        c["can_id"] = (sigs[i]["can_id"] | 0) + 0x100;
    }
    up["broadcast_ms"] = 47;
    std::string body;
    serializeJson(up, body);
    std::string why;
    const bool ok = portalPost(body.c_str(), &why);
    check(ok, "the car's whole settings file is applied and saved",
          fmt("%zu bytes, %zu signals: %s", body.size(), sigs.size(), ok ? "ok" : why.c_str()));
    check(!simfs::files.count(MasterConfig::UPLOAD_PATH), "the upload is removed once applied");
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check(d["signals"].size() == 45 && d["broadcast_ms"] == 47, "every signal and the new value saved",
          fmt("%zu signals, broadcast_ms %d", d["signals"].size(), d["broadcast_ms"] | 0));
    const std::string good = simfs::files["/config.json"];

    // A file cut short (the phone gave up part way), or not a settings file.
    check(!portalPost(body.substr(0, body.size() / 2).c_str(), &why) && why.find("not valid JSON") == 0,
          "a file cut short is refused, saying so", why);
    check(simfs::files["/config.json"] == good, "and the stored settings are untouched");
    check(!simfs::files.count(MasterConfig::UPLOAD_PATH), "the refused upload is removed");
    check(!portalPost("[1,2,3]", &why) && why.find("not a settings file") == 0, "an array is refused", why);
    check(simfs::files["/config.json"] == good, "and the stored settings are untouched");

    // Out of memory reading it: nothing applied, nothing written.
    up["broadcast_ms"] = 48;
    body.clear();
    serializeJson(up, body);
    TightAllocator tight(4 * 1024);
    Cfg.jsonAlloc = &tight;
    const bool oom = portalPost(body.c_str(), &why);
    Cfg.jsonAlloc = nullptr;
    check(!oom && why.find("out of memory") == 0, "out of memory reading it: refused, saying so", why);
    check(Cfg.broadcastMs == 47, "nothing of it applied", fmt("broadcast_ms %u", Cfg.broadcastMs));
    check(simfs::files["/config.json"] == good, "and the stored settings are untouched");

    // Read, but the flash will not take the save: the stored file stays.
    portalStore(body);
    simfs::writeBudget = 100;
    char w[120] = "";
    const bool full = Cfg.applyFile(MasterConfig::UPLOAD_PATH, w, sizeof w);
    simfs::writeBudget = -1;
    check(!full && std::string(w).find("applied, but not saved") == 0, "flash full: not saved, saying so", w);
    check(simfs::files["/config.json"] == good, "and the stored settings are untouched");
    check(!simfs::files.count(MasterConfig::UPLOAD_PATH), "the upload is removed before the save");
    commonChecks("config:");
}

/**
 * The learner sizes its tables to the heap that is free when it starts,
 * keeping 95 KB for Wi-Fi, the portal and its saves. A task created after it
 * takes its stack out of that reserve - two did (the trouble codes and the
 * drive log, 6 KB each), and a save on the car then failed and the master
 * restarted. It goes last.
 */
static void scLearnerSizesLast() {
    boot();
    runUntil(2);
    const auto &t = sim::tasksCreated;
    const auto it = std::find(t.begin(), t.end(), std::string("learner"));
    check(it != t.end(), "the learner started");
    std::string after;
    if (it != t.end())
        for (auto j = it + 1; j != t.end(); ++j) after += (after.empty() ? "" : ", ") + *j;
    check(it != t.end() && it + 1 == t.end(), "no task created after the learner sized itself",
          after.empty() ? std::string("none") : after);
}

/** Interrupted save: only config.tmp exists at boot. */
static void scConfigTmpOnly() {
    simfs::files["/config.tmp"] = R"({"cfg_ver":5,"broadcast_ms":77})";
    boot();
    runUntil(3);
    check(Cfg.broadcastMs == 77, "boot recovers the interrupted save", fmt("%u", Cfg.broadcastMs));
    check(simfs::files.count("/config.json") == 1, "and commits it");
}

/**
 * A settings file that will not read at boot: the settings before the last save
 * stand in, the file is set aside, and no signal is lost. Factory settings used
 * to, and the next save wrote them over the file. Short of memory to read it, it
 * is left alone until there is.
 */
static void scConfigUnreadable() {
    const std::string good = readFixture("car_config_2026-12-23.json");
    check(!good.empty(), "the car's settings of 2026-12-23");
    simfs::files["/config.json"] = good;
    s_keepSettle = true;
    wireAs(good);
    Cfg.begin();
    Cfg.apSsid[0] = 'X';
    check(Cfg.save() && simfs::files.count("/config.bak") && simfs::files["/config.bak"] == good,
          "a save keeps the file it replaces");
    const std::string second = simfs::files["/config.json"];
    simfs::files["/config.json"] = second.substr(0, second.size() / 2);      // half of it gone
    Cfg.begin();
    check(Cfg.signals.size() == 83 && Cfg.canTxPin == 4, "unreadable: the one before the last save",
          fmt("%zu signals, CAN TX on GPIO %d", Cfg.signals.size(), (int)Cfg.canTxPin));
    check(simfs::files["/config.bad"] == second.substr(0, second.size() / 2), "the unreadable one is kept aside");
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/config.json"]) && d["signals"].size() == 83, "and the settings are back in place");
    // Memory: ArduinoJson's allocator refuses.
    struct Poor : ArduinoJson::Allocator {
        void *allocate(size_t n) override { return n > 64 ? nullptr : std::malloc(n); }
        void deallocate(void *p) override { std::free(p); }
        void *reallocate(void *p, size_t n) override { return n > 64 ? nullptr : std::realloc(p, n); }
    } poor;
    const std::string third = simfs::files["/config.json"];
    Cfg.jsonAlloc = &poor;
    Cfg.begin();
    Cfg.jsonAlloc = nullptr;
    Cfg.requestSave();
    Cfg.serviceSave();
    check(simfs::files["/config.json"] == third, "no memory to read it: nothing is saved over it",
          fmt("%zu signals in use", Cfg.signals.size()));
    // Too little for the settings, but not for the ones before them: those do
    // for this boot, and the settings stay where they are for the next.
    struct Once : ArduinoJson::Allocator {
        size_t left = 12000;
        void *allocate(size_t n) override { return take(n) ? std::malloc(n) : nullptr; }
        void deallocate(void *p) override { std::free(p); }
        void *reallocate(void *p, size_t n) override { return take(n) ? std::realloc(p, n) : nullptr; }
        bool take(size_t n) {
            if (n > left) { left = SIZE_MAX; return false; }
            if (left != SIZE_MAX) left -= n;
            return true;
        }
    } once;
    simfs::files["/config.json"] = second;
    simfs::files["/config.bak"]  = good;
    Cfg.jsonAlloc = &once;
    Cfg.begin();
    Cfg.jsonAlloc = nullptr;
    check(Cfg.signals.size() == 83 && Cfg.apSsid[0] != 'X', "too little memory for it alone: the ones before stand in",
          fmt("%zu signals, \"%s\"", Cfg.signals.size(), Cfg.apSsid));
    check(simfs::files["/config.json"] == second && !simfs::files.count("/config.tmp"),
          "...for this boot only: the settings stay in their place");
    boot();
    runUntil(10);
    check(Cfg.signals.size() == 83 && Cfg.apSsid[0] == 'X', "and the next boot has them",
          fmt("%zu signals, \"%s\"", Cfg.signals.size(), Cfg.apSsid));
}

/** A mount that fails once at power-up (the supply sagging while the car
 *  cranks) must not format the partition: that erases the settings, every
 *  learned signal, the evidence log and the drive logs. */
static void scConfigMountGlitch() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"broadcast_ms":77})";
    simfs::files["/log/00001.tlg"] = "TLG1";
    simfs::mountFails = 1;
    boot();
    runUntil(3);
    check(simfs::formats == 0, "one failed mount does not format", fmt("%d formats", simfs::formats));
    check(Cfg.broadcastMs == 77, "the saved settings are loaded", fmt("broadcast_ms %u", Cfg.broadcastMs));
    check(simfs::files.count("/log/00001.tlg") + simfs::files.count(simfs::logKey("/log/00001.tlg")) == 1,
          "the drive logs are kept");
}

/** A partition never formatted (the first flash) is still formatted once. */
static void scConfigFirstMount() {
    simfs::blank = true;
    boot();
    runUntil(3);
    check(simfs::formats == 1, "a blank partition is formatted", fmt("%d formats", simfs::formats));
    Cfg.save();
    check(simfs::files.count("/config.json") == 1, "and settings can be saved on it");
}

/** Car switched off: the master sleeps. */
static void scSleep() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"sleep_idle_s":20})";
    boot();
    runUntil(15);
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(60);
    check(sleepEntered, "deep sleep after the bus went quiet", fmt("at %.1f s", tNow()));
    check(tNow() >= 35 && tNow() <= 45, "after about the configured 20 s", fmt("%.1f s", tNow()));
}


/** Awake for 49.7 days: past the 24.8-day signed boundary and across the
 *  32-bit millis() wrap. Booted at 0 like the chip, then the clock is moved
 *  on in jumps of 20 days (under 24.8, so no interval is ever ambiguous -
 *  a running system never sees one that long either), running a minute
 *  after each. Sleep is off: only an awake master gets this old. */
static void scClockWrap() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"sleep_enabled":false})";
    boot();
    runUntil(60);
    const uint64_t DAY = 86400ull * 1000000ull;
    for (int i = 0; i < 2; i++) {
        simrtos::jumpUs(20 * DAY);
        runUntil(tNow() + 60);
    }
    check(millis() > 0x80000000u, "uptime is past 24.8 days", fmt("millis %u", millis()));
    const double t1 = tNow();
    check(txCount([](const twai_message_t &m) { return isObd(m); }, t1 - 30, t1) > 10,
          "OBD-II polls past 24.8 days");
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "RPM flows past 24.8 days", info);
    // To 90 s before the wrap, then through it.
    const uint64_t wrapUs = 4294967296ull * 1000ull;
    simrtos::jumpUs(wrapUs - 90000000ull - simrtos::nowUs());
    const double t2 = tNow();
    runUntil(t2 + 220);
    check(millis() < 200000, "the 32-bit clock wrapped", fmt("millis %u", millis()));
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "RPM still flows after the wrap", info);
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "coolant still flows after the wrap", info);
    check(txCount([](const twai_message_t &m) { return isObd(m); }, t2 + 150, t2 + 220) > 20,
          "OBD-II keeps polling after the wrap");
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.errors == 0 && txCount(isSsm, t2 + 150, t2 + 220) > 20, "SSM2 keeps working after the wrap",
          fmt("%u ok, %u err", ss.responses, ss.errors));
    MasterStats st; masterGetStats(st);
    check(st.guardPauseMs == 0 && diagGuardOk(), "no phantom guard pause", fmt("%u ms", st.guardPauseMs));
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.mode == SIG_VERIFIED, "learned signals intact", sigStr(rpm));
    // Learning must still work after the wrap: forget everything, relearn.
    learnerForget();
    runUntil(tNow() + 120);
    const SigInfo again = learnedFor(METRIC_ID_RPM);
    check(again.found && again.s.canId == 0x231 && again.s.startBit == 16 && again.s.bitLength == 16 &&
          !again.s.bigEndian && again.s.mode == SIG_VERIFIED,
          "relearned after the wrap, in the exact field", sigStr(again));
    commonChecks();
}

/** OBD-II and SSM2 at once, sharing the diagnostic channel. */
static void scBoth() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":3})";
    boot();
    runUntil(60);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.responses > 50 && ss.errors == 0, "SSM2 runs", fmt("%u ok %u err", ss.responses, ss.errors));
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 30, 60) > 30, "OBD-II runs too");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    commonChecks();
}

/** OBD-II only: SSM2 must stay silent. */
static void scObdOnly() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":2})";
    boot();
    runUntil(60);
    check(txCount(isSsm, 0) == 0, "no SSM2 frame sent");
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 30, 60) > 30, "OBD-II runs");
    commonChecks();
}

/** Engine ECU off while the bus is alive, then on again. */
static void scEcuOff() {
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    boot();
    runUntil(120);
    const double rate = txCount(anyFrame, 30, 120) / 90.0;
    check(rate < 2, "an ECU that does not answer is not flooded", fmt("%.2f frames/s", rate));
    MasterStats st; masterGetStats(st);
    check(st.obdAnswers == 2, "OBD-II marked as not answering");
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;
    runUntil(150);
    check(masterPidSupported(0x0C), "OBD-II found once the ECU wakes");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow after it wakes", info);
    commonChecks();
}

static double minCfGapMs(double fromS, double toS) {
    double best = 1e9, last = -1;
    for (const auto &r : sim::transmitted) {
        const double t = tOf(r.tUs);
        if (t < fromS || t >= toS || !isSsm(r.msg)) continue;
        const uint8_t pci = r.msg.data[0] & 0xF0;
        if (pci == 0x20 && last >= 0) best = std::min(best, (t - last) * 1000);
        last = (pci == 0x10 || pci == 0x20) ? t : -1;
    }
    return best;
}

/** The ECU's flow control asks for 5 ms between our frames. */
static void scSsmStmin() {
    ecu.ssmStmin = 5;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(40);
    const double gap = minCfGapMs(5, 40);
    check(gap >= 5.0, "our consecutive frames honour STmin 5 ms", fmt("min gap %.2f ms", gap));
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.errors == 0 && ss.responses > 20, "exchanges succeed", fmt("%u ok %u err", ss.responses, ss.errors));
    commonChecks();
}

/** A reserved STmin value: ISO 15765-2 says wait the longest, 127 ms. */
static void scSsmStminReserved() {
    ecu.ssmStmin = 0x80;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(60);
    const double gap = minCfGapMs(5, 60);
    check(gap >= 127.0, "reserved STmin read as 127 ms", fmt("min gap %.2f ms", gap));
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.responses > 3, "exchanges still complete", fmt("%u ok %u err", ss.responses, ss.errors));
}

/** Every fifth SSM2 reply stops half-way. */
static void scSsmCut() {
    ecu.ssmCutEveryN = 5;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(90);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.errors > 5, "cut replies are counted as failures", fmt("%u", ss.errors));
    check(ss.initOk && ss.responses > 100, "SSM2 keeps working between them", fmt("%u ok", ss.responses));
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "values keep flowing", info);
    int unexpected = 0;
    for (const auto &l : logLines) if (l.find("] E ") != std::string::npos) unexpected++;
    check(unexpected == 0 && simBugs() == 0, "no errors beyond the expected failures");
}

/** Every SSM2 reply is cut: the engine must back off, not hammer. */
static void scSsmDead() {
    ecu.ssmCutEveryN = 1;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1})";
    boot();
    runUntil(120);
    const double rate = txCount(isSsm, 60, 120) / 60.0;
    check(rate < 3, "a failing ECU is not hammered", fmt("%.2f frames/s", rate));
    Ssm2Status ss; ssm2GetStatus(ss);
    check(!ss.initOk, "reported as not answering");
}

/** Portal actions during a drive: request instead, forget, census reset. */
static void scPortalActions() {
    boot();
    runUntil(120);
    check(learnedFor(METRIC_ID_RPM).found, "RPM learned first");
    learnerUnlearn(METRIC_ID_RPM);
    runUntil(126);
    check(txCount([](const twai_message_t &m) { return isObd(m, 0x0C); }, 124, 126) > 5,
          "Request instead: RPM requested over OBD-II again");
    runUntil(200);
    const SigInfo again = learnedFor(METRIC_ID_RPM);
    const bool sameField = again.found && again.s.canId == 0x231 && again.s.startBit == 16 &&
                           again.s.bitLength == 16 && !again.s.bigEndian;
    check(!sameField, "the refused field is not learned again", sigStr(again));
    masterResetCensus();
    runUntil(205);
    const sim::Shown *ids = shown(METRIC_ID_MASTER_CAN_IDS);
    check(ids && ids->value <= 12, "census reset and rebuilt", fmt("%.0f IDs", ids ? ids->value : -1.0f));
    learnerForget();
    runUntil(207);
    Cfg.lock(); size_t learnedLeft = 0; for (auto &sg : Cfg.signals) if (sg.learned) learnedLeft++; Cfg.unlock();
    check(learnedLeft == 0, "Forget removes every learned signal", fmt("%zu", learnedLeft));
    runUntil(300);
    check(learnedFor(METRIC_ID_SPEED).found, "learning starts over after Forget");
    commonChecks();
}

/** Far more identifiers than the census holds. */
static void scCensusFull() {
    faults.extraIds = 150;
    boot();
    runUntil(150);
    const sim::Shown *ids = shown(METRIC_ID_MASTER_CAN_IDS);
    check(ids && ids->value == 128, "census fills to its 128 entries", fmt("%.0f", ids ? ids->value : -1.0f));
    check(learnedFor(METRIC_ID_RPM).found, "learning still works");
    commonChecks();
}

/**
 * The census is 48 rows that are always there and more in blocks of 16 when a
 * bus has more identifiers (it was 128 rows, 17 KB, for a car with about 25).
 * This car takes none of them; a busier bus gets every row it did before,
 * read the same way - by the portal's Bus tab, a row at a time in identifier
 * order, and by the learner.
 */
static bool logHas(const char *text);
static void scCensusRows() {
    const auto runFor = [](double s) { runUntil(tNow() + s); };
    boot();
    runUntil(30);
    const size_t own = masterCensusCount();
    check(own >= 10 && own <= 48, "this car's identifiers fit the rows that are always there",
          fmt("%u of 48", (unsigned)own));
    check(!logHas("more rows"), "no block of rows taken from the heap for it");
    {   // the same list the metric store hands out whole, slot by slot
        static MetricViewM all[192];
        const size_t n = masterGetMetrics(all, 192);
        size_t w = 0; bool same = true;
        for (size_t i = 0; i < masterMetricSlots(); i++) {
            MetricViewM v;
            if (!masterMetricAt(i, v)) continue;
            same &= w < n && all[w].id == v.id && all[w].value == v.value && all[w].source == v.source;
            w++;
        }
        check(same && w == n && n > 10, "the metric store read slot by slot is the store",
              fmt("%u of %u", (unsigned)w, (unsigned)n));
    }

    faults.extraIds = 40;                        // a busier bus: 0x500..0x527 as well
    runUntil(40);
    const size_t n = masterCensusCount();
    check(n == own + 40 && n > 48, "a bus with more identifiers gets more rows",
          fmt("%u rows", (unsigned)n));
    check(logHas("more rows"), "and says so once a block");

    // A frame of the test's own, landing in a row past the fixed ones.
    twai_message_t m = {};
    m.identifier = 0x6A5; m.data_length_code = 8;
    const uint8_t first[8]  = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    const uint8_t second[8] = {0x10, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x08};
    memcpy(m.data, first, 8);  injectFrame(m); runFor(0.05);
    memcpy(m.data, second, 8); injectFrame(m); runFor(0.05);
    memcpy(m.data, first, 8);  injectFrame(m); runFor(0.05);
    uint8_t order[128];
    const size_t no = masterCensusOrder(order, sizeof order);
    bool sorted = no == masterCensusCount(), once = true, found = false;
    bool seen[128] = {false};
    uint32_t last = 0;
    size_t mineAt = 0;
    for (size_t i = 0; i < no; i++) {
        CensusView v;
        if (!masterCensusRow(order[i], v)) { sorted = false; break; }
        sorted &= i == 0 || v.id >= last;
        last = v.id;
        once &= order[i] < 128 && !seen[order[i]];
        if (order[i] < 128) seen[order[i]] = true;
        if (v.id == 0x6A5) { found = true; mineAt = order[i]; }
    }
    check(sorted && once, "the rows in identifier order, each once", fmt("%u rows", (unsigned)no));
    CensusView v = {};
    uint8_t ed[64] = {0}, ed2[64] = {0};
    const bool got = found && masterCensusRow(mineAt, v, ed);
    check(got && mineAt >= 48, "the test's frame sits in a row past the fixed 48",
          fmt("row %u", (unsigned)mineAt));
    check(got && v.count == 3 && v.dlc == 8 && !memcmp(v.data, first, 8) &&
          v.changed[0] == 0x01 && v.changed[7] == 0x80 && v.changed[3] == 0 && v.ageMs < 200,
          "its count, payload and changed bits are right",
          fmt("x%u, changed %02X..%02X", (unsigned)v.count, v.changed[0], v.changed[7]));
    check(got && ed[0] == 2 && ed[63] == 2 && ed[1] == 0 && masterCensusEdges(0x6A5, false, ed2) &&
          !memcmp(ed, ed2, 64), "and so are its per-bit flip counters",
          fmt("bit 0 flipped %u, bit 63 %u", ed[0], ed[63]));
    CensusView none;
    check(!masterCensusRow(masterCensusCount(), none), "no row past the last");

    masterResetCensus();                         // the portal's "reset"
    runFor(0.002);
    const size_t afterReset = masterCensusCount();
    runUntil(50);
    // (all but the ones sent once: the test's own frame, a computer's first answer)
    check(afterReset < n && masterCensusCount() > 48 && masterCensusCount() + 3 >= n,
          "after a reset the bus fills it again, past the fixed rows",
          fmt("%u right after, %u later", (unsigned)afterReset, (unsigned)masterCensusCount()));
    bool live = true;
    for (size_t i = 48; i < masterCensusCount(); i++) {
        CensusView r;
        live &= masterCensusRow(i, r) && r.count > 0 && r.ageMs < 2000;
    }
    check(live, "the rows past 48 are live again");
    check(learnedFor(METRIC_ID_RPM).found, "learning works alongside");
    commonChecks();
}

/**
 * The verifier's counters follow their signals when the table changes - in
 * place, where a second copy of the table (4.6 KB) used to be kept for it.
 * Every way a table changes, and a few hundred arbitrary ones, against the
 * plain copy it replaced.
 */
static void scVerifyCarry() {
    const size_t CAP = 96;
    uint32_t rnd = 12345;
    const auto next = [&]() { rnd = rnd * 1664525u + 1013904223u; return rnd >> 8; };
    int bad = 0, cases = 0;
    std::string firstBad;
    const auto run = [&](const std::vector<uint8_t> &from, const char *what) {
        uint16_t marks[CAP], want[CAP];
        for (size_t i = 0; i < CAP; i++) marks[i] = (uint16_t)(100 + i);
        for (size_t i = 0; i < CAP; i++)
            want[i] = i < from.size() && from[i] != 0xFF && from[i] < CAP ? (uint16_t)(100 + from[i]) : 0;
        masterVerifyCarryTest(marks, from.data(), from.size(), CAP);
        cases++;
        for (size_t i = 0; i < CAP; i++)
            if (marks[i] != want[i]) {
                if (!bad++) firstBad = fmt("%s: row %u holds %u, should hold %u", what, (unsigned)i, marks[i], want[i]);
                break;
            }
    };
    std::vector<uint8_t> f(40);
    for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)i;
    run(f, "nothing moved");
    for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)(i < 7 ? i : i + 1);
    run(f, "a row removed");
    for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)(i < 7 ? i : i == 7 ? 0xFF : i - 1);
    run(f, "a row put in");
    for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)i;
    f[3] = 9; f[9] = 3;
    run(f, "two rows swapped");
    f[3] = 9; f[9] = 20; f[20] = 3;
    run(f, "three rows in a ring");
    for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)(f.size() - 1 - i);
    run(f, "the table turned round");
    for (size_t i = 0; i < f.size(); i++) f[i] = 5;
    run(f, "every row from one");
    f.assign(96, 0);
    for (size_t i = 0; i < 96; i++) f[i] = (uint8_t)((i + 1) % 96);
    run(f, "a full table shifted round");
    f.clear();
    run(f, "an empty table");
    for (int k = 0; k < 400; k++) {
        f.resize(next() % 97);
        for (auto &x : f) {
            const uint32_t r = next() % 100;
            x = r < 25 ? 0xFF : (uint8_t)(next() % 96);        // new rows, moved rows, rows shared
        }
        if (k % 3 == 0) {                                      // a shuffle: every row moved
            for (size_t i = 0; i < f.size(); i++) f[i] = (uint8_t)i;
            for (size_t i = f.size(); i > 1; i--) std::swap(f[i - 1], f[next() % i]);
        }
        run(f, "an arbitrary change");
    }
    check(bad == 0, "every row holds its signal's counters after the table changed",
          bad ? firstBad : fmt("%d tables", cases));
}

/**
 * Every task's stack is watched, the five started outside main.cpp as well
 * (they never were; the raw recorder's not until 2026-11-30): the least each
 * has had left is what says whether a stack - 61 KB of the heap between them -
 * could be smaller. The Bluetooth bridge's task runs only with it switched on
 * (elm_off_by_default), so it is on here.
 */
static void scStackWatch() {
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"elm_on":true})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(8);
    StackView sv[16];
    const size_t n = masterStacks(sv, 16);
    std::string names;
    bool sane = true;
    for (size_t i = 0; i < n; i++) {
        names += std::string(i ? " " : "") + sv[i].name;
        sane &= sv[i].size >= 4096 && sv[i].minFree > 0 && sv[i].minFree <= sv[i].size;
    }
    bool all = true;
    for (const char *want : {"twai_rx", "obd_poll", "broadcast", "housekeep", "busguard", "loopTask",
                             "ssm2", "codes", "learner", "drivelog", "rawrec", "elm327"})
        all &= (" " + names + " ").find(std::string(" ") + want + " ") != std::string::npos;
    check(all && n == 12, "all twelve tasks report their stack", names);
    check(sane, "each with its size and the least it has had left");
    // The raw recorder saves a held black box through LittleFS: 6 KB then, 4 without one.
    uint32_t rr = 0;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(sv[i].name, "rawrec")) rr = sv[i].size;
    RawRecStatus rs;
    rawRecStatus(rs);
    check(rr == (rs.bbOn ? 6144u : 4096u), "the raw recorder's stack: 6 KB with a black box, 4 without",
          fmt("%u bytes, black box %u KB", (unsigned)rr, (unsigned)(rs.bbSize / 1024)));
    runUntil(70);
    check(serialOut.find("[stack] least left of size: twai_rx ") != std::string::npos &&
          serialOut.find(" drivelog ") != std::string::npos, "and the serial log lists them once a minute");
    commonChecks();
}

/** A flood the receive queue cannot keep up with. */
static void scRxFlood() {
    boot();
    runUntil(20);
    faults.burstFramesPerMs = 20;               // 20 000 extra frames a second
    runUntil(40);
    faults.burstFramesPerMs = 0;
    runUntil(60);
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "values flow again after the flood", info);
    check(simBugs() == 0, "no misuse detected");
}

static void scTiming(const char *json, const char *what, int kbps) {
    simfs::files["/config.json"] = json;
    sim::busKbps = kbps;                     // the car's bus at the rate set
    boot();
    runUntil(5);
    check(controller().installed, what, fmt("installs %d", reinstalls));
    check(simBugs() == 0, "timing registers valid for the controller");
}
static void scTiming250() { scTiming(R"({"cfg_ver":5,"bitrate_kbps":250,"can_sp875":true})", "250 kbit/s at 87.5 % installs", 250); }
static void scTiming125() { scTiming(R"({"cfg_ver":5,"bitrate_kbps":125,"can_sp875":true})", "125 kbit/s at 87.5 % installs", 125); }
static void scTiming500() { scTiming(R"({"cfg_ver":5,"bitrate_kbps":500,"can_sp875":true})", "500 kbit/s at 87.5 % installs", 500); }
static void scTiming1M()  { scTiming(R"({"cfg_ver":5,"bitrate_kbps":1000,"can_sp875":true})", "1 Mbit/s installs", 1000); }

/** A phone on the portal holds sleep off - but not for ever. */
static void scSleepHeld() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"sleep_idle_s":20})";
    WiFi.stations = 1;
    boot();
    runUntil(15);
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(100);
    check(!sleepEntered, "stays awake while a portal client is connected");
    runUntil(400);
    check(sleepEntered, "but sleeps within the 5-minute cap", fmt("at %.0f s", tNow()));
}

static bool isRequest(const twai_message_t &m) { return isObd(m) || isSsm(m) || isObdIso(m); }
static bool logHas(const char *text) {
    for (const auto &l : logLines) if (l.find(text) != std::string::npos) return true;
    return false;
}

/** Power-on with the wait at its default and no key in the file: listen only
 *  for 10 s after the bus comes up, the car's broadcasts on the displays all
 *  along, then requests as usual. */
static void scSettle() {
    s_keepSettle = true;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"signals":[
        {"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,"scale":0.25,
         "offset":0,"metric":268,"mode":3,"ref":268,"learned":true,"name":"learned 010C"}]})";
    boot();
    runUntil(1);
    check(Cfg.startDelayS == 10, "a file without the key gets the 10 s default", fmt("%u s", Cfg.startDelayS));
    check(controller().installed && controller().mode == TWAI_MODE_LISTEN_ONLY, "controller starts listen-only");
    runUntil(5);
    MasterStats st; masterGetStats(st);
    check(st.settleMs > 4500 && st.settleMs <= 5500, "the wait counts down in the status", fmt("%u ms left", st.settleMs));
    check(!st.silent, "not reported as listen-only by choice");
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 250, info), "the car's broadcast values reach the displays meanwhile", info);
    runUntil(10);
    check(txCount(anyFrame, 0, 10) == 0, "not one frame transmitted in the first 10 s",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 0, 10)));
    runUntil(13);
    check(controller().mode == TWAI_MODE_NORMAL && reinstalls == 2, "normal mode once it is over",
          fmt("reinstalls %d", reinstalls));
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 10, 13) > 0, "OBD-II requests start after it");
    masterGetStats(st);
    check(st.settleMs == 0 && !st.silent, "the status says it is over");
    check(logHas("listening only for 10 s") && logHas("bus settled"), "start and end are logged");
    runUntil(45);
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "requested values flow afterwards", info);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.errors == 0, "SSM2 starts afterwards, without a failed exchange",
          fmt("init %d, %u err, last '%s'", ss.initOk, ss.errors, ss.lastErr));
    masterGetStats(st);
    check(st.guardTrips == 0 && st.errWhileTx == 0, "no bus errors, no guard trips");
    commonChecks();
}

/** The car switched off and on again while the master stayed awake: the wait
 *  starts over when the bus comes back. */
static void scSettleRestart() {
    s_keepSettle = true;                              // no file: every default
    boot();
    runUntil(30);
    check(txCount(isRequest, 25, 30) > 0, "requesting after the first wait");
    faults.silenceBus = true;                         // ignition off...
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(40);
    check(!sleepEntered, "awake: sleep is 90 s away");
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only while the bus is quiet");
    MasterStats st; masterGetStats(st);
    check(st.settleMs == 10000, "the whole wait is ahead again", fmt("%u ms", st.settleMs));
    faults.silenceBus = false;                        // ...and on again
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;
    const double on = tNow();
    runUntil(on + 9.8);
    check(txCount(anyFrame, on, on + 9.8) == 0, "nothing sent for 10 s after the bus returns",
          fmt("%llu", (unsigned long long)txCount(anyFrame, on, on + 9.8)));
    std::string info;
    runUntil(on + 16);
    check(controller().mode == TWAI_MODE_NORMAL, "normal mode again after it");
    check(txCount(isRequest, on + 10, on + 16) > 0, "requests resume after it");
    runUntil(on + 30);
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "requested values flow again", info);
    commonChecks();
}

/** Adjustable from the portal: lengthened, shortened or ended live, clamped,
 *  saved - and raising it mid-drive never silences a bus that is up. */
static void scSettlePortal() {
    s_keepSettle = true;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"start_delay_s":20})";
    boot();
    runUntil(5);
    check(Cfg.startDelayS == 20, "a stored wait is used", fmt("%u s", Cfg.startDelayS));
    portalPost(R"({"start_delay_s":30})");            // longer, while waiting
    runUntil(25);
    check(txCount(anyFrame, 0, 25) == 0, "lengthened to 30 s while waiting: still listening at 25 s");
    portalPost(R"({"start_delay_s":28})");            // shorter, still waiting
    runUntil(27.8);
    check(txCount(anyFrame, 0, 27.8) == 0, "shortened to 28 s: still listening at 27.8 s");
    portalPost(R"({"start_delay_s":0})");             // enough waiting
    runUntil(31);
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 27.8, 31) > 0, "0 ends the wait at once");
    check(controller().mode == TWAI_MODE_NORMAL, "and the controller is back to normal");
    portalPost(R"({"start_delay_s":60})");            // longer, mid-drive
    runUntil(40);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isRequest, 35, 40) > 0,
          "a longer wait set mid-drive does not silence the running bus");
    portalPost(R"({"start_delay_s":99999})");
    check(Cfg.startDelayS == 300, "clamped to 300 s", fmt("%u", Cfg.startDelayS));
    portalPost(R"({"start_delay_s":-5})");
    check(Cfg.startDelayS == 0, "a negative wait is no wait", fmt("%u", Cfg.startDelayS));
    portalPost(R"({"start_delay_s":15})");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check((d["start_delay_s"] | -1) == 15, "saved in the file", fmt("%d", d["start_delay_s"] | -1));
    commonChecks();
}

/**
 * @brief Compare what the firmware holds against a stored config, key by key.
 * @param a     The stored file (what must survive).
 * @param b     The firmware's own re-serialisation.
 * @param path  Where in the document, for the report.
 * @param diffs Collected differences.
 */
static void jsonDiff(JsonVariantConst a, JsonVariantConst b, const std::string &path,
                     std::vector<std::string> &diffs) {
    if (a.is<JsonObjectConst>()) {
        if (!b.is<JsonObjectConst>()) { diffs.push_back(path + ": no longer an object"); return; }
        for (JsonPairConst kv : a.as<JsonObjectConst>()) {
            const std::string p = path + "." + kv.key().c_str();
            if (!b[kv.key()].isUnbound() && !b[kv.key()].isNull())
                jsonDiff(kv.value(), b[kv.key()], p, diffs);
            else if (!kv.value().isNull())
                diffs.push_back(p + ": DROPPED");
        }
    } else if (a.is<JsonArrayConst>()) {
        if (!b.is<JsonArrayConst>()) { diffs.push_back(path + ": no longer a list"); return; }
        const size_t na = a.size(), nb = b.size();
        // Which values a PID gives is the firmware's own list, for the portal and never read back
        // (MasterConfig::toJson): a newer one may know more of them, not fewer.
        static const std::string OWN = "].metrics";
        if (path.find("pids[") != std::string::npos && path.size() > OWN.size() &&
            !path.compare(path.size() - OWN.size(), OWN.size(), OWN)) {
            for (JsonVariantConst x : a.as<JsonArrayConst>()) {
                bool still = false;
                for (JsonVariantConst y : b.as<JsonArrayConst>()) still |= x == y;
                if (!still) diffs.push_back(path + ": a value it gave is gone");
            }
            return;
        }
        if (na != nb) diffs.push_back(path + fmt(": %u entries stored, %u loaded", (unsigned)na, (unsigned)nb));
        for (size_t i = 0; i < na && i < nb; i++)
            jsonDiff(a[i], b[i], path + fmt("[%u]", (unsigned)i), diffs);
    } else if (a.is<double>() && b.is<double>()) {
        const double x = a.as<double>(), y = b.as<double>();
        // Stored as float on the device: allow float rounding, nothing more.
        if (std::fabs(x - y) > 1e-5 * std::max(1.0, std::fabs(x)))
            diffs.push_back(path + fmt(": %.6g stored, %.6g loaded", x, y));
    } else if (a.is<const char *>()) {
        if (!b.is<const char *>() || std::strcmp(a.as<const char *>(), b.as<const char *>()))
            diffs.push_back(path + ": text changed");
    } else if (a.is<bool>()) {
        if (!b.is<bool>() || a.as<bool>() != b.as<bool>()) diffs.push_back(path + ": flag changed");
    } else if (!a.isNull()) {
        std::string sa, sb;
        serializeJson(a, sa); serializeJson(b, sb);
        if (sa != sb) diffs.push_back(path + ": " + sa + " -> " + sb);
    }
}

/**
 * The config read off the real master (DEVICE_CONFIG=path): does this
 * firmware load every setting and every learned signal exactly, and keep
 * them while it runs?
 */
static void scDeviceConfig() {
    const char *path = std::getenv("DEVICE_CONFIG");
    if (!path) { check(false, "DEVICE_CONFIG not set"); return; }
    FILE *f = std::fopen(path, "rb");
    if (!f) { check(false, "cannot read DEVICE_CONFIG", path); return; }
    std::string text;
    char buf[4096]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    JsonDocument stored;
    check(!deserializeJson(stored, text), "stored config parses");
    simfs::files["/config.json"] = text;
    s_keepSettle = true;                          // the file exactly as stored
    wireAs(text);

    boot();
    runUntil(2);
    check(simfs::files["/config.json"] == text, "not rewritten at boot (byte for byte)");

    auto compare = [&](const char *when) {
        JsonDocument loaded;
        Cfg.toJson(loaded);
        std::vector<std::string> diffs;
        jsonDiff(stored.as<JsonVariantConst>(), loaded.as<JsonVariantConst>(), "config", diffs);
        for (size_t i = 0; i < diffs.size() && i < 60; i++) std::printf("      %s\n", diffs[i].c_str());
        check(diffs.empty(), when, fmt("%u differences", (unsigned)diffs.size()));
    };
    compare("every stored setting loaded unchanged");

    size_t learned = 0;
    for (JsonVariantConst s : stored["signals"].as<JsonArrayConst>()) learned += (s["learned"] | false);
    std::printf("      %u signals (%u learned), %u SSM, %u PIDs in the stored file\n",
                (unsigned)stored["signals"].size(), (unsigned)learned,
                (unsigned)stored["ssm"].size(), (unsigned)stored["pids"].size());

    // A minute of driving: the stored signals must all still be there, with
    // their modes, whatever the learner does alongside them. A candidate
    // still being confirmed (mode 2) is the one kind that may go: this car is
    // not the one it was proposed in, and the verifier is there to judge it.
    runUntil(60);
    JsonDocument after;
    deserializeJson(after, simfs::files["/config.json"]);
    size_t kept = 0, settled = 0;
    for (JsonVariantConst s : stored["signals"].as<JsonArrayConst>()) {
        if ((s["mode"] | 0) == SIG_AUTO) continue;
        settled++;
        for (JsonVariantConst t : after["signals"].as<JsonArrayConst>())
            if ((t["can_id"] | -1) == (s["can_id"] | -2) && (t["start"] | -1) == (s["start"] | -2) &&
                (t["len"] | -1) == (s["len"] | -2) && (t["metric"] | -1) == (s["metric"] | -2) &&
                (t["mode"] | -1) == (s["mode"] | -2)) { kept++; break; }
    }
    check(kept == settled, "every stored signal still saved after a minute",
          fmt("%u of %u", (unsigned)kept, (unsigned)settled));
    check(after["ssm"].size() == stored["ssm"].size() && after["pids"].size() == stored["pids"].size(),
          "SSM and PID tables intact after a minute");
}

/* ═══════════════════ the check-engine light: P1718 / P0700 ═══════════════════
 *
 * The transmission ECU sets P1718 when it stops receiving the engine ECU's
 * periodic CAN messages, and P0700 to ask for the lamp. These scenarios run the
 * master with the car's own settings file (DEVICE_CONFIG, as device_config
 * does) in the simulated car with a transmission ECU watching for those frames,
 * and reproduce each way the master can take them away from it.
 */

/** The car's settings file, exactly as read off the master; the stored
 *  defaults for anything it lacks (the settle wait included). */
static void loadCarConfig() {
    std::string text;
    if (const char *path = std::getenv("DEVICE_CONFIG")) {
        if (FILE *f = std::fopen(path, "rb")) {
            char buf[4096]; size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
            std::fclose(f);
        }
    }
    if (text.empty())        // the values that matter, if the fixture is not there
        text = R"({"cfg_ver":5,"diag_mode":2,"guard":false,"obd_gap":10,"obd_to":20,"obd_addr":0,"sleep_enabled":false})";
    simfs::files["/config.json"] = text;
    s_keepSettle = true;
}

/* Event types of the evidence log (main.cpp EvType), for the checks. */
enum { EVT_BOOT = 0, EVT_BUS_UP, EVT_SETTLE_END, EVT_TX_TRIP, EVT_RX_TRIP, EVT_BUS_OFF, EVT_SLEEP, EVT_RESUME };
static int evCount(int type, uint16_t *aOut = nullptr, uint8_t *actOut = nullptr, uint16_t *bOut = nullptr) {
    static EvView ev[64];
    const size_t n = masterEventLog(ev, 64);
    int k = 0;
    for (size_t i = 0; i < n; i++)
        if (ev[i].type == type) {
            k++;
            if (aOut) *aOut = ev[i].a;
            if (actOut) *actOut = ev[i].act;
            if (bOut) *bOut = ev[i].b;
        }
    return k;
}
static int unexpectedErrors(const char *allowed) {
    int n = 0;
    for (const auto &l : logLines)
        if (l.find("] E ") != std::string::npos && l.find(allowed) == std::string::npos) n++;
    return n;
}

/**
 * SUSPECT 2, the marginal link. The car's settings (transmit-side bus guard off,
 * as on the car), a link on which our normal-mode controller detects errors in
 * the engine ECU's broadcasts and error-flags them - destroying them for every
 * module - and the transmission ECU watching. The receive-error guard must
 * notice the storm on our own receive-error counter and drop the controller to
 * listen-only, where it cannot flag anything, before the TCM loses the frames.
 * Before that guard existed the master carried on and the TCM set P1718.
 */
static void scTcmP1718() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"tx_passive":false})");   // active mode: the guard's case
    boot();
    runUntil(20);                                   // settle over, requests running
    check(tcm().armed && !tcm().p1718, "the TCM is receiving the ECM's broadcasts",
          fmt("%u received", tcm().ecmRx));
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 12, 20) > 10,
          "master in normal mode, requesting over OBD-II");
    faults.rxCorruptRate = 0.9;                     // the link goes marginal
    runUntil(60);
    MasterStats st; masterGetStats(st);
    check(st.rxGuardSilent && st.guardSilent, "receive-error guard tripped on the REC storm",
          fmt("REC %u, TEC %u", st.rec, st.tec));
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "controller switched to listen-only");
    check(st.silent, "the portal reports listen-only");
    check(!tcm().p1718 && !tcm().p0700, "the TCM never lost the ECM: no P1718, no P0700",
          fmt("%u frames destroyed before the guard acted, %u received", tcm().ecmLost, tcm().ecmRx));
    check(tcm().windowRx >= 30, "the ECM's broadcasts flow to the TCM again", fmt("%u in the window", tcm().windowRx));
    check(txCount(anyFrame, 25, 60) == 0, "nothing transmitted since", fmt("%llu", (unsigned long long)txCount(anyFrame, 25, 60)));
    const sim::Shown *rx = shown(METRIC_ID_MASTER_CAN_RX);
    check(rx && rx->value > 100, "still listening: frames reach the displays' health channel",
          fmt("%.0f frames/s", rx ? rx->value : -1.0f));
    uint16_t rec = 0; uint8_t act = 0;
    const int trips = evCount(EVT_RX_TRIP, &rec, &act);
    check(trips == 1 && rec >= 96 && (act & 0x01),
          "evidence log: the trip, its REC, and that we were polling at the time",
          fmt("%d trips, REC %u, activity 0x%02X", trips, rec, act));
    check(simfs::files.count("/evlog.json") == 1, "evidence written to flash");
    diagGuardReset();                               // Resume from the portal
    faults.rxCorruptRate = 0;                       // (the link fixed)
    runUntil(70);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 65, 70) > 0, "Resume puts it back to normal");
    check(evCount(EVT_RESUME) == 1, "...and that is recorded too");
    check(unexpectedErrors("receive-error guard") == 0 && simBugs() == 0, "no other errors");
}

/** The same fault with the receive-error guard turned off: the master carries
 *  on as before, and the TCM sets P1718 - the car's fault, reproduced. That is
 *  what the guard prevents, and turning it off is the owner's choice. */
static void scTcmP1718Optout() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"tx_passive":false})");   // active mode: the guard's case
    boot();
    portalPost(R"({"rx_guard":false})");
    runUntil(20);
    faults.rxCorruptRate = 0.9;
    runUntil(60);
    MasterStats st; masterGetStats(st);
    check(controller().mode == TWAI_MODE_NORMAL && !st.rxGuardSilent, "guard off: the master stays in normal mode");
    check(tcm().p1718 && tcm().p0700, "...and the TCM sets P1718 and P0700 - the fault, reproduced",
          fmt("%u destroyed, %u in the window", tcm().ecmLost, tcm().windowRx));
    check(evCount(EVT_RX_TRIP) == 0, "no trip recorded (nothing acted)");
    check(txCount(isObdReq, 30, 60) > 0, "requests continued regardless");
}

/** Stray errors that are not ours (a few a second on a busy bus) keep REC near
 *  zero, so they must not trip the receive-error guard either. */
static void scRxGuardTrickle() {
    boot();
    runUntil(10);
    faults.idleErrorsPerSec = 3;
    runUntil(120);
    MasterStats st; masterGetStats(st);
    check(st.errIdle > 200, "plenty of stray errors seen", fmt("%u", st.errIdle));
    check(!st.rxGuardSilent && controller().mode == TWAI_MODE_NORMAL, "a trickle does not trip the receive-error guard",
          fmt("REC %u", st.rec));
    check(evCount(EVT_RX_TRIP) == 0, "nothing recorded as a trip");
    commonChecks();
}

/**
 * A moderate marginal link: a few per cent of the ECM's frames. The first frame
 * the master misreads costs a burst of retransmissions - it flags every one -
 * and CAN's fault confinement drives its REC past the guard's level within that
 * burst (+9 per flag), so the guard trips on the first misread and the damage
 * stops at one burst. (The error-rate criterion is the backstop for errors that
 * do not come in bursts.)
 */
static void scRxGuardModerate() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"tx_passive":false})");   // active mode: the guard's case
    boot();
    runUntil(20);
    faults.rxCorruptRate = 0.05;                    // ~7 of the ECM's 150 frames/s
    runUntil(45);
    MasterStats st; masterGetStats(st);
    uint16_t rec = 0, inWin = 0;
    const int trips = evCount(EVT_RX_TRIP, &rec, nullptr, &inWin);
    check(trips == 1, "tripped on the first misread burst", fmt("%d trips, REC %u, %u errors in the window", trips, rec, inWin));
    check(tcm().destroyed <= 20 && tcm().ecmBusOffs == 0, "one burst of retransmissions at most, the ECM never bus-off",
          fmt("%u destroyed, %u ECM bus-offs", tcm().destroyed, tcm().ecmBusOffs));
    check(st.rxGuardSilent && controller().mode == TWAI_MODE_LISTEN_ONLY, "controller listen-only");
    check(!tcm().p1718, "the TCM never set P1718 (moderate loss does not gap the frames)",
          fmt("%u destroyed", tcm().ecmLost));
    check(tcm().ecmLost < 400, "the corruption was stopped within the window", fmt("%u destroyed", tcm().ecmLost));
    check(txCount(anyFrame, 32, 45) == 0, "nothing transmitted since");
    check(unexpectedErrors("receive-error guard") == 0 && simBugs() == 0, "no other errors");
}

/**
 * THE LISTEN-ONLY ERRATUM (what the car showed after the 2026-09-26 flash: 100 000+
 * errors with the master listen-only, and the MIL sooner than before). On the
 * ESP32-S3 a listen-only controller still sends active error flags, and its
 * frozen REC keeps it error-active: before listenOnlyErratumFix it destroyed
 * every retransmission of a frame it misread until the ECM was bus-off. SILENT
 * mode on a marginal link must not touch the bus at all.
 */
static void scLomErratumSilent() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":4})");
    faults.rxCorruptRate = 0.05;                    // misreads from the first frame
    boot();
    runUntil(120);
    MasterStats st; masterGetStats(st);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only (SILENT)");
    check(controller().rec == 128, "error-passive: REC set to 128 and frozen there", fmt("REC %u", controller().rec));
    check(!sim::txPadOnController(), "TX pad taken from the controller while it listens");
    check(st.busErrors > 50, "the master does see the misreads", fmt("%u errors", st.busErrors));
    check(tcm().destroyed == 0 && tcm().ecmBusOffs == 0, "not one frame destroyed, the ECM never bus-off",
          fmt("%u destroyed, %u ECM bus-offs", tcm().destroyed, tcm().ecmBusOffs));
    check(!tcm().p1718 && !tcm().p0700, "no P1718, no P0700");
    check(transmitted.empty(), "nothing transmitted", fmt("%zu", transmitted.size()));
    const sim::Shown *rx = shown(METRIC_ID_MASTER_CAN_RX);
    check(rx && rx->value > 100, "still listening", fmt("%.0f frames/s", rx ? rx->value : -1.0f));
    commonChecks();
}

/** The car's own case: its settings, a marginal link from the start - through
 *  the settle wait (listen-only), the first normal-mode contact (the guard
 *  trips) and on, listen-only, for the rest of a three-minute drive. */
static void scLomErratumDrive() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"tx_passive":false})");   // active mode: the guard's case
    faults.rxCorruptRate = 0.05;
    boot();
    runUntil(9.9);
    check(tcm().destroyed == 0, "nothing destroyed during the settle wait", fmt("%u", tcm().destroyed));
    runUntil(180);
    MasterStats st; masterGetStats(st);
    check(st.rxGuardSilent && controller().mode == TWAI_MODE_LISTEN_ONLY, "the receive-error guard put it listen-only");
    check(controller().rec == 128 && !sim::txPadOnController(), "...error-passive, TX pad off the controller",
          fmt("REC %u", controller().rec));
    check(tcm().destroyed <= 20, "at most one burst destroyed (the first normal-mode misread)",
          fmt("%u destroyed", tcm().destroyed));
    check(tcm().ecmBusOffs == 0, "the ECM never driven bus-off", fmt("%u", tcm().ecmBusOffs));
    check(!tcm().p1718 && !tcm().p0700, "no P1718, no P0700");
    check(unexpectedErrors("receive-error guard") == 0 && simBugs() == 0, "no other errors");
}

/** Why the firmware before the settle wait took far longer to set the MIL: in
 *  normal mode CAN's fault confinement works - on each misread the master's REC
 *  outruns the ECM's TEC and it goes error-passive before the ECM reaches
 *  bus-off, so sparse misreads cost retransmissions, never the ECM. (Frequent
 *  ones still add up on the ECM - its TEC only winds down on its own frames -
 *  which is what the receive-error guard is for. In listen-only, before the
 *  erratum fix, every single misread drove the ECM bus-off.) */
static void scNormalConfinement() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"rx_guard":false,"start_delay_s":0,"tx_passive":false})");
    boot();
    runUntil(10);
    faults.rxCorruptRate = 0.002;                   // a misread every few seconds
    runUntil(130);
    check(controller().mode == TWAI_MODE_NORMAL, "normal mode throughout (guards off)");
    check(tcm().destroyed > 0, "retransmissions were destroyed", fmt("%u", tcm().destroyed));
    check(tcm().ecmBusOffs == 0, "yet the ECM was never bus-off: the master backed off first",
          fmt("%u", tcm().ecmBusOffs));
    check(!tcm().p1718, "no P1718 at this misread rate");
}

/**
 * What the car showed after the listen-only fix: REC back at 0 in listen-only
 * and a million errors a drive. If REC is not frozen there (a good frame winds
 * it down), REC 128 alone does not keep the controller error-passive, and an
 * error-active controller with its TX pad detached counts rounds of its own
 * unheard error flag as bus errors. TEC 128 holds - TEC only moves when it
 * transmits - so every error counted is one real misread.
 */
static void scLomRecDrift() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":4})");
    faults.lomRecCounts = true;
    faults.rxCorruptRate = 0.05;
    boot();
    runUntil(120);
    MasterStats st; masterGetStats(st);
    check(controller().tec >= 128, "TEC error-passive in listen-only, and it stays there",
          fmt("TEC %u", controller().tec));
    check(controller().rec < 128, "REC drifted down on good frames, as on the car", fmt("REC %u", controller().rec));
    check(tcm().misreads > 50, "the master misread frames", fmt("%u misreads", tcm().misreads));
    check(st.busErrors == tcm().misreads, "one error counted per misread - no rounds of unheard flags",
          fmt("%u errors for %u misreads", st.busErrors, tcm().misreads));
    check(tcm().destroyed == 0 && !tcm().p1718, "nothing destroyed, no P1718");
    commonChecks();
}

/**
 * The S3 in the car read the listen-only TEC back one lower than written (128
 * as 127) - error-active once a good frame had wound REC down, and then every
 * misread became rounds of the controller's own unheard error flags, each
 * counted. TEC is written well clear of 128 now, and pinned again should it
 * wind down at all - even on a chip that loses one per frame received.
 */
static void lomTecHold(bool drain) {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":4})");
    faults.lomRecCounts = true;                     // REC winds down on good frames, as on the car
    faults.tecExitDrop  = 1;                        // TEC 128 read back as 127, as on the car
    faults.lomTecDrain  = drain;
    faults.rxCorruptRate = 0.05;
    boot();
    uint32_t minTec = 255;
    for (double t = 1; t <= 120; t += 0.05) {
        runUntil(t);
        if (controller().mode == TWAI_MODE_LISTEN_ONLY && controller().state == TWAI_STATE_RUNNING)
            minTec = std::min(minTec, controller().tec);
    }
    MasterStats st; masterGetStats(st);
    check(minTec >= 128, "error-passive throughout the listen", fmt("lowest TEC %u", minTec));
    check(tcm().misreads > 50, "the master misread frames", fmt("%u misreads", tcm().misreads));
    check(st.busErrors <= tcm().misreads, "one error counted per misread - no rounds of unheard flags",
          fmt("%u errors for %u misreads", st.busErrors, tcm().misreads));
    check(drain ? st.lomRepins > 0 : st.lomRepins == 0,
          drain ? "pinned again as it wound down" : "never needed pinning again",
          fmt("%u times, TEC read back %u", st.lomRepins, st.lomTecRead));
    check(tcm().destroyed == 0 && !tcm().p1718, "nothing destroyed, no P1718");
    commonChecks();
}
static void scLomTecHold()  { lomTecHold(false); }
static void scLomTecDrain() { lomTecHold(true); }

/**
 * ESP-IDF v4.4.7's twai_get_status_info() reports TEC = REC = 0 for any driver
 * installed listen-only, whatever the controller holds ("frozen ... thus are
 * meaningless"). Read through it, the counters "fell to 0 within
 * milliseconds" on the bench (2026-09-30), the guard pinned them again every
 * 50 ms - 75 times in 4 s - and each pin was a moment in reset mode, deaf to
 * the bus. Read from the controller's own registers they hold, as Espressif
 * says listen-only keeps them: nothing to pin, no deaf moments, and the portal
 * shows the counters the controller really has.
 */
static void scLomCountersReal() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":4})");
    boot();
    runUntil(5);
    const uint64_t resets0 = sim::resetModeEntries;
    runUntil(65);
    MasterStats st; masterGetStats(st);
    check(st.lomRepins == 0, "listen-only counters never pinned again", fmt("%u times", st.lomRepins));
    check(sim::resetModeEntries == resets0, "never deaf for a pin while listening",
          fmt("%llu reset-mode entries in 60 s", (unsigned long long)(sim::resetModeEntries - resets0)));
    // (199 with faults.tecExitDrop, on by default: one lower once out of reset mode.)
    check(st.tec >= 199 && st.rec == 128, "the portal shows the controller's counters, not the driver's zeros",
          fmt("TEC %u, REC %u", st.tec, st.rec));
    check(st.tec == controller().tec && st.rec == controller().rec, "the ones the controller holds",
          fmt("controller TEC %u, REC %u", controller().tec, controller().rec));
    commonChecks();
}

/**
 * Frames the data bytes of which are not all there. A DLC of 9-15 is legal on
 * the wire (8 bytes follow) and the driver hands it over as it came, with
 * data[8]; a remote frame keeps its DLC with no data at all (the driver
 * zeroes the bytes). Neither may be read past data[8], nor decoded as values.
 */
static void scRxOddFrames() {
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"start_delay_s":0,"diag_mode":4,"signals":[{"can_id":1911,
      "ext":false,"start":0,"len":8,"be":false,"signed":false,"scale":1,"offset":0,"metric":4097,"mode":1,"ref":0,
      "learned":false,"name":"t"}]})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(3);
    twai_message_t rtr = {};
    rtr.identifier = 0x777;                         // the taught signal's frame, as a remote request
    rtr.rtr = 1;
    rtr.data_length_code = 8;
    sim::injectFrame(rtr);
    twai_message_t big = {};
    big.identifier = 0x7E8;                         // an OBD-II reply, DLC 15, length nibble 15
    big.dlc_non_comp = 1;
    big.data_length_code = 15;
    const uint8_t b[8] = {0x0F, 0x41, 0xA6, 1, 2, 3, 4, 5};
    memcpy(big.data, b, 8);
    sim::injectFrame(big);
    runUntil(4);
    check(!shown(4097), "a remote frame is not decoded as the signal's value");
    MasterStats st; masterGetStats(st);
    check(st.canRx > 0, "frames counted", fmt("%u", st.canRx));
    commonChecks();
}

/** The default bit timing: the Arduino-CAN profile - 87.5 %, SJW 2, triple sampling. */
static void scTimingDefault() {
    boot();
    runUntil(2);
    check(std::fabs(sim::timing.samplePct - 87.5) < 0.1 && sim::timing.sjw == 2 && sim::timing.triple,
          "87.5 %, SJW 2, triple sampling by default",
          fmt("%.1f %%, SJW %d, triple %d", sim::timing.samplePct, sim::timing.sjw, sim::timing.triple));
    check(Cfg.canTiming == 2, "can_timing defaults to 2");
    check(simBugs() == 0, "timing registers valid for the controller");
}
/** can_timing 0 keeps the ESP-IDF preset: 80 %, SJW 3, single sample. */
static void scTimingIdf() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"can_timing":0})";
    boot();
    runUntil(2);
    check(std::fabs(sim::timing.samplePct - 80.0) < 0.1 && sim::timing.sjw == 3 && !sim::timing.triple,
          "ESP-IDF preset: 80 %, SJW 3, single sample",
          fmt("%.1f %%, SJW %d, triple %d", sim::timing.samplePct, sim::timing.sjw, sim::timing.triple));
}
/** The older 87.5 % switch still works with the ESP-IDF preset profile. */
static void scTimingSp875Legacy() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"can_timing":0,"can_sp875":true})";
    boot();
    runUntil(2);
    check(std::fabs(sim::timing.samplePct - 87.5) < 0.1 && !sim::timing.triple,
          "can_sp875 with the preset profile: 87.5 %, single sample",
          fmt("%.1f %%, triple %d", sim::timing.samplePct, sim::timing.triple));
}

/** The error classifier: what the controller says each error was. */
static void scErrorKinds() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"rx_guard":false,"start_delay_s":0})");
    boot();
    runUntil(10);
    faults.rxCorruptRate = 0.05;                     // misreads while receiving
    runUntil(30);
    faults.rxCorruptRate = 0;
    faults.errorPerOwnFrame = 0.2;                   // errors in our own requests
    runUntil(33);
    faults.errorPerOwnFrame = 0;
    ErrKindView ek[6];
    const size_t n = masterErrorKinds(ek, 6);
    bool rx = false, tx = false;
    for (size_t i = 0; i < n; i++) {
        if (ek[i].code == 0xAA && !ek[i].silent && ek[i].errors > 0) rx = true;
        if (ek[i].code == 0x0A && !ek[i].silent) tx = true;
    }
    check(n >= 2 && rx, "misreads recorded as stuff errors while receiving, in the data field", fmt("%zu kinds", n));
    check(tx, "our own failed frames recorded as bit errors while sending");
    check(n && ek[0].code == 0xAA, "sorted by count, the misreads first");
    char txt[64];
    errKindText(0xAA, txt, sizeof(txt));
    check(std::string(txt) == "stuff error receiving in data field", "readable for the portal and the log", txt);
    errKindText(0x19, txt, sizeof(txt));
    check(std::string(txt) == "bit error sending in ACK slot", "the ACK-slot case reads as such", txt);
    check(sim::serialOut.find("[errs ] stuff error receiving in data field, normal mode") != std::string::npos,
          "the serial heartbeat lists them");
}

/** Radio transmit power: 13 dBm by default, and a change applies live. */
static void scRadioPower() {
    boot();
    runUntil(2);
    check(sim::radioQdbm == 52, "13 dBm at boot", fmt("%d quarter-dBm", sim::radioQdbm));
    portalPost(R"({"radio_dbm":8})");
    runUntil(3);
    check(sim::radioQdbm == 32, "a change from the portal applies without a reboot", fmt("%d", sim::radioQdbm));
    portalPost(R"({"radio_dbm":99})");
    check(Cfg.radioDbm == 20, "clamped to 20 dBm", fmt("%u", Cfg.radioDbm));
}

/**
 * PASSIVE MODE, the default. The link the car has - the master misreading a
 * large share of the ECM's frames - with the car's settings, requests running
 * the whole time: the controller is kept error-passive, so every error flag it
 * sends is recessive and not one frame is destroyed, the ECM is never driven
 * bus-off, the TCM never loses it, and requests are never stopped for it.
 */
static void scPassiveMarginal() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":2})");     // transmitting, whatever else the file says
    boot();
    runUntil(15);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec >= 128,
          "normal mode, error-passive from the start", fmt("TEC %u", controller().tec));
    faults.rxCorruptRate = 0.3;                      // far worse than the car
    uint32_t minTec = 999;
    for (double t = 16; t <= 120; t += 0.5) {       // TEC stays passive throughout
        runUntil(t);
        if (controller().mode == TWAI_MODE_NORMAL) minTec = std::min(minTec, controller().tec);
    }
    MasterStats st; masterGetStats(st);
    check(minTec >= 128, "TEC never fell below 128 (topped up between requests)", fmt("lowest %u", minTec));
    check(tcm().misreads > 1000, "the master misread plenty", fmt("%u misreads", tcm().misreads));
    check(tcm().destroyed == 0 && tcm().ecmBusOffs == 0, "not one frame destroyed, the ECM never bus-off",
          fmt("%u destroyed, %u bus-offs", tcm().destroyed, tcm().ecmBusOffs));
    check(!tcm().p1718 && !tcm().p0700, "no P1718, no P0700");
    check(!st.rxGuardSilent && controller().mode == TWAI_MODE_NORMAL, "requests never stopped for it");
    check(txCount([](const twai_message_t &m) { return isObd(m); }, 100, 120) > 50, "OBD-II requests running at the end",
          fmt("%llu in 20 s", (unsigned long long)txCount([](const twai_message_t &m) { return isObd(m); }, 100, 120)));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "requested values still reach the displays", info);
    check(st.errWhileTx == 0, "no misread blamed on our own frames (top-ups are not errors)", fmt("%u", st.errWhileTx));
    int passiveLogs = 0;
    for (const auto &l : logLines) if (l.find("TWAI error-passive") != std::string::npos) passiveLogs++;
    check(passiveLogs == 0, "no 'error-passive' warnings for the intended state");
    commonChecks();
}

/** Passive mode off: back to an error-active node (TEC 0 in normal mode). */
static void scPassiveOff() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"tx_passive":false})";
    boot();
    runUntil(15);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec < 128, "error-active when switched off",
          fmt("TEC %u", controller().tec));
    check(!Cfg.txPassive, "the setting is off");
    check(sim::activeFlagStarts >= 1, "able to send error frames, as asked (and the simulator sees it)",
          fmt("%d", sim::activeFlagStarts));
}

/**
 * Errors let pass: the TX pad goes back to the controller only once TEC really
 * reads error-passive. A TEC write that does not take - the register keeping
 * the 0 twai_start() left - is written again; a controller able to flag errors
 * actively never reaches the bus. Here the write at the switch from the settle
 * wait to requesting, and the first top-up after it, are both lost.
 */
static void scPassiveTecVerified() {
    s_keepSettle = true;                              // every default: tx_passive on
    boot();
    runUntil(9.5);                                    // still listening (settle wait)
    faults.tecWriteIgnored = 2;
    runUntil(30);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec >= 128, "requesting, error-passive",
          fmt("TEC %u", controller().tec));
    check(sim::activeFlagStarts == 0, "never on the bus able to send an error frame",
          fmt("%d times", sim::activeFlagStarts));
    check(txCount(isRequest, 12, 30) > 0, "and requesting", fmt("%llu", (unsigned long long)txCount(isRequest, 12, 30)));
    commonChecks();
}

/**
 * LET ERRORS PASS (tx_passive, the default): the master never sends an error
 * frame. Its controller is never on the bus able to send an ACTIVE error flag -
 * the six dominant bits that destroy a frame for every module - not while the
 * bus settles, not when it goes from listening to requesting, not after a
 * bus-off restart, and not on a switch to listen-only and back, although every
 * start clears the counters that keep it error-passive.
 */
static void scErrorFramesNever() {
    s_keepSettle = true;                              // no file: every default
    boot();
    runUntil(8);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listening while the bus settles");
    runUntil(20);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec >= 128, "then requesting, error-passive",
          fmt("TEC %u", controller().tec));
    check(txCount(isRequest, 10, 20) > 0, "requests went out");
    faults.busOffNow = true;
    runUntil(22);
    check(controller().state == TWAI_STATE_RUNNING && controller().mode == TWAI_MODE_NORMAL &&
          controller().tec >= 128, "restarted after a bus-off, error-passive again", fmt("TEC %u", controller().tec));
    portalPost(R"({"diag_mode":4})");                 // to listen-only...
    runUntil(26);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only when asked");
    portalPost(R"({"diag_mode":0})");                 // ...and back
    runUntil(32);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec >= 128, "requesting again, error-passive",
          fmt("TEC %u", controller().tec));
    faults.rxCorruptRate = 0.3;                       // a bad link from here on
    runUntil(90);
    check(sim::activeFlagStarts == 0, "never on the bus able to send an error frame",
          fmt("%d times", sim::activeFlagStarts));
    check(tcm().misreads > 100 && tcm().destroyed == 0, "every frame it misread passed untouched",
          fmt("%u misread, %u destroyed", tcm().misreads, tcm().destroyed));
    check(!tcm().p1718 && !tcm().p0700, "no P1718, no P0700");
    check(txCount(isRequest, 60, 90) > 0, "still requesting (after the bus-off pause)",
          fmt("%llu", (unsigned long long)txCount(isRequest, 60, 90)));
    commonChecks();
}

/**
 * SAFE BUS SETTINGS (portal, Maintenance): the settings on the master in the
 * car - listen only, both guards off, no P2CAN wait - and on top of them errors
 * flagged, the ESP-IDF timing and no TX hold, put back to the bus defaults in
 * one go. It transmits and receives again with errors let pass, and nothing
 * else changes: the bitrate, the pacing the user tuned, the displays, Wi-Fi
 * and every learned signal stay as they were.
 */
static void scBusDefaults() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":4,"rx_guard":false,"guard":false,"obd_p2can":0,"start_delay_s":5,
        "tx_passive":false,"can_timing":0,"tx_hold":false,"obd_to":25,"obd_gap":20,"req_max_hz":40})");
    boot();
    runUntil(12);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "the stored settings only listen");
    JsonDocument before, after;
    Cfg.toJson(before);
    Cfg.loadBusDefaults();                            // what /api/bus_defaults does
    Cfg.save();                                       // before its reboot
    Cfg.toJson(after);
    static const char *BUS[] = {"diag_mode", "tx_passive", "can_timing", "can_sp875", "guard", "guard_errs",
                                "guard_win", "guard_pause", "guard_trips", "rx_guard", "rx_guard_rec",
                                "rx_guard_errs", "obd_p2can", "start_delay_s", "tx_hold"};
    check(after["diag_mode"] == DIAG_MODE_AUTO && after["tx_passive"] == true && after["can_timing"] == 2 &&
          after["guard"] == true && after["rx_guard"] == true && after["obd_p2can"] == 50 &&
          after["start_delay_s"] == BUS_SETTLE_S && after["tx_hold"] == true,
          "the bus settings are the defaults: requests on, errors let pass, 87.5 % triple, guards, P2CAN");
    std::string changed;
    int kept = 0;
    for (JsonPairConst kv : before.as<JsonObjectConst>()) {
        bool bus = false;
        for (const char *k : BUS) if (!std::strcmp(kv.key().c_str(), k)) bus = true;
        if (bus) continue;
        std::string a, b;
        serializeJson(kv.value(), a);
        serializeJson(after[kv.key()], b);
        if (a != b) changed += std::string(kv.key().c_str()) + " ";
        else kept++;
    }
    check(changed.empty() && kept > 30, "everything else kept: bitrate, pacing, displays, Wi-Fi, tables",
          changed.empty() ? fmt("%d settings and tables unchanged", kept) : changed);
    check(after["signals"].size() > 0 && after["obd_to"] == 25 && after["req_max_hz"] == 40,
          "learned signals and the tuned pacing among them",
          fmt("%u signals", (unsigned)after["signals"].size()));
    JsonDocument file;
    deserializeJson(file, simfs::files["/config.json"]);
    check(file["diag_mode"] == DIAG_MODE_AUTO && file["tx_passive"] == true && file["obd_to"] == 25,
          "saved: what the reboot reads back");
    runUntil(30);
    check(controller().mode == TWAI_MODE_NORMAL && controller().tec >= 128,
          "transmitting again, errors let pass", fmt("TEC %u", controller().tec));
    check(txCount(isRequest, 20, 30) > 0, "requests going out",
          fmt("%llu", (unsigned long long)txCount(isRequest, 20, 30)));
    check(sim::activeFlagStarts == 0, "never able to send an error frame", fmt("%d", sim::activeFlagStarts));
    commonChecks();
}

/** The misses on the ECM's IDs (the frames the fault misreads) and on the rest. */
static void ecmMisses(uint32_t &ecm, uint32_t &other, int &idsHit) {
    MissView mv[32];
    const size_t n = masterMissedIds(mv, 32);
    ecm = other = 0;
    idsHit = 0;
    for (size_t i = 0; i < n; i++) {
        const uint32_t m = mv[i].missed[0] + mv[i].missed[1];
        if (m) idsHit++;
        if (mv[i].id == 0x231 || mv[i].id == 0x232) ecm += m; else other += m;
    }
}

/**
 * WHERE THE ERRORS COME FROM. The master counts, per ID, the car's periodic
 * frames it did not receive - a gap of whole periods is a frame it misread -
 * and checks each bus error against its own radio. A link that misreads the
 * ECM's frames, in listen-only and then in normal mode: the misses are exactly
 * the ECM's IDs and add up to what it misread, nothing else is missed, a
 * clean link misses nothing, and the errors land near the radio no more
 * often than chance.
 */
static void scLinkMisses() {
    simfs::files["/config.json"] = R"({"cfg_ver":5})";   // every default
    boot();
    runUntil(20);
    MasterStats st;
    masterGetStats(st);
    check(st.missed[0] == 0 && st.expected[0] > 1000, "a clean link: nothing missed",
          fmt("%u of %u", st.missed[0], st.expected[0]));
    portalPost(R"({"diag_mode":4})");                 // listen-only...
    runUntil(22);
    faults.rxCorruptRate = 0.05;
    const uint32_t mis0 = tcm().misreads;
    runUntil(50);
    const uint32_t misLom = tcm().misreads - mis0;
    masterGetStats(st);
    check(st.missed[1] > 0 && st.missed[1] <= misLom, "listen-only: the misreads show as missed frames",
          fmt("%u missed, %u misread", st.missed[1], misLom));
    faults.rxCorruptRate = 0;
    portalPost(R"({"diag_mode":0})");                 // ...then normal mode
    runUntil(54);
    faults.rxCorruptRate = 0.05;
    const uint32_t mis1 = tcm().misreads;
    masterGetStats(st);
    const uint32_t n0Miss = st.missed[0], n0Exp = st.expected[0];   // the clean start aside
    runUntil(82);
    const uint32_t misNormal = tcm().misreads - mis1;
    masterGetStats(st);
    uint32_t ecm, other;
    int idsHit;
    ecmMisses(ecm, other, idsHit);
    const uint32_t misread = misLom + misNormal;
    check(ecm >= misread * 7 / 10 && ecm <= misread, "the missed frames are the ECM frames it misread",
          fmt("%u missed on 0x231/0x232, %u misread", ecm, misread));
    check(other == 0, "no other ID missed", fmt("%u", other));
    const double rN = 100.0 * (st.missed[0] - n0Miss) / std::max<uint32_t>(1, st.expected[0] - n0Exp);
    const double rL = 100.0 * st.missed[1] / std::max<uint32_t>(1, st.expected[1]);
    check(st.missed[0] > 0 && rN < 2 * rL && rL < 2 * rN, "the same link reads the same in both modes",
          fmt("normal %.2f %%, listen-only %.2f %%", rN, rL));
    const double near = 100.0 * st.errNearRadio / std::max<uint32_t>(1, st.errRadioChecked);
    const double hot  = st.radioHotPermille / 10.0;
    check(st.errRadioChecked > 100 && std::fabs(near - hot) < 5 && hot > 2,
          "errors that have nothing to do with the radio land near it only by chance",
          fmt("%.1f %% of %u errors near the radio, radio that busy %.1f %% of the time", near,
              st.errRadioChecked, hot));
    check(st.rxByMode[0] > 0 && st.rxByMode[1] > 0 && st.errByMode[1] > 0,
          "frames and errors booked by mode", fmt("%u/%u frames, %u/%u errors", st.rxByMode[0],
              st.rxByMode[1], st.errByMode[0], st.errByMode[1]));
    commonChecks();
}

/**
 * The same instruments on a master whose radio disturbs its CAN side: the
 * errors bunch up around the display broadcasts, far above chance, and the
 * misses are spread over every module's IDs - the signature of the master's
 * own supply, not of one module's link.
 */
static void scLinkRadio() {
    simfs::files["/config.json"] = R"({"cfg_ver":5})";
    boot();
    runUntil(20);
    faults.radioCorruptRate = 0.5;
    runUntil(80);
    MasterStats st;
    masterGetStats(st);
    const double near = 100.0 * st.errNearRadio / std::max<uint32_t>(1, st.errRadioChecked);
    const double hot  = st.radioHotPermille / 10.0;
    check(sim::radioMisreads > 100 && st.errRadioChecked >= sim::radioMisreads * 9 / 10,
          "the radio-borne misreads were counted as bus errors",
          fmt("%llu misread, %u errors", (unsigned long long)sim::radioMisreads, st.errRadioChecked));
    check(near > 90 && near > 3 * hot, "the errors bunch up around the radio, far above chance",
          fmt("%.0f %% near the radio, radio that busy %.0f %% of the time", near, hot));
    uint32_t ecm, other;
    int idsHit;
    ecmMisses(ecm, other, idsHit);
    check(idsHit >= 5 && other > ecm / 2, "missed frames spread over every module's IDs",
          fmt("%d IDs, %u on the ECM's, %u on the rest", idsHit, ecm, other));
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isRequest, 70, 80) > 0,
          "still requesting throughout");
    commonChecks();
}

/**
 * A driver install that fails - out of memory, no free interrupt - must not
 * leave the master deaf until a reboot. A failed switch is retried by the
 * guard (the mode it wants still differs from the one installed), but the
 * install at boot into normal mode was retried by nothing.
 */
static void scNoDriverRetry() {
    simfs::files["/config.json"] = R"({"cfg_ver":5})";   // boot() adds start_delay_s 0: normal at once
    faults.installFailures = 1;                       // the install at boot fails
    boot();
    runUntil(1);
    check(!controller().installed, "the install at boot failed: no driver");
    runUntil(8);
    check(controller().installed && controller().mode == TWAI_MODE_NORMAL,
          "installed again within seconds, and requesting");
    check(txCount(isRequest, 6, 8) > 0, "requests going out",
          fmt("%llu", (unsigned long long)txCount(isRequest, 6, 8)));
    faults.installFailures = 1;                       // and a failed switch recovers too
    portalPost(R"({"diag_mode":4})");
    runUntil(12);
    check(controller().installed && controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only as asked");
    portalPost(R"({"diag_mode":0})");
    runUntil(20);
    check(controller().mode == TWAI_MODE_NORMAL, "back to normal");
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/**
 * The start in normal mode after listen-only writes TEC (128 -> 220). That is
 * not an error in a frame of ours: errors that happen to arrive in the same
 * moment must not be booked against our frames, nor trip the bus guard.
 */
static void scTecWriteNotOurs() {
    s_keepSettle = true;                              // no file: the settle wait, guard on
    boot();
    runUntil(5);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listening while the bus settles");
    while (controller().mode != TWAI_MODE_NORMAL && tNow() < 20) runUntil(tNow() + 0.001);
    faults.idleErrorsPerSec = 2000;                   // errors not of ours, right at the switch
    runUntil(tNow() + 0.1);
    faults.idleErrorsPerSec = 0;
    runUntil(tNow() + 1);
    MasterStats st;
    masterGetStats(st);
    check(st.errWhileTx == 0, "no error booked against our frames", fmt("%u", st.errWhileTx));
    check(st.guardTrips == 0, "no bus-guard trip", fmt("%u", st.guardTrips));
}

/**
 * A flash write holds the CAN interrupt off, and the frames queued meanwhile
 * come out microseconds apart. The missed-frame count must not learn that
 * burst as an ID's rhythm - early, while it still learns the periods, or
 * later - nor count the stall as misses.
 */
static void scLinkBursts() {
    simfs::files["/config.json"] = R"({"cfg_ver":5})";
    faults.rxStallEveryMs = 700;                      // from the start: during learning too
    faults.rxStallMs = 60;
    boot();
    runUntil(40);
    MasterStats st;
    masterGetStats(st);
    check(st.missed[0] == 0, "the stalls are not taken for misses", fmt("%u", st.missed[0]));
    MissView mv[32];
    const size_t n = masterMissedIds(mv, 32);
    int slow = 0;                                     // the 50 and 100 ms IDs: learned after 0.7 s
    for (size_t i = 0; i < n; i++)
        if (mv[i].periodMs >= 45 && mv[i].periodMs <= 110 && mv[i].expected[0] > 50) slow++;
    check(slow >= 5, "every 50-100 ms ID still has its rhythm", fmt("%d of 5", slow));
    faults.rxCorruptRate = 0.05;
    const uint32_t mis0 = tcm().misreads;
    runUntil(80);
    uint32_t ecm, other;
    int idsHit;
    ecmMisses(ecm, other, idsHit);
    const uint32_t misread = tcm().misreads - mis0;
    check(ecm >= misread * 6 / 10 && ecm <= misread, "misreads still counted between the stalls",
          fmt("%u missed, %u misread", ecm, misread));
    check(other == 0, "and nothing else", fmt("%u", other));
}

/**
 * A Wi-Fi name or password the AP cannot take locks the portal - the only way
 * into the settings - away for good: refused, the old one kept. A password
 * longer than 31 characters used to be cut short, so the AP's was no longer
 * the one typed.
 */
static void scPortalApSafe() {
    simfs::files["/config.json"] = R"({"cfg_ver":5})";
    boot();
    runUntil(2);
    portalPost(R"({"ap_ssid":""})");
    check(!strcmp(Cfg.apSsid, MasterConfig::AP_SSID_DEFAULT), "an empty Wi-Fi name is refused",
          Cfg.apSsid);
    const std::string pw40(40, 'k'), pw70(70, 'k');
    portalPost((R"({"ap_pass":")" + pw40 + "\"}").c_str());
    check(pw40 == Cfg.apPass, "a 40-character password is kept whole", fmt("%zu", strlen(Cfg.apPass)));
    portalPost((R"({"ap_pass":")" + pw70 + "\"}").c_str());
    check(pw40 == Cfg.apPass, "one WPA2 cannot use (70) is refused", fmt("%zu", strlen(Cfg.apPass)));
    portalPost(R"({"ap_ssid":"Legacy B4 master"})");
    check(!strcmp(Cfg.apSsid, "Legacy B4 master"), "a proper name is taken", Cfg.apSsid);
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check(d["ap_pass"].as<std::string>() == pw40, "and saved as typed");
}

/**
 * The portal switched off (portal_on) takes the only way into the settings
 * with it: there is no serial console, and the configuration survives a
 * reflash. BOOT held for 3 s brings it back; a short press does nothing, and
 * with the portal on the button is not even looked at.
 */
static void scPortalRescue() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"portal_on":false})";
    boot();
    sim::restartReturns = true;
    runUntil(5);
    sim::bootButtonDown = true;                       // a short press
    runUntil(6.5);
    sim::bootButtonDown = false;
    runUntil(8);
    check(sim::restarts == 0 && !Cfg.portalOn, "a short press of BOOT does nothing");
    sim::bootButtonDown = true;
    runUntil(12);
    sim::bootButtonDown = false;
    check(sim::restarts == 1, "BOOT held 3 s restarts the master", fmt("%d restarts", sim::restarts));
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check(d["portal_on"] == true, "with the portal on for the next boot");
    sim::bootButtonDown = true;
    runUntil(20);
    check(sim::restarts == 1, "with the portal on, BOOT is left alone", fmt("%d restarts", sim::restarts));
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/** SSM2 and OBD-II together, heavy traffic: the top-up keeps up, and a
 *  bus-off recovery comes back passive. */
static void scPassiveBusOff() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":3,"rx_guard":false,"guard":false})";
    boot();
    runUntil(20);
    faults.busOffNow = true;                         // (the sim forces it while running normal)
    runUntil(25);
    check(controller().state == TWAI_STATE_RUNNING && controller().mode == TWAI_MODE_NORMAL,
          "recovered from bus-off, still requesting");
    check(controller().tec >= 128, "error-passive again after the recovery", fmt("TEC %u", controller().tec));
    uint32_t minTec = 999;
    for (double t = 26; t <= 60; t += 0.25) { runUntil(t); minTec = std::min(minTec, controller().tec); }
    check(minTec >= 128, "TEC held up under SSM2 + OBD-II traffic", fmt("lowest %u", minTec));
    check(txCount(anyFrame, 40, 60) > 100, "both engines kept requesting",
          fmt("%llu frames", (unsigned long long)txCount(anyFrame, 40, 60)));
}

/** The likeliest moment for the trip is the first normal-mode contact with a
 *  marginal link, right after the settle wait - and the switch back to
 *  listen-only must not wait for the 2 s mode-switch throttle. */
static void scRxGuardPrompt() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"tx_passive":false})");   // active mode: the guard's case
    boot();
    runUntil(5);
    faults.rxCorruptRate = 0.9;                     // marginal from the start (no effect while listen-only)
    runUntil(9.9);
    check(tcm().ecmLost == 0, "listen-only during the settle wait corrupts nothing");
    runUntil(10.8);                                 // settle ends at ~10.1 s
    check(controller().mode == TWAI_MODE_LISTEN_ONLY && evCount(EVT_RX_TRIP) == 1,
          "tripped and back to listen-only within 0.7 s of the first normal-mode contact",
          fmt("mode %d", controller().mode));
    check(tcm().ecmLost < 80, "only a short burst of frames destroyed", fmt("%u", tcm().ecmLost));
    runUntil(30);
    check(!tcm().p1718, "no P1718");
    check(unexpectedErrors("receive-error guard") == 0 && simBugs() == 0, "no other errors");
}

/** Bus-off with the transmit-side bus guard off, as on the car: the
 *  receive-error guard holds the controller listen-only instead of letting it
 *  recover and carry straight on. Resume from the portal puts it back. */
static void scBusOffGuardOff() {
    loadCarConfig();                                // guard false
    boot();
    runUntil(20);
    faults.busOffNow = true;
    runUntil(25);
    MasterStats st; masterGetStats(st);
    check(controller().state == TWAI_STATE_RUNNING, "controller recovered from bus-off");
    check(st.rxGuardSilent && controller().mode == TWAI_MODE_LISTEN_ONLY, "...into listen-only, not back to requesting");
    check(st.guardTrips == 0, "the (off) bus guard was not involved");
    uint16_t tec = 0, latched = 0;
    const int offs = evCount(EVT_BUS_OFF, &tec, nullptr, &latched);
    check(offs == 1 && latched == 1, "bus-off recorded as latching listen-only",
          fmt("%d bus-offs, TEC %u, latched %u", offs, tec, latched));
    runUntil(40);
    check(txCount(anyFrame, 21, 40) == 0, "nothing transmitted since", fmt("%llu", (unsigned long long)txCount(anyFrame, 21, 40)));
    diagGuardReset();
    runUntil(50);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 45, 50) > 0, "Resume puts it back");
    check(unexpectedErrors("bus-off") == 0 && simBugs() == 0, "no other errors");
}

/**
 * Bus-off with the receive-error guard's latch (the bus guard off, as on the
 * car): listen-only is wanted from that moment on. The driver will not
 * uninstall a controller in the middle of its bus-off recovery, so a mode
 * switch asked for then fails - and the controller used to come back from
 * the recovery in NORMAL mode, TX pad attached, until the next try 2 s later.
 * With errors flagged actively (tx_passive off) that is exactly the traffic
 * the latch is there to stop. Sampled every half millisecond.
 */
static void busOffLatchNoNormal(double at) {
    loadCarConfig();                                // guard false, rx_guard true
    portalPostBeforeBoot(R"({"tx_passive":false})");
    boot();
    runUntil(at);
    faults.busOffNow = true;
    int onBusNormal = 0;
    double firstBad = -1, silentAt = -1;
    for (double t = at; t <= at + 6; t += 0.0005) {
        runUntil(t);
        MasterStats st; masterGetStats(st);
        if (!st.rxGuardSilent) continue;            // not latched yet
        const sim::CtrlView c = controller();
        if (c.installed && c.state == TWAI_STATE_RUNNING && c.mode == TWAI_MODE_NORMAL &&
            sim::txPadOnController()) {
            if (!onBusNormal++) firstBad = t;
        }
        if (silentAt < 0 && c.installed && c.state == TWAI_STATE_RUNNING && c.mode == TWAI_MODE_LISTEN_ONLY)
            silentAt = t;
    }
    check(onBusNormal == 0, "never back on the bus in normal mode once listen-only is latched",
          onBusNormal ? fmt("%d samples, first at %.4f s", onBusNormal, firstBad) : std::string("0"));
    check(silentAt > 0 && silentAt < at + 0.5, "listen-only as soon as the recovery is over",
          fmt("at %.4f s", silentAt));
    check(unexpectedErrors("bus-off") == 0, "no failed reinstall (\"TWAI init failed\")");
    commonChecks("bus-off");
}
/** Long after the last mode switch. */
static void scBusOffLatchNoNormal() { busOffLatchNoNormal(20); }
/** Half a second after the settle wait switched to normal - inside the 2 s
 *  throttle on mode switches, the likeliest moment for a marginal link. */
static void scBusOffLatchAfterSettle() { busOffLatchNoNormal(10.6); }

static double minObdGapMs(double fromS, double toS) {
    double best = 1e9, last = -1;
    for (const auto &r : sim::transmitted) {
        const double t = tOf(r.tUs);
        if (t < fromS || t >= toS || !isObd(r.msg)) continue;
        if (last >= 0) best = std::min(best, (t - last) * 1000);
        last = t;
    }
    return best;
}

/** Frames of ours sent after an OBD-II request and before @p ms had passed -
 *  while the ECU was still answering it, or still had the time to. */
static int sentInsideReply(double fromS, double toS, double ms) {
    int n = 0;
    for (size_t i = 0; i < sim::transmitted.size(); i++) {
        const auto &a = sim::transmitted[i];
        const double t = tOf(a.tUs);
        if (t < fromS || t >= toS || !isObd(a.msg)) continue;
        for (size_t j = i + 1; j < sim::transmitted.size(); j++) {
            if ((sim::transmitted[j].tUs - a.tUs) / 1000.0 >= ms - 0.5) break;
            n++;
        }
    }
    return n;
}

/**
 * SUSPECT 1, request pacing. The car's obd_to is 20 ms; ISO 15765-4 gives the
 * ECU 50 ms (P2CAN) to answer. An ECU that answers in 35 ms was timed out at
 * 20 ms: the next request went out into the reply it was still sending, and
 * - its answers all counted as misses - its PIDs backed off to a trickle. The
 * wait for a reply now lasts until P2CAN (obd_p2can) with the bus held: that
 * ECU is simply answered-for, at full rate, and nothing of ours is sent
 * before its reply. One slower than the standard allows still gets P2CAN to
 * itself. The stored obd_to is left as it is (device_config must show 0
 * differences); the wait is the extra.
 */
static void scPacingP2can() {
    loadCarConfig();
    JsonDocument stored;
    deserializeJson(stored, simfs::files["/config.json"]);
    const int storedTo = stored["obd_to"] | 80;
    ecu.replyLatencyUs = 35000;
    boot();
    runUntil(30);
    check(masterPidSupported(0x0C), "the probe (150 ms wait) finds the ECU");
    check(sentInsideReply(12, 30, 35) == 0, "nothing of ours is sent before the reply (35 ms) is in",
          fmt("%d frames", sentInsideReply(12, 30, 35)));
    MasterStats st; masterGetStats(st);
    check(st.obdLate == 0 && st.obdLatUs > 30000 && st.obdLatUs < 40000,
          "an answer inside P2CAN is an answer, not a miss - and the portal says how long it took",
          fmt("%u late, typical %.1f ms, slowest %.1f ms", st.obdLate, st.obdLatUs / 1000.0, st.obdLatMaxUs / 1000.0));
    check(txCount(isObdReq, 12, 30) > 150, "so its PIDs are polled at their rate, not backed off",
          fmt("%llu requests in 18 s", (unsigned long long)txCount(isObdReq, 12, 30)));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    check(Cfg.obdTimeoutMs == storedTo, "the stored obd_to is untouched", fmt("%u (stored %d)", Cfg.obdTimeoutMs, storedTo));

    ecu.replyLatencyUs = 80000;                     // slower than the standard allows
    runUntil(60);
    const double gap = minObdGapMs(35, 60);
    check(gap >= 49.5, "an ECU slower than P2CAN: the next request still waits P2CAN (50 ms)", fmt("min gap %.1f ms", gap));
    check(sentInsideReply(35, 60, 50) == 0, "and nothing else of ours goes out in that time",
          fmt("%d frames", sentInsideReply(35, 60, 50)));
    masterGetStats(st);
    check(st.obdLate > 0, "its late answers are counted for the portal", fmt("%u late, slowest %.1f ms", st.obdLate, st.obdLatMaxUs / 1000.0));
    check(shown(METRIC_ID_COOLANT_TEMP) != nullptr, "and still decoded");

    portalPost(R"({"obd_p2can":0})");
    runUntil(80);
    const double gap0 = minObdGapMs(65, 80);
    check(gap0 < 50.0, "obd_p2can 0 turns the wait off (adjustable)", fmt("min gap %.1f ms", gap0));
    portalPost(R"({"obd_p2can":5000})");
    check(Cfg.obdP2CanMs == 2000, "clamped to 2000 ms", fmt("%u", Cfg.obdP2CanMs));
    portalPost(R"({"obd_p2can":50})");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check((d["obd_p2can"] | -1) == 50, "saved in the file", fmt("%d", d["obd_p2can"] | -1));
}

/**
 * The same rule in AUTO mode, where SSM2 shares the bus - with the car's
 * 2026-09-26 settings (obd_to 25, obd_gap 20). The wait used to be the OBD-II
 * poller's alone: it gave the bus up at obd_to, and the SSM2 engine put a
 * 15-frame request to the same ECU 25 ms after a question it had not answered
 * yet (390 frames a minute in this scenario). The bus is kept until the reply
 * or P2CAN now, whoever wants it next.
 */
static void scPacingP2canAuto() {
    loadCarConfig();
    portalPostBeforeBoot(R"({"diag_mode":0,"obd_to":25,"obd_gap":20})");
    ecu.replyLatencyUs = 35000;
    boot();
    runUntil(60);
    check(txCount([](const twai_message_t &m) { return isSsm(m); }, 12, 60) > 0, "SSM2 shares the bus");
    check(sentInsideReply(12, 60, 35) == 0, "no request of either engine while the ECU answers an OBD-II one",
          fmt("%d frames", sentInsideReply(12, 60, 35)));
    const double gap = minObdGapMs(12, 60);
    check(gap >= 49.5, "the next OBD-II request comes after the reply and the gap", fmt("min gap %.1f ms", gap));
    check(txCount(isObdReq, 12, 60) > 300, "OBD-II polling keeps its rate", fmt("%llu", (unsigned long long)txCount(isObdReq, 12, 60)));
    MasterStats st; masterGetStats(st);
    check(st.obdLate == 0, "no answer counted late", fmt("%u", st.obdLate));
}

/** The overall request budget: an adjustable ceiling on requests per second
 *  that spreads them out and never drops a value. Off (0) by default. */
static void scBudget() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":2,"req_max_hz":20})";
    boot();
    runUntil(20);
    const double rate = txCount(isObdReq, 5, 20) / 15.0;
    check(rate <= 21.0, "OBD-II requests capped at req_max_hz (20/s)", fmt("%.1f/s", rate));
    check(rate >= 8.0, "...and still flowing", fmt("%.1f/s", rate));
    const double gap = minObdGapMs(5, 20);
    check(gap >= 49.0, "at least 50 ms between requests", fmt("min gap %.1f ms", gap));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    portalPost(R"({"req_max_hz":0})");
    runUntil(40);
    const double rate0 = txCount(isObdReq, 25, 40) / 15.0;
    check(rate0 > 22.0, "0 removes the cap (adjustable)", fmt("%.1f/s", rate0));
    portalPost(R"({"req_max_hz":999})");
    check(Cfg.reqMaxHz == 200, "clamped to 200/s", fmt("%u", Cfg.reqMaxHz));
    commonChecks();
}

static bool isFunctional(const twai_message_t &m) { return m.identifier == 0x7DF; }

/**
 * SUSPECT 5, functional requests. 0x7DF reaches every ECU, the transmission
 * ECU included, and it answers. With addressing on auto, one missed physical
 * probe used to switch the master to 0x7DF for good. Physical now gets several
 * tries and, once it has worked, is never given up.
 */
static void scNoFunctional() {
    ecu.obdPhysical = false;            // the engine ECU misses the first probes...
    boot();
    runUntil(2.5);
    ecu.obdPhysical = true;             // ...then answers
    runUntil(30);
    MasterStats st; masterGetStats(st);
    check(st.obdPhysical, "still addressing the engine ECU alone after a transient miss");
    check(txCount(isFunctional, 0) == 0, "not one functional (0x7DF) frame - the TCM is never addressed",
          fmt("%llu", (unsigned long long)txCount(isFunctional, 0)));
    check(masterPidSupported(0x0C), "OBD-II working");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow", info);
    commonChecks();
}

/**
 * SUSPECTS 3 and 4, a reboot during cranking. The reset reason is recorded and
 * the settle wait holds the controller listen-only while the car's modules
 * start, so a master that browned out at cranking cannot start requesting -
 * or even ACKing - into a bus that is still coming up. An earlier boot in the
 * stored log survives to show the history.
 */
static void scCrankReset() {
    sim::resetReason = 9;                                       // ESP_RST_BROWNOUT
    simfs::files["/evlog.json"] = "[[123456,0,32,1,5]]";        // an earlier clean power-on
    loadCarConfig();
    boot();
    runUntil(0.5);
    check(logHas("boot: reset reason 9"), "the brown-out reset is logged");
    check(controller().mode == TWAI_MODE_LISTEN_ONLY, "listen-only while the bus settles after it");
    runUntil(9.5);
    check(txCount(anyFrame, 0, 9.5) == 0, "nothing transmitted for the settle wait",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 0, 9.5)));
    runUntil(15);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 10.5, 15) > 0, "requests after the wait");
    static EvView ev[64];
    const size_t n = masterEventLog(ev, 64);
    check(n >= 4 && ev[0].type == EVT_BOOT && ev[0].a == 1, "the earlier boot loaded from flash first",
          fmt("%zu records, first type %u reason %u", n, n ? ev[0].type : 99, n ? ev[0].a : 0));
    uint16_t reason = 0;
    const int boots = evCount(EVT_BOOT, &reason);
    check(boots == 2 && reason == 9, "this boot recorded as a brown-out", fmt("%d boots, last reason %u", boots, reason));
    check(evCount(EVT_BUS_UP) == 1, "the bus coming up is recorded");
    uint16_t waited = 0;
    const int settled = evCount(EVT_SETTLE_END, &waited);
    check(settled == 1 && waited == 10, "the end of the settle wait is recorded", fmt("%d, %u s", settled, waited));
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/evlog.json"]) && d.size() == n, "all of it written to flash",
          fmt("%u records in the file", (unsigned)d.size()));
    commonChecks();
}

/** The evidence log around a transmit-side guard trip, and clearing it. */
static void scEvlog() {
    boot();
    runUntil(20);
    faults.errorPerOwnFrame = 0.5;
    runUntil(30);
    faults.errorPerOwnFrame = 0;
    uint16_t reason = 0;
    const int boots = evCount(EVT_BOOT, &reason);
    check(boots == 1 && reason == 1, "boot recorded as a power-on", fmt("%d boots, reason %u", boots, reason));
    uint16_t trip = 0; uint8_t act = 0;
    const int trips = evCount(EVT_TX_TRIP, &trip, &act);
    check(trips >= 1 && (act & 0x01), "the bus-guard trip is recorded with OBD-II polling at the time",
          fmt("%d trips, last trip %u, activity 0x%02X", trips, trip, act));
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/evlog.json"]) && d.size() >= 3, "written to flash", fmt("%u records", (unsigned)d.size()));
    masterEventLogClear();
    runUntil(35);
    check(evCount(EVT_BOOT) == 0 && evCount(EVT_TX_TRIP) == 0, "Clear empties it");
    JsonDocument e;
    check(!deserializeJson(e, simfs::files["/evlog.json"]) && e.size() == 0, "...on flash too");
}

/** The CAN TX line: driven recessive the instant the firmware starts, and
 *  latched recessive across deep sleep (tx_hold). */
static void scTxHold() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"sleep_idle_s":20})";
    boot();
    runUntil(2);
    check(txConfiguredOut && txDrivenHigh, "CAN TX driven recessive at boot, before the driver");
    check(gpioHoldEnabled == 0, "no latch while running - the controller owns the pin");
    runUntil(15);
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(60);
    check(sleepEntered, "slept");
    check(gpioHoldEnabled > 0 && txDrivenHigh, "TX latched recessive for the whole sleep");
    check(evCount(EVT_SLEEP) == 1, "sleep recorded in the evidence log");
}

/**
 * twai_driver_install() routes the TX pad to the controller before it resets
 * the peripheral, and after a restart (which resets only the CPUs) that is
 * still the last run's controller, clocked, in whatever state it was left. So
 * every install - at boot, on each switch to listen-only and back - is made
 * with the pad latched recessive, and the latch is gone once requesting.
 */
static void scInstallPadLatched() {
    s_keepSettle = true;                              // settle wait: listen-only first, then normal
    boot();
    runUntil(15);
    portalPost(R"({"diag_mode":4})");
    runUntil(20);
    portalPost(R"({"diag_mode":0})");
    runUntil(30);
    check(sim::reinstalls >= 4, "installed at boot and on every switch", fmt("%d installs", sim::reinstalls));
    check(sim::installsUnheld == 0, "every one with the TX pad latched", fmt("%d not", sim::installsUnheld));
    check(controller().mode == TWAI_MODE_NORMAL && gpioHoldEnabled == 0 && sim::txPadOnController(),
          "and released for requesting");
    check(txCount(isRequest, 25, 30) > 0, "requests going out", fmt("%llu", (unsigned long long)txCount(isRequest, 25, 30)));
    commonChecks();
}

/** ...and the latch is the owner's to turn off. */
static void scTxHoldOff() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"sleep_idle_s":20,"tx_hold":false})";
    boot();
    runUntil(15);
    check(txConfiguredOut && txDrivenHigh, "the boot-time recessive drive is unconditional");
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(60);
    check(sleepEntered && gpioHoldEnabled == 0, "tx_hold off: no latch across sleep (adjustable)");
}

/* ─────────────── off means off; on means sending properly ─────────────── */

static uint32_t txQueued() {
    twai_status_info_t st = {};
    return twai_get_status_info(&st) == ESP_OK ? st.msgs_to_tx : 0;
}

/**
 * The car switched off under a request. Every module goes quiet at once, so
 * nobody acknowledges the master's frame - and a CAN controller retransmits an
 * unacknowledged frame back to back for as long as it stays on the bus (an
 * error-passive sender's acknowledgement errors do not count towards bus-off).
 * Before, that lasted until the bus had been quiet for 2 s and the settle wait
 * switched the controller to listen-only - and for ever with start_delay_s 0:
 * a frame on the wires of a car that is off, the kind of traffic that wakes
 * sleeping modules. Now nothing is sent once nothing has been heard for 250
 * ms, and a frame nobody acknowledges is aborted.
 */
static void carOffUnderRequest(bool settle) {
    loadCarConfig();                                 // the car's file: OBD-II only, obd_gap 10
    if (!settle) portalPostBeforeBoot(R"({"start_delay_s":0})");
    boot();
    runUntil(40);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 30, 40) > 50, "polling the running car");
    const double off = tNow();
    faults.silenceBus = true;                        // ignition off: every module at once
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    faults.nobodyAcks = true;
    runUntil(off + 5);
    check(sim::deadBusTxUs < 300000, "a frame nobody acknowledges is not kept on the dead bus",
          fmt("%.2f s of retransmissions", sim::deadBusTxUs / 1e6));
    check(txCount(anyFrame, off + 0.3, off + 5) == 0, "nothing new sent once the car is quiet",
          fmt("%llu frames", (unsigned long long)txCount(anyFrame, off + 0.3, off + 5)));
    check(txQueued() == 0, "nothing left waiting in the controller", fmt("%u", txQueued()));
    // Back on: the requests resume and are answered.
    faults.nobodyAcks = false;
    faults.silenceBus = false;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;
    runUntil(off + 30);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "values flow once the car is back on", info);
    check(simBugs() == 0 && sim::txInReset == 0, "no misuse of the driver", fmt("%d", simBugs()));
}
static void scCarOffTx()         { carOffUnderRequest(true); }
static void scCarOffTxNoSettle() { carOffUnderRequest(false); }

/**
 * Ignition off while something else keeps the bus alive: the engine ECU no
 * longer answers, but frames still flow. Every PID used to be asked down to
 * once in 10 s each - with the car's 60-odd PIDs, six requests a second
 * for as long as the bus stayed up, traffic that can keep the body modules
 * from ever going to sleep. Once nothing has answered for a run of requests,
 * the poller goes back to the probe (PID 0x00, every 10 s); one answer
 * there and the full poll resumes.
 */
static void scEcuGoneQuiet() {
    loadCarConfig();
    boot();
    runUntil(40);
    const uint64_t before = txCount(isObdReq, 30, 40);
    check(before > 50, "polling the running car", fmt("%llu requests in 10 s", (unsigned long long)before));
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;   // engine ECU off, bus still up
    runUntil(160);
    const double rate = txCount(anyFrame, 100, 160) / 60.0;
    check(rate <= 0.2, "a switched-off ECU is probed, not polled", fmt("%.2f frames/s", rate));
    check(txCount(isObdReq, 100, 160) > 0, "...but still probed", fmt("%llu", (unsigned long long)txCount(isObdReq, 100, 160)));
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;
    runUntil(185);
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "the full poll is back once it answers", info);
    check(txCount(isObdReq, 175, 185) > 50, "at the full rate", fmt("%llu in 10 s", (unsigned long long)txCount(isObdReq, 175, 185)));
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/**
 * A restart from the portal (Reboot, Factory reset, Safe bus settings, the
 * BOOT rescue). The chip resets, and until the new firmware's first line runs
 * the TX pin is an unconfigured pad: with the transceiver's input floating it
 * can read low - dominant - and jam the car's bus, typically with the car on,
 * since that is when the portal is used. masterBeforeRestart() now takes the
 * controller off the bus and latches the pad recessive across the reset;
 * setup() releases the latch once it drives the pin itself.
 */
static void scRestartOffBus() {
    loadCarConfig();
    boot();
    sim::restartReturns = true;
    runUntil(30);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 20, 30) > 0, "polling before the restart");
    masterBeforeRestart();                            // what every restart path calls first
    const double t = tNow();
    check(!sim::txPadOnController() && txDrivenHigh, "TX pad off the controller, driven recessive");
    check(gpioHoldEnabled > 0, "...and latched there across the reset");
    runUntil(t + 0.5);                                // the portal's 300 ms before ESP.restart()
    check(txCount(anyFrame, t, t + 0.5) == 0, "nothing sent before the reset",
          fmt("%llu", (unsigned long long)txCount(anyFrame, t, t + 0.5)));
    check(sim::bugUninstallWhileWaiting == 0 && simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/**
 * The car's settings when it logged 47 bus-offs in 155 s: errors let pass,
 * bus guard and receive-error guard both off. Every bus-off is recovered and
 * the controller restarted - with TEC 220, so five more errors put it off
 * again. However often that happens, a frame goes out only from a running
 * controller in normal mode with its pad attached: never into reset mode (a
 * TEC write), never with the pad routed away.
 */
static void scBusOffCycles() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":3,"guard":false,"rx_guard":false})";
    boot();
    runUntil(20);
    faults.errorPerOwnFrame = 0.35;                  // a failing transmit path
    for (double t = 25; t <= 140; t += 5) {
        runUntil(t);
        MasterStats st; masterGetStats(st);
        if (st.busOffStorm) diagGuardReset();        // user resumes so cycles keep stressing recovery
    }
    uint16_t tec = 0;
    const int offs = evCount(EVT_BUS_OFF, &tec);
    check(offs >= 10, "repeated bus-offs, recovered each time", fmt("%d", offs));
    check(txCount(anyFrame, 120, 140) > 10, "still transmitting after resuming",
          fmt("%llu", (unsigned long long)txCount(anyFrame, 120, 140)));
    check(sim::txInReset == 0 && simBugs() == 0, "never a frame into reset mode or a detached pad",
          fmt("%d in reset, %d bugs", sim::txInReset, simBugs()));
    check(sim::activeFlagStarts == 0, "never on the bus able to send an active error flag",
          fmt("%d", sim::activeFlagStarts));
}

/* ═══════════ trouble codes, service reminder, G-meter, drive log ═══════════ */

/** What a display shows in code slot @p slot: "P1718 stored transmission". */
static std::string shownCode(int slot) {
    const sim::Shown *s = shown(METRIC_ID_DTC_1 + slot);
    if (!s || (simrtos::nowUs() - s->tUs) > 1500000) return "-";
    uint16_t raw; uint8_t kind, mod;
    dtcUnpack(s->value, raw, kind, mod);
    char c[6];
    dtcCode(raw, c);
    return fmt("%s %s %s", c, DTC_KIND_NAME[kind], DTC_MODULE_NAME[mod]);
}
static int isoReq(uint32_t id, uint8_t svc) {
    const auto it = sim::isoRequests.find(id << 8 | svc);
    return it == sim::isoRequests.end() ? 0 : it->second;
}
/** Ignition off: every module at once, nobody left to acknowledge a frame. */
static void carOff() {
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    faults.nobodyAcks = true;
}
static void carOn() {
    faults.silenceBus = false;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;
    faults.nobodyAcks = false;
}
/** A stored settings file with these keys, as saved on an earlier drive. */
static void storedConfig(const char *keys) {
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,)", (int)MasterConfig::CFG_VERSION) + (keys + 1);
}
static double shownValue(uint16_t id) {
    const sim::Shown *s = shown(id);
    return s && simrtos::nowUs() - s->tUs < 1500000 ? s->value : NAN;
}

/** Codes in both computers: read a few seconds after the car comes on, each
 *  shown once with its name, read again every minute, never with the car off. */
static void scDtcRead() {
    ecu.ecmStored  = {0x0700};
    ecu.ecmPending = {0x0171, 0x0700};          // a confirmed code is often pending too
    ecu.tcmStored  = {0x1718};
    boot();
    runUntil(6);
    check(txCount(isObdIso, 0) == 0, "nothing asked in the first seconds (probe and SSM2 first)");
    runUntil(20);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.haveRead && cs.reads == 1, "read once the car has been on a few seconds", fmt("%u reads", cs.reads));
    check(shownValue(METRIC_ID_DTC_TOTAL) == 3, "three codes for the displays, P0700 once",
          fmt("%.0f", shownValue(METRIC_ID_DTC_TOTAL)));
    check(shownCode(0) == "P0700 stored engine", "first: the engine's stored code", shownCode(0));
    check(shownCode(1) == "P1718 stored transmission", "then the transmission's", shownCode(1));
    check(shownCode(2) == "P0171 pending engine", "then the pending one", shownCode(2));
    check(shownCode(3) == "-", "no fourth slot");
    check(!std::strcmp(dtcText(0x1718), "AT CAN communication circuit") &&
          !std::strcmp(dtcText(0x0700), "Transmission asks for the lamp"), "named", dtcText(0x1718));
    check(cs.list[0][2] == LIST_REFUSED && cs.list[1][2] == LIST_REFUSED,
          "permanent codes: refused by both (a 2009 car keeps none)");
    check(isoReq(0x7E0, 0x03) == 1 && isoReq(0x7E1, 0x03) == 1 && isoReq(0x7DF, 0x03) == 0,
          "each computer asked on its own address, never through 0x7DF");
    check(!std::strcmp(cs.vin, "JF1BL5KS59G000123") && !std::strcmp(cs.calId[0], "A2WC522N") &&
          !std::strcmp(cs.cvn[0], "1A2B3C4D"), "VIN, calibration ID and CVN read",
          fmt("%s %s %s", cs.vin, cs.calId[0], cs.cvn[0]));
    sim::speedOverride = [](double) { return 0.0; };     // at the next stop (autosave_standstill)
    runUntil(25);
    sim::speedOverride = nullptr;
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check(!std::strcmp(d["ecu_cal_id"] | "", "A2WC522N") && !std::strcmp(d["vin"] | "", "JF1BL5KS59G000123"),
          "calibration ID and VIN saved, for the portal with the car off");

    runUntil(75);
    codesGetStatus(cs);
    check(cs.reads == 2, "read again a minute later", fmt("%u reads", cs.reads));
    check(isoReq(0x7E0, 0x09) == 3, "the identity read once (VIN, calibration, CVN)",
          fmt("%d", isoReq(0x7E0, 0x09)));
    ecu.tcmPending.push_back(0x0705);
    runUntil(135);
    check(shownValue(METRIC_ID_DTC_TOTAL) == 4 && shownCode(3) == "P0705 pending transmission",
          "a new code shows at the next read", shownCode(3));

    const double off = tNow();
    carOff();
    runUntil(off + 30);
    check(txCount(anyFrame, off + 0.3) == 0, "nothing asked once the car is off");
    check(std::isnan(shownValue(METRIC_ID_DTC_TOTAL)), "the displays let the codes go with the car");
    char why[64];
    check(!codesRequestClear(why, sizeof why), "no clear with the car off", why);
    commonChecks();
}

/** Clear: refused while moving; at a standstill both computers clear and the
 *  list is read again; an engine that must be off says so. */
static void scDtcClear() {
    ecu.ecmStored = {0x0700};
    ecu.tcmStored = {0x1718};
    sim::speedOverride = [](double t) { return t < 30 ? 50.0 : 0.0; };
    boot();
    runUntil(20);
    char why[64] = "";
    check(!codesRequestClear(why, sizeof why) && !std::strcmp(why, "stop the car first"),
          "refused while moving", why);
    check(isoReq(0x7E0, 0x04) == 0, "and nothing sent");
    runUntil(35);
    check(codesRequestClear(why, sizeof why), "accepted at a standstill", why);
    runUntil(40);
    CodesStatus cs; codesGetStatus(cs);
    check(isoReq(0x7E0, 0x04) == 1 && isoReq(0x7E1, 0x04) == 1 && sim::codesCleared == 2,
          "service 04 to each computer, once", cs.note);
    check(std::strstr(cs.clearNote, "engine cleared") && std::strstr(cs.clearNote, "transmission cleared"),
          "the portal says what each did", cs.clearNote);
    check(cs.n == 0 && shownValue(METRIC_ID_DTC_TOTAL) == 0, "read again: nothing left",
          fmt("%u codes", cs.n));

    ecu.clearNeedsEngineOff = true;
    ecu.ecmStored = {0x0420};
    check(codesRequestClear(why, sizeof why), "asked again with the engine running");
    runUntil(45);
    codesGetStatus(cs);
    check(std::strstr(cs.clearNote, "engine refused - switch the engine off") != nullptr,
          "an engine that must be off: said in plain words", cs.clearNote);
    check(cs.n == 1 && shownCode(0) == "P0420 stored engine", "and the code is still listed", shownCode(0));
    commonChecks();
}

/** Frames of ours sent within @p ms after a request to every computer
 *  (0x7DF) for one of @p pids - before the slower computer had answered. */
static int sentInsideFunctional(double fromS, double toS, double ms, std::initializer_list<int> pids) {
    int n = 0;
    for (size_t i = 0; i < sim::transmitted.size(); i++) {
        const auto &a = sim::transmitted[i];
        const double t = tOf(a.tUs);
        if (t < fromS || t >= toS || a.msg.identifier != 0x7DF || !isObd(a.msg)) continue;
        if (std::find(pids.begin(), pids.end(), (int)a.msg.data[2]) == pids.end()) continue;
        for (size_t j = i + 1; j < sim::transmitted.size(); j++) {
            if ((sim::transmitted[j].tUs - a.tUs) / 1000.0 >= ms - 0.2) break;
            n++;
        }
    }
    return n;
}

/**
 * Requests to every computer (obd_addr 2, or the fallback when the engine ECU
 * ignores its own address): the transmission ECU answers some PIDs as well.
 * Its "no lamp, no codes" (PID 01) and its coolant must not alternate with
 * the engine ECU's on the same values, and the next request must not go out
 * while the slower of the two is still answering.
 */
static void scObdTwoEcus() {
    storedConfig(R"({"diag_mode":2,"obd_addr":2,"obd_gap":1,"learn":false,"dtc_poll_s":0})");
    ecu.ecmMilOn = true;                            // the engine ECU: lamp on, one code
    ecu.tcmLatencyUs = 9000;                        // the TCM answers after the engine ECU (4 ms)
    boot();
    runUntil(8);
    MasterStats st; masterGetStats(st);
    check(!st.obdPhysical && txCount(isFunctional, 5, 8) > 0, "asking every computer (0x7DF)");
    int wrong = 0, seen = 0;
    for (double t = 8; t <= 30; t += 0.011) {
        runUntil(t);
        const double mil = shownValue(METRIC_ID_MIL);
        if (std::isnan(mil)) continue;
        seen++;
        if (mil != 1) wrong++;
    }
    check(seen > 500 && wrong == 0, "the lamp is the engine ECU's, never the TCM's \"off\" over it",
          fmt("%d of %d samples wrong", wrong, seen));
    const int early = sentInsideFunctional(8, 30, 9, {0x01, 0x05, 0x0D});
    check(early == 0, "no request while the slower computer is still answering the last one",
          fmt("%d frames", early));
    check(txCount(isObdReq, 8, 30) > 200, "polling keeps going", fmt("%llu requests", (unsigned long long)txCount(isObdReq, 8, 30)));
    // The engine ECU stops answering PID 01: the TCM's reading is better than none.
    ecu.ecmMilOn = false;
    commonChecks();
}

/**
 * The car's self-tests: PID 01's other three bytes, passed on as they came
 * (what they mean is for the displays and the node at home to say), from the
 * engine ECU only and with the lamp and the count out of the same answer. The
 * learner does not look for them on the bus.
 */
static void scObdSelfTests() {
    storedConfig(R"({"diag_mode":2,"obd_addr":2,"dtc_poll_s":0})");
    ecu.selfTests = 0x07E921;                       // the car's on Dec 2: 6 of 8 done
    boot();
    runUntil(8);
    check(shownValue(METRIC_ID_SELF_TESTS) == 0x07E921, "the three bytes as the car sent them", fmt("%.0f", shownValue(METRIC_ID_SELF_TESTS)));
    ecu.selfTests = 0x07E901;                       // the oxygen sensor's is done
    ecu.ecmMilOn = true;
    runUntil(30);
    int wrong = 0;
    for (double t = 30; t <= 60; t += 0.05) {
        runUntil(t);
        wrong += shownValue(METRIC_ID_SELF_TESTS) != 0x07E901;
    }
    check(!wrong, "...as they change; the gearbox computer's never over them", fmt("%d wrong", wrong));
    check(shownValue(METRIC_ID_MIL) == 1 && shownValue(METRIC_ID_DTC_COUNT) == 1, "the lamp and the count from the same answer");
    bool looked = false;
    for (size_t i = 0; i < learnerStatusRows(); i++) {
        LearnView v;
        looked = looked || (learnerStatusRow(i, v) && v.metric == METRIC_ID_SELF_TESTS);
    }
    check(!looked, "nobody looks for them on the bus");
    commonChecks();
}

/**
 * "Still working" (7F 01 78): the ECU answers the PID later, and until it has
 * - or two seconds have passed - nothing else is asked of it.
 */
static void scObdPending() {
    storedConfig(R"({"diag_mode":2,"learn":false,"dtc_poll_s":0})");
    ecu.pendingPid = 0x05;                          // coolant: pending, the value 120 ms later
    ecu.pendingUs  = 120000;
    boot();
    runUntil(20);
    int early = 0, asked = 0;
    for (size_t i = 0; i < sim::transmitted.size(); i++) {
        const auto &a = sim::transmitted[i];
        if (!isObd(a.msg, 0x05)) continue;
        asked++;
        for (size_t j = i + 1; j < sim::transmitted.size(); j++) {
            if ((sim::transmitted[j].tUs - a.tUs) / 1000.0 >= 123.5) break;
            early++;
        }
    }
    check(asked >= 5, "the PID is asked", fmt("%d times", asked));
    check(early == 0, "nothing sent between \"still working\" and the answer", fmt("%d frames", early));
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "the late answer is the value shown", info);
    check(txCount(isObdReq, 5, 20) > 100, "the other PIDs are polled as usual",
          fmt("%llu requests", (unsigned long long)txCount(isObdReq, 5, 20)));
    commonChecks();
}

/**
 * Codes asked through 0x7DF (a TCM deaf to its own address): the engine ECU
 * answers that request too, and with three or more codes its answer is a
 * first frame waiting for flow control. It gets one - a tester that leaves it
 * waiting leaves the engine ECU busy for a second each time.
 */
static void scDtcFunctionalFlowControl() {
    ecu.tcmPhysical = false;
    ecu.tcmStored = {0x1718};
    ecu.ecmStored = {0x0700, 0x0171, 0x0420, 0x0300};   // 10 bytes: a first frame
    boot();
    runUntil(20);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.tcmFunctional && cs.reads == 1, "codes read, the TCM through 0x7DF", cs.note);
    check(cs.n == 5, "the engine ECU's four and the TCM's one", fmt("%u codes", cs.n));
    check(sim::isoAbandoned == 0, "no long answer of the engine ECU left waiting for flow control",
          fmt("%d abandoned", sim::isoAbandoned));
    runUntil(140);
    codesGetStatus(cs);
    check(cs.reads == 3 && sim::isoAbandoned == 0, "nor at the later reads", fmt("%u reads, %d abandoned", cs.reads, sim::isoAbandoned));
    commonChecks();
}

static double maxObdGapMs(double fromS, double toS) {
    double worst = 0, last = -1;
    for (const auto &r : sim::transmitted) {
        const double t = tOf(r.tUs);
        if (t < fromS || t >= toS || !isObd(r.msg)) continue;
        if (last >= 0) worst = std::max(worst, (t - last) * 1000);
        last = t;
    }
    return worst;
}

/**
 * A transmission computer that does not speak OBD-II at all (a JDM car's may
 * not). Every code read used to ask it twice - on 0x7E1 and through 0x7DF,
 * the request that reaches every computer - and hold the bus half a second
 * each time: a second a minute with every polled value frozen. Now a silent
 * answer is waited for 150 ms, and after three silent reads it is asked only
 * every tenth - at once again when "Read now" is pressed, or the car comes on.
 */
static void scDtcTcmSilent() {
    storedConfig(R"({"diag_mode":2,"learn":false})");
    ecu.tcmEnabled = false;
    ecu.ecmStored = {0x0700};
    boot();
    runUntil(14);                                   // the first read, at ~8 s
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads == 1 && cs.n == 1, "the engine ECU's code is read", cs.note);
    check(maxObdGapMs(5, 14) < 400, "a silent computer holds the polling up 150 ms a request, not 500",
          fmt("longest gap %.0f ms", maxObdGapMs(5, 14)));
    runUntil(8 * 60);                               // reads at 8, 68 ... 428 s: eight of them
    codesGetStatus(cs);
    const int own = isoReq(0x7E1, 0x03), all = isoReq(0x7DF, 0x03);
    check(cs.reads >= 7, "the engine ECU is read every minute as before", fmt("%u reads", cs.reads));
    check(own == 3 && all == 3, "the silent TCM: asked at three reads, then left alone",
          fmt("%d on 0x7E1, %d through 0x7DF", own, all));
    check(maxObdGapMs(200, 8 * 60) < 150, "and the polling is no longer held up at each read",
          fmt("longest gap %.0f ms", maxObdGapMs(200, 8 * 60)));
    codesRequestRead();                             // "Read now" asks everyone
    runUntil(8 * 60 + 5);
    check(isoReq(0x7E1, 0x03) == own + 1, "Read now asks it again", fmt("%d", isoReq(0x7E1, 0x03)));
    ecu.tcmEnabled = true;                          // it wakes up (or was only slow to)
    ecu.tcmStored = {0x1718};
    codesRequestRead();
    runUntil(8 * 60 + 10);
    codesGetStatus(cs);
    check(cs.n == 2 && shownCode(1) == "P1718 stored transmission", "and once it answers, its codes are back",
          fmt("%u codes", cs.n));
    runUntil(8 * 60 + 80);
    check(isoReq(0x7E1, 0x03) >= own + 3, "and it is read every minute again",
          fmt("%d", isoReq(0x7E1, 0x03)));
    commonChecks();
}

/** How often one PID was asked in a window: the count, the mean interval and
 *  the longest. */
struct AskGaps { size_t asks = 0; double meanMs = 0, worstMs = 0; };
static AskGaps askGaps(int pid, double fromS, double toS) {
    AskGaps g;
    double first = -1, last = -1;
    for (const auto &r : sim::transmitted) {
        const double t = tOf(r.tUs);
        if (t < fromS || t >= toS || !isObd(r.msg, pid)) continue;
        if (last < 0) first = t;
        else g.worstMs = std::max(g.worstMs, (t - last) * 1000);
        last = t;
        g.asks++;
    }
    if (g.asks > 1) g.meanMs = (last - first) * 1000 / (double)(g.asks - 1);
    return g;
}

/** The longest any PID of the table went between two requests, against its
 *  own limit: a second past its period, or the age at which its value leaves
 *  the broadcast (metric_ttl_ms) if that comes first - and its period if it
 *  is slower than that. @return how many were over by more than @p slackMs. */
static size_t pidsOverLimit(double fromS, double toS, double slackMs, std::string &worst, size_t *askedOut = nullptr) {
    Cfg.lock();
    const std::vector<RtPid> pids = Cfg.pids;
    const uint32_t ttl = Cfg.metricTtlMs;
    Cfg.unlock();
    const double staleAt = ttl - std::min(ttl / 4.0, 500.0);
    size_t over = 0, asked = 0;
    double worstBy = -1e9;
    for (const auto &p : pids) {
        const AskGaps g = askGaps(p.pid, fromS, toS);
        if (g.asks) asked++;
        if (g.asks < 2) continue;                       // a 30 s one: no interval to measure
        const double limit = std::min<double>(p.periodMs + 1000.0, std::max<double>(p.periodMs, staleAt));
        const double by = g.worstMs - limit;
        if (by > worstBy) { worstBy = by; worst = fmt("PID %02X (%u ms): longest %.0f ms", p.pid, p.periodMs, g.worstMs); }
        if (by > slackMs) over++;
    }
    if (askedOut) *askedOut = asked;
    return over;
}

/**
 * More to ask than there is time for. The table's PIDs at their own periods
 * come to far more requests than the bus carries with the car's 20 ms pause
 * (about 40 a second): 120 a second for the 32 this ECU supports. Asked each
 * in turn, every PID quicker than one round of the table was asked once a
 * round - engine speed (every 50 ms, says the table) and the fuel trim (every
 * 250 ms) both every half second: the period meant nothing. Now the PID most
 * overdue for its own period goes first, so the quick ones keep their share,
 * and a PID a second past its time goes ahead of them. The number of requests
 * is the same; obd_order 1 gives the old order back.
 */
static void scObdPollOrder() {
    loadCarConfig();
    // OBD-II only and nothing learned or mapped: every value is the poller's.
    portalPostBeforeBoot(R"({"diag_mode":2,"learn":false,"signals":[],"obd_gap":20,"obd_to":25,"dtc_poll_s":0})");
    boot();
    runUntil(100);
    const double from = 30, to = 100;
    const double rate = txCount(isObdReq, from, to) / (to - from);
    check(rate > 38 && rate < 46, "requests at the pace the pause allows", fmt("%.1f/s", rate));
    const AskGaps rpm = askGaps(0x0C, from, to), spd = askGaps(0x0D, from, to), trim = askGaps(0x06, from, to),
                  clt = askGaps(0x05, from, to);
    check(rpm.meanMs > 0 && rpm.meanMs < 220, "engine speed (50 ms) asked five times a second or more",
          fmt("every %.0f ms", rpm.meanMs));
    check(spd.meanMs > 0 && spd.meanMs < 400, "road speed (100 ms) about three times a second",
          fmt("every %.0f ms", spd.meanMs));
    check(rpm.meanMs * 1.5 < spd.meanMs && spd.meanMs * 1.5 < trim.meanMs && trim.meanMs * 1.5 < clt.meanMs,
          "the quicker its period, the more often a PID is asked",
          fmt("50 ms: %.0f, 100 ms: %.0f, 250 ms: %.0f, 1 s: %.0f ms", rpm.meanMs, spd.meanMs, trim.meanMs, clt.meanMs));
    std::string worst, info;
    size_t asked = 0;
    const size_t late = pidsOverLimit(from, to, 300, worst, &asked);
    check(asked == 32, "every PID the ECU supports still asked", fmt("%zu", asked));
    check(late == 0, "none kept waiting much more than a second past its time", worst);
    check(freshNear(METRIC_ID_RPM, truth().rpm, 400, info), "engine speed follows the car", info);
    check(freshNear(METRIC_ID_DIST_CLEARED, 1234, 1, info), "a 10 s value is still on the displays", info);
    // Each in turn, as before: the same requests in the old order.
    portalPost(R"({"obd_order":1})");
    runUntil(170);
    const AskGaps rpm1 = askGaps(0x0C, 110, 170), trim1 = askGaps(0x06, 110, 170);
    const double rate1 = txCount(isObdReq, 110, 170) / 60.0;
    check(rpm1.meanMs > 400 && std::fabs(rpm1.meanMs - trim1.meanMs) < 50,
          "obd_order 1: each in turn again - the quick ones once a round",
          fmt("50 ms: %.0f, 250 ms: %.0f ms", rpm1.meanMs, trim1.meanMs));
    check(std::fabs(rate1 - rate) < 2, "at the same number of requests", fmt("%.1f/s", rate1));
    commonChecks();
}

/**
 * The same with an ECU that supports every PID of the table, 66 of them: 200
 * requests a second wanted, 40 to be had. Each in turn, a round took 1.3 s.
 * The two limits must hold when nearly everything is up against them: no PID
 * much more than a second past its time, and none left until its value would
 * age out of the broadcast - the car's metric_ttl_ms is 10 s, and so is the
 * period of eight of its PIDs.
 */
static void scObdPollAll() {
    loadCarConfig();
    ecu.supportAllPids = true;
    portalPostBeforeBoot(R"({"diag_mode":2,"learn":false,"signals":[],"obd_gap":20,"obd_to":25,"dtc_poll_s":0})");
    boot();
    runUntil(110);
    const double from = 30, to = 110;
    const double rate = txCount(isObdReq, from, to) / (to - from);
    check(rate > 38 && rate < 46, "requests at the pace the pause allows", fmt("%.1f/s", rate));
    const AskGaps rpm = askGaps(0x0C, from, to), spd = askGaps(0x0D, from, to), clt = askGaps(0x05, from, to);
    check(rpm.meanMs > 0 && rpm.meanMs < 500, "engine speed (50 ms) still asked more than twice a second",
          fmt("every %.0f ms", rpm.meanMs));
    check(spd.meanMs > 0 && spd.meanMs < 900, "road speed (100 ms) more than once a second",
          fmt("every %.0f ms", spd.meanMs));
    check(clt.meanMs < 2200, "a 1 s PID every 2 s or so", fmt("every %.0f ms", clt.meanMs));
    std::string worst, info;
    size_t asked = 0;
    const size_t late = pidsOverLimit(from, to, 500, worst, &asked);
    check(asked == 66, "every PID still asked", fmt("%zu", asked));
    check(late == 0, "none kept waiting much more than a second past its time, none left to go stale", worst);
    const AskGaps slow = askGaps(0x31, from, to);
    check(slow.worstMs < 10600, "a 10 s PID asked again before its value leaves the broadcast",
          fmt("longest %.0f ms", slow.worstMs));
    check(freshNear(METRIC_ID_DIST_CLEARED, 1234, 1, info), "...so it is still on the displays", info);
    check(freshNear(METRIC_ID_SPEED, truth().speed, 6, info), "road speed follows the car", info);
    commonChecks();
}

/**
 * Powered for more than 24.8 days - the OBD port is live with the key out, and
 * sleep is off in the car's settings - and then an ordinary key-off and key-on.
 * When the ECU answered again every PID's deadline was set to zero, "due now";
 * but a deadline that long ago reads, as a signed difference, as one in the
 * future. Not one PID was asked again until the clock wrapped, up to 24.8 days
 * later (or the master was restarted): the supported-PID probe answered, the
 * portal said OBD-II active, and no value came. Times are now compared as time
 * elapsed, which has no such horizon.
 */
static void scObdResumeOldClock() {
    loadCarConfig();
    boot();
    runUntil(30);
    const uint64_t DAY = 86400ull * 1000000ull;
    simrtos::jumpUs(20 * DAY);
    runUntil(tNow() + 30);
    simrtos::jumpUs(5 * DAY);
    runUntil(tNow() + 40);
    check(millis() > 0x80000000u, "powered for more than 24.8 days", fmt("millis %u", millis()));
    const double t0 = tNow();
    check(txCount(isObdReq, t0 - 10, t0) > 50, "polling the running car",
          fmt("%llu requests in 10 s", (unsigned long long)txCount(isObdReq, t0 - 10, t0)));
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;   // key off, the bus still up
    runUntil(t0 + 60);
    check(txCount(isObdReq, t0 + 30, t0 + 60) <= 4, "the switched-off ECU is probed, not polled",
          fmt("%llu", (unsigned long long)txCount(isObdReq, t0 + 30, t0 + 60)));
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = true;    // key on
    runUntil(t0 + 90);
    check(txCount(isObdReq, t0 + 80, t0 + 90) > 50, "the full poll is back once it answers",
          fmt("%llu requests in 10 s", (unsigned long long)txCount(isObdReq, t0 + 80, t0 + 90)));
    std::string info;
    check(freshNear(METRIC_ID_SPEED, truth().speed, 6, info), "road speed (OBD-II only on this car) flows again", info);
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/** A transmission computer that answers only 0x7DF: asked there once its own
 *  address stays silent, its reply picked out by ID, flow control to 0x7E1. */
static void scDtcTcmFunctional() {
    ecu.tcmPhysical = false;
    ecu.tcmStored = {0x1718, 0x0705, 0x0710, 0x0715};   // a reply of several frames
    boot();
    runUntil(20);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.tcmFunctional, "fell back to 0x7DF for the transmission");
    check(isoReq(0x7E1, 0x03) == 1 && isoReq(0x7DF, 0x03) == 1, "its own address first, then 0x7DF",
          fmt("%d / %d", isoReq(0x7E1, 0x03), isoReq(0x7DF, 0x03)));
    check(txCount([](const twai_message_t &m) { return m.identifier == 0x7E1 && (m.data[0] & 0xF0) == 0x30; }, 0) >= 1,
          "flow control to the transmission's own address");
    check(shownValue(METRIC_ID_DTC_TOTAL) == 4 && shownCode(0) == "P1718 stored transmission",
          "its four codes, the engine's answer to 0x7DF ignored", shownCode(0));
    runUntil(75);
    check(isoReq(0x7E1, 0x03) == 1 && isoReq(0x7DF, 0x03) == 2, "and straight to 0x7DF from then on");
    commonChecks();
}

/** Listen-only: no code is asked for, and a clear is refused. */
static void scDtcSilent() {
    ecu.ecmStored = {0x0700};
    storedConfig(R"({"diag_mode":4})");
    boot();
    runUntil(40);
    check(txCount(anyFrame, 0) == 0, "not one frame sent");
    char why[64];
    check(!codesRequestClear(why, sizeof why) && std::strstr(why, "listen only"), "clear refused", why);
    portalPost(R"({"dtc_poll_s":0,"diag_mode":0})");
    runUntil(120);
    check(txCount(isObdIso, 0) == 0, "dtc_poll_s 0: only when asked");
    codesRequestRead();
    runUntil(125);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads == 1 && shownValue(METRIC_ID_DTC_TOTAL) == 1, "asked: read", cs.note);
    commonChecks();
}

/** One list unanswered while the rest of the read works (its reply lost, the
 *  bus busy a moment): its codes stay on the displays - not gone for a minute.
 *  A list that answers again says what is really there. */
static void scDtcPartialRead() {
    ecu.ecmStored  = {0x0700};
    ecu.tcmStored  = {0x1718};
    ecu.tcmPending = {0x0705};
    boot();
    runUntil(20);
    check(shownValue(METRIC_ID_DTC_TOTAL) == 3, "three codes after the first read",
          fmt("%.0f", shownValue(METRIC_ID_DTC_TOTAL)));
    int lost = 0;
    ecu.ignoreIso = [&lost](bool tcm, uint8_t svc) { return tcm && svc == 0x07 && lost++ < 1; };
    runUntil(80);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads == 2 && lost == 1 && cs.list[1][1] == LIST_NO_REPLY,
          "second read: the transmission's pending list went unanswered", fmt("%u reads, %d lost", cs.reads, lost));
    check(shownValue(METRIC_ID_DTC_TOTAL) == 3 && shownCode(2) == "P0705 pending transmission",
          "its code is still shown", shownCode(2));
    check(std::strstr(cs.note, "kept from the last read") != nullptr, "and the portal says so", cs.note);
    ecu.tcmPending.clear();
    runUntil(140);
    codesGetStatus(cs);
    check(cs.reads == 3 && cs.list[1][1] == LIST_ANSWERED && shownValue(METRIC_ID_DTC_TOTAL) == 2,
          "answered again: the code that went is gone", fmt("%u reads, %.0f codes", cs.reads, shownValue(METRIC_ID_DTC_TOTAL)));
    ecu.ignoreIso = [](bool tcm, uint8_t svc) { return !tcm && svc == 0x03; };
    runUntil(400);
    codesGetStatus(cs);
    check(cs.list[0][0] == LIST_NO_REPLY && cs.n == 1 && shownCode(0) == "P1718 stored transmission",
          "a list unanswered read after read is not kept for ever", fmt("%u codes, first %s", cs.n, shownCode(0).c_str()));
    commonChecks();
}

/** dtc_poll_s 0 (only when asked), a read from the portal, then polling
 *  switched back on: it starts without waiting for an ignition cycle. */
static void scDtcPollResume() {
    ecu.ecmStored = {0x0700};
    storedConfig(R"({"dtc_poll_s":0})");
    boot();
    runUntil(30);
    check(isoReq(0x7E0, 0x03) == 0, "dtc_poll_s 0: no read on its own");
    codesRequestRead();
    runUntil(35);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads == 1, "a read from the portal", cs.note);
    portalPost(R"({"dtc_poll_s":60})");
    runUntil(160);
    codesGetStatus(cs);
    check(cs.reads >= 2, "polling switched on: reads again with the car still on", fmt("%u reads", cs.reads));
    commonChecks();
}

/** An ECM that refuses service 09 is asked for its identity once, not three
 *  more requests at every read for the rest of the drive. */
static void scDtcIdentRefused() {
    ecu.vehicleInfo = false;
    boot();
    runUntil(140);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads == 3, "three reads", fmt("%u reads", cs.reads));
    check(isoReq(0x7E0, 0x09) == 3, "service 09 refused: VIN, calibration and CVN asked once",
          fmt("%d requests", isoReq(0x7E0, 0x09)));
    check(!cs.vin[0] && !cs.calId[0][0], "and nothing made up");
    commonChecks();
}

/** More distinct values than the store holds: the one that does not fit is
 *  reported once in the log, not dropped without a word. */
static void scMetricStoreFull() {
    boot();
    runUntil(5);
    for (uint16_t i = 0; i < 200; i++) publishMetric(0xE000 + i, 1.0f, SRC_DERIVED);
    for (uint16_t i = 0; i < 200; i++) publishMetric(0xE000 + i, 2.0f, SRC_DERIVED);
    int told = 0;
    for (const auto &l : sim::logLines) if (l.find("store full") != std::string::npos) told++;
    check(told == 1, "store full: said once", fmt("%d lines", told));
}

/** Oil change due by the odometer SSM2 reads (123456 km in the simulator). */
static void scServiceDue() {
    storedConfig(R"({"oil_every_km":7500,"oil_at_km":116000})");
    boot();
    runUntil(30);
    std::string info;
    float odo = 0;
    check(masterOdometer(odo) && std::fabs(odo - 123456) < 2.5, "odometer from SSM2", fmt("%.0f km", odo));
    check(freshNear(METRIC_ID_SERVICE_KM, 116000 + 7500 - 123456, 2.5, info), "due in 44 km", info);
    char why[64] = "";
    check(masterServiceReset(why, sizeof why), "oil changed now", why);
    runUntil(40);
    check(freshNear(METRIC_ID_SERVICE_KM, 7500, 2.5, info), "the next one 7500 km away", info);
    JsonDocument d;
    deserializeJson(d, simfs::files["/config.json"]);
    check((d["oil_at_km"] | -1L) == 123456L, "the reading is saved", fmt("%ld", d["oil_at_km"] | -1L));
    commonChecks();
}

/** No last change set: no reminder. No odometer (OBD-II only): "oil changed
 *  now" says why it cannot. */
static void scServiceUnset() {
    storedConfig(R"({"diag_mode":2})");
    boot();
    runUntil(40);
    check(!shown(METRIC_ID_SERVICE_KM), "no reminder until the last change is set");
    char why[80] = "";
    check(!masterServiceReset(why, sizeof why) && std::strstr(why, "odometer"), "no odometer: refused", why);
    commonChecks();
}

/** 0-100 km/h in 10 s, 10 s at 100, a stop in 5 s. */
static double accelRun(double t) {
    if (t < 10) return 0;
    if (t < 20) return (t - 10) * 10;
    if (t < 30) return 100;
    if (t < 35) return 100 - (t - 30) * 20;
    return 0;
}

/** G-meter without the stability unit's frame: longitudinal from speed. */
static void scGDerived() {
    sim::speedOverride = accelRun;
    boot();
    const double g0 = 100 / 3.6 / 10 / 9.80665, gb = -2 * g0;   // 0.283 g, -0.566 g
    runUntil(15.5);
    check(std::fabs(shownValue(METRIC_ID_LON_ACCEL) - g0) < 0.03 && sourceOf(METRIC_ID_LON_ACCEL) == SRC_DERIVED,
          "speeding up: from the speed", fmt("%.3f g (truth %.3f)", shownValue(METRIC_ID_LON_ACCEL), g0));
    runUntil(25);
    check(shownValue(METRIC_ID_LON_ACCEL) == 0, "steady: 0 g, and exactly",
          fmt("%g g", shownValue(METRIC_ID_LON_ACCEL)));
    // The slope of a steady speed used to be some 1e-16 of rounding, another
    // one at every pass - each a change, sent to the displays fifty times a second.
    sim::watchLog.clear();
    sim::watchMetric = METRIC_ID_LON_ACCEL;
    runUntil(29);
    check(sim::watchLog.size() <= 1, "and nothing to send of it", fmt("%u changes in 4 s", (unsigned)sim::watchLog.size()));
    sim::watchMetric = 0;
    runUntil(33);
    check(std::fabs(shownValue(METRIC_ID_LON_ACCEL) - gb) < 0.05, "braking",
          fmt("%.3f g (truth %.3f)", shownValue(METRIC_ID_LON_ACCEL), gb));
    check(!shown(METRIC_ID_LAT_ACCEL), "no lateral G without a yaw rate");
    commonChecks();
}

/** The stability unit's frame taught: its yaw rate gives lateral G (speed x
 *  yaw); its own G fields, once taught, outrank anything derived. */
static void scGTaught() {
    sim::speedOverride = accelRun;
    vdc.enabled = true;
    vdc.yawDegS = 10;
    boot();
    portalPost(R"({"signals":[
      {"name":"Yaw","can_id":212,"start":0,"len":16,"be":false,"signed":true,"scale":0.01,"offset":0,"metric":4110,"mode":1}]})");
    runUntil(25);
    const double lat = 100 / 3.6 * 10 * M_PI / 180 / 9.80665;   // 0.494 g
    check(std::fabs(shownValue(METRIC_ID_YAW_RATE) - 10) < 0.02, "yaw rate read from the frame",
          fmt("%.2f", shownValue(METRIC_ID_YAW_RATE)));
    check(std::fabs(shownValue(METRIC_ID_LAT_ACCEL) - lat) < 0.02 && sourceOf(METRIC_ID_LAT_ACCEL) == SRC_DERIVED,
          "lateral G = speed x yaw", fmt("%.3f g (truth %.3f)", shownValue(METRIC_ID_LAT_ACCEL), lat));
    portalPost(R"({"signals":[
      {"name":"Yaw","can_id":212,"start":0,"len":16,"be":false,"signed":true,"scale":0.01,"offset":0,"metric":4110,"mode":1},
      {"name":"Lat G","can_id":212,"start":16,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4108,"mode":1},
      {"name":"Lon G","can_id":212,"start":32,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4109,"mode":1}]})");
    runUntil(32);
    check(sourceOf(METRIC_ID_LAT_ACCEL) == SRC_RAW && sourceOf(METRIC_ID_LON_ACCEL) == SRC_RAW,
          "taught fields outrank the derived values");
    check(std::fabs(shownValue(METRIC_ID_LON_ACCEL) + 0.566) < 0.02, "braking G from the frame",
          fmt("%.3f g", shownValue(METRIC_ID_LON_ACCEL)));
    commonChecks();
}

/** A drive log file, parsed. */
struct LogFile { bool ok = false; uint8_t hz = 0; std::vector<uint16_t> ids; uint32_t startMs = 0;
                 std::vector<uint32_t> t; std::vector<std::vector<float>> rows; };
static LogFile readLog(const std::string &path) {
    LogFile L;
    if (!simfs::files.count(path)) return L;
    const std::string &d = simfs::files[path];
    auto u8 = [&](size_t i) { return (uint8_t)d[i]; };
    auto u32 = [&](size_t i) { return (uint32_t)(u8(i) | u8(i + 1) << 8 | u8(i + 2) << 16 | (uint32_t)u8(i + 3) << 24); };
    if (d.size() < 16 || d.compare(0, 4, "TLG1")) return L;
    L.hz = u8(5);
    const size_t cols = u8(6);
    L.startMs = u32(12);
    size_t p = 16;
    for (size_t i = 0; i < cols; i++, p += 2) L.ids.push_back((uint16_t)(u8(p) | u8(p + 1) << 8));
    const size_t row = 4 + 4 * cols;
    for (; p + row <= d.size(); p += row) {
        L.t.push_back(u32(p));
        std::vector<float> r(cols);
        for (size_t i = 0; i < cols; i++) std::memcpy(&r[i], d.data() + p + 4 + 4 * i, 4);
        L.rows.push_back(r);
    }
    L.ok = (d.size() - 16 - 2 * cols) % row == 0;
    return L;
}

/** Recorded at 10 Hz into flash, one file a drive, values matching the car. */
static void scDriveLog() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269,4097]})");
    boot();
    runUntil(40);
    DriveLogStatus st; driveLogStatus(st);
    check(st.recording && !std::strcmp(st.file, "00001.tlg"), "recording into 00001.tlg", st.file);
    // (With PSRAM the rows wait for a standstill, a minute at most: drive_log_no_holes.)
    if (!memPsram())
        check(st.flushes >= 2, "written to flash as it goes, not only at the end", fmt("%u writes", st.flushes));
    carOff();
    runUntil(45);
    driveLogStatus(st);
    check(!st.recording, "closed when the car went off", st.file);
    const LogFile L = readLog(simfs::logKey("/log/00001.tlg"));
    check(L.ok && L.hz == 10 && L.ids == std::vector<uint16_t>({268, 269, 4097}), "header: 10 Hz, RPM, speed, boost");
    const double secs = L.t.empty() ? 0 : L.t.back() / 1000.0;
    check(std::fabs(L.rows.size() - secs * 10) < secs * 0.5 + 2 && secs > 38, "ten rows a second for the whole drive",
          fmt("%zu rows over %.1f s", L.rows.size(), secs));
    // Every row after the first seconds has the engine's values in it.
    size_t good = 0, n = 0;
    for (size_t i = 0; i < L.rows.size(); i++) {
        const double at = tOf(((uint64_t)L.startMs + L.t[i]) * 1000);
        if (at < 12) continue;
        n++;
        if (!std::isnan(L.rows[i][0]) && L.rows[i][0] > 600 && L.rows[i][0] < 4200 &&
            !std::isnan(L.rows[i][1]) && L.rows[i][1] >= 0 && L.rows[i][1] < 120) good++;
    }
    check(n > 200 && good == n, "every row has RPM and speed", fmt("%zu of %zu", good, n));

    carOn();
    runUntil(70);
    carOff();
    runUntil(75);
    LogFileInfo li[8];
    const size_t nl = driveLogList(li, 8);
    check(nl == 2 && !std::strcmp(li[1].name, "00002.tlg") && li[1].rows > 150, "the next drive: its own file",
          nl == 2 ? fmt("%s %u rows %.0f s", li[1].name, li[1].rows, li[1].seconds) : fmt("%zu files", nl));
    char path[32];
    check(!driveLogPath("../config.json", path, sizeof path) && !driveLogPath("00009.tlg", path, sizeof path),
          "only log files can be named");
    check(driveLogDelete("00001.tlg") && !simfs::files.count(simfs::logKey("/log/00001.tlg")), "deleted on request");
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/config.json"]) && (d["log_on"] | false), "the settings untouched");
    commonChecks();
}

/**
 * No holes in a drive's log, and few erases under it. The flash costs what it
 * cost on the car (simfs::timed), with 26 drives on it, 24 values at 10 Hz.
 * Every 4 KB written used to list every drive twice and walk every used block
 * of the partition four times: 0.4 to 1.6 s without a row, every five seconds
 * (the car's drives of 2026-12-02) - and two erases, some 45 CAN frames lost in
 * each. Now rows come at 10 Hz whatever is written, a write is one block; with
 * PSRAM the blocks wait for a standstill, a minute at most.
 */
static double s_stopFrom = 0, s_stopTo = 0;
static void scDriveLogNoHoles() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_max_kb":8000,"start_delay_s":0,
      "log_ids":[268,269,4097,273,260,261,262,263,264,265,266,267,270,271,272,274,275,276,277,278,279,280,281,282]})");
    simfs::logsBlank = false;
    std::string old(75 * 1024, '\0');
    std::memcpy(&old[0], "TLG1", 4);
    for (int i = 1; i <= 26; i++) simfs::files[simfs::logKey(fmt("/log/%05d.tlg", i))] = old;
    simfs::timed = true;
    s_stopFrom = 130; s_stopTo = 150;                    // 60 km/h but for 20 s at the lights
    sim::speedOverride = [](double t) { return t >= s_stopFrom && t < s_stopTo ? 0.0 : 60.0; };
    boot();
    const bool ps = memPsram();
    runUntil(20);
    const std::string path = simfs::logKey("/log/00027.tlg");
    const int e0 = simfs::logErases, w0 = simfs::walks, n0 = simfs::entries;
    const size_t at0 = simfs::files.count(path) ? simfs::files[path].size() : 0;
    // 40 s of driving, nothing older than a minute yet.
    runUntil(60);
    const int early = simfs::logErases - e0;
    check(simfs::walks == w0 && simfs::entries == n0, "a write counts nothing again",
          fmt("%d walks of the partition, %d files opened in 40 s", simfs::walks - w0, simfs::entries - n0));
    const size_t at1 = simfs::files.count(path) ? simfs::files[path].size() : 0;
    if (ps) check(early == 0 && at1 == at0, "moving: the blocks wait in PSRAM", fmt("%d erases", early));
    else    check(early >= 8 && early <= 11 && at1 - at0 > 30000, "one erase every 4 KB",
                  fmt("%d erases, %zu bytes", early, at1 - at0));
    // On to 130 s: the oldest rows are over a minute old, written as they get so.
    runUntil(129);
    const size_t at2 = simfs::files.count(path) ? simfs::files[path].size() : 0;
    const double heldS = (129 - 2) - at2 / 1000.0;        // 1,000 bytes a second, from about 2 s
    check(heldS > (ps ? 50 : 0) && heldS < (ps ? 70 : 8), "never more than a minute waits",
          fmt("%.0f s of rows not written", heldS));
    // At the lights: all of them out, a block at a time.
    runUntil(140);
    const size_t at3 = simfs::files[path].size();
    check((139 - 2) * 1000.0 - at3 < 9000, "standing: written out", fmt("%zu KB on the flash", at3 / 1024));
    runUntil(175);
    carOff();
    runUntil(182);
    const LogFile L = readLog(path);
    uint32_t worst = 0;
    for (size_t i = 1; i < L.t.size(); i++) worst = std::max(worst, L.t[i] - L.t[i - 1]);
    const double secs = L.t.empty() ? 0 : L.t.back() / 1000.0;
    check(L.ok && worst <= 190, "no hole in the log", fmt("the longest gap between two rows %u ms", worst));
    check(secs > 165 && std::fabs(L.rows.size() - secs * 10) < 15, "ten rows a second",
          fmt("%zu rows over %.1f s", L.rows.size(), secs));
    bool rising = true;
    for (size_t i = 1; i < L.t.size(); i++) rising &= L.t[i] > L.t[i - 1];
    check(rising, "every row once, in order");
    const int blocks = (int)(simfs::files[path].size() / 4090) + 1;
    check(simfs::logErases - e0 <= blocks + 3, "an erase a block, none to copy one",
          fmt("%d erases for %d blocks", simfs::logErases - e0, blocks));
    check(sim::flashLostAnswers == 0, "no answer lost to a write",
          fmt("%u CAN frames lost in %u erases", sim::flashLost, sim::flashStalls));
    sim::speedOverride = nullptr;
    commonChecks();
}

/** Rows waiting in memory reach the flash before a restart asked for from the
 *  portal, before a download, and the drive just begun is in the list. */
static void scDriveLogRestart() {
    storedConfig(R"({"log_on":true,"log_hz":10,"start_delay_s":0,"log_ids":[268,269,4097]})");
    sim::speedOverride = [](double) { return 60.0; };
    boot();
    runUntil(12);
    LogFileInfo li[4];
    size_t n = driveLogList(li, 4);
    const std::string path = simfs::logKey("/log/00001.tlg");
    check(n == 1 && li[0].recording && li[0].rows > 80 && li[0].cols == 3 && li[0].seconds > 8,
          "the drive being recorded is listed", fmt("%zu file(s), %u rows, %s", n, n ? li[0].rows : 0u,
          simfs::files.count(path) ? "on the flash" : "in memory"));
    driveLogFlush();
    LogFile L = readLog(path);
    check(L.ok && L.rows.size() > 80, "a download has every row", fmt("%zu rows", L.rows.size()));
    runUntil(25);
    masterBeforeRestart();
    L = readLog(path);
    check(L.ok && L.rows.size() > 210, "and so has a restart", fmt("%zu rows", L.rows.size()));
    check(driveLogDelete("00001.tlg") && !simfs::files.count(path), "deleted while recording");
    sim::speedOverride = nullptr;
    commonChecks();
}

/** The oldest drive cannot be deleted to make room - it is open, being
 *  downloaded from the portal: the next oldest goes instead, and the logger
 *  does not spin on the one it cannot delete. */
static void scDriveLogHeldFile() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_max_kb":64,
      "log_ids":[268,269,4097,273,260,261,262,263,264,265,266,267,270,271,272,274,275,276,277,278,279,280,281,282]})");
    std::string old(28 * 1024, '\0');
    std::memcpy(&old[0], "TLG1", 4);
    simfs::logsBlank = false;                     // the logs' partition, in use since an earlier drive
    simfs::files[simfs::logKey("/log/00001.tlg")] = old;
    simfs::files[simfs::logKey("/log/00002.tlg")] = old;
    simfs::held.insert(simfs::logKey("/log/00001.tlg"));
    boot();
    runUntil(35);
    DriveLogStatus st; driveLogStatus(st);
    check(simfs::files.count(simfs::logKey("/log/00001.tlg")) && !simfs::files.count(simfs::logKey("/log/00002.tlg")),
          "the next oldest made room, the open one kept");
    check(st.recording && !std::strcmp(st.file, "00003.tlg"), "still recording", st.note);
    // 28 KB that cannot go and the new drive reach the 64 KB cap: it stops,
    // and says why.
    runUntil(70);
    driveLogStatus(st);
    check(!st.recording && std::strstr(st.note, "log space full"), "full: stopped, not stuck", st.note);
    check(simfs::removes < 10, "no delete tried over and over", fmt("%d removes", simfs::removes));
    commonChecks();
}

/** The space it may use: the oldest drive goes to make room, and the settings
 *  always keep 128 KB of the partition - on a master still on the older
 *  partition table, whose logs share the settings partition. */
static void scDriveLogFull() {
    simfs::logsPartition = false;
    // 24 values: 100-byte rows, 1 KB a second.
    storedConfig(R"({"log_on":true,"log_hz":10,"log_max_kb":64,
      "log_ids":[268,269,4097,273,260,261,262,263,264,265,266,267,270,271,272,274,275,276,277,278,279,280,281,282]})");
    boot();
    runUntil(40);
    carOff(); runUntil(45);
    carOn();  runUntil(85);
    carOff(); runUntil(90);
    LogFileInfo li[8];
    size_t nl = driveLogList(li, 8);
    uint32_t total = 0;
    for (size_t i = 0; i < nl; i++) total += li[i].bytes;
    check(nl == 1 && !std::strcmp(li[0].name, "00002.tlg") && total <= 64 * 1024,
          "the first drive deleted to make room for the second", fmt("%zu files, %u bytes", nl, total));

    // A partition nearly full of something else: the logger stops, settings saves still work.
    simfs::totalBytes = simfs::usedBytes() + 140 * 1024;
    carOn();
    runUntil(180);
    DriveLogStatus st; driveLogStatus(st);
    check(std::strstr(st.note, "log space full") != nullptr, "stops when only the reserve is left", st.note);
    check(simfs::usedBytes() + 100 * 1024 <= simfs::totalBytes, "the reserve is still free",
          fmt("%zu KB free", (simfs::totalBytes - simfs::usedBytes()) / 1024));
    portalPost(R"({"oil_every_km":8000})");
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/config.json"]) && (d["oil_every_km"] | 0) == 8000,
          "a settings save still fits");
    commonChecks();
}

/* ───────────── the drive logs' own partition (the upper 8 MB) ───────────── */

static const char *LOG24 = R"({"log_on":true,"log_hz":20,"log_max_kb":8000,)"
    R"("log_ids":[268,269,4097,273,260,261,262,263,264,265,266,267,270,271,272,274,275,276,277,278,279,280,281,282]})";

static size_t logBytesOn(bool own) {
    size_t n = 0;
    const std::string pre = own ? simfs::logKey("/log/") : "/log/";
    for (const auto &kv : simfs::files)
        if (kv.first.compare(0, pre.size(), pre) == 0) n += kv.second.size();
    return n;
}

/**
 * With the new partition table the logs have the upper 8 MB to themselves: a
 * blank partition formatted once at the first boot, more than the 1200 KB the
 * settings partition ever allowed, and nothing of it on the settings
 * partition, which keeps its files, its size and its free space.
 */
static void scLogOwnPartition() {
    storedConfig(LOG24);                          // 24 values at 20 Hz: 2 KB a second
    simfs::files["/evlog.json"] = "[]";
    const size_t settingsBefore = simfs::usedBytes();
    boot();
    runUntil(5);
    DriveLogStatus st; driveLogStatus(st);
    check(st.own && st.partKb == 8192, "the logs are on their own 8 MB partition",
          fmt("own %d, %u KB", st.own, st.partKb));
    check(simfs::logsFormats == 1 && simfs::formats == 0,
          "the new partition formatted once, the settings partition never",
          fmt("%d / %d formats", simfs::logsFormats, simfs::formats));
    check(st.capKb == 8000, "all of log_max_kb may be used", fmt("%u KB", st.capKb));
    runUntil(760);                                // ~1.5 MB of one drive
    const size_t own = logBytesOn(true);
    check(own > 1200 * 1024, "more than the settings partition ever held (1200 KB)",
          fmt("%zu KB", own / 1024));
    check(logBytesOn(false) == 0, "nothing of it on the settings partition");
    driveLogStatus(st);
    check(st.recording && !st.note[0], "still recording", st.note);
    // The settings themselves grow as the learner saves (~20 KB); the logs add nothing.
    check(simfs::usedBytes() < settingsBefore + 64 * 1024, "the settings partition holds only the settings",
          fmt("%zu KB used of 1536, was %zu KB", simfs::usedBytes() / 1024, settingsBefore / 1024));
    portalPost(R"({"oil_every_km":8000})");
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/config.json"]) && (d["oil_every_km"] | 0) == 8000,
          "settings saves as before");
    LogFileInfo li[4];
    const size_t nl = driveLogList(li, 4);
    char path[32];
    std::string got;
    if (nl && driveLogPath(li[0].name, path, sizeof path)) {
        driveLogFlush();
        File f = driveLogOpen(path);
        char b[4096]; size_t n;
        while (f && (n = f.readBytes(b, sizeof b)) > 0) got.append(b, n);
    }
    check(nl == 1 && got.size() > 1200 * 1024 && got == simfs::files[simfs::logKey(std::string("/log/") + li[0].name)],
          "the portal's download reads it from there", fmt("%zu KB", got.size() / 1024));
    commonChecks();
}

/** The partition fills: the oldest drive goes, and LittleFS keeps room to work. */
static void scLogOwnFull() {
    storedConfig(LOG24);
    simfs::logsBytes = 600 * 1024;                // a small partition, to fill it in minutes
    boot();
    runUntil(200); carOff(); runUntil(205);       // ~400 KB
    carOn(); runUntil(400);                       // ~400 KB more: the first must go
    LogFileInfo li[8];
    const size_t nl = driveLogList(li, 8);
    check(nl == 1 && !std::strcmp(li[0].name, "00002.tlg"), "the oldest drive deleted to make room",
          fmt("%zu files, first %s", nl, nl ? li[0].name : "-"));
    check(simfs::usedBytesOf("@logs") + 16 * 1024 <= simfs::logsBytes, "LittleFS keeps working room",
          fmt("%zu of %zu KB", simfs::usedBytesOf("@logs") / 1024, simfs::logsBytes / 1024));
    commonChecks();
}

/** A master still on the older partition table (no "logs"): the logs stay on
 *  the settings partition, at most 1200 KB of it, whatever log_max_kb says. */
static void scLogOldTable() {
    simfs::logsPartition = false;
    storedConfig(LOG24);
    boot();
    runUntil(5);
    DriveLogStatus st; driveLogStatus(st);
    check(!st.own && st.capKb == 1200, "on the settings partition, 1200 KB at most",
          fmt("own %d, %u KB", st.own, st.capKb));
    check(simfs::logsFormats == 0 && simfs::formats == 0, "nothing formatted");
    runUntil(700);
    check(logBytesOn(false) <= 1200 * 1024 && logBytesOn(false) > 1000 * 1024, "the logs kept to 1200 KB",
          fmt("%zu KB", logBytesOn(false) / 1024));
    portalPost(R"({"oil_every_km":8000})");
    JsonDocument d;
    check(!deserializeJson(d, simfs::files["/config.json"]) && (d["oil_every_km"] | 0) == 8000,
          "a settings save still fits");
    commonChecks();
}

/** A drive file as the older firmware left it on the settings partition. */
static std::string oldDrive(size_t rows, uint8_t seed) {
    std::string d(16, '\0');
    std::memcpy(&d[0], "TLG1", 4);
    d[4] = 1; d[5] = 10; d[6] = 2;
    d += std::string("\x0c\x01\x0d\x01", 4);
    for (size_t r = 0; r < rows; r++)
        for (int k = 0; k < 12; k++) d += (char)(seed + r * 7 + k);
    return d;
}

/** The first boot with the new table: the drives on the settings partition
 *  are moved to the logs' own, byte for byte, and the numbering goes on. */
static void scLogMoveOld() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269]})");
    const std::string a = oldDrive(30000, 1), b = oldDrive(5000, 9);   // 352 KB and 59 KB
    simfs::files["/log/00004.tlg"] = a;
    simfs::files["/log/00007.tlg"] = b;
    const std::string cfg = simfs::files["/config.json"];
    boot();
    runUntil(2);                                  // the move is the logger's first act
    check(!simfs::files.count("/log/00004.tlg") && !simfs::files.count("/log/00007.tlg"),
          "gone from the settings partition");
    check(simfs::files[simfs::logKey("/log/00004.tlg")] == a && simfs::files[simfs::logKey("/log/00007.tlg")] == b,
          "on the logs partition, byte for byte");
    // (A file this short gains the firmware's own tables at boot - not the move's doing.)
    JsonDocument before, after;
    deserializeJson(before, cfg);
    deserializeJson(after, simfs::files["/config.json"]);
    check((after["log_on"] | false) && after["log_ids"].size() == 2 && after["log_ids"][1] == before["log_ids"][1],
          "the settings kept");
    runUntil(20);
    DriveLogStatus st; driveLogStatus(st);
    check(st.recording && !std::strcmp(st.file, "00008.tlg"), "the new drive numbered after them", st.file);
    LogFileInfo li[8];
    const size_t nl = driveLogList(li, 8);
    check(nl == 3 && !std::strcmp(li[0].name, "00004.tlg") && li[0].rows == 30000, "listed in the portal",
          fmt("%zu files, %s %u rows", nl, nl ? li[0].name : "-", nl ? li[0].rows : 0));
    commonChecks();
}

/** A move cut short by a power cut (the copy whole, the original not yet
 *  deleted): only the original goes - no second copy, nothing lost. */
static void scLogMoveCut() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269]})");
    const std::string a = oldDrive(3000, 3);
    simfs::logsBlank = false;
    simfs::files["/log/00002.tlg"] = a;
    simfs::files[simfs::logKey("/log/00002.tlg")] = a;
    boot();
    runUntil(10);
    check(!simfs::files.count("/log/00002.tlg") && simfs::files[simfs::logKey("/log/00002.tlg")] == a,
          "the original deleted, the copy kept as it was");
    check(simfs::logsFormats == 0, "the partition in use not formatted");
    commonChecks();
}

/** A copy that falls short (the flash refusing writes): the partial copy is
 *  removed and the original stays where it was. */
static void scLogMoveFails() {
    storedConfig(R"({"log_on":false})");
    const std::string a = oldDrive(30000, 5);
    simfs::files["/log/00001.tlg"] = a;
    simfs::writeBudget = 64 * 1024;               // the flash takes 64 KB, then nothing
    boot();
    runUntil(10);
    simfs::writeBudget = -1;
    check(simfs::files["/log/00001.tlg"] == a, "the original kept, unchanged");
    check(!simfs::files.count(simfs::logKey("/log/00001.tlg")), "no partial copy left");
}

/* ───────────── firmware update over the portal (FwUpdate) ───────────── */

/** A firmware image as a build makes one: the ESP32 magic byte first, and the
 *  master's mark somewhere inside (at @p markAt; npos = left out). */
static std::string fwImage(size_t bytes, size_t markAt) {
    std::string img(bytes, '\0');
    for (size_t i = 0; i < bytes; i++) img[i] = (char)(i * 131 + 7);
    img[0] = (char)0xE9;
    if (markAt != std::string::npos) {
        const char *m = "CANTELEMETRY-MASTER-FIRMWARE/1";
        std::memcpy(&img[markAt], m, std::strlen(m));
    }
    return img;
}
/** Send an image as the portal's upload does, in @p piece-byte pieces. */
static bool fwSend(const std::string &img, size_t piece, char *why, size_t cap) {
    if (!fwUpdateBegin(why, cap)) return false;
    for (size_t at = 0; at < img.size(); at += piece) {
        const size_t n = std::min(piece, img.size() - at);
        if (!fwUpdateWrite((const uint8_t *)img.data() + at, n, why, cap)) return false;
    }
    return fwUpdateEnd(why, cap);
}

/** Parked: the image goes in whole, its mark found even where two pieces
 *  meet, and the master is set to boot into it. Every write announced as a
 *  stall (the CAN interrupt is held off while flash is written). */
static void scFwUpdate() {
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    FwStatus fs; fwStatus(fs);
    check(fs.version && !std::strcmp(fs.slot, "app0") && !fs.trial && !fs.rolledBack && std::strlen(fs.build) == 16,
          "the portal says which firmware runs", fmt("%s, build %s, %s", fs.version, fs.build, fs.slot));
    const std::string img = fwImage(1100 * 1024, 1460 * 300 - 11);   // the mark across two pieces
    char why[96] = "";
    const bool ok = fwSend(img, 1460, why, sizeof why);
    check(ok && sim::otaSwitched && sim::otaImage == img, "written whole and switched to", why);
    check(!fwUpdateBusy(), "and finished");
    runUntil(20);
    check(!sim::sleepEntered && simBugs() == 0, "the car side carried on", fmt("%d", simBugs()));
    commonChecks();
}

/** Moving: refused before anything is written. */
static void scFwUpdateMoving() {
    sim::speedOverride = [](double) { return 60.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    check(!fwUpdateBegin(why, sizeof why) && !std::strcmp(why, "stop the car first"), "refused while moving", why);
    check(sim::otaBegins == 0 && sim::otaImage.empty(), "nothing written");
    commonChecks();
}

/** Not the master's firmware: a display's (no mark) or not an image at all -
 *  nothing switched, the running firmware stays. */
static void scFwUpdateWrongImage() {
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    const std::string display = fwImage(900 * 1024, std::string::npos);
    check(!fwSend(display, 1460, why, sizeof why) && std::strstr(why, "not the master's firmware"),
          "a display's firmware is refused at the end", why);
    check(!sim::otaSwitched && sim::otaAborted, "nothing switched, the slot's writing undone");
    std::string notImage = fwImage(400 * 1024, 5000);
    notImage[0] = 'P';                                   // a zip, a page - anything but an image
    check(!fwSend(notImage, 1460, why, sizeof why) && std::strstr(why, "not a firmware image"),
          "anything else is refused at the first piece", why);
    check(!sim::otaSwitched && !fwUpdateBusy(), "nothing switched");
    commonChecks();
}

/** An upload that stops coming (the phone left the Wi-Fi): given up after
 *  FW_STALL_MS, and the master sleeps as usual once the bus is quiet - not
 *  held awake by it for ever. */
static void scFwUpdateCut() {
    storedConfig(R"({"sleep_idle_s":20})");
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(10);
    char why[96] = "";
    const std::string img = fwImage(600 * 1024, 4000);
    check(fwUpdateBegin(why, sizeof why) &&
          fwUpdateWrite((const uint8_t *)img.data(), 64 * 1024, why, sizeof why), "an upload starts", why);
    carOff();
    runUntil(35);                                      // quiet 25 s: would sleep, but the upload holds it
    check(!sim::sleepEntered && fwUpdateBusy(), "no sleep in the middle of an upload");
    runUntil(50);
    check(!fwUpdateBusy() && sim::otaAborted && !sim::otaSwitched, "given up when nothing more came, nothing switched");
    runUntil(80);
    check(sim::sleepEntered, "then sleeps as usual");
}

/** A new firmware on trial: kept only after 30 s of running with the portal
 *  up - a crash before then boots the previous one (the bootloader's doing). */
static void scFwTrial() {
    sim::otaState = ESP_OTA_IMG_PENDING_VERIFY;
    boot();
    runUntil(20);
    FwStatus fs; fwStatus(fs);
    check(fs.trial && !sim::otaMarkedValid, "on trial for its first 30 s");
    check(logHas("new, on trial"), "and says so at boot");
    runUntil(40);
    fwStatus(fs);
    check(sim::otaMarkedValid && !fs.trial, "kept once it has run 30 s");
    commonChecks();
}

/** The trial is timed from the boot, not from the clock's zero: here the clock
 *  already reads 200 s when the firmware starts (QEMU's system timer runs on
 *  through a software restart; the board's restarts from 0 - this holds either
 *  way). It used to be kept at its first look. */
static void scFwTrialLateClock() {
    // Sleep off: its "quiet since" also counts from the clock's zero (right on
    // the board, where every reset restarts the clock), and it would sleep at once.
    storedConfig(R"({"sleep_enabled":false})");
    sim::otaState = ESP_OTA_IMG_PENDING_VERIFY;
    simrtos::sleepUs(200ULL * 1000 * 1000);
    boot();
    runUntil(20);
    FwStatus fs; fwStatus(fs);
    check(fs.trial && !sim::otaMarkedValid, "still on trial 20 s after the boot, the clock at 220 s");
    runUntil(40);
    fwStatus(fs);
    check(sim::otaMarkedValid && !fs.trial, "kept once it has run 30 s");
    commonChecks();
}

/** On trial and the car goes off: confirmed before deep sleep (a wake is a
 *  reset, which would go back to the previous firmware). */
static void scFwTrialSleep() {
    storedConfig(R"({"sleep_idle_s":10})");
    sim::otaState = ESP_OTA_IMG_PENDING_VERIFY;
    boot();
    runUntil(5);
    carOff();
    runUntil(40);
    check(sim::sleepEntered && sim::otaMarkedValid, "kept before it slept");
}

/** Flashed over USB (no trial) or rolled back: nothing to confirm; a
 *  rollback is reported. */
static void scFwRolledBack() {
    sim::otaLastInvalid = true;
    boot();
    runUntil(40);
    FwStatus fs; fwStatus(fs);
    check(fs.rolledBack && logHas("did not run properly"), "the rollback is reported");
    check(!sim::otaMarkedValid, "nothing on trial, nothing confirmed");
    commonChecks();
}

/** The sleep check read the clock, then the time of the last frame. A frame
 *  stamped in between - the receive task runs on the other core, or the check
 *  is preempted - is newer than "now", the difference wraps to 49 days, and the
 *  master slept on a busy bus (QEMU, a real 40-minute Subaru drive, 2026-11-17:
 *  "bus quiet for 90 s - sleeping" at 1,100 frames a second). Here every clock
 *  reading of the housekeeping task is followed by 2 ms of the other tasks. */
static void scSleepBusyBusRace() {
    boot();
    simrtos::g_afterMillis = [] {
        static bool inside = false;
        if (inside || simrtos::g_criticalDepth || std::strcmp(simrtos::currentName(), "housekeep")) return;
        inside = true;
        simrtos::sleepUs(2000);
        inside = false;
    };
    runUntil(150);
    const bool slept = sim::sleepEntered;
    simrtos::g_afterMillis = nullptr;
    check(!slept, "no sleep while the car is on", slept ? fmt("slept at %.1f s", tNow()) : "");
    carOff();
    const double off = tNow();
    runUntil(off + 120);
    check(sim::sleepEntered && tNow() >= off + 89, "asleep 90 s after the car went off",
          fmt("%.1f s after", tNow() - off));
}

/**
 * The same race on the values themselves: every clock reading outside a
 * critical section, by any task but the receiver's, is followed by 2 ms of the
 * others - frames stamped after it. The G the car broadcasts must never give
 * way to the one derived from the speed, nor a value the bus carries be missing
 * from the radio, from a drive's log, or read as weeks old.
 */
static void scStampRaces() {
    vdc.enabled = true;
    vdc.yawDegS = 6;
    storedConfig(R"({"start_delay_s":0,"log_on":true,"log_hz":20,"log_ids":[4109,4108,4110],"signals":[
      {"name":"Yaw","can_id":212,"start":0,"len":16,"be":false,"signed":true,"scale":0.01,"offset":0,"metric":4110,"mode":1},
      {"name":"Lat G","can_id":212,"start":16,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4108,"mode":1},
      {"name":"Lon G","can_id":212,"start":32,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4109,"mode":1}]})");
    boot();
    runUntil(8);
    simrtos::g_afterMillis = [] {
        static bool inside = false;
        const char *t = simrtos::currentName();
        if (inside || simrtos::g_criticalDepth || (std::strcmp(t, "broadcast") && std::strcmp(t, "drivelog") &&
                                                   std::strcmp(t, "obd_poll") && std::strcmp(t, "ssm2"))) return;
        inside = true;
        simrtos::sleepUs(2000);
        inside = false;
    };
    int derived = 0, old = 0, gone = 0, looks = 0;
    double worstRadio = 0;
    while (tNow() < 60) {
        loop();
        looks++;
        for (uint16_t id : {METRIC_ID_LAT_ACCEL, METRIC_ID_LON_ACCEL, METRIC_ID_YAW_RATE}) {
            float v; uint32_t age; uint8_t src;
            if (!metricLookup(id, v, age, src)) { gone++; continue; }
            derived += src != SRC_RAW;
            old     += age > 1000;
            if (const sim::Shown *s = shown(id))
                worstRadio = std::max(worstRadio, (simrtos::nowUs() - s->tUs) / 1e3);
        }
    }
    simrtos::g_afterMillis = nullptr;
    check(looks > 1000 && derived == 0 && gone == 0, "the broadcast G never gives way to the derived one",
          fmt("%d of %d readings", derived, looks * 3));
    check(old == 0, "none read as old", fmt("%d", old));
    check(worstRadio < 500, "none missing from the radio", fmt("%.0f ms at the most", worstRadio));
    carOff();
    runUntil(66);
    const LogFile L = readLog(simfs::logKey("/log/00001.tlg"));
    size_t nan = 0, n = 0;
    for (size_t i = 0; i < L.rows.size(); i++)
        if (L.t[i] > 9000) { n++; nan += std::isnan(L.rows[i][0]) || std::isnan(L.rows[i][1]) || std::isnan(L.rows[i][2]); }
    check(n > 500 && nan == 0, "none missing from the drive's log", fmt("%zu of %zu rows", nan, n));
    commonChecks();
}

struct Scenario { const char *name; void (*fn)(); double budgetS; };
/* ───────────── body values: flashing, positions, derived ───────────── */

/** A signal on the simulated body frame 0x3D1, as the portal saves one. */
static std::string bodySig(uint16_t metric, int start, int len, const char *map = nullptr) {
    return fmt(R"({"can_id":%u,"ext":false,"start":%d,"len":%d,"be":false,"signed":false,"scale":1,)"
               R"("offset":0,"metric":%u,"mode":1,"ref":0,"learned":false,"name":"t%s%s})",
               0x3D1u, start, len, (unsigned)metric, map ? "\",\"map\":" : "\"", map ? map : "");
}
static std::string sigFile(std::initializer_list<std::string> sigs) {
    std::string a;                         // (not fmt: its buffer is 256 bytes)
    for (const auto &x : sigs) a += (a.empty() ? "" : ",") + x;
    return "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) + ",\"signals\":[" + a + "]}";
}
/** A metric the displays show now (fresh), and what it reads. */
static bool shownNow(uint16_t id, double &v) {
    const sim::Shown *s = shown(id);
    if (!s || (simrtos::nowUs() - s->tUs) / 1e3 >= 1500) return false;
    v = s->value;
    return true;
}

/**
 * Teach by doing needs a flashing turn signal's flashes counted: on for only
 * part of the ON step, it never looks like a switch. The census counts every
 * flip of every bit, frame by frame - whatever rate the phone polls at.
 */
static void scTeachFlips() {
    body.enabled = true;
    boot();
    uint8_t a[64], b[64], c[64], d[64];
    runUntil(3);
    check(masterCensusEdges(0x3D1, false, a), "the body frame is in the census");
    runUntil(7);                                         // OFF, 4 s
    masterCensusEdges(0x3D1, false, b);
    body.turnLeft = true;                                // ON, 4 s: the lamp flashes
    runUntil(11);
    masterCensusEdges(0x3D1, false, c);
    body.turnLeft = false;                               // OFF again
    runUntil(15);
    masterCensusEdges(0x3D1, false, d);
    const auto fl = [](const uint8_t *x, const uint8_t *y, int bit) { return (uint8_t)(y[bit] - x[bit]); };
    check(fl(a, b, 16) == 0, "the lamp's bit: no flips while off", fmt("%u", fl(a, b, 16)));
    // Lit at once, then every 350 ms: 12 flips in 4 s.
    check(fl(b, c, 16) >= 11 && fl(b, c, 16) <= 13, "12 flips while it flashed for 4 s",
          fmt("%u", fl(b, c, 16)));
    check(fl(c, d, 16) <= 1, "at most one (going dark) after it", fmt("%u", fl(c, d, 16)));
    check(fl(b, c, 56) >= 70, "the rolling counter's low bit flips every frame", fmt("%u", fl(b, c, 56)));
    int lever = 0;
    for (int bit = 0; bit < 8; bit++) lever += fl(a, d, bit);
    check(lever == 0, "the lever byte never moved", fmt("%d", lever));
    uint8_t none[64];
    check(!masterCensusEdges(0x7FF, false, none), "an identifier never heard has no counters");
    commonChecks();
}

/**
 * A value table: a gear lever field, each raw code publishing its letter; a
 * code not in the table (the lever between positions, or in one never
 * taught) publishes nothing. Malformed pairs in the file are dropped.
 */
static void scSignalTable() {
    body.enabled = true;
    simfs::files["/config.json"] = sigFile({
        bodySig(METRIC_ID_GEAR_LEVER, 4, 3, "[[0,80],[1,82],[2,78],[4,68]]"),
        bodySig(METRIC_ID_CUSTOM_1, 0, 4, R"([[16,1],[1,1],[1,2],"x",[2],[3,40000],[5,-7]])")});
    boot();
    Cfg.lock();
    const RtSignal lev = Cfg.signals.size() > 0 ? Cfg.signals[0] : RtSignal{};
    const RtSignal bad = Cfg.signals.size() > 1 ? Cfg.signals[1] : RtSignal{};
    Cfg.unlock();
    check(lev.nMap == 4 && lev.mapRaw[3] == 4 && lev.mapVal[3] == 'D', "the lever's table is read",
          fmt("%u entries", lev.nMap));
    check(bad.nMap == 2 && bad.mapRaw[0] == 1 && bad.mapVal[0] == 1 && bad.mapRaw[1] == 5 && bad.mapVal[1] == -7,
          "out of range, duplicate and malformed pairs are dropped", fmt("%u entries", bad.nMap));

    const char *seq = "PRND";
    for (int i = 0; i < 4; i++) {
        body.lever = seq[i];
        runUntil(2.0 + 1.5 * i);
        double v = 0;
        bool ok = false;
        v = -1;
        ok = shownNow(METRIC_ID_GEAR_LEVER, v);
        check(ok && v == seq[i], fmt("lever in %c: the displays read '%c'", seq[i], seq[i]).c_str(),
              fmt("%.0f", v));
    }
    body.lever = 'M';                                    // code 7: not in the table
    runUntil(10);
    double v = 0;
    check(!shownNow(METRIC_ID_GEAR_LEVER, v), "a position not in the table publishes nothing (it goes stale)",
          fmt("%.0f", v));
    check(!shown(METRIC_ID_CUSTOM_1), "a raw value never in its table is never published");

    // Saved as it was read: the table goes back into the file.
    JsonDocument doc;
    Cfg.toJson(doc);
    std::string m0, m1;
    serializeJson(doc["signals"][0]["map"], m0);
    serializeJson(doc["signals"][1]["map"], m1);
    check(m0 == "[[0,80],[1,82],[2,78],[4,68]]", "the table is saved", m0);
    check(m1 == "[[1,1],[5,-7]]", "only the valid pairs are saved", m1);
    commonChecks();
}

/** A bit-combination signal on the body frame, as the portal saves one. */
static std::string bodySigBits(uint16_t metric, const char *bits, const char *map) {
    return std::string(R"({"can_id":977,"ext":false,"start":0,"len":1,"be":false,"signed":false,)"
                       R"("scale":1,"offset":0,"metric":)") + std::to_string(metric) +
           R"(,"mode":1,"ref":0,"learned":false,"name":"t","bits":)" + bits + R"(,"map":)" + map + "}";
}

/**
 * The gear lever as a combination of bits scattered over three bytes (P bit
 * 24, D bit 30, N bit 39 held low only in N, R bit 42), with a bit beside
 * them (27) that flips every 1.5 s on its own: every position reads from
 * exactly its bits, whatever the neighbour does. Bit lists that cannot be
 * decoded as saved drop their signal.
 */
static void scSignalBits() {
    body.enabled = true;
    // Code bit i = bits[i]: P 24+39 = 0b0011, R 39+42 = 0b0110, N none, D 39+30 = 0b1010.
    simfs::files["/config.json"] = sigFile({
        bodySigBits(METRIC_ID_GEAR_LEVER, "[24,39,42,30]", "[[3,80],[6,82],[0,78],[10,68]]"),
        bodySigBits(METRIC_ID_CUSTOM_1, "[5,5]", "[[0,1]]"),      // a bit twice
        bodySigBits(METRIC_ID_CUSTOM_2, "[64]", "[[0,1]]"),       // no such bit
        bodySigBits(METRIC_ID_CUSTOM_3, "[]", "[[0,1]]")});       // no bits
    boot();
    Cfg.lock();
    const size_t n = Cfg.signals.size();
    const RtSignal lev = n ? Cfg.signals[0] : RtSignal{};
    Cfg.unlock();
    check(n == 1, "bit lists that cannot be decoded as saved drop their signal", fmt("%zu kept", n));
    check(lev.nBits == 4 && lev.bitList[0] == 24 && lev.bitList[3] == 30 && lev.nMap == 4,
          "the combination and its table are read", fmt("%u bits, %u entries", lev.nBits, lev.nMap));
    const char *seq = "PRNDNRP";
    double v = 0;
    bool ok = false;
    for (int i = 0; seq[i]; i++) {                      // 7 x 1.5 s: the neighbour flips throughout
        body.lever = seq[i];
        runUntil(2.0 + 1.5 * i);
        v = -1;
        ok = shownNow(METRIC_ID_GEAR_LEVER, v);
        check(ok && v == seq[i], fmt("lever in %c reads '%c'", seq[i], seq[i]).c_str(), fmt("%.0f", v));
    }
    body.lever = 'M';                                   // only N's bit set: a code not in the table
    runUntil(16);
    ok = shownNow(METRIC_ID_GEAR_LEVER, v);
    check(!ok, "a position not taught publishes nothing");

    JsonDocument doc;
    Cfg.toJson(doc);
    std::string bits, map;
    serializeJson(doc["signals"][0]["bits"], bits);
    serializeJson(doc["signals"][0]["map"], map);
    check(bits == "[24,39,42,30]" && map == "[[3,80],[6,82],[0,78],[10,68]]", "saved as it was read",
          bits + " " + map);
    commonChecks();
}

/**
 * A car that sends one flasher for both sides (body frame bit 17) and the side
 * as a bit of its own (bit 18, set for the right): the portal teaches each
 * side as that flasher while the side bit says so - a two-bit combination
 * with a table, every code in it. The left lamp flashes on the displays with
 * the left indicator and stays dark with the right, and the other way round.
 */
static void scTurnGated() {
    body.enabled = true;
    simfs::files["/config.json"] = sigFile({
        bodySigBits(METRIC_ID_TURN_LEFT, "[17,18]", "[[0,0],[1,1],[2,0],[3,0]]"),
        bodySigBits(METRIC_ID_TURN_RIGHT, "[17,18]", "[[0,0],[1,0],[2,0],[3,1]]")});
    boot();
    runUntil(3);
    // Sampled every 50 ms through 4 s: how often each lamp was shown lit, dark or not at all.
    const auto watch = [](double from) {
        struct { int litL = 0, darkL = 0, litR = 0, darkR = 0, gone = 0; } c;
        for (int i = 0; i < 80; i++) {
            runUntil(from + 0.05 * i);
            double l = -1, r = -1;
            const bool sl = shownNow(METRIC_ID_TURN_LEFT, l), sr = shownNow(METRIC_ID_TURN_RIGHT, r);
            if (!sl || !sr) { c.gone++; continue; }
            (l > 0.5 ? c.litL : c.darkL)++;
            (r > 0.5 ? c.litR : c.darkR)++;
        }
        return c;
    };
    auto off = watch(tNow());
    check(off.litL == 0 && off.litR == 0 && off.gone == 0, "off: both lamps shown, both dark",
          fmt("lit %d/%d, not shown %d", off.litL, off.litR, off.gone));
    body.turnLeft = true;
    auto left = watch(tNow() + 0.1);
    check(left.litL >= 30 && left.darkL >= 30, "left on: the left lamp flashes", fmt("lit %d dark %d", left.litL, left.darkL));
    check(left.litR == 0, "...and the right stays dark", fmt("lit %d", left.litR));
    body.turnLeft = false;
    runUntil(tNow() + 1);
    body.turnRight = true;
    auto right = watch(tNow() + 0.1);
    check(right.litR >= 30 && right.darkR >= 30, "right on: the right lamp flashes", fmt("lit %d dark %d", right.litR, right.darkR));
    check(right.litL == 0, "...and the left stays dark", fmt("lit %d", right.litL));
    body.turnRight = false;
    commonChecks();
}

/**
 * A lever taught with a bit that is not its own (as on the car on 2026-09-30:
 * eight bits, some of which only changed with the lever that day). Here it is
 * the front left door (bit 8), shut while it was taught: with the door open,
 * an exact match finds no position at all, and the displays keep the old
 * letter until it goes stale. A code one bit from exactly one position reads
 * as that position; one equally near several (between positions) stays
 * unknown.
 */
static void scLeverTolerant() {
    body.enabled = true;
    // Code bit i = bits[i], door shut: P 3, R 6, N 0, D 10.
    simfs::files["/config.json"] = sigFile({
        bodySigBits(METRIC_ID_GEAR_LEVER, "[24,39,42,30,8]", "[[3,80],[6,82],[0,78],[10,68]]")});
    boot();
    runUntil(2);
    body.doors = 0x01;                                   // the door opens and stays open
    const char *seq = "RNDP";
    int reads = 0, right = 0, wrong = 0;
    for (int i = 0; seq[i]; i++) {
        body.lever = seq[i];
        const double t0 = tNow();
        for (double t = t0 + 0.3; t < t0 + 4; t += 0.1) {
            runUntil(t);
            double v = -1;
            reads++;
            if (!shownNow(METRIC_ID_GEAR_LEVER, v)) continue;
            if (v == seq[i]) right++; else wrong++;
        }
    }
    check(wrong == 0, "never the wrong letter", fmt("%d wrong", wrong));
    check(right == reads, "with the door open, every position still reads", fmt("%d of %d", right, reads));
    body.lever = 'M';                                    // only N's bit set: as near every position as any other
    runUntil(tNow() + 4);
    double v = -1;
    const bool shownM = shownNow(METRIC_ID_GEAR_LEVER, v);
    check(!shownM, "a code equally near several positions publishes nothing", fmt("%.0f", v));
    commonChecks();
}

/** The learner's state for one value (LS_*), or -1 while it has no slot. */
static int learnState(uint16_t metric) {
    std::vector<LearnView> lv(128);
    const size_t n = learnerStatus(lv.data(), 128);
    for (size_t i = 0; i < n; i++) if (lv[i].metric == metric) return lv[i].state;
    return -1;
}
/** The signal that feeds @p metric, whatever its mode. */
static SigInfo signalFor(uint16_t metric, uint32_t canId = 0) {
    Cfg.lock();
    SigInfo r = {false, {}};
    for (const auto &s : Cfg.signals)
        if (s.metricId == metric && (!canId || s.canId == canId)) { r = {true, s}; break; }
    Cfg.unlock();
    return r;
}

/**
 * A candidate that is right some of the time. The verifier promotes one that
 * disagrees no more than one time in eleven, and rejected one that disagreed
 * two times in three - and in between did neither, for ever: the value stayed
 * "confirming", was requested for ever, and the learner, which waits for the
 * verdict, never looked at another field for it. Two such candidates sat in
 * the car's settings on 2026-11-14; this is one of them, the battery voltage
 * proposed from a byte that hardly moves: within its 0.12 V of the ECU's
 * figure four times in ten. Given six times the comparisons a good signal
 * needs, more than one disagreement in eleven is now a rejection.
 */
static void scCandidateJudged() {
    // (The voltage is the only PID here, asked for every 200 ms: its readings
    // then follow each other closely enough to be compared on any firmware.)
    simfs::files["/config.json"] =                  // (not fmt: its buffer is 256 bytes)
        "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
        R"(,"diag_mode":2,"pids":[{"pid":66,"enabled":true,"period":200}],"signals":[{"can_id":561,"ext":false,)"
        R"("start":40,"len":8,"be":false,"signed":false,"scale":0.04235,"offset":11.00845,"metric":322,"mode":2,)"
        R"("ref":322,"learned":true,"vtol":0.12,"vsp":0.6,"name":"learned 0142"}]})";
    boot();
    runUntil(300);
    const SigInfo bv = signalFor(METRIC_ID_BATT_VOLTAGE);
    check(!bv.found, "the candidate is judged, not left confirming for ever",
          bv.found ? fmt("still there, mode %u", bv.s.mode) : "");
    bool rejected = false;
    for (const auto &l : sim::logLines) rejected |= l.find("'learned 0142' (0x231) REJECTED") != std::string::npos;
    check(rejected, "rejected: it disagreed too often ever to be verified");
    double v = 0;
    const bool shown = shownNow(METRIC_ID_BATT_VOLTAGE, v);
    check(shown && std::fabs(v - (14.1 + 0.2 * std::sin(tNow()))) < 0.15 && sourceOf(METRIC_ID_BATT_VOLTAGE) == SRC_OBD,
          "the voltage on the displays is the ECU's", fmt("%.2f V, source %d", v, sourceOf(METRIC_ID_BATT_VOLTAGE)));
    commonChecks("REJECTED");
}

/**
 * A value asked for once a second. The verifier compares each reading of the
 * ECU's figure with the frame, once the next reading has shown the value held
 * still - and gave up on a reading after 600 ms. Coolant, intake air and oil
 * temperature are asked for every second, fuel level every two: their
 * readings never met, no comparison was ever made, and a correct candidate
 * for any of them stayed "confirming" for ever. The only way to such a value
 * was "Listen now" - which takes the best match unchecked, and is how the
 * car came by an intake temperature read from the coolant byte. Here the
 * coolant is proposed from the right byte with the right scale.
 */
static void scVerifySlowValue() {
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2,"signals":[{"can_id":864,"ext":false,)"
        R"("start":24,"len":8,"be":false,"signed":false,"scale":1,"offset":-40,"metric":261,"mode":2,)"
        R"("ref":261,"learned":true,"name":"learned 0105"}]})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(120);
    const AskGaps g = askGaps(0x05, 5, 60);
    check(g.meanMs > 700, "the coolant is asked for about once a second", fmt("every %.0f ms", g.meanMs));
    const SigInfo c = signalFor(METRIC_ID_COOLANT_TEMP);
    check(c.found && c.s.mode == SIG_VERIFIED, "a correct candidate for it is verified", c.found ? sigStr(c) : "gone");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 1.5, info) && sourceOf(METRIC_ID_COOLANT_TEMP) == SRC_RAW,
          "and the displays read it from the bus", info);
    check(txCount([](const twai_message_t &m) { return isObd(m, 0x05); }, 100, 120) <= 1,
          "no longer requested (a re-check at most)");
    commonChecks();
}

/**
 * A learned signal that was right when it was confirmed and is wrong now. The
 * car's intake temperature was matched to the coolant byte: during a warm-up
 * the two rise together, and the match was confirmed - then the car got
 * moving, the intake air cooled, and the displays and the drive log went on
 * showing a figure that followed the coolant. Once a value is read from the
 * bus its requests stop, and nothing ever compared it with the ECU again.
 * Now each learned signal in use is checked against the ECU every
 * learn_recheck_s (30 s) - one request - and four disagreements in a row put
 * the value back on requests and the field out of the running for it.
 */
static void scLearnRecheck() {
    ecu.coolantCycle = true;
    ecu.iatWithCoolantS = 60;            // follows the coolant for a minute, then falls to 25 C
    simfs::files["/config.json"] = "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
        R"(,"diag_mode":2,"signals":[)"
        R"({"can_id":864,"ext":false,"start":24,"len":8,"be":false,"signed":false,"scale":1,"offset":-40,)"
        R"("metric":261,"mode":3,"ref":261,"learned":true,"vtol":1.02,"vsp":5,"name":"learned 0105"},)"
        R"({"can_id":864,"ext":false,"start":24,"len":8,"be":false,"signed":false,"scale":0.4,"offset":-9,)"
        R"("metric":271,"mode":3,"ref":271,"learned":true,"vtol":0.8,"vsp":4,"name":"learned 010F"}]})";
    boot();
    runUntil(420);
    double v = 0;
    const bool shown = shownNow(METRIC_ID_IAT, v);
    check(shown && std::fabs(v - sim::iatNow()) <= 1.5, "the intake temperature on the displays is the ECU's again",
          fmt("shown %.1f, the ECU's %.1f", v, sim::iatNow()));
    check(sourceOf(METRIC_ID_IAT) == SRC_OBD, "...requested again", fmt("source %d", sourceOf(METRIC_ID_IAT)));
    const SigInfo iat = signalFor(METRIC_ID_IAT, 0x360);
    check(!iat.found, "the field that followed the coolant no longer stands for it", iat.found ? sigStr(iat) : "");
    bool told = false;
    for (const auto &l : sim::logLines) told |= l.find("'learned 010F' (0x360) no longer agrees with the ECU") != std::string::npos;
    check(told, "and the log says why");
    const SigInfo clt = signalFor(METRIC_ID_COOLANT_TEMP, 0x360);
    check(clt.found && clt.s.mode == SIG_VERIFIED, "the coolant, right all along, stays read from the bus", clt.found ? sigStr(clt) : "gone");
    const uint64_t asked = txCount([](const twai_message_t &m) { return isObd(m, 0x05); }, 100, 420);
    check(asked >= 6 && asked <= 14, "checked against the ECU about every 30 s - one request each time",
          fmt("%llu requests for it in 320 s", (unsigned long long)asked));
    commonChecks();
}

/**
 * The re-check is the owner's to set: learn_recheck_s in the portal (Advanced,
 * Learning) - 0 switches it off, any interval up to an hour applies at once,
 * without a restart, and is saved. With it off, nothing covered is asked for
 * again, as before the re-check existed.
 */
static void scLearnRecheckSetting() {
    simfs::files["/config.json"] = "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
        R"(,"diag_mode":2,"learn_recheck_s":0,"signals":[)"
        R"({"can_id":864,"ext":false,"start":24,"len":8,"be":false,"signed":false,"scale":1,"offset":-40,)"
        R"("metric":261,"mode":3,"ref":261,"learned":true,"vtol":1.02,"vsp":5,"name":"learned 0105"}]})";
    boot();
    auto asks = [](double a, double b) { return txCount([](const twai_message_t &m) { return isObd(m, 0x05); }, a, b); };
    runUntil(200);
    check(Cfg.learnRecheckS == 0, "0 is kept as off", fmt("%u", Cfg.learnRecheckS));
    check(asks(20, 200) == 0, "off: the coolant, read from the bus, is never asked for",
          fmt("%llu requests in 180 s", (unsigned long long)asks(20, 200)));
    portalPost(R"({"learn_recheck_s":60})");             // changed in the portal, no restart
    runUntil(445);
    const uint64_t n = asks(205, 445);
    check(n >= 3 && n <= 5, "60 s: asked about once a minute, at once", fmt("%llu requests in 240 s", (unsigned long long)n));
    JsonDocument saved;
    deserializeJson(saved, simfs::files["/config.json"]);
    check((saved["learn_recheck_s"] | -1) == 60, "and saved", fmt("%d", saved["learn_recheck_s"] | -1));
    portalPost(R"({"learn_recheck_s":99999})");
    check(Cfg.learnRecheckS == 3600, "an interval past an hour is held to an hour", fmt("%u", Cfg.learnRecheckS));
    const SigInfo c = signalFor(METRIC_ID_COOLANT_TEMP, 0x360);
    check(c.found && c.s.mode == SIG_VERIFIED, "the coolant, right, stays read from the bus", c.found ? sigStr(c) : "gone");
    commonChecks();
}

/**
 * A field rejected for a value is remembered across a restart. The learner
 * kept its rejections in memory only, and the rejected row was dropped from
 * the settings the moment it was read: after the next power cycle the same
 * field could be proposed again, and confirmed again by the same coincidence.
 * The rejections are saved now (learn_excl). Here the owner has rejected the
 * coolant byte for the coolant; "Restart learning" clears the learner's
 * memory as a power cycle does.
 */
static void scLearnExclKept() {
    ecu.coolantCycle = true;
    simfs::files["/config.json"] = "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
        R"(,"diag_mode":2,"signals":[)"
        R"({"can_id":864,"ext":false,"start":24,"len":8,"be":false,"signed":false,"scale":1,"offset":-40,)"
        R"("metric":261,"mode":4,"ref":261,"learned":true,"vtol":1.02,"vsp":5,"name":"learned 0105"}]})";
    boot();
    runUntil(30);
    JsonDocument saved;
    deserializeJson(saved, simfs::files["/config.json"]);
    bool kept = false;
    for (JsonVariantConst e : saved["learn_excl"].as<JsonArrayConst>())
        kept |= (e[0] | 0) == 0x360 && (e[1] | -1) == 24 && (e[2] | 0) == 8 && (e[4] | 0) == METRIC_ID_COOLANT_TEMP;
    check(kept, "the rejection is saved with the settings");
    learnerReset();                      // the learner's memory gone, as after a power cycle
    runUntil(500);
    const SigInfo c = signalFor(METRIC_ID_COOLANT_TEMP, 0x360);
    check(!c.found, "the rejected field is not proposed again", c.found ? sigStr(c) : "");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 1.5, info) && sourceOf(METRIC_ID_COOLANT_TEMP) == SRC_OBD,
          "the coolant is requested instead", info);
    learnerForget();                     // "Forget learned values" starts everything over
    runUntil(520);
    JsonDocument after;
    deserializeJson(after, simfs::files["/config.json"]);
    check(after["learn_excl"].size() == 0, "and \"Forget learned values\" forgets the rejections too",
          fmt("%u left", (unsigned)after["learn_excl"].size()));
    commonChecks();
}

/**
 * A learned signal switched off by hand. The learner took only signals in
 * use, being confirmed or rejected into account: one switched off in the
 * portal was invisible to it, and it learned the same field again - a second
 * row, confirmed and in use, undoing the owner's choice. A learned row that
 * is switched off now keeps the learner off that field for that value; the
 * row stays as it is, to be switched on again.
 */
static void scLearnOffRespected() {
    simfs::files["/config.json"] = "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
        R"(,"diag_mode":2,"signals":[{"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,)"
        R"("scale":0.25,"offset":0,"metric":268,"mode":0,"ref":268,"learned":true,"vtol":100,"vsp":500,"name":"learned 010C"}]})";
    boot();
    runUntil(150);
    size_t rows = 0, inUse = 0;
    Cfg.lock();
    for (const auto &sg : Cfg.signals)
        if (sg.metricId == METRIC_ID_RPM) { rows++; inUse += sg.publishes() || sg.mode == SIG_AUTO; }
    Cfg.unlock();
    check(rows == 1 && inUse == 0, "engine speed is not learned again on the field switched off",
          fmt("%zu rows, %zu in use or being confirmed", rows, inUse));
    check(sourceOf(METRIC_ID_RPM) == SRC_OBD, "it is requested, as chosen", fmt("source %d", sourceOf(METRIC_ID_RPM)));
    const SigInfo spd = learnedFor(METRIC_ID_SPEED);
    check(spd.found && spd.s.mode == SIG_VERIFIED, "other values are learned as before (road speed)", sigStr(spd));
    commonChecks();
}

/**
 * A value carried in a frame sent once a second - the car's MAF and fuel
 * level are in 0x705. The learner pairs each reading of the ECU's figure with
 * the frame as last received, and that could be a second older than the
 * reading: every change of the value scattered the fit, the right field
 * reached 87-91 % at best, and it was thrown out with the fields that match
 * nothing - the MAF was "not found" there (the car got it with "Listen now",
 * unchecked). A reading is now paired only with a frame that arrived after
 * the value settled at that level.
 */
static void scLearnSlowFrame() {
    ecu.maf705 = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(240);
    const SigInfo c = signalFor(METRIC_ID_MAF);
    check(c.found && c.s.canId == 0x705 && c.s.startBit == 24 && c.s.bitLength == 16 && !c.s.bigEndian &&
          std::fabs(c.s.scale - 0.005) < 0.0001, "the MAF is found in the once-a-second frame", c.found ? sigStr(c) : "not found");
    check(c.found && c.s.mode == SIG_VERIFIED, "...and confirmed", c.found ? fmt("mode %u", c.s.mode) : "");
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.mode == SIG_VERIFIED && rpm.s.canId == 0x231, "values in fast frames are learned as before", sigStr(rpm));
    commonChecks();
}

/**
 * The right field, first fitted wrongly. "Listen now" takes the best match
 * after ten samples, and a scale fitted from ten samples can be well out. A
 * rejected field used never to be proposed for that value again, whatever a
 * later fit said - so the value was requested for ever, although the car
 * broadcasts it. Rejected once, a field may now be proposed again with a
 * different scale; twice, or put back to requests by the user, and it is left
 * alone. Here engine speed sits in the settings with a scale 8 % out.
 */
static void scCandidateSecondLook() {
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2,"signals":[{"can_id":561,"ext":false,)"
        R"("start":16,"len":16,"be":false,"signed":false,"scale":0.27,"offset":0,"metric":268,"mode":2,)"
        R"("ref":268,"learned":true,"name":"learned 010C"}]})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(200);
    bool rejected = false;
    for (const auto &l : sim::logLines) rejected |= l.find("'learned 010C' (0x231) REJECTED") != std::string::npos;
    check(rejected, "the wrong scale is rejected");
    const SigInfo rpm = signalFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.mode == SIG_VERIFIED && rpm.s.canId == 0x231 && rpm.s.startBit == 16 &&
          rpm.s.bitLength == 16 && std::fabs(rpm.s.scale - 0.25) < 0.004,
          "and the same field is learned again with the right one", rpm.found ? sigStr(rpm) : "not learned");
    std::string info;
    check(freshNear(METRIC_ID_RPM, truth().rpm, 60, info), "engine speed on the displays is right", info);
    const uint64_t asked = txCount([](const twai_message_t &m) { return isObd(m, 0x0C); }, 180, 200);
    check(asked <= 1, "and no longer requested (a re-check at most)", fmt("%llu requests in 20 s", (unsigned long long)asked));
    // Put back to requests by the user: that is for good, whatever a later fit says.
    learnerUnlearn(METRIC_ID_RPM);
    runUntil(320);
    const SigInfo again = signalFor(METRIC_ID_RPM);
    check(!(again.found && again.s.canId == 0x231 && again.s.startBit == 16 && again.s.bitLength == 16 && !again.s.bigEndian),
          "\"Request instead\" still means it: that field is not proposed again", again.found ? sigStr(again) : "none");
    commonChecks("REJECTED");
}

/**
 * A field that follows a value in a few big steps is not that value. The
 * car's timing advance was "learned" from a byte of the gearbox frame worth
 * 1.66 degrees a step (verified, too: it does follow the timing), and from
 * then on the displays and the drive log had that in place of the ECU's own
 * half degrees; its MAP came from a byte worth 10 kPa a step. A broadcast
 * copy of a value is about as fine as the ECU's answer: a field whose one
 * step is worth more than a quarter of the movement asked of the value, and
 * more than three of the value's own steps, is no longer proposed.
 */
static void scLearnNotCoarse() {
    gearbox.enabled = true;
    gearbox.lever = 'D';
    ecu.ownTiming = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(240);
    const SigInfo t = signalFor(METRIC_ID_TIMING_ADV);
    check(!t.found, "timing advance is not taken from the gearbox byte that follows it in 1.66 degree steps",
          t.found ? sigStr(t) : "");
    // Read in the middle of one of the timing's steady spells (3.1 s held,
    // 0.6 s moving), not while it moves between two.
    const double ph = std::fmod(tNow(), 3.7);
    runUntil(tNow() + (ph < 1.5 ? 1.5 - ph : 3.7 - ph + 1.5));
    double v = 0;
    const bool shown = shownNow(METRIC_ID_TIMING_ADV, v);
    check(shown && std::fabs(v - sim::timingNow()) <= 0.51, "the displays have the ECU's own figure, to half a degree",
          fmt("shown %.2f, the ECU's %.2f", v, sim::timingNow()));
    check(sourceOf(METRIC_ID_TIMING_ADV) == SRC_OBD, "...from OBD-II", fmt("source %d", sourceOf(METRIC_ID_TIMING_ADV)));
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.mode == SIG_VERIFIED && rpm.s.canId == 0x231, "what is on the bus is still learned (engine speed)",
          sigStr(rpm));
    const SigInfo thr = learnedFor(METRIC_ID_THROTTLE);
    check(thr.found && thr.s.bitLength == 8 && std::fabs(thr.s.scale - 0.392) < 0.02,
          "...a single byte included, where it is as fine as the value (throttle)", sigStr(thr));
    commonChecks();
}

/**
 * A value whose top byte only starts to move once the learner's field table is
 * full. The table is filled from the bytes that have changed so far, in the
 * first seconds; a 16-bit field needs both of its bytes to have changed. On the
 * Impreza's 40-minute drive (QEMU, 2026-11-17) speed's low byte moved 8 s in,
 * its high byte at 23.7 s (14.4 km/h) - and the table was full at 10.2 s, so
 * speed was never learned in the whole drive: none of its 16-bit fields ever
 * got a place. Here the car creeps at 1-11 km/h for 240 s (only the low byte
 * moves) while 40 frames whose bytes follow the engine loosely - never dropped
 * as useless, never a match - fill the table; then it drives. 240 s: well
 * after engine speed is learned, whose samples then stop - a candidate still
 * waiting for its 150 of them used to be kept for ever, and on the real drive
 * not one field was ever swapped.
 */
static void scLearnLateField() {
    faults.extraIds = 40;
    faults.extraEngine = true;
    ecu.fewPids = true;              // as on the recorded drive: a learned value keeps its slot
    sim::speedOverride = [](double t) {
        return t < 240 ? 6 + 5 * std::sin(t / 4.0) : 50 + 40 * std::sin((t - 240) / 12.0);
    };
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(80);
    check(logHas("field table full"), "the field table is full while only speed's low byte moves");
    runUntil(600);
    const SigInfo spd = learnedFor(METRIC_ID_SPEED);
    check(spd.found && spd.s.canId == 0x252 && spd.s.bitLength >= 16 && spd.s.mode == SIG_VERIFIED,
          "speed is learned from its 16-bit field once its high byte moves", spd.found ? sigStr(spd) : "not learned");
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.canId == 0x231 && rpm.s.mode == SIG_VERIFIED,
          "engine speed is still learned from its own frame, not the look-alikes", sigStr(rpm));
    bool lookAlike = false;
    Cfg.lock();
    for (const auto &sg : Cfg.signals) lookAlike |= sg.learned && sg.canId >= 0x500 && sg.canId < 0x528;
    Cfg.unlock();
    check(!lookAlike, "nothing learned from the frames that only follow the engine");
    sim::speedOverride = nullptr;
    commonChecks();
}

/**
 * Engine speed at its full width (VehicleProfile::learnRefined: the generic
 * and the Subaru fork). The newer Subarus send engine speed 1 rpm a bit from
 * bit 16 of 0x140 - 14 bits on the 2017 Forester (16|14@1+), whose recorded
 * drives never passed 2,541 rpm: its 12 lowest bits read the same, and with
 * the field table full the learner took them, which start again from 0 above
 * 4,095 rpm (QEMU, 2026-11-17). Here a 13-bit field with a flag flipping right
 * above it, so no 14- or 16-bit field fits (the learner's own fields are 8,
 * 10, 12, 14 and 16 bits wide) and only the 12-bit one does, while the engine
 * stays under 4,000 rpm for five minutes: the match is widened over the bit
 * that never moved and stops at the flag - 13 bits, right when the engine
 * then revs past 5,000. Zero: engine speed reads 0 when its field does.
 */
static void scLearnFullWidth() {
    vehicleSelect(VEH_SUBARU);
    otherCar.enabled = true;
    otherCar.rpmBits = 13;
    sim::rpmOverride = [](double t) {
        return t < 300 ? 2200 + 1500 * std::sin(t / 6.0) : 5200 + 500 * std::sin(t / 6.0);
    };
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(295);
    SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.canId == 0x140 && rpm.s.startBit == 16 && rpm.s.bitLength == 13 &&
          !rpm.s.bigEndian && rpm.s.mode == SIG_VERIFIED,
          "engine speed is learned from 0x140 at its full 13 bits, not the 12 that read the same under 4,096 rpm",
          sigStr(rpm));
    check(rpm.found && rpm.s.offset == 0.0f && std::fabs(rpm.s.scale - 1.0f) < 0.01f,
          "...1 rpm a bit, and 0 when its field is", sigStr(rpm));
    runUntil(330);
    double v = 0;
    const bool shown = shownNow(METRIC_ID_RPM, v);
    check(shown && std::fabs(v - sim::truth().rpm) < 100, "above 4,096 rpm the displays have it right",
          fmt("shown %.0f, the engine %.0f", v, sim::truth().rpm));
    runUntil(450);
    rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.canId == 0x140 && rpm.s.bitLength == 13 && rpm.s.mode == SIG_VERIFIED,
          "...and the re-check against the ECU up there keeps it", sigStr(rpm));
    sim::rpmOverride = nullptr;
    commonChecks();
}

/**
 * The car's own speed over a wheel's (learnRefined). The Forester's and the
 * Imprezas' 0x0D4 carries four wheel speeds and 0x0D1 the car's, all
 * 0.05625 km/h a bit; all five fit the ECU's whole km/h equally well, and a
 * wheel's was learned (QEMU, 2026-11-17) - right in a straight line, a few
 * per cent off in a corner. A frame with three such fields is a set of
 * wheels: a field that fits as well alone in its frame is taken instead. The
 * ECU cuts its speed down to the whole km/h, as theirs did, which left the
 * fitted line -0.5 km/h off at a standstill: speed reads 0 when its field is.
 */
static void scLearnCarSpeed() {
    vehicleSelect(VEH_SUBARU);
    otherCar.enabled = true;
    sim::speedOverride = [](double t) { return t < 8 ? 0.0 : 40.0 - 40.0 * std::cos((t - 8) / 9.0); };
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(300);
    const SigInfo spd = learnedFor(METRIC_ID_SPEED);
    check(spd.found && spd.s.canId == 0x0D1 && spd.s.startBit == 0 && spd.s.bitLength == 16 &&
          spd.s.mode == SIG_VERIFIED,
          "speed is learned from the car's own figure (0x0D1), not one of 0x0D4's four wheels", sigStr(spd));
    check(spd.found && spd.s.offset == 0.0f && std::fabs(spd.s.scale - 0.05625f) < 0.001f,
          "...0.05625 km/h a bit, and 0 when its field is (not the -0.5 the ECU's cut-down km/h leaves)",
          sigStr(spd));
    sim::speedOverride = nullptr;
    commonChecks();
}

/**
 * A DBC file's signals, as master/tools/dbc_to_config.py writes them. run.py
 * converts test_host/dbc/sim_car.dbc - this simulator's own frames written as
 * a DBC, Intel and Motorola, signed, a lever with a table of texts - and hands
 * the result over (DBC_SIGNALS). Read by the firmware off the bus, every
 * value must be what the car sends: the tool numbers bits as the master does.
 * Engine speed, speed and coolant go in as candidates and are verified
 * against the ECU's own answers before they are used.
 */
static void scDbcPreset() {
    const char *path = std::getenv("DBC_SIGNALS");
    std::string text;
    if (path && *path) {
        if (FILE *f = std::fopen(path, "rb")) {
            char buf[4096];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
            std::fclose(f);
        }
    }
    const size_t a = text.find('['), b = text.rfind(']');
    check(a != std::string::npos && b != std::string::npos && b > a,
          "run.py converted the simulated car's DBC (DBC_SIGNALS)", path ? path : "not set");
    if (a == std::string::npos || b == std::string::npos || b <= a) return;
    gearbox.enabled = true;
    gearbox.lever = 'D';
    simfs::files["/config.json"] = "{\"cfg_ver\":" + std::to_string((int)MasterConfig::CFG_VERSION) +
                                   ",\"diag_mode\":2,\"signals\":" + text.substr(a, b - a + 1) + "}";
    boot();
    runUntil(150);
    struct Want { uint16_t metric; uint32_t id; uint8_t mode; const char *what; };
    const Want wants[] = {
        {METRIC_ID_RPM, 0x231, SIG_VERIFIED, "engine speed (Intel, 0.25 rpm) - verified against the ECU"},
        {METRIC_ID_SPEED, 0x252, SIG_VERIFIED, "speed (Motorola) - verified against the ECU"},
        {METRIC_ID_COOLANT_TEMP, 0x360, SIG_VERIFIED, "coolant (one byte, -40) - verified against the ECU"},
        {METRIC_ID_STEERING_ANGLE, 0x002, SIG_ON, "the steering angle (signed) - published as given"},
        {METRIC_ID_GEAR_LEVER, 0x253, SIG_ON, "the lever (a table of letters) - published as given"},
    };
    for (const Want &w : wants) {
        const SigInfo s = learnedFor(w.metric);
        check(s.found && s.s.canId == w.id && s.s.mode == w.mode && !s.s.learned, w.what, sigStr(s));
    }
    // Each read before its check: the order a call's arguments are worked
    // out in is the compiler's, and the detail would show the last value.
    const sim::Truth tr = sim::truth();
    const double steer = std::sin(tNow() / 3.0) * 90.0;
    double rpm = 0, spd = 0, cool = 0, ang = 0, lever = 0;
    const bool hasRpm = shownNow(METRIC_ID_RPM, rpm), hasSpd = shownNow(METRIC_ID_SPEED, spd),
               hasCool = shownNow(METRIC_ID_COOLANT_TEMP, cool), hasAng = shownNow(METRIC_ID_STEERING_ANGLE, ang),
               hasLever = shownNow(METRIC_ID_GEAR_LEVER, lever);
    check(hasRpm && std::fabs(rpm - tr.rpm) < 30, "the displays: engine speed as the car runs",
          fmt("%.0f against %.0f", rpm, tr.rpm));
    check(hasSpd && std::fabs(spd - tr.speed) < 1.0, "...speed", fmt("%.1f against %.1f", spd, tr.speed));
    check(hasCool && std::fabs(cool - tr.coolant) < 1.0, "...coolant", fmt("%.1f against %.1f", cool, tr.coolant));
    check(hasAng && std::fabs(ang - steer) < 3.0, "...the steering angle, signed", fmt("%.1f against %.1f", ang, steer));
    check(hasLever && (int)lever == 'D', "...the lever's letter (D)", fmt("%.0f", lever));
    commonChecks();
}

/**
 * A value that has only dithered by a step is not searched for. Ten per cent
 * of a fuel trim that sits near zero is one step of it; noise that size
 * "swung" twice, and from then on any field that drifted the same way for a
 * while was a match - the car's A/F learning was proposed from a field of
 * the steering frame. A value with no figure of its own for the movement it
 * needs must now also cover eight of its own steps.
 */
static void scLearnNeedsSteps() {
    ecu.trimDither = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":1})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(120);
    double v = 99;
    const bool read = shownNow(METRIC_ID_SSM_AF_LEARN, v);
    check(read && std::fabs(v) < 1.0, "the trim is read (and is doing nothing)", fmt("%.2f %%", v));
    const int st = learnState(METRIC_ID_SSM_AF_LEARN);
    check(st == LS_NEED_MOVE, "a trim dithering one step either side of zero still \"needs movement\"",
          fmt("state %d", st));
    check(!signalFor(METRIC_ID_SSM_AF_LEARN).found, "and nothing is proposed for it");
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.mode == SIG_VERIFIED, "values that do move are learned as before (engine speed)", sigStr(rpm));
    commonChecks();
}

/** The car's lever and its "Reverse" bit, exactly as its settings file holds
 *  them (2026-11-14): eight bits of 0x253, and bit 54 of 0x252. */
static const char *CAR_LEVER =
    R"({"can_id":595,"ext":false,"start":9,"len":8,"be":false,"signed":false,"scale":1,"offset":0,)"
    R"("metric":4111,"mode":1,"ref":0,"learned":false,"name":"Gear lever",)"
    R"("bits":[9,28,29,48,49,51,52,54],"map":[[127,80],[132,82],[123,78],[120,68]]})";
static const char *CAR_REVERSE =
    R"({"can_id":594,"ext":false,"start":54,"len":1,"be":false,"signed":false,"scale":1,"offset":0,)"
    R"("metric":4616,"mode":1,"ref":0,"learned":false,"name":"Reverse"})";
static double s_roadKmh = 0;

/** What the displays read for the lever and for Reverse over @p seconds:
 *  how often the lever was @p want, anything else, or nothing; and how often
 *  Reverse was on. */
struct LeverReads { int right = 0, wrong = 0, none = 0, reverseOn = 0, n = 0; char last = '?'; };
static LeverReads readLever(char want, double seconds) {
    LeverReads r;
    const double t0 = tNow();
    for (double t = t0 + 0.5; t < t0 + seconds; t += 0.1) {
        runUntil(t);
        double v = -1;
        r.n++;
        if (!shownNow(METRIC_ID_GEAR_LEVER, v)) r.none++;
        else if (v == want) r.right++;
        else { r.wrong++; r.last = (char)v; }
        if (shownNow(METRIC_ID_REVERSE, v) && v >= 0.5) r.reverseOn++;
    }
    return r;
}

/**
 * "Above a certain speed it shows R instead of D." The car's lever was taught
 * (2026-09-30) as every bit of 0x253 that changed with it that day: eight of
 * them. Three are the lever - its own two-bit field and the park/neutral
 * switch. The other five say what the gearbox is doing, and standing still in
 * P, R, N and D they happened to tell R from the rest. At speed in D they
 * read as they do in reverse, and the combination was then one bit away from
 * the R entry - which a reading that tolerates a wrong bit takes for R. The
 * car's separate "Reverse" bit is the same state bit seen in the engine's
 * frame, and on the displays Reverse wins over the lever.
 *
 * A saved combination is now read from the lever's own field where it has
 * one - the shortest run of neighbouring bits that tells every position apart,
 * the rule the portal teaches by - and a lever read that way outranks a
 * separate reverse bit. The saved table is not rewritten.
 */
static void scLeverOwnField() {
    gearbox.enabled = true;
    sim::speedOverride = [](double) { return s_roadKmh; };
    simfs::files["/config.json"] = sigFile({CAR_LEVER, CAR_REVERSE});
    boot();
    runUntil(2);
    const char *seq = "PRND";
    for (int i = 0; seq[i]; i++) {
        gearbox.lever = seq[i];
        const LeverReads r = readLever(seq[i], 3);
        check(r.right == r.n, fmt("standing still, %c reads %c", seq[i], seq[i]).c_str(),
              fmt("%d of %d", r.right, r.n));
        check((r.reverseOn == r.n) == (seq[i] == 'R') && (r.reverseOn == 0) == (seq[i] != 'R'),
              fmt("...and Reverse is %s", seq[i] == 'R' ? "on" : "off").c_str(), fmt("%d of %d", r.reverseOn, r.n));
    }
    s_roadKmh = 60;                                   // in D, above the speed the converter locks at
    const LeverReads d = readLever('D', 10);
    check(d.wrong == 0, "at 60 km/h in D the displays never show another letter",
          d.wrong ? fmt("%d of %d read %c", d.wrong, d.n, d.last) : "");
    check(d.right == d.n, "...they show D throughout", fmt("%d of %d", d.right, d.n));
    check(d.reverseOn == 0, "...and Reverse stays off", fmt("on in %d of %d", d.reverseOn, d.n));
    s_roadKmh = 0;
    gearbox.lever = 'R';
    const LeverReads r = readLever('R', 3);
    check(r.right == r.n && r.reverseOn == r.n, "reverse is still reverse", fmt("%d and %d of %d", r.right, r.reverseOn, r.n));
    JsonDocument doc;
    Cfg.toJson(doc);
    std::string bits, map;
    serializeJson(doc["signals"][0]["bits"], bits);
    serializeJson(doc["signals"][0]["map"], map);
    check(bits == "[9,28,29,48,49,51,52,54]" && map == "[[127,80],[132,82],[123,78],[120,68]]",
          "the saved table is kept as it was taught", bits + " " + map);
    commonChecks();
}

/**
 * A lever whose positions are separate bits, taught one by one as Reverse,
 * Lever in N and Lever in D: the master puts them together as the gear
 * lever. A field taught onto the lever itself wins over them.
 */
static void scDerivedLever() {
    body.enabled = true;
    const std::string bits[] = {bodySig(METRIC_ID_REVERSE, 4, 1), bodySig(METRIC_ID_NEUTRAL, 5, 1),
                                bodySig(METRIC_ID_DRIVE, 6, 1)};
    simfs::files["/config.json"] = sigFile({bits[0], bits[1], bits[2]});
    boot();
    runUntil(3);
    double v = 0;
    bool ok = false;
    check(!shownNow(METRIC_ID_GEAR_LEVER, v), "in P, which has no bit here, the lever is not guessed");
    const char *seq = "RND";
    for (int i = 0; i < 3; i++) {
        body.lever = seq[i];
        runUntil(4.5 + 1.5 * i);
        v = -1;
        ok = shownNow(METRIC_ID_GEAR_LEVER, v);
        check(ok && v == seq[i], fmt("%c from its own bit", seq[i]).c_str(),
              fmt("%.0f", v));
    }
    check(sourceOf(METRIC_ID_GEAR_LEVER) == SRC_DERIVED, "published as derived", fmt("%d", sourceOf(METRIC_ID_GEAR_LEVER)));

    // Now the lever's field as well: it is read straight from the bus, and wins.
    const std::string all = sigFile({bits[0], bits[1], bits[2],
                                     bodySig(METRIC_ID_GEAR_LEVER, 4, 3, "[[0,80],[1,82],[2,78],[4,68]]")});
    portalPost(all.c_str());
    body.lever = 'P';
    runUntil(11);
    v = -1;
    ok = shownNow(METRIC_ID_GEAR_LEVER, v);
    check(ok && v == 'P', "with the field taught, P reads too", fmt("%.0f", v));
    check(sourceOf(METRIC_ID_GEAR_LEVER) == SRC_RAW, "read from the bus, not derived", fmt("%d", sourceOf(METRIC_ID_GEAR_LEVER)));
    commonChecks();
}

/** Doors taught one by one light the "door open" lamp, unless "door open"
 *  itself has been taught. */
static void scDerivedDoors() {
    body.enabled = true;
    const std::string doors[] = {bodySig(METRIC_ID_DOOR_FL, 8, 1), bodySig(METRIC_ID_DOOR_FR, 9, 1),
                                 bodySig(METRIC_ID_TRUNK, 12, 1), bodySig(METRIC_ID_HOOD, 13, 1)};
    simfs::files["/config.json"] = sigFile({doors[0], doors[1], doors[2], doors[3]});
    boot();
    runUntil(3);
    double v = -1;
    bool ok = false;
    v = -1;
    ok = shownNow(METRIC_ID_DOOR_OPEN, v);
    check(ok && v == 0, "all shut: door open reads 0", fmt("%.0f", v));
    body.doors = 0x02;                                   // front right
    runUntil(4.5);
    v = -1;
    ok = shownNow(METRIC_ID_DOOR_OPEN, v);
    check(ok && v == 1, "a door open: 1", fmt("%.0f", v));
    body.doors = 0x10;                                   // the trunk
    runUntil(6);
    v = -1;
    ok = shownNow(METRIC_ID_DOOR_OPEN, v);
    check(ok && v == 1, "the trunk open: 1", fmt("%.0f", v));
    body.doors = 0x00;
    runUntil(7.5);
    v = -1;
    ok = shownNow(METRIC_ID_DOOR_OPEN, v);
    check(ok && v == 0, "shut again: 0", fmt("%.0f", v));
    check(sourceOf(METRIC_ID_DOOR_OPEN) == SRC_DERIVED, "published as derived");

    // "Door open" taught directly (a bit that stays 0 here): it wins.
    const std::string all = sigFile({doors[0], doors[1], doors[2], doors[3], bodySig(METRIC_ID_DOOR_OPEN, 15, 1)});
    portalPost(all.c_str());
    body.doors = 0x01;
    runUntil(10);
    v = -1;
    ok = shownNow(METRIC_ID_DOOR_OPEN, v);
    check(ok && v == 0, "the taught one is what shows", fmt("%.0f", v));
    check(sourceOf(METRIC_ID_DOOR_OPEN) == SRC_RAW, "read from the bus", fmt("%d", sourceOf(METRIC_ID_DOOR_OPEN)));
    commonChecks();
}

/**
 * A flashing indicator over a lossy radio: a third of the master's packets
 * never reach the displays (broadcasts are not acknowledged, so the master
 * cannot know). A lamp lit for 350 ms whose change is lost waits for the
 * keep-alive, 300 ms later - the flash is gone, or shown late and short.
 * Every change of an on/off value is sent again in the next two bursts, so a
 * lost packet costs 40 ms instead, and the displays keep the car's rhythm.
 */
static void scLampRadioLoss() {
    body.enabled = true;
    simfs::files["/config.json"] = sigFile({bodySig(METRIC_ID_TURN_LEFT, 16, 1)});
    faults.radioLoss = 0.33;
    watchMetric = METRIC_ID_TURN_LEFT;
    boot();
    runUntil(3);
    body.turnLeft = true;
    const uint64_t on = simrtos::nowUs();
    runUntil(tNow() + 20);                               // 20 s: 57 flashes
    const uint64_t off = simrtos::nowUs();
    body.turnLeft = false;
    runUntil(tNow() + 2);
    // Each change as the displays got it should come 350 ms after the one
    // before, as the car's flasher made them.
    std::vector<double> gaps;
    for (size_t i = 1; i < watchLog.size(); i++)
        if (watchLog[i - 1].tUs >= on + 500000 && watchLog[i].tUs <= off)
            gaps.push_back((watchLog[i].tUs - watchLog[i - 1].tUs) / 1e3);
    const size_t good = (size_t)std::count_if(gaps.begin(), gaps.end(),
                                              [](double g) { return std::fabs(g - 350) <= 100; });
    check(gaps.size() >= 50, "the displays saw the lamp change about every 350 ms", fmt("%zu changes", gaps.size()));
    check(good * 100 >= gaps.size() * 95, "each change on time (350 +- 100 ms) though a third of the packets are lost",
          fmt("%zu of %zu on time; %llu of %llu packets lost", good, gaps.size(),
              (unsigned long long)espLost, (unsigned long long)espPackets));
    double v = -1;
    const bool dark = shownNow(METRIC_ID_TURN_LEFT, v) && v == 0;
    check(dark, "and dark once it stops", fmt("%.0f", v));
    commonChecks();
}

/* ──────────────────────────── raw bus recording ───────────────────────── */

/** A recording read back, record by record, as master/tools/canrec.py reads it. */
struct RecFrame { uint64_t tUs; uint32_t id; bool ext, rtr, tx; uint8_t dlc; uint8_t d[8]; uint16_t session; };
struct RecDecoded {
    bool header = false, stopped = false;
    std::string err;                     ///< The first thing that would not decode.
    std::vector<RecFrame> frames;
    std::vector<std::array<uint32_t, 4>> events;   ///< type, a, b, session
    std::vector<std::array<uint32_t, 5>> errors;   ///< count, ecc, flags, tec, rec
    uint32_t deaf = 0;                   ///< Deaf moments recorded.
    uint32_t lostBuf = 0, lostCtrl = 0, syncs = 0, sessions = 0, stops = 0, dataBytes = 0;
    std::vector<uint64_t> sessionStart;  ///< Each session's start time [us].
    std::vector<uint32_t> sessionAt;     ///< ...and where its record is (data offset).
    std::vector<uint16_t> sessionNo;     ///< ...and its number.
    /** Each session's first record's time - its session record, or the sync a
     *  recording that starts with the black box's minutes begins with (where
     *  canrec.py starts the session's clock too). */
    std::map<uint16_t, uint64_t> firstOf;
};
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

static RecDecoded decodeRec(const std::vector<uint8_t> &raw) {
    RecDecoded r;
    if (raw.size() < 8192 || std::memcmp(raw.data(), "CANREC1\0", 8)) return r;
    r.header = true;
    r.stopped = raw[64] == 0;
    const uint32_t version = le16(&raw[8]);
    const uint32_t page = le16(&raw[10]), dataOff = le32(&raw[12]), size = le32(&raw[16]);
    struct Ref { uint32_t id; bool ext, tx; uint8_t dlc; uint8_t d[8]; };
    std::vector<Ref> refs;
    uint64_t t = 0;
    uint16_t session = 0;
    uint32_t pos = dataOff;
    auto uleb = [&](uint64_t &v) {
        v = 0;
        for (int sh = 0;; sh += 7) {
            const uint8_t c = raw[pos++];
            v |= (uint64_t)(c & 0x7F) << sh;
            if (!(c & 0x80)) return;
        }
    };
    // Up to the end of what was read, as canrec.py does: a recording that ran
    // on into the black box is longer than its partition.
    (void)size;
    while (pos + page <= raw.size() && raw[pos] != 0xFF && r.err.empty()) {
        const uint32_t end = pos + page;
        while (pos < end && raw[pos] != 0xFF && r.err.empty()) {
            const uint32_t at = pos;
            const uint8_t tag = raw[pos++];
            uint64_t dt = 0;
            if (tag == 0xE1) {
                t = le64(&raw[pos]); session = le16(&raw[pos + 12]); pos += 15; r.syncs++;
                if ((at - dataOff) % 4096) r.err = fmt("a sync record mid-sector at %u", at);
                if (version >= 3) refs.clear();          // each sector reads on its own
                r.firstOf.emplace(session, t);
            } else if (tag == 0xE2) {
                t = le64(&raw[pos]); session = le16(&raw[pos + 8]); pos += 11; r.sessions++;
                refs.clear();
                r.sessionStart.push_back(t);
                r.sessionAt.push_back(at - dataOff);
                r.sessionNo.push_back(session);
                r.firstOf.emplace(session, t);
            } else if (tag == 0xE3) {
                uleb(dt); t += dt * 10;
                (raw[pos + 2] == 1 ? r.lostBuf : r.lostCtrl) += le16(&raw[pos]);
                pos += 3;
            } else if (tag == 0xE4) {
                uleb(dt); t += dt * 10;
                r.events.push_back({raw[pos], le16(&raw[pos + 1]), le16(&raw[pos + 3]), session});
                pos += 5;
            } else if (tag == 0xE5) {
                uleb(dt); t += dt * 10; r.stops++;
            } else if (tag == 0xE6) {
                uleb(dt); t += dt * 10;
                r.errors.push_back({le16(&raw[pos]), raw[pos + 2], raw[pos + 3], raw[pos + 4], raw[pos + 5]});
                pos += 6;
            } else if (tag == 0xE7) {
                uleb(dt); t += dt * 10;
                r.deaf += le16(&raw[pos]);
                pos += 2;
            } else if (tag == 0xE0) {
                uleb(dt); t += dt * 10;
                RecFrame f = {};
                const uint8_t fl = raw[pos++];
                int idx = -1;
                if (fl & 8) idx = raw[pos++];
                f.ext = fl & 1; f.rtr = fl & 2; f.tx = fl & 4;
                if (f.ext) { f.id = le32(&raw[pos]); pos += 4; } else { f.id = le16(&raw[pos]); pos += 2; }
                f.dlc = raw[pos++];
                const uint8_t nb = f.dlc > 8 ? 8 : f.dlc;
                if (!f.rtr) { std::memcpy(f.d, &raw[pos], nb); pos += nb; }
                f.tUs = t; f.session = session;
                if (idx >= 0) {
                    if (idx > (int)refs.size()) { r.err = fmt("index %d out of order at %u", idx, at); break; }
                    Ref ref = {f.id, f.ext, f.tx, f.dlc, {}};
                    std::memcpy(ref.d, f.d, 8);
                    if (idx == (int)refs.size()) refs.push_back(ref); else refs[idx] = ref;
                }
                r.frames.push_back(f);
            } else if (tag < 0xE0) {
                if (tag >= refs.size()) { r.err = fmt("index %u before its definition at %u", tag, at); break; }
                uleb(dt); t += dt * 10;
                Ref &ref = refs[tag];
                const uint8_t mask = raw[pos++];
                for (int i = 0; i < ref.dlc && i < 8; i++) if (mask & (1 << i)) ref.d[i] = raw[pos++];
                RecFrame f = {};
                f.tUs = t; f.id = ref.id; f.ext = ref.ext; f.tx = ref.tx; f.dlc = ref.dlc; f.session = session;
                std::memcpy(f.d, ref.d, 8);
                r.frames.push_back(f);
            } else {
                r.err = fmt("unknown record 0x%02X at %u", tag, at);
            }
            if (pos > end) r.err = fmt("a record crosses a page at %u", at);
        }
        pos = end;
    }
    r.dataBytes = pos - dataOff;
    return r;
}

/** The same frame as on the wire: its DLC as sent (9-15 too), and its bytes. */
static bool sameFrame(const RecFrame &f, const twai_message_t &m) {
    const uint8_t nb = m.data_length_code > 8 ? 8 : m.data_length_code;
    return f.id == m.identifier && f.ext == (bool)m.extd && f.rtr == (bool)m.rtr && f.dlc == m.data_length_code &&
           (m.rtr || !std::memcmp(f.d, m.data, nb));
}

static RawRecState recState() { RawRecStatus s; rawRecStatus(s); return s.state; }
/** Run until the recorder is in @p want (or @p maxS passes). */
static bool recWait(RawRecState want, double maxS) {
    const double until = tNow() + maxS;
    while (recState() != want && tNow() < until) runUntil(tNow() + 0.05);
    return recState() == want;
}
static bool anyLogsFile() {
    for (const auto &kv : simfs::files) if (!kv.first.compare(0, 5, "@logs")) return true;
    return false;
}

/** The recording as canrec.py should print it (sessions laid end to end a
 *  second apart), for run.py to compare with the tool's output. */
static std::string recCandump(const RecDecoded &r) {
    std::string out;
    double offset = 0, last = 0;
    int cur = -1;
    uint64_t first = 0;
    for (const auto &f : r.frames) {
        if (f.session != cur) {
            cur = f.session;
            const auto it = r.firstOf.find(f.session);
            first = it != r.firstOf.end() ? it->second : f.tUs;
            offset = out.empty() ? 0.0 : last + 1.0;
        }
        const double ts = offset + (double)(f.tUs - first) / 1e6;
        last = ts;
        char line[96], data[24] = "";
        if (f.rtr) snprintf(data, sizeof data, f.dlc ? "R%u" : "R", f.dlc);
        else {
            for (int i = 0; i < f.dlc && i < 8; i++) snprintf(data + 2 * i, 3, "%02X", f.d[i]);
            if (f.dlc > 8) snprintf(data + 16, 4, "_%X", f.dlc);     // candump's len8_dlc
        }
        snprintf(line, sizeof line, "(%.6f) %s %s#%s\n", ts, f.tx ? "tx0" : "can0",
                 (f.ext ? fmt("%08X", f.id) : fmt("%03X", f.id)).c_str(), data);
        out += line;
    }
    return out;
}

/**
 * The whole bus, recorded: armed from the portal with a drive log on the
 * partition, the erase takes the logs and drive logging stops; a minute of
 * the simulated car, and every frame the master received - in order, to the
 * byte, at its time - and every frame it sent are in the recording. A save
 * asked for meanwhile waits for the end (a block erase would cost frames).
 */
static void scRawRecRoundtrip() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269]})");
    sim::speedOverride = [](double) { return 0.0; };
    sim::keepDelivered = true;
    boot();
    runUntil(25);
    driveLogFlush();                        // with PSRAM its rows are still there
    LogFileInfo li[4];
    check(driveLogList(li, 4) >= 1 && anyLogsFile(), "a drive log on the partition before");
    char why[160] = "";
    check(rawRecArm(why, sizeof why), "armed", why);
    check(recWait(RR_RECORDING, 30), "the partition erased, recording");
    check(simfs::logsErasedBytes >= simfs::logsBytes, "the whole partition erased first",
          fmt("%llu KB", (unsigned long long)(simfs::logsErasedBytes / 1024)));
    check(driveLogList(li, 4) == 0 && !anyLogsFile(), "the drive logs went with it");
    DriveLogStatus ds;
    driveLogStatus(ds);
    check(std::strstr(ds.note, "raw") != nullptr, "drive logging off while the recording has the space", ds.note);
    const int savesBefore = simfs::renames;
    Cfg.requestSave();
    const double t0 = tNow();
    sim::speedOverride = nullptr;                    // the drive
    runUntil(t0 + 60);
    check(simfs::renames == savesBefore, "a save asked for meanwhile waits");
    RawRecStatus st;
    rawRecStatus(st);
    const double stopS = tNow();
    rawRecStop();
    sim::speedOverride = [](double) { return 0.0; };
    runUntil(stopS + 1);
    sim::speedOverride = nullptr;
    check(recState() == RR_STOPPED, "stopped");
    check(simfs::renames > savesBefore, "the save done once it stopped, the car as well");
    const RecDecoded r = decodeRec(simfs::logsRawBytes());
    check(r.header && r.stopped && r.err.empty() && r.stops == 1 && r.sessions == 1,
          "the recording reads back", r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);
    check(simfs::flashWriteViolations == 0, "no page written twice");
    check(r.lostBuf == 0 && r.lostCtrl == 0 && st.lost == 0, "nothing lost",
          fmt("%u buffer, %u controller", r.lostBuf, r.lostCtrl));

    // Every frame the master received, in order, to the byte, at its time.
    std::vector<const RecFrame *> rx, tx;
    for (const auto &f : r.frames) (f.tx ? tx : rx).push_back(&f);
    size_t j = 0, bad = 0, late = 0;
    if (!rx.empty()) {
        while (j < sim::delivered.size() && sim::delivered[j].tUs + 2000 < rx[0]->tUs) j++;
        // A frame received just before the recording's first can fall inside
        // that window (with a black box it starts at the sync of the sector in
        // hand): start at the received frame that is the recording's first.
        for (size_t k = j; k < j + 16 && k < sim::delivered.size(); k++)
            if (sameFrame(*rx[0], sim::delivered[k].msg)) { j = k; break; }
    }
    const size_t j0 = j;
    for (const RecFrame *f : rx) {
        if (j >= sim::delivered.size() || !sameFrame(*f, sim::delivered[j].msg)) { bad++; j++; continue; }
        const int64_t d = (int64_t)f->tUs - (int64_t)sim::delivered[j].tUs;
        if (d < -20 || d > 2000) late++;
        j++;
    }
    size_t missing = 0;                               // received before the stop, not recorded
    for (size_t k = j; k < sim::delivered.size(); k++)
        if (tOf(sim::delivered[k].tUs) < stopS - 0.01) missing++;
    check(rx.size() > 20000 && bad == 0 && missing == 0,
          "every frame received is in it, in order, to the byte",
          fmt("%zu frames from #%zu, %zu different, %zu missing", rx.size(), j0, bad, missing));
    check(late == 0, "each at the time it came, to 10 us", fmt("%zu off", late));
    // And every frame the master sent.
    size_t k = 0, txBad = 0;
    while (!tx.empty() && k < sim::transmitted.size() && sim::transmitted[k].tUs + 2000 < tx[0]->tUs) k++;
    // A frame sent just before the recorder started can fall inside that
    // window: start at the first sent frame that is the recording's first.
    while (!tx.empty() && k + 1 < sim::transmitted.size() && !sameFrame(*tx[0], sim::transmitted[k].msg) &&
           sim::transmitted[k + 1].tUs <= tx[0]->tUs + 2000)
        k++;
    for (const RecFrame *f : tx) {
        if (k >= sim::transmitted.size() || !sameFrame(*f, sim::transmitted[k].msg)) txBad++;
        k++;
    }
    size_t txAfter = 0;
    for (size_t q = k; q < sim::transmitted.size(); q++)
        if (tOf(sim::transmitted[q].tUs) < stopS - 0.01) txAfter++;
    check(tx.size() > 100 && txBad == 0 && txAfter == 0, "every frame the master sent is in it",
          fmt("%zu frames, %zu different, %zu missing", tx.size(), txBad, txAfter));
    const double bpf = (double)r.dataBytes / r.frames.size();
    check(bpf < 8, "compact: under 8 bytes a frame", fmt("%.2f bytes a frame, %u KB a minute", bpf,
          (unsigned)(r.dataBytes / 1024)));
    // For run.py: the tool must read it the same.
    if (const char *out = getenv("RAWREC_OUT")) {
        const std::vector<uint8_t> &raw = simfs::logsRawBytes();
        FILE *f = fopen((std::string(out) + ".bin").c_str(), "wb");
        if (f) { fwrite(raw.data(), 1, rawRecSize(), f); fclose(f); }
        f = fopen((std::string(out) + "_expected.log").c_str(), "wb");
        if (f) { const std::string s = recCandump(r); fwrite(s.data(), 1, s.size(), f); fclose(f); }
    }
    commonChecks();
}

/** A recording made earlier, as the flash holds it: the header, then a session
 *  with two frames of 0x123 (in full, then the byte that changed). */
static void craftRecording(bool stopped) {
    std::vector<uint8_t> &raw = simfs::logsRawBytes();
    std::fill(raw.begin(), raw.end(), 0xFF);
    const uint8_t h[] = {'C', 'A', 'N', 'R', 'E', 'C', '1', 0, 1, 0, 0, 1, 0, 0x10, 0, 0};
    std::memcpy(raw.data(), h, sizeof h);
    const uint32_t size = (uint32_t)simfs::logsBytes;
    std::memcpy(raw.data() + 16, &size, 4);
    raw[20] = 0xF4; raw[21] = 1; raw[22] = raw[23] = 0;           // 500 kbit/s
    std::memset(raw.data() + 24, 0, 36);
    std::memcpy(raw.data() + 28, "earlier", 7);
    if (stopped) raw[64] = 0;
    const uint8_t d[] = {
        0xE2, 0x40, 0x42, 0x0F, 0, 0, 0, 0, 0, 1, 0, 1,                 // session 1 at 1 s
        0xE0, 0x00, 0x08, 0x00, 0x23, 0x01, 8, 1, 2, 3, 4, 5, 6, 7, 8,   // 0x123 in full, index 0
        0x00, 0x64, 0x01, 0x11,                                          // 1 ms on: byte 0 now 0x11
        0xE5, 0x00};                                                     // stopped
    std::memcpy(raw.data() + 4096, d, stopped ? sizeof d : sizeof d - 2);
    simfs::logsBlank = true;                          // no LittleFS there
}

/**
 * Carried on after a restart: a master that boots with a recording on the
 * partition leaves it alone - the drive logs do not format it (they would, a
 * partition LittleFS cannot mount) - and goes on recording behind it, on the
 * next page, as a new session. Restarted again in the same sector, the next
 * session is numbered after that one, not after the one the sector began with.
 */
static void scRawRecResume() {
    craftRecording(false);
    const std::vector<uint8_t> before(simfs::logsRawBytes().begin(), simfs::logsRawBytes().begin() + 4096 + 256);
    sim::keepDelivered = true;
    boot();
    runUntil(15);
    check(recState() == RR_RECORDING, "recording on after the restart");
    check(simfs::logsFormats == 0, "the partition not formatted by the drive logs");
    DriveLogStatus ds;
    driveLogStatus(ds);
    check(!ds.recording && std::strstr(ds.note, "raw"), "drive logging off", ds.note);
    const std::vector<uint8_t> &raw = simfs::logsRawBytes();
    check(std::equal(before.begin(), before.end(), raw.begin()), "what was recorded before untouched");
    // Restarts in quick succession (each writes its last frames first, as
    // masterBeforeRestart does): a page or so apart, mostly in one sector.
    for (int k = 0; k < 3; k++) {
        rawRecFlush();
        rawRecBegin();
        runUntil(tNow() + 0.02);
    }
    rawRecStop();
    check(raw[64] == 0x00, "stopped: the header says so");
    const RecDecoded r = decodeRec(raw);
    size_t first = 0, second = 0;
    for (const auto &f : r.frames) (f.session == 1 ? first : second)++;
    check(r.err.empty() && r.sessions == 5 && r.sessionAt.size() == 5 && r.sessionAt[1] == 256,
          "a new session on the next page", r.err.empty() ? fmt("%u sessions, the second at %u", r.sessions,
          r.sessionAt.size() > 1 ? r.sessionAt[1] : 0) : r.err);
    std::string nos;
    for (uint16_t n : r.sessionNo) nos += fmt("%u ", n);
    check(r.sessionNo == std::vector<uint16_t>({1, 2, 3, 4, 5}), "numbered 1 to 5", nos);
    bool midSector = false;                           // the case a sector's first record alone got wrong
    for (size_t i = 2; i + 1 < r.sessionAt.size(); i++)
        midSector |= r.sessionAt[i] % 4096 && r.sessionAt[i + 1] / 4096 == r.sessionAt[i] / 4096;
    check(midSector, "(one begun mid-sector, the next in the same sector)");
    check(first == 2 && r.frames.size() > 2 && r.frames[1].d[0] == 0x11 && second > 5000,
          "the earlier frames, then this drive's", fmt("%zu + %zu", first, second));
    commonChecks();
}

/** Stopped, it stays: a boot neither records nor formats; given back from
 *  the portal, the partition is the drive logs' again and they record. */
static void scRawRecStoppedKept() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269]})");
    craftRecording(true);
    boot();
    runUntil(15);
    check(recState() == RR_STOPPED && simfs::logsWrittenBytes == 0, "a stopped recording is not added to");
    check(simfs::logsFormats == 0 && !anyLogsFile(), "nor formatted, nor logged into");
    check(rawRecSize() == 4096 + 256, "offered for download as it was", fmt("%u bytes", rawRecSize()));
    char why[120] = "";
    check(rawRecRelease(why, sizeof why), "given back to the drive logs", why);
    check(recState() == RR_OFF && simfs::logsFormats == 1, "formatted for them");
    runUntil(40);
    LogFileInfo li[4];
    check(driveLogList(li, 4) >= 1, "drive logs again", fmt("%zu", driveLogList(li, 4)));
    commonChecks();
}

/** A partition that fills: the recording ends at its last page, whole, and
 *  what waited for it (a save) happens. */
static void scRawRecFull() {
    simfs::logsBytes = 72 * 1024;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(5);
    char why[120] = "";
    check(rawRecArm(why, sizeof why) && recWait(RR_RECORDING, 10), "armed", why);
    sim::speedOverride = nullptr;
    const int saves = simfs::renames;
    Cfg.requestSave();
    check(recWait(RR_FULL, 120), "full", fmt("after %.0f s", tNow()));
    runUntil(tNow() + 2);
    const uint64_t written = simfs::logsWrittenBytes;
    runUntil(tNow() + 10);
    check(simfs::logsWrittenBytes == written, "nothing written after it is full");
    const RecDecoded r = decodeRec(simfs::logsRawBytes());
    check(r.err.empty() && r.dataBytes == 68 * 1024, "every page of it readable",
          r.err.empty() ? fmt("%u bytes, %zu frames", r.dataBytes, r.frames.size()) : r.err);
    check(simfs::flashWriteViolations == 0, "no page written twice");
    check(simfs::renames > saves, "the save that waited is done");
    commonChecks();
}

/** No log space on the older partition table; and never while moving (the
 *  erase leaves the master deaf for up to a minute). */
static void scRawRecRefused() {
    simfs::logsPartition = false;
    sim::speedOverride = [](double) { return 60.0; };
    boot();
    runUntil(10);
    char why[160] = "";
    const RawRecState st = recState();
    bool armed = rawRecArm(why, sizeof why);
    check(st == RR_NONE && !armed && std::strstr(why, "partition table"), "no partition: refused", why);
    simfs::logsPartition = true;                      // a USB upload later: the partition there
    rawRecBegin();                                    // (twice: one task all the same)
    armed = rawRecArm(why, sizeof why);
    check(recState() == RR_OFF && !armed && std::strstr(why, "moving"), "refused while moving", why);
    check(simfs::logsErasedBytes == 0, "nothing erased");
    commonChecks();
}

/** Frames the controller had to drop (its queue overflowing behind a long
 *  stall) are in the recording as such, where they happened. */
static void scRawRecLostMarked() {
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(5);
    char why[120] = "";
    check(rawRecArm(why, sizeof why) && recWait(RR_RECORDING, 10), "armed", why);
    twai_status_info_t s0;
    twai_get_status_info(&s0);
    sim::faults.rxStallEveryMs = 4000;
    sim::faults.rxStallMs = 1200;                     // ~430 of the simulator's frames for a 256-frame queue
    runUntil(tNow() + 20);
    sim::faults.rxStallEveryMs = 0;
    runUntil(tNow() + 2);
    twai_status_info_t s1;
    twai_get_status_info(&s1);
    rawRecStop();
    const uint32_t dropped = (s1.rx_missed_count + s1.rx_overrun_count) - (s0.rx_missed_count + s0.rx_overrun_count);
    const RecDecoded r = decodeRec(simfs::logsRawBytes());
    check(dropped > 100 && r.err.empty() && r.lostCtrl == dropped && r.lostBuf == 0,
          "every dropped frame counted in it", fmt("%u dropped, %u in the recording", dropped, r.lostCtrl));
    commonChecks();
}

/**
 * Everything that comes over the line, recognised or not: a frame with a DLC
 * of 12 (legal on the wire, 8 bytes follow) keeps its DLC, a remote frame and
 * an extended one of an identifier nothing knows are in as they came, the bus
 * errors (error frames) are in with what the controller said they were, and
 * so are the moments the master could not hear the bus.
 */
static void scRawRecEverything() {
    sim::speedOverride = [](double) { return 0.0; };
    sim::keepDelivered = true;
    boot();
    runUntil(5);
    char why[120] = "";
    check(rawRecArm(why, sizeof why) && recWait(RR_RECORDING, 10), "armed", why);
    runUntil(tNow() + 1);
    twai_message_t big = {};
    big.identifier = 0x6A5;                          // nobody's: not a known ID
    big.dlc_non_comp = 1;
    big.data_length_code = 12;
    for (int i = 0; i < 8; i++) big.data[i] = (uint8_t)(0xA0 + i);
    sim::injectFrame(big);
    twai_message_t rtr = {};
    rtr.identifier = 0x6A6;
    rtr.rtr = 1;
    rtr.data_length_code = 3;
    sim::injectFrame(rtr);
    twai_message_t ext = {};
    ext.identifier = 0x1ABCDE01;
    ext.extd = 1;
    ext.data_length_code = 2;
    ext.data[0] = 0x55; ext.data[1] = 0xAA;
    sim::injectFrame(ext);
    sim::faults.errorPerOwnFrame = 0.05;             // error frames during the master's requests
    runUntil(tNow() + 6);
    sim::faults.errorPerOwnFrame = 0;
    masterBusBlind();                                // as a flash write does
    masterBusBlind();
    runUntil(tNow() + 1);
    rawRecStop();
    runUntil(tNow() + 0.5);
    const RecDecoded r = decodeRec(simfs::logsRawBytes());
    check(r.err.empty(), "reads back", r.err);
    const RecFrame *fb = nullptr, *fr = nullptr, *fe = nullptr;
    for (const auto &f : r.frames) {
        if (f.id == 0x6A5 && !f.ext) fb = &f;
        if (f.id == 0x6A6 && !f.ext) fr = &f;
        if (f.id == 0x1ABCDE01 && f.ext) fe = &f;
    }
    check(fb && fb->dlc == 12 && fb->d[0] == 0xA0 && fb->d[7] == 0xA7, "a DLC of 12 kept, its 8 bytes",
          fb ? fmt("DLC %u", fb->dlc) : "not in it");
    check(fr && fr->rtr && fr->dlc == 3, "a remote frame, its DLC", fr ? fmt("DLC %u", fr->dlc) : "not in it");
    check(fe && fe->dlc == 2 && fe->d[0] == 0x55, "an extended frame nothing knows", fe ? "in it" : "not in it");
    MasterStats st;
    masterGetStats(st);
    uint32_t errs = 0;
    bool kinds = !r.errors.empty();
    for (const auto &e : r.errors) {
        errs += e[0];
        kinds &= e[1] == 0x0A;                       // bit error, sending (bit 5 clear), in the data field
    }
    check(errs > 0 && errs == st.errByMode[0] + st.errByMode[1] && kinds,
          "every bus error in it, with its kind", fmt("%u in it, %u counted", errs, st.errByMode[0] + st.errByMode[1]));
    check(r.deaf >= 2, "the moments it could not hear", fmt("%u", r.deaf));
    if (const char *out = getenv("RAWREC_OUT")) {    // for run.py: canrec.py must read it alike
        FILE *f = fopen((std::string(out) + ".bin").c_str(), "wb");
        if (f) { fwrite(simfs::logsRawBytes().data(), 1, rawRecSize(), f); fclose(f); }
        f = fopen((std::string(out) + "_expected.log").c_str(), "wb");
        if (f) { const std::string s = recCandump(r); fwrite(s.data(), 1, s.size(), f); fclose(f); }
    }
    commonChecks();
}

/* ───────────────────────── the car's computers ────────────────────────── */

/** Run until the scan or search has finished (or @p maxS passes). */
static bool compIdle(double maxS) {
    const double until = tNow() + maxS;
    for (;;) {
        CompStatus st;
        compGetStatus(st);
        if (st.phase == 0) return true;
        if (tNow() >= until) return false;
        runUntil(tNow() + 0.1);
    }
}
/** Single-frame requests the master sent to IDs the scan alone asks (not
 *  0x7DF/0x7E0/0x7E1, where the OBD-II poller, SSM2 and the codes go):
 *  their service bytes; flow control left out, anything else as 0xFF. */
static std::vector<uint8_t> scanServices(double from = 0) {
    std::vector<uint8_t> out;
    for (const auto &r : sim::transmitted) {
        const twai_message_t &m = r.msg;
        if (tOf(r.tUs) < from) continue;
        const bool scanOnly = m.extd || (m.identifier >= 0x700 && m.identifier <= 0x7F7 &&
                                         m.identifier != 0x7DF && m.identifier != 0x7E0 && m.identifier != 0x7E1);
        if (!scanOnly) continue;
        const uint8_t pci = m.data[0] & 0xF0;
        if (pci == 0x00) out.push_back(m.data[1]);
        else if (pci != 0x30) out.push_back(0xFF);
    }
    return out;
}
static int foundIndex(uint32_t tx) {
    CompFound f;
    for (size_t i = 0; compFoundAt(i, f); i++) if (f.tx == tx) return (int)i;
    return -1;
}
static std::string asciiAfter(const CompAnswer &a, size_t skip) {
    std::string s;
    for (size_t k = skip; k < a.len; k++) s += (a.d[k] >= 32 && a.d[k] < 127) ? (char)a.d[k] : '.';
    return s;
}

/**
 * "Find the car's computers", standing still: every 11-bit ID 0x700-0x7F7
 * that no module sends on is asked "3E 00", and every 29-bit computer at once.
 * The answers come from wherever they come - the meter on 0x7D0, not its
 * request + 8 - and each computer is asked who it is: the engine computer is
 * an OBD-II one and gives its SSM IDs, the body computer and the meter their
 * KWP2000 identification, the 29-bit one its UDS name. Nothing is sent on an
 * ID the car's modules use (0x705, 0x706), nothing but reading services goes
 * out, the OBD-II poller keeps its turns, and moving it is refused.
 */
static void scCompScan() {
    sim::others.enabled = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    const double t0 = tNow();
    check(compRequestScan(why, sizeof why), "the scan starts", why);
    const bool done = compIdle(120);
    CompStatus st;
    compGetStatus(st);
    check(done && st.scanned, "and finishes", fmt("in %.1f s, %u IDs left alone", tNow() - t0, (unsigned)st.skipped));
    std::string list;
    CompFound f;
    for (size_t i = 0; compFoundAt(i, f); i++) list += fmt("%s0x%X>0x%X", i ? " " : "", (unsigned)f.tx, (unsigned)f.rx);
    const int ecm = foundIndex(0x7E0), biu = foundIndex(0x750), meter = foundIndex(0x7C0), eps = foundIndex(0x18DA30F1);
    check(ecm >= 0 && biu >= 0 && meter >= 0 && eps >= 0 && st.found <= 5, "every computer, and nothing else", list);
    CompFound fe, fb, fm, fp;
    compFoundAt(ecm, fe); compFoundAt(biu, fb); compFoundAt(meter, fm); compFoundAt(eps, fp);
    check(fb.rx == 0x758 && fm.rx == 0x7D0 && fp.rx == 0x18DAF130, "each answer taken where it came from",
          fmt("0x%X 0x%X 0x%X", (unsigned)fb.rx, (unsigned)fm.rx, (unsigned)fp.rx));
    check(fe.ans[ASK_OBD].how == HOW_ANSWERED && fe.ans[ASK_SSM].how == HOW_ANSWERED && fe.ans[ASK_SSM].d[0] == 0xEA,
          "the engine computer: OBD-II, and its SSM IDs", fmt("%02X %02X %02X", fe.ans[ASK_SSM].d[1], fe.ans[ASK_SSM].d[2], fe.ans[ASK_SSM].d[3]));
    check(fb.ans[ASK_KWP].how == HOW_ANSWERED && asciiAfter(fb.ans[ASK_KWP], 2).find("BIU") != std::string::npos &&
          fb.ans[ASK_OBD].how == HOW_REFUSED, "the body computer: its KWP2000 identification", asciiAfter(fb.ans[ASK_KWP], 2));
    check(fp.ans[ASK_UDS_NAME].how == HOW_ANSWERED && asciiAfter(fp.ans[ASK_UDS_NAME], 3) == "EPS",
          "the 29-bit one: its UDS name", asciiAfter(fp.ans[ASK_UDS_NAME], 3));
    size_t onTheirs = 0;
    for (const auto &r : sim::transmitted)
        if (!r.msg.extd && (r.msg.identifier == 0x705 || r.msg.identifier == 0x706)) onTheirs++;
    check(onTheirs == 0 && st.skipped >= 2, "never a frame on an ID the car's modules send on",
          fmt("%zu frames on 0x705/0x706", onTheirs));
    const std::vector<uint8_t> svc = scanServices();
    bool onlyReads = !svc.empty();
    for (uint8_t b : svc) onlyReads &= b == 0x3E || b == 0x01 || b == 0xAA || b == 0x1A || b == 0x22 || b == 0x21;
    check(onlyReads, "only reading services sent", fmt("%zu requests", svc.size()));
    const uint64_t obd = txCount(isObdReq, t0, tNow());
    check(obd > (tNow() - t0) * 10, "the OBD-II poller kept its turns",
          fmt("%llu requests in %.0f s", (unsigned long long)obd, tNow() - t0));
    sim::speedOverride = [](double) { return 40.0; };
    runUntil(tNow() + 3);
    check(!compRequestScan(why, sizeof why) && std::strstr(why, "moving"), "refused while moving", why);
    commonChecks();
}

/**
 * "Find its data": the body computer's blocks are 50 (16 bytes) and 51 (3
 * bytes) - found by asking 21 01 to 21 FE, nothing else sent - and the 29-bit
 * computer, which has no service 21, is left after its first refusal.
 */
static void scCompSearch() {
    sim::others.enabled = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    compRequestScan(why, sizeof why);
    compIdle(120);
    const int biu = foundIndex(0x750), eps = foundIndex(0x18DA30F1);
    const double t0 = tNow();
    check(biu >= 0 && compRequestSearch((size_t)biu, why, sizeof why), "the search starts", why);
    compIdle(120);
    CompFound f;
    compFoundAt(biu, f);
    std::string lids;
    for (uint8_t k = 0; k < f.nLids; k++) lids += fmt("%s%02X(%u)", k ? " " : "", f.lid[k], f.lidLen[k]);
    check(f.search == SEARCH_DONE && f.nLids == 2 && f.lid[0] == 0x50 && f.lidLen[0] == 16 && f.lid[1] == 0x51 &&
          f.lidLen[1] == 3, "the body computer's blocks: 50 and 51", fmt("%s in %.1f s", lids.c_str(), tNow() - t0));
    std::vector<uint8_t> svc = scanServices(t0);
    bool only21 = !svc.empty();
    for (uint8_t b : svc) only21 &= b == 0x21;
    check(only21, "only 21 sent", fmt("%zu requests", svc.size()));
    const double t1 = tNow();
    check(compRequestSearch((size_t)eps, why, sizeof why), "the 29-bit one's search starts", why);
    compIdle(60);
    compFoundAt(eps, f);
    const size_t asked = scanServices(t1).size();
    check(f.search == SEARCH_NO_SERVICE && asked == 1, "it has no service 21: one request", fmt("%zu requests", asked));
    commonChecks();
}

/**
 * The reads table: the body computer's block 50 and the meter's block 01 in
 * the frame table as rows of their own, a door mapped on the first publishing
 * like a broadcast; never missed frames. Gone quiet, each is asked only every
 * 10 s.
 */
static void scCompReader() {
    sim::others.enabled = true;
    const uint32_t id50 = compPseudo(0x750, 0x50, 0);
    storedConfig(fmt(R"({"reads":[{"tx":1872,"rx":1880,"lid":80,"ms":500},{"tx":1984,"rx":2000,"lid":1,"ms":1000}],)"
                     R"("signals":[{"can_id":%u,"ext":true,"start":8,"len":1,"metric":%u,"mode":%d}]})",
                     (unsigned)id50, (unsigned)METRIC_ID_DOOR_FL, (int)SIG_ON).c_str());
    boot();
    runUntil(20);
    float v = -1; uint32_t age = 0; uint8_t src = 0;
    bool have = metricLookup(METRIC_ID_DOOR_FL, v, age, src);
    check(have && v == 0 && age < 2000, "the door, shut", fmt("%.0f, %u ms old", v, (unsigned)age));
    sim::others.doorDriver = true;
    runUntil(tNow() + 2);
    have = metricLookup(METRIC_ID_DOOR_FL, v, age, src);
    check(have && v == 1, "opened", fmt("%.0f", v));
    sim::others.doorDriver = false;
    runUntil(tNow() + 2);
    have = metricLookup(METRIC_ID_DOOR_FL, v, age, src);
    check(have && v == 0, "shut again", fmt("%.0f", v));
    CompReadView r0, r1;
    have = compReadAt(0, r0) && compReadAt(1, r1);
    check(have && r0.reads > 30 && r1.reads > 15 && r0.len == 16 && r1.len == 6,
          "both read, each at its own pace", fmt("%u and %u reads", (unsigned)r0.reads, (unsigned)r1.reads));
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    int rows = 0;
    for (size_t i = 0; i < n; i++) {
        CensusView c;
        if (masterCensusRow(order[i], c) && compPseudoId(c.id, c.extd)) rows++;
    }
    check(rows == 3, "three rows in the frame table", fmt("%d", rows));
    MissView mv[64];
    const size_t nm = masterMissedIds(mv, 64);
    bool listed = false;
    for (size_t i = 0; i < nm; i++) listed |= compPseudoId(mv[i].id, mv[i].extd);
    check(!listed, "never counted as missed frames");
    sim::others.enabled = false;
    runUntil(tNow() + 10);
    const size_t sent0 = scanServices().size();
    runUntil(tNow() + 30);
    const size_t sent = scanServices().size() - sent0;
    check(sent <= 8, "quiet, each is asked every 10 s", fmt("%zu requests in 30 s", sent));
    commonChecks();
}

/**
 * "Find its identifiers" on the A/C unit as the car's answered a scan tool
 * (2026-11-28 21:07): the lists "22 4100" to "22 41A0" give 30 identifiers
 * (4101 4102 4110-4116 4118 4121-4123 4126 4131 4132 4134 4135 4150-4152 4161
 * 4162 4164-4166 4170 4182 4192 4193), "22 0000" one more that the unit then
 * refuses; each read once for its length. Only service 22 is sent; a computer
 * without it is left after its refusal.
 */
static void scCompDids() {
    sim::others.enabled = true;
    sim::others.acDids = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    compRequestScan(why, sizeof why);
    compIdle(120);
    const int ac = foundIndex(0x750), eps = foundIndex(0x18DA30F1);
    const double t0 = tNow();
    check(ac >= 0 && compRequestDids((size_t)ac, why, sizeof why), "the identifier search starts", why);
    compIdle(200);
    CompFound f;
    compFoundAt(ac, f);
    static const uint16_t WANT[] = {0x4101, 0x4102, 0x4110, 0x4111, 0x4112, 0x4113, 0x4114, 0x4115, 0x4116, 0x4118,
                                    0x4121, 0x4122, 0x4123, 0x4126, 0x4131, 0x4132, 0x4134, 0x4135, 0x4150, 0x4151,
                                    0x4152, 0x4161, 0x4162, 0x4164, 0x4165, 0x4166, 0x4170, 0x4182, 0x4192, 0x4193};
    size_t matched = 0, readable = 0;
    bool refused10 = false;
    std::string list;
    for (uint8_t k = 0; k < f.nDids; k++) {
        list += fmt("%s%04X(%u)", k ? " " : "", f.did[k], f.didLen[k]);
        for (uint16_t w : WANT) if (f.did[k] == w && f.didLen[k] > 0) matched++;
        if (f.didLen[k]) readable++;
        if (f.did[k] == 0x0010) refused10 = f.didLen[k] == 0 && f.didCode[k] == 0x31;
    }
    check(f.dids == DIDS_DONE && matched == 30 && readable == 30 && f.nDids == 31,
          "the car's 30 identifiers, each with its length", fmt("%s in %.0f s", list.c_str(), tNow() - t0));
    check(refused10, "the one listed at 22 0000 and refused when read is kept as refused");
    std::vector<uint8_t> svc = scanServices(t0);
    bool only22 = !svc.empty();
    for (uint8_t b : svc) only22 &= b == 0x22;
    check(only22, "only 22 sent", fmt("%zu requests", svc.size()));
    const double t1 = tNow();
    check(eps >= 0 && compRequestDids((size_t)eps, why, sizeof why), "the 29-bit one's search starts", why);
    compIdle(120);
    compFoundAt(eps, f);
    check(f.dids == DIDS_NO_LIST && f.nDids == 0, "it reads 22 F197 but lists nothing",
          fmt("state %u, %zu requests", f.dids, scanServices(t1).size()));
    sim::speedOverride = [](double) { return 40.0; };
    runUntil(tNow() + 3);
    check(!compRequestDids((size_t)ac, why, sizeof why) && std::strstr(why, "moving"), "refused while moving", why);
    commonChecks();
}

/**
 * An identifier in the reads table ({"did": 16641} = 22 4101): its answer is
 * the frame-table row "0x750 22 4101" (COMP_DID_BASE | 0x50 << 16 | 0x4101),
 * a value mapped there follows the unit, the row is kept through a save, and
 * an identifier row for a 29-bit computer is dropped on load (its row needs a
 * 0x7xx request ID).
 */
static void scCompDidRead() {
    sim::others.enabled = true;
    sim::others.acDids = true;
    sim::others.acBlower = 3;
    const uint32_t row = compPseudoDid(0x750, 0x4101);
    storedConfig(fmt(R"({"reads":[{"tx":1872,"rx":1880,"did":16641,"ms":500},)"
                     R"({"tx":417997041,"rx":417919280,"did":61847,"ms":500}],)"
                     R"("signals":[{"can_id":%u,"ext":true,"start":0,"len":8,"metric":%u,"mode":%d}]})",
                     (unsigned)row, (unsigned)METRIC_ID_CUSTOM_1, (int)SIG_ON).c_str());
    boot();
    runUntil(20);
    float v = -1; uint32_t age = 0; uint8_t src = 0;
    bool have = metricLookup(METRIC_ID_CUSTOM_1, v, age, src);
    check(have && v == 3 && age < 2000, "the blower, from 22 4101", fmt("%.0f, %u ms old", v, (unsigned)age));
    sim::others.acBlower = 7;
    runUntil(tNow() + 2);
    have = metricLookup(METRIC_ID_CUSTOM_1, v, age, src);
    check(have && v == 7, "turned up", fmt("%.0f", v));
    CompReadView r0;
    have = compReadAt(0, r0);
    check(have && r0.did == 0x4101 && r0.reads > 30 && r0.len == 1 && !compReadAt(1, r0),
          "read every 500 ms; the 29-bit identifier row dropped", fmt("%u reads", (unsigned)r0.reads));
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    bool inTable = false;
    for (size_t i = 0; i < n; i++) {
        CensusView c;
        if (masterCensusRow(order[i], c) && c.extd && c.id == row) inTable = true;
    }
    check(inTable, "in the frame table as its own row", fmt("0x%08X", (unsigned)row));
    JsonDocument doc;
    Cfg.lock();
    Cfg.toJson(doc);
    Cfg.unlock();
    std::string saved;
    serializeJson(doc["reads"], saved);
    check(saved.find("\"did\":16641") != std::string::npos, "kept in the saved settings", saved);
    commonChecks();
}

/**
 * A computer the scan cannot find - 0x7DE -> 0x764 never answers "3E", as the
 * car's answered only a scan tool's "AA" - added by its IDs: asked who it is
 * (SSM: EA B2 04 FF 0B 24 88 00 07, as on the car), its block 21 10 found and
 * read with the driver's door; kept through the next scan. Refused for an ID
 * that is not one computer's (0x7DF, 0x7E8), a mixed 11/29-bit pair, while
 * moving.
 */
static void scCompAdd() {
    sim::others.enabled = true;
    sim::others.hidden7DE = true;
    sim::others.quiet7DE = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    compRequestScan(why, sizeof why);
    compIdle(120);
    check(foundIndex(0x7DE) < 0, "the scan does not find it");
    check(!compAdd(0x7DF, 0x764, why, sizeof why) && !compAdd(0x7E8, 0x764, why, sizeof why) &&
          !compAdd(0x7DE, 0x18DAF130, why, sizeof why), "every computer at once, an answer ID, a mixed pair: refused", why);
    check(compAdd(0x7DE, 0x764, why, sizeof why), "added by hand", why);
    compIdle(60);
    const int i = foundIndex(0x7DE);
    CompFound f;
    const bool ok = i >= 0 && compFoundAt(i, f);
    check(ok && f.added && f.rx == 0x764 && f.ans[ASK_SSM].how == HOW_ANSWERED && f.ans[ASK_SSM].len == 9 &&
          f.ans[ASK_SSM].d[1] == 0xB2, "asked who it is: its SSM IDs",
          ok ? fmt("%02X %02X %02X", f.ans[ASK_SSM].d[0], f.ans[ASK_SSM].d[1], f.ans[ASK_SSM].d[2]) : "");
    check(compRequestSearch((size_t)i, why, sizeof why), "its data searched", why);
    compIdle(200);
    compFoundAt(i, f);
    check(f.search == SEARCH_DONE && f.nLids == 1 && f.lid[0] == 0x10 && f.lidLen[0] == 3, "block 21 10 found",
          fmt("%u blocks", f.nLids));
    compRequestScan(why, sizeof why);
    compIdle(120);
    check(foundIndex(0x7DE) >= 0, "kept through the next scan");
    // An ID below 0x700. "Read all" of the trouble codes looked such a one up
    // in a table of 0x700-0x7FF, a quarter of a gigabyte in front of it: a
    // crash, and the master restarted.
    check(!compAdd(0x231, 0x239, why, sizeof why) && std::strstr(why, "another module"),
          "the car's own broadcasts are not a request ID", why);
    check(compAdd(0x6F0, 0x6F8, why, sizeof why), "one nobody sends on is", why);
    compIdle(60);
    const uint32_t reads0 = [] { CodesStatus c; codesGetStatus(c); return c.reads; }();
    codesRequestRead(true);
    runUntil(tNow() + 20);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.reads > reads0 && !cs.busy, "every computer's codes read with it in the list", cs.note);
    sim::speedOverride = [](double) { return 40.0; };
    runUntil(tNow() + 3);
    check(!compAdd(0x7DE, 0x764, why, sizeof why) && std::strstr(why, "moving"), "refused while moving", why);
    commonChecks();
}

/**
 * Find asks a computer silent to "3E" the scan tool's own hello, "22 F1 00":
 * the car's 0x7DE -> 0x764 refused it with 0x12 (2026-11-28) - there all the
 * same, found, and asked who it is (its SSM IDs).
 */
static void scCompToolHello() {
    sim::others.enabled = true;
    sim::others.hidden7DE = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    compRequestScan(why, sizeof why);
    compIdle(150);
    const int i = foundIndex(0x7DE);
    CompFound f;
    const bool ok = i >= 0 && compFoundAt(i, f);
    check(ok && f.rx == 0x764 && !f.added, "0x7DE found by the tool's hello", ok ? fmt("0x%X", (unsigned)f.rx) : "");
    check(ok && f.ans[ASK_SSM].how == HOW_ANSWERED && f.ans[ASK_SSM].d[1] == 0xB2, "and asked who it is");
    commonChecks();
}

/**
 * "Learn everything": the scan, then each computer but the engine one asked
 * for its blocks (21) and its identifiers (22) in turn - the A/C unit's 30
 * identifiers and block 50/51, the meter's block 01 - with nothing known in
 * advance; the engine computer is not searched. Only reading services sent.
 */
static void scCompLearnAll() {
    sim::others.enabled = true;
    sim::others.acDids = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    const double t0 = tNow();
    check(compRequestLearn(why, sizeof why), "Learn everything starts", why);
    CompStatus st;
    for (int k = 0; k < 4000; k++) {
        runUntil(tNow() + 0.25);
        compGetStatus(st);
        if (!st.learning && st.phase == 0) break;
    }
    check(st.learned, "and finishes", fmt("in %.0f s", tNow() - t0));
    CompFound fa, fm, fe;
    const int ac = foundIndex(0x750), meter = foundIndex(0x7C0), ecm = foundIndex(0x7E0);
    compFoundAt(ac, fa); compFoundAt(meter, fm); compFoundAt(ecm, fe);
    check(fa.search == SEARCH_DONE && fa.nLids == 2 && fa.dids == DIDS_DONE && fa.nDids == 31,
          "the A/C unit: its blocks and its identifiers", fmt("%u blocks, %u identifiers", fa.nLids, fa.nDids));
    check(fm.search == SEARCH_DONE && fm.nLids == 1 && fm.lid[0] == 0x01, "the meter: its block 01");
    check(fe.search == SEARCH_NONE && fe.dids == DIDS_NONE, "the engine computer left to the OBD-II and SSM requests");
    std::vector<uint8_t> svc = scanServices(t0);
    bool onlyReads = !svc.empty();
    for (uint8_t b : svc) onlyReads &= b == 0x3E || b == 0x01 || b == 0xAA || b == 0x1A || b == 0x22 || b == 0x21;
    check(onlyReads, "only reading services sent", fmt("%zu requests", svc.size()));
    commonChecks();
}

/** No reads (the default) and no scan: none of them is asked anything. */
static void scCompOff() {
    sim::others.enabled = true;
    boot();
    runUntil(40);
    check(sim::others.asked.empty() && scanServices().empty(), "nothing sent to them",
          fmt("%zu", sim::others.asked.size()));
    commonChecks();
}

/** ISR ECC capture: even though ESP-IDF clears ECC to 0x00 inside the TWAI ISR
 *  on every running bus error, our wrapped capture ring preserves real ECC
 *  codes, errKindText(0x00) reports cleared/unavailable, and uncaught errors
 *  still tally into errByMode. */
static void scEccIsrCapture() {
    faults.idfClearsEcc = true;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":2,"guard":false,"rx_guard":false,"start_delay_s":0})";
    boot();
    runUntil(5);
    faults.rxCorruptRate = 0.05;
    runUntil(12);
    faults.rxCorruptRate = 0;
    check(TWAI.error_code_capture_reg.val == 0, "IDF cleared ECC register to 0x00 on running errors",
          fmt("reg=0x%02X", (unsigned)TWAI.error_code_capture_reg.val));
    faults.errorPerOwnFrame = 0.15;
    runUntil(16);
    faults.errorPerOwnFrame = 0;
    ErrKindView ek[8];
    const size_t n = masterErrorKinds(ek, 8);
    bool gotRx = false, gotTx = false;
    uint32_t kindSum = 0;
    for (size_t i = 0; i < n; i++) {
        kindSum += ek[i].errors;
        if (ek[i].code == 0xAA && !ek[i].silent) gotRx = true;
        if (ek[i].code == 0x0A && !ek[i].silent) gotTx = true;
    }
    MasterStats st; masterGetStats(st);
    check(gotRx && gotTx, "ISR ECC ring captured both RX (0xAA) and TX (0x0A) codes", fmt("%zu kinds", n));
    check(st.errByMode[0] == kindSum && st.errByMode[0] >= st.busErrors,
          "all bus errors accounted for in link statistics",
          fmt("errByMode=%u kindSum=%u busErrors=%u", st.errByMode[0], kindSum, st.busErrors));
    char txt[64];
    errKindText(0x00, txt, sizeof(txt));
    check(std::string(txt) == "cleared/unavailable (0x00)", "ECC 0x00 renders as cleared/unavailable", txt);
}

/** Bus-off storm circuit-breaker & exponential TX backoff, with the bus guard
 *  on (rx_guard off): >= 3 bus-offs in 30 s latches listen-only, sets
 *  busOffStorm, logs EV_BUS_OFF with b=2, and exponential TX backoff pauses TX
 *  after the first two bus-offs. Resume clears the latch cleanly. */
static void scBusOffStorm() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":2,"guard":true,"guard_pause":0,"rx_guard":false,"start_delay_s":0})";
    boot();
    runUntil(5);
    // 1st bus-off -> 500 ms backoff
    faults.busOffNow = true;
    runUntil(5.15);
    MasterStats st; masterGetStats(st);
    check(!st.busOffStorm && st.busOffBackoffMs > 0 && st.busOffBackoffMs <= 500,
          "1st bus-off activates 500 ms TX backoff", fmt("backoff=%u ms", st.busOffBackoffMs));
    check(txCount(anyFrame, 5.10, 5.45) == 0, "zero TX during 1st backoff");
    runUntil(7.0);
    check(txCount(anyFrame, 5.8, 7.0) > 0, "TX resumes after 1st backoff");
    // 2nd bus-off -> 2000 ms backoff
    faults.busOffNow = true;
    runUntil(7.2);
    masterGetStats(st);
    check(!st.busOffStorm && st.busOffBackoffMs > 500 && st.busOffBackoffMs <= 2000,
          "2nd bus-off escalates to 2 s TX backoff", fmt("backoff=%u ms", st.busOffBackoffMs));
    runUntil(10.0);
    // 3rd bus-off within 30 s -> storm circuit-breaker latches listen-only
    faults.busOffNow = true;
    runUntil(12.0);
    masterGetStats(st);
    check(st.busOffStorm && st.guardSilent && controller().mode == TWAI_MODE_LISTEN_ONLY,
          "3rd bus-off in 30 s trips storm breaker into listen-only",
          fmt("storm=%d mode=%d", (int)st.busOffStorm, (int)controller().mode));
    uint16_t tec = 0, bval = 0;
    const int offs = evCount(EVT_BUS_OFF, &tec, nullptr, &bval);
    check(offs == 3 && bval == 2, "EV_BUS_OFF recorded storm latch (b=2)", fmt("offs=%d b=%u", offs, bval));
    runUntil(25.0);
    check(txCount(anyFrame, 11.0, 25.0) == 0, "zero TX while storm breaker is latched");
    diagGuardReset();
    runUntil(30.0);
    masterGetStats(st);
    check(!st.busOffStorm && controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 27.0, 30.0) > 0,
          "Resume clears storm breaker and restores normal operation");
}

/** "Find its outputs": the body computer's outputs listed by "30 <id> 01"
 *  (report current state) - 01 door locks, 02 horn, 10 rear defogger, each
 *  with its state - and not one of them switched: no other control parameter
 *  is ever sent. A computer without service 30 is left after its refusal;
 *  never while moving. */
static void scCompOutputs() {
    sim::others.enabled = true;
    sim::others.defogOn = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    char why[96] = "";
    compRequestScan(why, sizeof why);
    compIdle(120);
    const int biu = foundIndex(0x750), meter = foundIndex(0x7C0);
    const double t0 = tNow();
    check(biu >= 0 && compRequestOutputs((size_t)biu, why, sizeof why), "the output search starts", why);
    compIdle(120);
    CompFound f;
    compFoundAt(biu, f);
    std::string outs;
    for (uint8_t k = 0; k < f.nOut; k++)
        outs += fmt("%s%02X(%s%02X)", k ? " " : "", f.outId[k], f.outCode[k] ? "refused " : "state ",
                    f.outCode[k] ? f.outCode[k] : f.outState[k][0]);
    check(f.outputs == OUT_DONE && f.nOut == 3 && f.outId[0] == 0x01 && f.outId[1] == 0x02 && f.outId[2] == 0x10 &&
          f.outCode[2] == 0 && f.outState[2][0] == 1, "its outputs: 01, 02 and 10, each with its state",
          fmt("%s in %.0f s", outs.c_str(), tNow() - t0));
    bool onlyReport = !sim::others.ioAsked.empty();
    for (const auto &q : sim::others.ioAsked) onlyReport &= q.second == 0x01;
    check(onlyReport && sim::others.actuated == 0, "nothing switched: only \"report current state\" asked",
          fmt("%zu requests, %d actuations", sim::others.ioAsked.size(), sim::others.actuated));
    const size_t before = sim::others.ioAsked.size();
    check(meter >= 0 && compRequestOutputs((size_t)meter, why, sizeof why), "the meter's search starts", why);
    compIdle(60);
    compFoundAt(meter, f);
    check(f.outputs == OUT_NO_SERVICE && sim::others.ioAsked.size() - before == 1, "it has no service 30: one request",
          fmt("%zu requests", sim::others.ioAsked.size() - before));
    sim::speedOverride = [](double) { return 40.0; };
    runUntil(tNow() + 3);
    check(!compRequestOutputs((size_t)biu, why, sizeof why) && std::strstr(why, "moving"), "refused while moving", why);
    commonChecks();
}

/** The learner learns from a computer's read block as from a broadcast frame:
 *  the body computer's block 0x50 carries the battery voltage (byte 8, 0.1 V
 *  a count - the frame-table row "0x750 21 50 · 8-15"), and the ECU's own
 *  figure (SSM2 0x1C) proposes it there and confirms it. Other extended
 *  frames stay out of the learner. */
static void scCompLearn() {
    sim::others.enabled = true;
    sim::others.battRamp = true;
    storedConfig(R"({"reads":[{"tx":1872,"rx":1880,"lid":80,"ms":250}]})");
    boot();
    runUntil(260);
    const SigInfo b = learnedFor(METRIC_ID_BATT_VOLTAGE);
    const uint32_t row = compPseudo(0x750, 0x50, 1);
    check(b.found && b.s.canId == row && b.s.extended && b.s.startBit == 0 && b.s.bitLength == 8 &&
          std::fabs(b.s.scale - 0.1f) < 0.01f, "battery voltage learned in the body computer's block",
          b.found ? sigStr(b) : "not found");
    check(b.found && b.s.mode == SIG_VERIFIED, "...and confirmed against the ECU", b.found ? fmt("mode %u", b.s.mode) : "");
    float v = 0; uint32_t age = 0; uint8_t src = 0;
    const bool have = metricLookup(METRIC_ID_BATT_VOLTAGE, v, age, src);
    check(have && std::fabs(v - sim::battVolts()) < 0.1f, "published from it", fmt("%.2f V (car %.2f V)", v, sim::battVolts()));
    commonChecks();
}

/** Both guards off - the car's settings: bus-off after bus-off (the car had 200
 *  in five minutes, 2026-11-28) and the master never switches itself to
 *  listen-only nor pauses its requests: the storm breaker and the backoff are
 *  the guards' behaviour, not the owner's. Turning a guard on brings them back;
 *  turning both off again ends a latch at once. */
static void scBusOffGuardsOff() {
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":2,"guard":false,"rx_guard":false,"start_delay_s":0})";
    boot();
    runUntil(5);
    for (double t = 5; t < 20; t += 1.5) { faults.busOffNow = true; runUntil(t + 1.5); }
    MasterStats st; masterGetStats(st);
    const int offs = evCount(EVT_BUS_OFF);
    check(offs >= 8 && !st.busOffStorm && !st.guardSilent && controller().mode == TWAI_MODE_NORMAL,
          "ten bus-offs in 15 s: still in normal mode", fmt("%d bus-offs, storm %d, mode %d", offs,
          (int)st.busOffStorm, (int)controller().mode));
    check(st.busOffBackoffMs == 0, "no backoff", fmt("%u ms", st.busOffBackoffMs));
    const uint64_t asked = txCount(isObdReq, 5, 20);
    check(asked > 15 * 10, "the requests went on throughout", fmt("%llu in 15 s", (unsigned long long)asked));
    // The owner turns the receive-error guard on: the guards' behaviour is back.
    {
        Cfg.lock(); Cfg.rxGuardEnabled = true; Cfg.unlock();
    }
    faults.busOffNow = true;
    runUntil(23);
    masterGetStats(st);
    check(st.guardSilent && controller().mode == TWAI_MODE_LISTEN_ONLY, "with rx_guard on, a bus-off latches listen-only",
          fmt("mode %d", (int)controller().mode));
    // ...and off again: the latch ends without Resume.
    {
        Cfg.lock(); Cfg.rxGuardEnabled = false; Cfg.unlock();
    }
    runUntil(26);
    masterGetStats(st);
    check(!st.busOffStorm && controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 25, 26) > 0,
          "both off again: back to normal mode and asking", fmt("storm %d mode %d", (int)st.busOffStorm,
          (int)controller().mode));
}

/** SSM2 multi-address 0xA8 rejected with NRC 0x12 (2009 Subaru 5B443C4107):
 *  steps straight down to batch 1, stops wasting multi-address reads, and reads
 *  both 1-byte and 2-byte parameters (0x10E odometer) cleanly. */
static void scSsmNrc12Batch1() {
    ecu.ssmMaxAddrs = 1;
    ecu.ssmSizeNrc  = 0x12;
    ecu.odometerKm  = 98764;
    // Enable 1-byte knock corr (0x22) and 2-byte odometer (0x10E)
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1,"start_delay_s":0,"ssm":[
        {"addr":34,"bytes":1,"signed":false,"scale":0.5,"offset":-64,"metric":8193,"enabled":true,"period":100,"cap_byte":3,"cap_bit":2,"name":"Knock corr"},
        {"addr":270,"bytes":2,"signed":false,"scale":2,"offset":0,"metric":8250,"enabled":true,"period":200,"cap_byte":34,"cap_bit":2,"name":"Odometer"}
    ]})";
    boot();
    runUntil(25);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.batch == 1, "SSM2 stepped down to batch 1 on 7F A8 12",
          fmt("init=%d batch=%u nrcs=%u", (int)ss.initOk, ss.batch, ss.nrcs));
    check(ss.nrcs <= 2 && ss.responses > 20, "stopped wasting multi-address requests",
          fmt("nrcs=%u ok=%u", ss.nrcs, ss.responses));
    const uint64_t ffLate = txCount([](const twai_message_t &m) { return isSsm(m) && (m.data[0] & 0xF0) == 0x10; }, 10, 25);
    check(ffLate == 0, "no ISO-TP multi-address First Frames sent after step-down", fmt("%llu", (unsigned long long)ffLate));
    float odo = 0;
    const bool gotOdo = masterOdometer(odo);
    const sim::Shown *so = shown(METRIC_ID_SSM_ODOMETER);
    check(gotOdo && std::fabs(odo - 98764.0f) <= 2.1f && so && std::fabs(so->value - 98764.0) <= 2.1,
          "2-byte SSM2 parameter (odometer) read via sequential 1-byte 0xA8",
          fmt("got=%d odo=%.1f", (int)gotOdo, odo));
    check(shown(METRIC_ID_SSM_KNOCK_CORR) != nullptr, "1-byte SSM2 parameter read cleanly");
    commonChecks();
}

/**
 * Engine alerts in time (2026-12-23). The car's ECU takes one address a read
 * (7F A8 12 otherwise), so each of its SSM2 values is a request of its own; all
 * asked at one period they came round every 5.2 to 6.3 s (5.7 s on his drives of
 * December), and a 3 s burst of misfires had an even chance of not being seen.
 * His settings now say what each is worth: fine knock, the four roughness
 * counters and the A/F correction every second, the rest every 2 to 5 s, 60 ms
 * between requests (200 before). Every alert's value comes round in about
 * 1.3 s, none of the others later than before, OBD-II keeps its pace, and every
 * burst is on the radio while it lasts.
 */
static void scSsmAlertPace() {
    const std::string text = readFixture("car_config_2026-12-23.json");
    check(!text.empty(), "the car's settings of 2026-12-23");
    if (text.empty()) return;
    simfs::files["/config.json"] = text;
    wireAs(text);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;     // the car's ECU,
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;                       // at its own pace
    // Cylinder 4 misfires for 3 s every 13.4 s, as on Dec 2 (32 counts).
    auto burst = [](double t) { return t >= 45 && std::fmod(t - 45, 13.4) < 3.0; };
    ecu.ssmOverride = [&](uint32_t a) { return a == 0xD9 ? (burst(tNow()) ? 32 : 0) : -1; };
    boot();
    runUntil(40);
    const uint64_t obd0 = sim::obdRequests;
    int bursts = 0, seen = 0;
    double worstSeen = 0, began = 0;
    bool was = false, got = false;
    while (tNow() < 160) {
        loop();
        const bool b = burst(tNow());
        if (b && !was) { bursts++; began = tNow(); got = false; }
        was = b;
        const sim::Shown *r = shown(METRIC_ID_SSM_ROUGH_C4);
        if (b && !got && r && r->value > 30) { got = true; seen++; worstSeen = std::max(worstSeen, tNow() - began); }
    }
    ecu.ssmOverride = nullptr;
    Ssm2Status ss; ssm2GetStatus(ss);
    check(ss.initOk && ss.batch == 1, "one address a read", fmt("init=%d batch=%u", (int)ss.initOk, ss.batch));

    // When each address was asked: its average round and its longest wait.
    std::map<uint32_t, std::vector<double>> at;
    for (const auto &r : sim::transmitted)
        if (isSsm(r.msg) && r.msg.data[0] == 5 && r.msg.data[1] == 0xA8 && tOf(r.tUs) >= 40 && tOf(r.tUs) < 160)
            at[(uint32_t)r.msg.data[3] << 16 | r.msg.data[4] << 8 | r.msg.data[5]].push_back(tOf(r.tUs));
    auto round = [&](uint32_t a, double &longest) {
        const std::vector<double> &t = at[a];
        longest = t.size() > 1 ? 0 : 999;
        for (size_t i = 1; i < t.size(); i++) longest = std::max(longest, t[i] - t[i - 1]);
        return t.size() > 1 ? (t.back() - t.front()) / (t.size() - 1) : 999.0;
    };
    double slowest = 0, longest = 0, w = 0;
    for (uint32_t a : {0x199u, 0xCEu, 0xCFu, 0xD8u, 0xD9u, 0x09u}) {
        slowest = std::max(slowest, round(a, w));
        longest = std::max(longest, w);
    }
    check(slowest <= 1.5 && longest <= 2.5, "knock, the four cylinders and the A/F correction every 1.5 s or sooner",
          fmt("slowest %.2f s a round, longest wait %.2f s", slowest, longest));
    // The switch bytes nothing else delivers give way to them, by a second at most.
    double swSlow = 0, swLong = 0; std::string swText; size_t swN = 0;
    for (uint32_t a : {0x62u, 0x63u, 0x64u, 0x65u, 0x68u, 0x121u}) {
        if (at[a].size() < 2) continue;
        const double r = round(a, w);
        swN++; swSlow = std::max(swSlow, r); swLong = std::max(swLong, w);
        swText += fmt(" 0x%03X every %.2f s", (unsigned)a, r);
    }
    check(swN >= 2 && swSlow <= 2.4 && swLong <= 3.0, "fans, fuel pump and starter still asked, every 2 s",
          swText + fmt(", longest wait %.2f s", swLong));
    double others = 0; uint32_t which = 0; size_t n = 0;
    Cfg.lock();
    const auto rows = Cfg.ssm;
    Cfg.unlock();
    for (const auto &e : rows) {
        if (!e.enabled) continue;
        n++;
        const double r = round(e.address, w);
        if (r > others) { others = r; which = e.address; }
    }
    check(n == 21 && others <= 6.3, "none of the 21 asked for later than before (every 5.2 to 6.3 s)",
          fmt("%zu values, 0x%03X every %.2f s", n, (unsigned)which, others));
    const double obd = (sim::obdRequests - obd0) / 120.0;
    check(obd >= 22, "OBD-II keeps its pace (24.9 a second before)", fmt("%.1f a second", obd));
    check(bursts >= 8 && seen == bursts && worstSeen <= 2.0, "every 3 s burst of misfires is on the radio in 2 s",
          fmt("%d of %d, the slowest after %.2f s", seen, bursts, worstSeen));
    // Refused: several addresses a read, and a block of them - once each.
    check(ss.errors == 0 && ss.nrcs <= 2, "no request failed", fmt("%u errors, %u refusals", ss.errors, ss.nrcs));
    commonChecks();
}

/**
 * One address a read, and room for more: the switch bytes are asked every
 * second, as before - they give way only to engine values that are waiting
 * (ssm_alert_pace).
 */
static void scSsmSwitchRoom() {
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":1,"start_delay_s":0})";
    boot();
    Cfg.lock();                       // two engine values and nothing else wanted
    for (auto &e : Cfg.ssm) { e.enabled = e.address == 0x11 || e.address == 0x15; e.periodMs = 1000; }
    Cfg.generation++;
    Cfg.unlock();
    runUntil(60);
    std::map<uint32_t, std::vector<double>> at;
    for (const auto &r : sim::transmitted)
        if (isSsm(r.msg) && r.msg.data[0] == 5 && r.msg.data[1] == 0xA8 && tOf(r.tUs) >= 20)
            at[(uint32_t)r.msg.data[3] << 16 | r.msg.data[4] << 8 | r.msg.data[5]].push_back(tOf(r.tUs));
    double slowest = 0; std::string text; size_t n = 0;
    for (uint32_t a : {0x62u, 0x63u, 0x64u, 0x65u, 0x68u, 0x121u}) {
        const std::vector<double> &t = at[a];
        if (t.size() < 2) continue;
        const double r = (t.back() - t.front()) / (t.size() - 1);
        n++; slowest = std::max(slowest, r);
        text += fmt(" 0x%03X every %.2f s", (unsigned)a, r);
    }
    check(n >= 3 && slowest <= 1.25, "with room on the channel each switch byte is asked every second", text);
    commonChecks();
}

/** Each SSM2 address answers with a byte of its own, so that a value shown can
 *  be told to be its own address's and no other's. */
static int ssmOwnByte(uint32_t a) { return (int)(40 + (a * 7 + (a >> 8) * 13) % 90); }

/** The SSM2 rows asked for whose value on the displays is not their own
 *  address's answer: a reading taken for another one's. */
static int ssmMixedUp(const std::vector<RtSsm> &rows) {
    int bad = 0;
    for (const auto &e : rows) {
        if (!e.enabled || e.isSigned) continue;
        const sim::Shown *s = shown(e.metricId);
        if (!s || sourceOf(e.metricId) != SRC_SSM) continue;
        const int raw = e.bytes == 2 ? ssmOwnByte(e.address) << 8 | ssmOwnByte(e.address + 1) : ssmOwnByte(e.address);
        if (std::fabs(s->value - (raw * e.scale + e.offset)) > std::fabs(e.scale) * 0.5f) bad++;
    }
    return bad;
}

/**
 * Answers to SSM2 reads that never come: one in twelve, as on the car's drive of
 * 2026-12-04 (257 of 2,918: bus errors, and the flash being written). Each held
 * the bus for ssm_to, a second - OBD-II's questions as well: 257 of its 892 s.
 * The ECU answers in 19 ms, and once that is known a read waits 150: the engine
 * alerts and OBD-II keep nearly the pace they have with nothing lost.
 */
static void scSsmLostAnswers() {
    const std::string text = readFixture("car_config_2026-12-23.json");
    check(!text.empty(), "the car's settings of 2026-12-23");
    if (text.empty()) return;
    simfs::files["/config.json"] = text;
    wireAs(text);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;
    ecu.ssmOverride = ssmOwnByte;
    ecu.ssmLoseEveryN = 12;
    boot();
    runUntil(40);
    Cfg.lock();
    const auto rows = Cfg.ssm;
    Cfg.unlock();
    const uint64_t obd0 = sim::obdRequests;
    const uint32_t lost0 = sim::ssmLost;
    int mixed = 0;
    while (tNow() < 140) { loop(); mixed = std::max(mixed, ssmMixedUp(rows)); }
    std::map<uint32_t, std::vector<double>> at;
    for (const auto &r : sim::transmitted)
        if (isSsm(r.msg) && r.msg.data[0] == 5 && r.msg.data[1] == 0xA8 && tOf(r.tUs) >= 40 && tOf(r.tUs) < 140)
            at[(uint32_t)r.msg.data[3] << 16 | r.msg.data[4] << 8 | r.msg.data[5]].push_back(tOf(r.tUs));
    double slowest = 0;
    for (uint32_t a : {0x199u, 0xCEu, 0xCFu, 0xD8u, 0xD9u, 0x09u})
        slowest = std::max(slowest, at[a].size() > 1 ? (at[a].back() - at[a].front()) / (at[a].size() - 1) : 999.0);
    const uint32_t lost = sim::ssmLost - lost0;
    const double obd = (sim::obdRequests - obd0) / 100.0;
    Ssm2Status ss; ssm2GetStatus(ss);
    check(lost > 60, "one answer in twelve lost", fmt("%u in 100 s", lost));
    check(slowest <= 1.6, "the engine alerts still come round every 1.6 s or sooner", fmt("%.2f s", slowest));
    check(obd >= 21, "OBD-II keeps its pace", fmt("%.1f requests a second", obd));
    check(ss.active && ss.initOk, "SSM2 never given up");
    check(mixed == 0, "every value its own address's", fmt("%d mixed up", mixed));
    ecu.ssmOverride = nullptr;
    commonChecks();
}

/**
 * ...and answers that come after all: one in twenty-five takes 160 to 460 ms,
 * and every other read of a two-byte value, the ECU on it alone until it is
 * given. "E8 xx" does not name its address: the late answer for the first byte
 * taken for the read asked again, that one's would be taken for the second
 * byte's. The next read waits until the engine computer has answered another
 * question since - or, with OBD-II off, until ssm_to is over.
 */
static void ssmSlowRun(bool obd) {
    std::string text = readFixture("car_config_2026-12-23.json");
    check(!text.empty(), "the car's settings of 2026-12-23");
    if (text.empty()) return;
    if (!obd) {
        JsonDocument d;
        deserializeJson(d, text);
        d["diag_mode"] = DIAG_MODE_SSM;
        text.clear();
        serializeJson(d, text);
    }
    simfs::files["/config.json"] = text;
    wireAs(text);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;
    ecu.ssmOverride = ssmOwnByte;
    int reads = 0, twos = 0;
    ecu.ssmSlow = [&](uint32_t a) -> uint32_t {
        if (tNow() < 20) return 0;                        // its usual pace first
        const uint32_t us = 160000 + (++reads * 37) % 300 * 1000;
        const bool two = a == 0x10E || a == 0x18;
        return (two && ++twos % 2) || (!two && reads % 25 == 0) ? us : 0;
    };
    boot();
    runUntil(40);
    Cfg.lock();
    const auto rows = Cfg.ssm;
    Cfg.unlock();
    const uint32_t slow0 = sim::ssmSlowed;
    int mixed = 0, seen = 0;
    while (tNow() < 120) { loop(); mixed = std::max(mixed, ssmMixedUp(rows)); }
    for (const auto &e : rows) seen += e.enabled && sourceOf(e.metricId) == SRC_SSM;
    Ssm2Status ss; ssm2GetStatus(ss);
    check(sim::ssmSlowed - slow0 >= 20, "answers that take 160 to 460 ms", fmt("%u in 80 s", sim::ssmSlowed - slow0));
    check(seen >= 15 && mixed == 0, "no late answer taken for another address's", fmt("%d values, %d mixed up", seen, mixed));
    check(ss.active && ss.initOk, "SSM2 goes on");
    ecu.ssmOverride = nullptr;
    ecu.ssmSlow = nullptr;
    commonChecks();
}
static void scSsmSlowAnswer() { ssmSlowRun(true); }
static void scSsmSlowAnswerAlone() { ssmSlowRun(false); }

/**
 * SSM2's block read (A0), which nobody has asked the car's ECU for: the master
 * finds out by itself, once, the car standing, against single reads of the same
 * addresses. With it 27 single reads become 13 blocks of a frame each: values
 * come round up to three times as often, for no more of the bus. Without it -
 * refused, silent, other bytes - all stays as it was, one question or three
 * later. The owner's settings and his ECU's pace; each address answers with a
 * byte of its own.
 */
struct BlockSeen {
    double alerts = 0, others = 0, obd = 0, ssm = 0;   ///< Rounds [s], and requests a second, 60 to 140 s.
    size_t trial = 0, blocks = 0;                      ///< A0 requests up to 40 s, and from 60 s on.
    double firstAt = 0;
    int    mixed = 0, seen = 0;
    Ssm2Status ss;
};
static BlockSeen ssmBlockRun(double (*speed)(double)) {
    BlockSeen o;
    const std::string text = readFixture("car_config_2026-12-23.json");
    check(!text.empty(), "the car's settings of 2026-12-23");
    if (text.empty()) return o;
    simfs::files["/config.json"] = text;
    wireAs(text);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;
    ecu.cfFirstUs = 15000; ecu.cfGapUs = 10000;
    ecu.ssmOverride = ssmOwnByte;
    sim::speedOverride = speed;
    boot();
    runUntil(60);
    Cfg.lock();
    const auto rows = Cfg.ssm;
    Cfg.unlock();
    const uint64_t obd0 = sim::obdRequests, ssm0 = sim::ssmRequests;
    while (tNow() < 140) { loop(); o.mixed = std::max(o.mixed, ssmMixedUp(rows)); }
    o.obd = (sim::obdRequests - obd0) / 80.0;
    o.ssm = (sim::ssmRequests - ssm0) / 80.0;
    std::map<uint32_t, std::vector<double>> at;        // when each address was asked for
    for (const auto &r : sim::transmitted) {
        const uint8_t *d = r.msg.data;
        const double t = tOf(r.tUs);
        if (!isSsm(r.msg) || (d[0] & 0xF0) || (d[1] != 0xA8 && d[1] != 0xA0)) continue;
        const uint32_t a = (uint32_t)d[3] << 16 | d[4] << 8 | d[5];
        if (d[1] == 0xA0) {
            if (!o.firstAt) o.firstAt = t;
            if (t < 60) o.trial++; else o.blocks++;
        }
        if (t < 60) continue;
        for (int i = 0; i < (d[1] == 0xA0 ? d[6] + 1 : 1); i++) at[a + i].push_back(t);
    }
    auto round = [&](uint32_t a) { const auto &t = at[a]; return t.size() > 1 ? (t.back() - t.front()) / (t.size() - 1) : 999.0; };
    for (uint32_t a : {0x199u, 0xCEu, 0xCFu, 0xD8u, 0xD9u, 0x09u}) o.alerts = std::max(o.alerts, round(a));
    for (const auto &e : rows) {
        if (!e.enabled) continue;
        o.others = std::max(o.others, round(e.address));
        o.seen += sourceOf(e.metricId) == SRC_SSM && shown(e.metricId);
    }
    ssm2GetStatus(o.ss);
    ecu.ssmOverride = nullptr;
    sim::speedOverride = nullptr;
    return o;
}
static std::string blockText(const BlockSeen &o) {
    return fmt("alerts every %.2f s, all within %.2f s; %.1f SSM2 and %.1f OBD-II requests a second", o.alerts, o.others,
               o.ssm, o.obd);
}
/** Standing at a light for the first 45 s, then driving. */
static double lightsThenGo(double t) { return t < 45 ? 0 : 60; }

static void scSsmBlockReads() {
    ecu.ssmBlock = EcuConfig::BLOCK_YES;
    const BlockSeen o = ssmBlockRun(lightsThenGo);
    check(o.firstAt > 0 && o.firstAt < 45, "asked for while the car stood", fmt("at %.1f s", o.firstAt));
    check(o.ss.block == 6 && o.blocks > 300, "in use, blocks of up to 6 bytes", fmt("%zu in 80 s", o.blocks));
    check(o.alerts <= 0.8 && o.others <= 2.0, "every value more often (1.15 and 5.2 s one at a time)", blockText(o));
    check(o.obd >= 23.5 && o.ssm <= 12.5, "for no more of the bus", blockText(o));
    check(o.seen >= 20 && o.mixed == 0, "each value its own address's", fmt("%d values, %d mixed up", o.seen, o.mixed));
    check(o.ss.errors == 0, "no request failed", fmt("%u errors", o.ss.errors));
    commonChecks();
}

/** Refused: one question, and nothing else is different from before. */
static void scSsmBlockRefused() {
    const BlockSeen o = ssmBlockRun(lightsThenGo);
    check(o.trial == 1 && o.blocks == 0 && o.ss.block == 0, "asked once, never again", fmt("%zu", o.trial + o.blocks));
    check(o.alerts <= 1.5 && o.others <= 6.3 && o.obd >= 22, "the single reads as they were", blockText(o));
    check(o.seen >= 20 && o.mixed == 0, "each value its own address's", fmt("%d values, %d mixed up", o.seen, o.mixed));
    commonChecks();
}

/** No answer at all: three questions, and none of what follows takes a late one. */
static void scSsmBlockSilent() {
    ecu.ssmBlock = EcuConfig::BLOCK_SILENT;
    const BlockSeen o = ssmBlockRun(lightsThenGo);
    check(o.trial >= 1 && o.trial <= 3 && o.blocks == 0 && o.ss.block == 0, "asked three times at most", fmt("%zu", o.trial));
    check(o.alerts <= 1.5 && o.others <= 6.3 && o.obd >= 22, "the single reads as they were", blockText(o));
    check(o.seen >= 20 && o.mixed == 0 && o.ss.active, "each value its own address's",
          fmt("%d values, %d mixed up", o.seen, o.mixed));
    commonChecks();
}

/** Answered, with something else than those addresses: not believed. */
static void scSsmBlockWrong() {
    ecu.ssmBlock = EcuConfig::BLOCK_WRONG;
    const BlockSeen o = ssmBlockRun(lightsThenGo);
    check(o.trial == 1 && o.blocks == 0 && o.ss.block == 0, "caught by the first single read", fmt("%zu", o.trial));
    check(o.seen >= 20 && o.mixed == 0, "nothing of it on the displays", fmt("%d values, %d mixed up", o.seen, o.mixed));
    check(o.alerts <= 1.5 && o.others <= 6.3, "the single reads as they were", blockText(o));
    commonChecks();
}

/**
 * One value the ECU passes over in silence - a row of the owner's own, for an
 * address it does not have. Asked again at once as the most overdue, for ever,
 * it kept every other value from being asked at all. Three silent answers and
 * the others go first; one of them answered, and it is dropped. In a block:
 * what else is in it is read one at a time. @p from: silent from then on.
 */
static void ssmSilentRun(bool obd, bool blocks, double from) {
    JsonDocument d;
    check(!deserializeJson(d, readFixture("car_config_2026-12-23.json")), "the car's settings of 2026-12-23");
    if (d.isNull()) return;
    if (!obd) d["diag_mode"] = DIAG_MODE_SSM;
    JsonObject own = d["ssm"].add<JsonObject>();
    own["addr"] = 0x10; own["bytes"] = 1; own["scale"] = 1; own["offset"] = 0; own["metric"] = 0x2F01;
    own["enabled"] = true; own["period"] = 1000; own["name"] = "my own";
    std::string text;
    serializeJson(d, text);
    simfs::files["/config.json"] = text;
    wireAs(text);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;
    if (blocks) ecu.ssmBlock = EcuConfig::BLOCK_YES;
    sim::speedOverride = lightsThenGo;
    boot();
    runUntil(from);
    ecu.ssmIgnore = 0x10;
    runUntil(40);
    std::map<uint32_t, uint64_t> r0 = sim::ssmAddrReads;
    runUntil(100);
    uint64_t least = UINT64_MAX;
    for (uint32_t a : {0x199u, 0xCEu, 0xCFu, 0xD8u, 0xD9u, 0x09u}) least = std::min(least, sim::ssmAddrReads[a] - r0[a]);
    Ssm2Status ss; ssm2GetStatus(ss);
    check(least >= (blocks ? 70u : 48u), "the engine alerts go on beside it",
          fmt("%llu readings of the slowest in 60 s, %u errors", (unsigned long long)least, ss.errors));
    check(ss.errors >= 3 && ss.errors <= 14, "asked for a few times, then left out", fmt("%u unanswered", ss.errors));
    check(ss.initOk && ss.block == (blocks ? 6 : 0), "SSM2 up", fmt("block %u", ss.block));
    ecu.ssmIgnore = 0;
    sim::speedOverride = nullptr;
    commonChecks();
}
static void scSsmSilentAddress() { ssmSilentRun(true, false, 0); }
static void scSsmSilentAlone()   { ssmSilentRun(false, false, 20); }       // it answered at first
static void scSsmSilentBlock()   { ssmSilentRun(true, true, 12); }         // ...while the blocks were found

/** Blocks, but not across an address the ECU does not have (0x00F here), and
 *  one answer in twelve lost: one at a time there, blocks elsewhere, and still
 *  no value taken for another's. */
static void scSsmBlockHole() {
    ecu.ssmBlock = EcuConfig::BLOCK_YES;
    ecu.ssmBlockHole = 0x0F;
    ecu.ssmLoseEveryN = 12;
    const BlockSeen o = ssmBlockRun(lightsThenGo);
    check(o.ss.block == 6 && o.blocks > 200, "blocks in use around it", fmt("%zu in 80 s", o.blocks));
    check(o.ss.nrcs == 2, "refused once, and never asked for again", fmt("%u refusals", o.ss.nrcs));
    check(o.alerts <= 1.2 && o.others <= 2.6, "still faster than one at a time (1.4 and 5.5 s)", blockText(o));
    check(o.seen >= 20 && o.mixed == 0, "each value its own address's", fmt("%d values, %d mixed up", o.seen, o.mixed));
    commonChecks();
}

/** A master that starts on the move asks nothing new before the car stands. */
static void scSsmBlockMoving() {
    ecu.ssmBlock = EcuConfig::BLOCK_YES;
    const BlockSeen o = ssmBlockRun([](double t) { return t < 100 ? 60.0 : 0.0; });
    check(o.firstAt >= 100, "no block asked for while it moves", fmt("the first at %.1f s", o.firstAt));
    check(o.ss.block == 6, "and at the first stop they are found");
    commonChecks();
}

/**
 * ...and how the owner gets there: a file of just those settings ("ssm_gap" and
 * the SSM2 table) uploaded on the portal while the master runs on the ones it
 * had. The readings speed up without a restart, and nothing else changes - not
 * the learned signals, nor a Wi-Fi password he set since.
 */
static void scSsmAlertUpload() {
    const std::string text = readFixture("car_config_2026-12-23.json");
    JsonDocument now, before, part;
    check(!deserializeJson(now, text), "the car's settings of 2026-12-23");
    if (now.isNull()) return;
    before.set(now);
    before["ssm_gap"] = 200;
    for (JsonObject e : before["ssm"].as<JsonArray>()) if (e["enabled"] | false) e["period"] = 250;
    before["ap_pass"] = "his own password";
    std::string old, file;
    serializeJson(before, old);
    part["ssm_gap"] = now["ssm_gap"];
    part["ssm"] = now["ssm"];
    serializeJson(part, file);
    simfs::files["/config.json"] = old;
    wireAs(old);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12; ecu.ssmPartialCaps = true;
    ecu.replyLatencyUs = 9500; ecu.ssmLatencyUs = 19000;
    boot();
    runUntil(40);
    auto knocks = [](double a, double b) {
        return txCount([](const twai_message_t &m) {
            return isSsm(m) && m.data[0] == 5 && m.data[1] == 0xA8 && m.data[4] == 0x01 && m.data[5] == 0x99; }, a, b);
    };
    const uint64_t slow = knocks(15, 40);
    before.clear();
    Cfg.toJson(before);                             // as they stand: this ECU's VIN and PIDs are in them
    std::string why;
    check(portalPost(file.c_str(), &why), "the file of two settings is taken", why);
    before["ssm_gap"] = now["ssm_gap"];
    before["ssm"] = now["ssm"];
    for (const char *where : {"in use", "in the flash"}) {
        JsonDocument after;
        if (!strcmp(where, "in use")) Cfg.toJson(after);
        else deserializeJson(after, simfs::files["/config.json"]);
        std::vector<std::string> diffs;
        jsonDiff(before.as<JsonVariantConst>(), after.as<JsonVariantConst>(), "config", diffs);
        for (size_t i = 0; i < diffs.size() && i < 20; i++) std::printf("      %s\n", diffs[i].c_str());
        check(diffs.empty() && !strcmp(after["ap_pass"] | "", "his own password") && after["signals"].size() == 83,
              fmt("nothing else changed, %s", where).c_str(),
              fmt("%u differences, %u signals", (unsigned)diffs.size(), (unsigned)after["signals"].size()));
    }
    runUntil(70);
    const uint64_t fast = knocks(45, 70);
    check(slow <= 6 && fast >= 17, "fine knock from every 5 s to every 1.3 s, without a restart",
          fmt("%llu then %llu readings in 25 s", (unsigned long long)slow, (unsigned long long)fast));
    commonChecks();
}

/** Module scan deduplication, OBD 01 00 fallback, stray reply rejection, and
 *  duplicate response-ID read blocking (0x700 vs 0x750). */
static void scCompScanDedup() {
    sim::others.enabled = true;
    sim::others.func700 = true;
    sim::others.injectStrayOn720 = true;
    ecu.skipTesterPresent = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(12);
    char why[96] = "";
    check(compRequestScan(why, sizeof why), "scan starts", why);
    check(compIdle(120), "scan finishes");
    const int ecm = foundIndex(0x7E0), tcm = foundIndex(0x7E1), biu = foundIndex(0x750),
              vdc = foundIndex(0x7DE), func = foundIndex(0x700), stray = foundIndex(0x720);
    check(ecm >= 0 && tcm >= 0, "ECM (0x7E0) and TCM (0x7E1) found via 01 00 despite skipping 3E 00",
          fmt("ecm=%d tcm=%d", ecm, tcm));
    check(biu >= 0 && vdc >= 0 && func < 0, "BIU (0x750) and VDC (0x7DE) deduplicated from functional 0x700",
          fmt("biu=%d vdc=%d 0x700=%d", biu, vdc, func));
    check(stray < 0, "stray 0x720 -> 0x76E reply dropped by direct PH_VERIFY re-query");
    // Verify MasterConfig::fromJson deduplicates colliding reads (0x700 -> 0x758 vs 0x750 -> 0x758)
    portalPost(R"({"reads":[{"tx":1792,"rx":1880,"lid":48,"ms":500},{"tx":1872,"rx":1880,"lid":48,"ms":500}]})");
    Cfg.lock();
    const size_t nReads = Cfg.reads.size();
    const uint32_t keptTx = nReads ? Cfg.reads[0].tx : 0;
    Cfg.unlock();
    check(nReads == 1 && keptTx == 0x750, "colliding 0x700/0x750 -> 0x758 reads deduplicated to physical 0x750",
          fmt("n=%zu tx=0x%X", nReads, keptTx));
    commonChecks();
}

/** Auto-learner DFCO guard (0x705 dropping to 0 at > 1000 RPM never learned as
 *  MAF) and metric arbitration (negative raw MAF rejected; disabling raw
 *  signal immediately yields to OBD). */
static void scLearnGuardsAndArb() {
    ecu.maf705 = true;
    ecu.dfco705 = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2,"start_delay_s":0})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(120);
    const SigInfo maf = signalFor(METRIC_ID_MAF);
    check(!maf.found, "0x705 DFCO signal (drops to 0 at >1000 RPM) is NOT learned as MAF",
          maf.found ? sigStr(maf) : "");
    check(sourceOf(METRIC_ID_MAF) == SRC_OBD, "MAF stays on live OBD-II", fmt("src=%d", sourceOf(METRIC_ID_MAF)));
    // Inject a broken raw MAF signal producing negative values (-3.382 g/s):
    // metricRawPlausible() must reject it so live OBD MAF is never overwritten.
    portalPost(R"({"signals":[{"can_id":561,"ext":false,"start":0,"len":8,"be":false,"signed":false,)"
               R"("scale":-0.1,"offset":-3.382,"metric":272,"mode":1,"ref":0,"learned":false,"name":"bad maf"}]})");
    runUntil(125);
    double v = 0;
    check(shownNow(METRIC_ID_MAF, v) && v > 0.0 && sourceOf(METRIC_ID_MAF) == SRC_OBD,
          "negative raw MAF glitch rejected; live OBD MAF preserved", fmt("v=%.2f src=%d", v, sourceOf(METRIC_ID_MAF)));
    // Enable a valid raw RPM signal, confirm SRC_RAW, then disable it -> must
    // immediately release SRC_RAW ownership back to OBD without stale hold.
    portalPost(R"({"signals":[{"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,)"
               R"("scale":0.25,"offset":0,"metric":268,"mode":1,"ref":0,"learned":false,"name":"RPM"}]})");
    runUntil(127);
    check(sourceOf(METRIC_ID_RPM) == SRC_RAW, "raw RPM took SRC_RAW ownership");
    portalPost(R"({"signals":[{"can_id":561,"ext":false,"start":16,"len":16,"be":false,"signed":false,)"
               R"("scale":0.25,"offset":0,"metric":268,"mode":0,"ref":0,"learned":false,"name":"RPM"}]})");
    runUntil(129);
    check(sourceOf(METRIC_ID_RPM) == SRC_OBD, "disabling raw RPM yields ownership back to OBD immediately",
          fmt("src=%d", sourceOf(METRIC_ID_RPM)));
}

/** Auto-disable unsupported OBD-II PIDs (0x5C Oil temp, 0x5D Injection timing)
 *  and unsupported SSM2 addresses (0x113 Oil temp) once live ECU bitmaps arrive. */
static void scAutoDisableUnsupported() {
    ecu.ssmPartialCaps = true;
    simfs::files["/config.json"] = R"({"cfg_ver":5,"diag_mode":0,"start_delay_s":0,"pids":[
        {"pid":12,"enabled":true,"period":100},{"pid":16,"enabled":true,"period":150},
        {"pid":92,"enabled":true,"period":1000},{"pid":93,"enabled":true,"period":250}
    ],"ssm":[
        {"addr":60,"bytes":1,"signed":false,"scale":1,"offset":-50,"metric":8222,"enabled":true,"period":250,"cap_byte":7,"cap_bit":8,"name":"VVT R"},
        {"addr":275,"bytes":1,"signed":false,"scale":1,"offset":-40,"metric":348,"enabled":true,"period":1000,"cap_byte":35,"cap_bit":5,"name":"Oil temp"}
    ]})";
    boot();
    runUntil(10);
    bool pid5c = true, pid5d = true, pid0c = false, ssm113 = true, ssm3c = false;
    Cfg.lock();
    for (const auto &p : Cfg.pids) {
        if (p.pid == 0x5C) pid5c = p.enabled;
        if (p.pid == 0x5D) pid5d = p.enabled;
        if (p.pid == 0x0C) pid0c = p.enabled;
    }
    for (const auto &s : Cfg.ssm) {
        if (s.address == 0x113) ssm113 = s.enabled;
        if (s.address == 0x03C) ssm3c  = s.enabled;
    }
    Cfg.unlock();
    check(!pid5c && !pid5d && pid0c, "unsupported OBD PIDs 0x5C/0x5D auto-disabled, supported 0x0C kept",
          fmt("5C=%d 5D=%d 0C=%d", pid5c, pid5d, pid0c));
    check(!ssm113 && ssm3c, "unsupported SSM2 0x113 auto-disabled, supported 0x03C kept",
          fmt("113=%d 3C=%d", ssm113, ssm3c));
}

/** Cleaned 2009 Subaru Legacy B4 preset loads cleanly, enforces safe defaults,
 *  has no colliding reads or dead Impreza IDs, and decodes verified signals. */
static void scPresetLegacyB4() {
    FILE *f = std::fopen("../configs/subaru_2009_legacy_b4_ej204.json", "rb");
    if (!f) f = std::fopen("master/configs/subaru_2009_legacy_b4_ej204.json", "rb");
    check(f != nullptr, "preset file exists");
    if (!f) return;
    std::string text;
    char buf[4096]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    simfs::files["/config.json"] = text;
    s_keepSettle = true;
    boot();
    runUntil(2);
    check(Cfg.guardEnabled && Cfg.rxGuardEnabled && Cfg.txPassive && Cfg.txRecessiveHold,
          "safe bus protection flags enabled");
    check(Cfg.ssmBatchMax == 1 && Cfg.reqMaxHz == 20 && Cfg.canTiming == 0 && !Cfg.canSample875,
          "ssm_batch=1, req_max_hz=20, 80% SJW 3 timing (can_sp875=false)",
          fmt("batch=%u hz=%u timing=%u sp875=%d", Cfg.ssmBatchMax, Cfg.reqMaxHz, Cfg.canTiming, (int)Cfg.canSample875));
    check(sim::timing.samplePct == 80.0 && sim::timing.sjw == 3 && !sim::timing.triple,
          "TWAI installed with clean 80% SJW 3 timing", fmt("%.1f%% SJW %d", sim::timing.samplePct, sim::timing.sjw));
    check(Cfg.reads.size() == 1 && Cfg.reads[0].tx == 0x750 && Cfg.reads[0].rx == 0x758 && Cfg.reads[0].lid == 0x30,
          "single physical BIU read 0x750->0x758 21 30 (no 0x700 duplicate)");
    bool hasDead = false, hasFuelRate = false, hasMaf705 = false;
    for (const auto &sg : Cfg.signals) {
        if (sg.canId == 0x0D0 || sg.canId == 0x0D4 || sg.canId == 0x144 || sg.canId == 0x282 || sg.canId == 0x374)
            hasDead = true;
        if (sg.canId == 0x705 && sg.startBit == 24 && sg.metricId == METRIC_ID_FUEL_RATE) hasFuelRate = true;
        if (sg.canId == 0x705 && sg.metricId == METRIC_ID_MAF) hasMaf705 = true;
    }
    check(!hasDead && hasFuelRate && !hasMaf705, "dead Impreza signals gone; 0x705 B3-B4 mapped to Fuel Rate (350)");
    // Inject a Legacy B4 0x705 frame (Fuel Rate raw=200 -> 1.0 L/h) & 0x253 Gear Lever P (bits 28-29 = 3 -> 'P')
    faults.silenceBus = true;
    twai_message_t m705 = {}; m705.identifier = 0x705; m705.data_length_code = 8;
    const uint8_t d705[8] = {0, 100, 0, 200, 0, 0, 0, 0}; memcpy(m705.data, d705, 8);
    twai_message_t m253 = {}; m253.identifier = 0x253; m253.data_length_code = 8;
    const uint8_t d253[8] = {0, 0, 0, 0x30, 0, 0, 0, 0}; memcpy(m253.data, d253, 8);
    sim::injectFrame(m705);
    sim::injectFrame(m253);
    runUntil(2.5);
    double fr = 0, lv = 0;
    const bool gotFr = shownNow(METRIC_ID_FUEL_RATE, fr);
    const bool gotLv = shownNow(METRIC_ID_GEAR_LEVER, lv);
    check(gotFr && std::fabs(fr - 1.0) < 0.05, "0x705 decodes Fuel Rate", fmt("%.2f", fr));
    check(gotLv && (int)lv == 'P', "0x253 decodes Gear Lever P", fmt("%.0f", lv));
}

/**
 * Multi-ECU Trouble Code Scanner & Clearer across 5th-gen Subaru BM Legacy
 * computers: ECM (0x7E0 OBD-II), Lineartronic CVT TCM (0x7E1 UDS 19 02 fallback),
 * BIU (0x750 KWP2000 18 00 FF 00 & 14 40 00 group clear), ABS/VDC (0x7B0 UDS
 * 19 02), and Airbag SRS (0x780 KWP2000, protected from wildcard Clear All).
 */
static void scMultiEcuDtc() {
    sim::others.enabled  = true;
    sim::others.bmLegacy = true;
    sim::speedOverride   = [](double) { return 0.0; };
    ecu.tcmUdsOnly       = true;                    // JDM CVT TCM: speaks UDS 19 02 / 14 FF FF FF
    ecu.ecmStored        = {0x0700};                // P0700
    ecu.tcmStored        = {0x0841};                // P0841 CVT fluid press. sensor A perf.
    ecu.tcmPending       = {0x2764};                // P2764 Lock-up solenoid circuit low
    sim::others.biuDtcs  = {{0x8221, 0x60}, {0xD222, 0x00}}; // B0221 stored, U1222 pending
    sim::others.vdcDtcs  = {{0x4071, 0x08}};        // C0071 Steering angle sensor stored
    sim::others.srsDtcs  = {{0x9101, 0x60}};        // B1101 stored in Airbag SRS

    storedConfig(R"({"dtc_poll_s":0,"start_delay_s":0,"learn":false})");
    boot();
    runUntil(4.0);

    // 1. Trigger "Scan all ECUs" (as from the portal's button)
    codesRequestRead(true);
    for (int i = 0; i < 60; i++) {
        runUntil(tNow() + 0.25);
        CodesStatus cs; codesGetStatus(cs);
        if (cs.haveRead && !cs.busy) break;
    }
    runUntil(tNow() + 1.0);
    CodesStatus cs; codesGetStatus(cs);
    check(cs.haveRead && cs.allScanned && cs.n == 7, "all 7 codes discovered across 5 ECUs",
          fmt("n=%u note='%s'", cs.n, cs.note));
    check(shownValue(METRIC_ID_DTC_TOTAL) == 7, "all 7 codes published to displays",
          fmt("%.0f", shownValue(METRIC_ID_DTC_TOTAL)));

    // Verify 4-bit module packing on ESP-NOW display slots (stored codes come first)
    bool sawCvt = false, sawBiu = false, sawVdc = false, sawSrs = false, sawPendU1222 = false;
    for (int slot = 0; slot < 7; slot++) {
        const std::string sc = shownCode(slot);
        if (sc == "P0841 stored transmission") sawCvt = true;
        if (sc == "B0221 stored body")         sawBiu = true;
        if (sc == "C0071 stored abs/vdc")      sawVdc = true;
        if (sc == "B1101 stored airbag")       sawSrs = true;
        if (sc == "U1222 pending body")        sawPendU1222 = true;
    }
    check(sawCvt && sawBiu && sawVdc && sawSrs && sawPendU1222,
          "CVT (UDS), BIU (KWP), VDC (UDS) and SRS (KWP) codes unpacked with exact module & kind");
    check(!std::strcmp(dtcText(0x0841), "CVT fluid press. sensor A perf.") &&
          !std::strcmp(dtcText(0x8221), "Wiper deicer / lighting circuit") &&
          !std::strcmp(dtcText(0xD222), "BIU lost CAN from TCM/CVT"),
          "Subaru BM/CVT/BIU code descriptions resolved");
    check(cs.ecus[1].proto == DTC_PROTO_UDS && cs.ecus[2].proto == DTC_PROTO_KWP &&
          cs.ecus[3].proto == DTC_PROTO_UDS && cs.ecus[5].proto == DTC_PROTO_KWP,
          "each ECU's protocol (UDS vs KWP2000) detected and cached",
          fmt("tcm=%u biu=%u vdc=%u srs=%u", cs.ecus[1].proto, cs.ecus[2].proto, cs.ecus[3].proto, cs.ecus[5].proto));

    // 2. Per-ECU Clear: clear ONLY BIU (slot 2) -> uses fallback 14 40 00, leaves ECM/CVT/VDC/SRS intact
    char why[64] = "";
    check(codesRequestClearModule(2, why, sizeof why), "per-ECU clear queued for BIU (slot 2)", why);
    runUntil(tNow() + 6.0);
    codesGetStatus(cs);
    check(sim::others.biuCleared == 1 && sim::others.vdcCleared == 0 && sim::others.srsCleared == 0 &&
          sim::codesCleared == 0, "only BIU cleared (via KWP 14 40 00 fallback); other ECUs untouched",
          fmt("biu=%d vdc=%d srs=%d obd=%d", sim::others.biuCleared, sim::others.vdcCleared,
              sim::others.srsCleared, sim::codesCleared));
    check(cs.n == 5 && std::strstr(cs.clearNote, "body cleared") != nullptr,
          "BIU's 2 codes gone, remaining 5 codes still listed", fmt("n=%u '%s'", cs.n, cs.clearNote));

    // 3. Wildcard Clear All (-1): clears ECM (04), CVT TCM (14 FF FF FF), VDC (14 FF FF FF),
    //    and SAFELY SKIPS Airbag SRS (slot 5)!
    check(codesRequestClear(why, sizeof why), "Clear All queued", why);
    runUntil(tNow() + 7.0);
    codesGetStatus(cs);
    check(sim::codesCleared == 2 && sim::others.vdcCleared == 1 && sim::others.srsCleared == 0,
          "Clear All cleared ECM, UDS CVT TCM & VDC while protecting Airbag SRS",
          fmt("obd=%d vdc=%d srs=%d", sim::codesCleared, sim::others.vdcCleared, sim::others.srsCleared));
    check(cs.n == 1 && shownCode(0) == "B1101 stored airbag",
          "only SRS code remains after wildcard Clear All", shownCode(0));

    // 4. Explicit SRS clear (slot 5) works when directly targeted by user
    check(codesRequestClearModule(5, why, sizeof why), "explicit SRS clear queued", why);
    runUntil(tNow() + 6.0);
    codesGetStatus(cs);
    check(sim::others.srsCleared == 1 && cs.n == 0 && shownValue(METRIC_ID_DTC_TOTAL) == 0,
          "explicit SRS clear succeeded; 0 codes left anywhere", fmt("n=%u", cs.n));
    commonChecks();
}

/**
 * Talking to one computer, nothing built in: "Read its blocks" on the body
 * computer the scan found (0x750 here) asks who it is and 21 01-FE, keeping
 * every block that answers (30 40 41 50 51 52 53 54 in this simulator); Refresh
 * marks the changed bytes; the console refuses reset and an ID another module
 * sends on; the output test - only to the computer read, only in KOEO - is
 * given back after its time and at once when the engine starts. No settings
 * write (3B) is ever sent.
 */
static void scBiuBmLegacy() {
    sim::others.enabled    = true;
    sim::others.bmLegacy   = true;
    sim::speedOverride     = [](double) { return 0.0; };
    sim::rpmOverride       = [](double) { return 850.0; };   // engine running initially

    storedConfig(R"({"dtc_poll_s":0,"start_delay_s":0,"learn":false})");
    boot();
    runUntil(3.0);

    auto waitBiuIdle = [&]() {
        for (int i = 0; i < 400; i++) {
            runUntil(tNow() + 0.15);
            BiuStatus bs; biuGetStatus(bs);
            if (!bs.busy && !bs.cmd.busy) return bs;
        }
        BiuStatus bs; biuGetStatus(bs);
        return bs;
    };

    char why[96] = "";
    check(!biuRequestActuate(0x10, 0x01, 1500, why, sizeof why), "no output test before a computer is read", why);
    check(biuRequestProbe(0x750, 0x758, why, sizeof why), "Read its blocks starts", why);
    BiuStatus bs = waitBiuIdle();
    std::string lids;
    for (uint8_t i = 0; i < bs.nBlocks; i++) lids += fmt("%s%02X", i ? " " : "", bs.blocks[i].lid);
    check(bs.connected && !std::strcmp(bs.partId, "88281AJ000 BIU") && bs.nBlocks == 8 && bs.blocks[0].lid == 0x30,
          "who it is, and every block that answers 21 01-FE", fmt("part='%s' blocks %s", bs.partId, lids.c_str()));

    sim::others.biu30[2] = 0x99;
    check(biuRequestRefresh(why, sizeof why), "Refresh starts", why);
    bs = waitBiuIdle();
    check(bs.blocks[0].lid == 0x30 && bs.blocks[0].reads == 2 &&
          bs.blocks[0].prev[2] == 0x04 && bs.blocks[0].data[2] == 0x99, "the changed byte marked");

    const uint8_t badReset[2] = {0x11, 0x01};
    check(!biuRequestSend(0x750, 0x758, badReset, 2, why, sizeof why) && std::strstr(why, "blocked"),
          "ECUReset (0x11) refused", why);
    const uint8_t prog[2] = {0x10, 0x02}, ssmWrite[5] = {0xB8, 0x00, 0x00, 0x10, 0x01};
    check(!biuRequestSend(0x750, 0x758, prog, 2, why, sizeof why) && std::strstr(why, "blocked"),
          "a programming session (10 02) refused", why);
    check(!biuRequestSend(0x7E0, 0x7E8, ssmWrite, 5, why, sizeof why) && std::strstr(why, "engine off"),
          "an SSM2 write (B8) with the engine running refused", why);
    const uint8_t blockRead[6] = {0xA0, 0x00, 0x00, 0x00, 0x07, 0x05};
    check(biuRequestSend(0x7E0, 0x7E8, blockRead, 6, why, sizeof why), "SSM2's block read (A0) sent", why);
    waitBiuIdle();
    const uint8_t tpReq[2] = {0x3E, 0x00};
    check(!biuRequestSend(0x705, 0x70D, tpReq, 2, why, sizeof why) && std::strstr(why, "broadcasts"),
          "an ID another module sends on refused", why);
    check(!biuRequestProbe(0x705, 0x70D, why, sizeof why), "...for Read its blocks too", why);
    const uint8_t rd30[2] = {0x21, 0x30};
    check(biuRequestSend(0x750, 0x758, rd30, 2, why, sizeof why), "21 30 sent", why);
    bs = waitBiuIdle();
    check(bs.cmd.done && bs.cmd.ok && bs.cmd.rspLen == 10 && bs.cmd.rsp[0] == 0x61 && bs.cmd.rsp[4] == 0x99,
          "its answer shown");

    check(!biuRequestActuate(0x10, 0x01, 1500, why, sizeof why) && std::strstr(why, "engine off"),
          "no output test with the engine running", why);
    check(sim::others.actuated == 0, "nothing switched with the engine running");

    sim::rpmOverride = [](double) { return 0.0; };
    runUntil(tNow() + 0.5);
    check(biuRequestActuate(0x10, 0x01, 1500, why, sizeof why), "output 0x10 tested in KOEO", why);
    runUntil(tNow() + 0.4);
    biuGetStatus(bs);
    check(bs.actActive && sim::others.outHolding && sim::others.lastOutId == 0x10, "output 0x10 set");
    runUntil(tNow() + 1.6);
    biuGetStatus(bs);
    check(!bs.actActive && !sim::others.outHolding && sim::others.outReleased == 1,
          "given back (30 10 00) after 1.5 s", bs.writeNote);
    check(biuRequestActuate(0x02, 0x01, 4000, why, sizeof why), "output 0x02 for 4 s", why);
    runUntil(tNow() + 0.4);
    check(sim::others.outHolding && sim::others.lastOutId == 0x02, "output 0x02 set");
    sim::rpmOverride = [](double) { return 900.0; };
    runUntil(tNow() + 0.4);
    biuGetStatus(bs);
    check(!bs.actActive && !sim::others.outHolding && sim::others.outReleased == 2,
          "starting the engine gives it back at once", bs.writeNote);
    check(sim::others.biuWrites == 0, "no settings write ever sent");
    commonChecks();
}

/* ─────────────────────────────── PSRAM (Mem.h) ─────────────────────────── */

/**
 * With 8 MB of PSRAM the learner's tables go there at their own maximum -
 * 400 fields and 400 bits, each with a slot for every value the pollers offer
 * (128 values, 48 switches: about 1.9 MB), where the internal heap gave the
 * car about 120 fields and 20 values at a time - and learning goes on as
 * `auto` has it: RPM on 0x231 and the throttle on 0x232, learned and verified.
 */
static void scPsramLearner() {
    sim::psramBytes = 8u << 20;
    boot();
    runUntil(3);
    check(logHas("boot: PSRAM 8192 KB"), "PSRAM found at boot");
    check(learnerInPsram() && logHas("learner started: 400 fields x 128 values, 400 bits x 48 switches") &&
          logHas("KB in PSRAM"), "the learner's tables in PSRAM, at their maximum, every value at once",
          fmt("%u KB of PSRAM in %zu blocks", sim::psramUsed / 1024, sim::psramBlocks));
    RawRecStatus rs;
    rawRecStatus(rs);
    const uint32_t learnerPs = sim::psramUsed - rs.bbSize;     // the black box has the rest
    check(learnerPs > 1700 * 1024 && learnerPs <= learnerPsramNeed() + 64 * 1024,
          "about 1.9 MB of it (what learnerPsramNeed() says)",
          fmt("%u KB beside the black box's %u, need %zu KB", learnerPs / 1024, rs.bbSize / 1024,
              learnerPsramNeed() / 1024));
    runUntil(150);
    const SigInfo rpm = learnedFor(METRIC_ID_RPM), thr = learnedFor(METRIC_ID_THROTTLE);
    check(rpm.found && rpm.s.canId == 0x231 && rpm.s.startBit == 16 && rpm.s.bitLength == 16 &&
          rpm.s.mode == SIG_VERIFIED, "RPM learned on 0x231 and verified, as without PSRAM", sigStr(rpm));
    check(thr.found && thr.s.canId == 0x232 && thr.s.startBit == 0 && thr.s.bitLength == 8,
          "the throttle learned on 0x232", sigStr(thr));
    commonChecks();
}

/**
 * PSRAM's 400 fields hold every field of a busy bus at once - forty frames
 * that follow the engine (its speed plus a slow wobble of 600 rpm, each on
 * its own period) among them. The verifier used to promote a candidate after
 * thirty agreeing comparisons however close together: engine speed was
 * verified on one of those look-alikes, 43 agreements in 3 s of its 38 s
 * wobble. Agreements must now span VERIFY_SPAN_MS (30 s): the look-alikes are
 * rejected, engine speed is learned from its own frame, and nothing from the
 * look-alikes is kept.
 */
static void scPsramLookAlikes() {
    sim::psramBytes = 8u << 20;
    faults.extraIds = 40;
    faults.extraEngine = true;
    ecu.fewPids = true;
    simfs::files["/config.json"] = fmt(R"({"cfg_ver":%d,"diag_mode":2})", (int)MasterConfig::CFG_VERSION);
    boot();
    runUntil(300);
    check(learnerInPsram(), "the learner's tables in PSRAM");
    const SigInfo rpm = learnedFor(METRIC_ID_RPM);
    check(rpm.found && rpm.s.canId == 0x231 && rpm.s.startBit == 16 && rpm.s.mode == SIG_VERIFIED,
          "engine speed learned from its own frame", sigStr(rpm));
    bool lookAlike = false;
    Cfg.lock();
    for (const auto &sg : Cfg.signals) lookAlike |= sg.learned && sg.canId >= 0x500 && sg.canId < 0x528;
    Cfg.unlock();
    check(!lookAlike, "nothing kept from the frames that only follow the engine");
    int verified = 0, shortest = 1 << 30;
    for (const std::string &l : sim::logLines) {
        const size_t v = l.find("VERIFIED"), o = l.find(" over ");
        if (v == std::string::npos || o == std::string::npos) continue;
        verified++;
        shortest = std::min(shortest, std::atoi(l.c_str() + o + 6));
    }
    check(verified > 0 && shortest >= 30, "every verification spans 30 s or more",
          fmt("%d verified, the shortest over %d s", verified, verified ? shortest : 0));
    commonChecks();
}

/** A module without PSRAM: everything as it was - the learner sized to the
 *  internal heap less its reserve, nothing asked of PSRAM, saves as before. */
static void scPsramAbsent() {
    sim::psramBytes = 0;
    loadCarConfig();
    boot();
    runUntil(3);
    check(logHas("boot: no PSRAM on this module"), "no PSRAM found, and said so");
    check(!learnerInPsram() && logHas("KB internal, "), "the learner sized to the internal heap, as before");
    check(portalPost(R"({"broadcast_ms":41})"), "a save");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check(d["signals"].size() == 18 && d["broadcast_ms"] == 41, "...with every signal and the new value",
          fmt("%zu signals", d["signals"].size()));
    check(sim::psramPeak == 0 && sim::psramBlocks == 0, "nothing asked of PSRAM", fmt("%u bytes", sim::psramPeak));
    commonChecks();
}

/**
 * The settings save, load and upload build their document in PSRAM (memJson):
 * a save's whole document - about 30 KB for the car's settings - comes from
 * there and goes back, the file the same as ever. With PSRAM too small for the
 * learner's tables they stay inside, sized as before, and a document PSRAM
 * cannot hold finishes in the internal heap.
 */
static void scPsramJson() {
    sim::psramBytes = 8u << 20;
    loadCarConfig();
    boot();
    runUntil(3);
    const uint32_t used0 = sim::psramUsed;
    sim::psramPeak = sim::psramUsed;
    check(portalPost(R"({"broadcast_ms":41})"), "a save");
    const uint32_t doc = sim::psramPeak - used0;
    check(doc > 8 * 1024, "its document built in PSRAM", fmt("%u KB at its largest", doc / 1024));
    check(sim::psramUsed == used0, "and given back after", fmt("%d bytes left behind", (int)(sim::psramUsed - used0)));
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check(d["signals"].size() == 18 && d["ssm"].size() == 72 && d["broadcast_ms"] == 41,
          "every signal, every SSM parameter and the new value saved",
          fmt("%zu signals, %zu ssm", d["signals"].size(), d["ssm"].size()));
    commonChecks();
}

/** PSRAM too small for even the smallest tables (32 KB): the learner sizes to
 *  the internal heap as without PSRAM; a save's document starts in PSRAM, goes
 *  on inside when PSRAM is full, and the file is whole. */
static void scPsramTooSmall() {
    sim::psramBytes = 32 * 1024;
    loadCarConfig();
    boot();
    runUntil(3);
    check(!learnerInPsram() && logHas("PSRAM would not take") && logHas("KB internal, "),
          "the learner's tables inside, sized as without PSRAM");
    check(portalPost(R"({"broadcast_ms":41})"), "a save");
    JsonDocument d; deserializeJson(d, simfs::files["/config.json"]);
    check(d["signals"].size() == 18 && d["ssm"].size() == 72 && d["broadcast_ms"] == 41,
          "the file whole: PSRAM full, the document went on inside",
          fmt("%zu signals, %zu ssm; PSRAM peak %u of %u KB", d["signals"].size(), d["ssm"].size(),
              sim::psramPeak / 1024, sim::psramBytes / 1024));
    commonChecks();
}

/**
 * Every value at once. Forty identifiers each carry a value of their own
 * (faults.valueIds: a staircase through 41 levels at its own pace) and the
 * "ECU" answers all forty, each every half second, as the pollers hand the
 * learner what they read. A value keeps its slot from the moment it is looked
 * for until the verifier settles its field (none here: these forty are not
 * the ECU's), so how many are found is how many slots the learner has.
 */
static int learnAllRun(double untilS, double &lastS) {
    constexpr int N = 40;
    bool found[N] = {};
    int nFound = 0;
    double nextFeed = 0;
    lastS = 0;
    while (tNow() < untilS && !sim::sleepEntered) {
        loop();
        if (tNow() < nextFeed) continue;
        const int half = (int)(nextFeed / 0.25) % 2;
        nextFeed += 0.25;
        for (int k = half; k < N; k += 2) learnerOnRef((uint16_t)(0x3000 + k), (float)sim::valueOf(k));
        for (int k = 0; k < N; k++) {
            if (found[k]) continue;
            const SigInfo si = learnedFor((uint16_t)(0x3000 + k));
            if (si.found && si.s.canId == (uint32_t)(0x600 + k) && si.s.startBit == 16 &&
                si.s.bitLength >= 9 && !si.s.bigEndian) { found[k] = true; nFound++; lastS = tNow(); }
        }
    }
    return nFound;
}

/** With the tables in PSRAM the learner has a slot for every value the
 *  pollers offer (128): all forty are found within the same two minutes. */
static void scLearnAllPsram() {
    sim::psramBytes = 8u << 20;
    sim::faults.valueIds = 40;
    boot();
    double last = 0;
    const int found = learnAllRun(180, last);
    check(learnerInPsram() && logHas("x 128 values"), "the learner in PSRAM, a slot for every value");
    check(found == 40, "all forty values found at once, each in its own frame",
          fmt("%d of 40, the last %.0f s in", found, last));
    commonChecks();
}

/** The internal heap as before: 20 values at a time and about a hundred
 *  fields for the whole bus, so few of the forty are found in the same time
 *  and the rest wait for a slot or a field. */
static void scLearnAllInternal() {
    sim::psramBytes = 0;
    sim::faults.valueIds = 40;
    boot();
    double last = 0;
    const int found = learnAllRun(180, last);
    check(!learnerInPsram() && logHas("x 20 values"), "the learner in the internal heap, 20 slots");
    check(found > 0 && found <= 20, "at most twenty at a time: the rest wait for a slot or a field",
          fmt("%d of 40 in the same 180 s", found));
    commonChecks();
}

/**
 * The learner gives core 0 back while it is behind (2026-12-02: the car's
 * master restarted with a task watchdog, the engine running, with every value
 * looked for against 400 fields in PSRAM). Its task waits only when no reading
 * is queued, so one that cannot keep up never waited, and the idle task - which
 * must run every 5 s - did not get the core. The simulator has no CPU time,
 * so "behind" is made here as it shows on the chip: more readings queued than
 * one pass takes. Kept up with (twenty readings a quarter second), it never
 * rests and drops nothing - nothing changes for a learner that keeps up; five
 * times that, it drops what the queue cannot hold, counts it, rests a tick
 * after every pass that leaves readings waiting, and still finds every value.
 */
static int s_feedRepeat = 1;
/** The pollers' side: above the learner (they are on the chip, and the other
 *  core), each value handed over s_feedRepeat times a quarter second. */
static void feederTask(void *) {
    for (int half = 0;; half ^= 1) {
        for (int r = 0; r < s_feedRepeat; r++)
            for (int k = half; k < 40; k += 2) learnerOnRef((uint16_t)(0x3000 + k), (float)sim::valueOf(k));
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

static void scLearnerRests() {
    sim::psramBytes = 8u << 20;
    sim::faults.valueIds = 40;
    boot();
    s_feedRepeat = 1;
    xTaskCreatePinnedToCore(feederTask, "feeder", 4096, nullptr, 6, nullptr, 1);
    runUntil(60);
    LearnerLoad ld; learnerLoad(ld);
    check(ld.rests == 0 && ld.dropped == 0, "keeping up: no rest, nothing dropped",
          fmt("%u rests, %u dropped", (unsigned)ld.rests, (unsigned)ld.dropped));
    s_feedRepeat = 5;
    runUntil(300);
    learnerLoad(ld);
    check(ld.dropped > 0, "behind: what the queue cannot hold is dropped and counted", fmt("%u dropped", (unsigned)ld.dropped));
    check(ld.rests > 0, "and the core is given back a tick after each pass that left readings waiting",
          fmt("%u rests", (unsigned)ld.rests));
    int nFound = 0;
    for (int k = 0; k < 40; k++) {
        const SigInfo si = learnedFor((uint16_t)(0x3000 + k));
        nFound += si.found && si.s.canId == (uint32_t)(0x600 + k) && si.s.startBit == 16 && si.s.bitLength >= 9 && !si.s.bigEndian;
    }
    check(nFound == 40, "every value still found", fmt("%d of 40", nFound));
    commonChecks();
}

/**
 * A TEC top-up opens reset mode for a few register writes. In reset mode the
 * receive window's addresses are the acceptance filter, and the driver's
 * interrupt, running in between, read it as a frame - all zero for "accept
 * everything": a standard frame, ID 0x000, no data - handed over as received.
 * The car, 2026-12-03: five such frames in one drive, once a 26-address SSM2
 * read wound TEC down fast enough for top-ups several times a second. The
 * simulator's register model hands one over every time the window opens with
 * interrupts on (and says so as a SIM-BUG); the window is closed to them now.
 */
static void scResetWindowNoJunk() {
    boot();
    runUntil(120);
    check(sim::resetModeEntries >= 5, "TEC topped up in reset mode, as a drive does",
          fmt("%llu times", (unsigned long long)sim::resetModeEntries));
    check(sim::junkFrames == 0, "nothing taken from the receive window in reset mode",
          fmt("%llu frames", (unsigned long long)sim::junkFrames));
    bool zero = false;
    for (size_t i = 0; i < masterCensusCount(); i++) {
        CensusView v;
        if (masterCensusRow(i, v) && v.id == 0 && !v.extd) zero = true;
    }
    check(!zero, "no ID 0x000 in the frame table");
    commonChecks();
}

/** The settings held for 3 s right after the signal table changed - a slow
 *  save - and what the receive task took in meanwhile. */
static volatile uint32_t s_holdRx0 = 0, s_holdRx1 = 0;
static void settingsHolder(void *) {
    Cfg.lock();
    Cfg.generation++;                      // the table changed, as a learner's proposal does
    MasterStats a; masterGetStats(a);
    s_holdRx0 = a.canRx;
    vTaskDelay(pdMS_TO_TICKS(3000));
    MasterStats b; masterGetStats(b);
    s_holdRx1 = b.canRx;
    Cfg.unlock();
    for (;;) vTaskDelay(portMAX_DELAY);
}

/**
 * The receive task never waits for the settings (the car, 2026-12-03: 27,740
 * frames, 3 %, dropped at a full receive queue). A save holds them while it
 * builds its document - tens of milliseconds for the car's 60 signals - and
 * the receive task took them, without a time limit, whenever the signal table
 * had changed: with 26 SSM2 values several times a second the learner and the
 * verifier change it, and save, far more often. Meanwhile the driver's queue
 * - 64 frames, 54 ms of this car's bus - filled and the rest were dropped. Now
 * the old table serves until the settings are free, and the queue holds 256.
 */
static void scRxNeverWaitsOnSettings() {
    boot();
    runUntil(20);
    check(sim::controller().rxLen >= 256, "the driver's receive queue holds 256 frames",
          fmt("%zu", sim::controller().rxLen));
    MasterStats st0; masterGetStats(st0);
    xTaskCreatePinnedToCore(settingsHolder, "holder", 4096, nullptr, 6, nullptr, 1);
    runUntil(30);
    MasterStats st1; masterGetStats(st1);
    check(s_holdRx1 > s_holdRx0 + 300, "frames taken in all the while the settings were held 3 s",
          fmt("%u frames", (unsigned)(s_holdRx1 - s_holdRx0)));
    check(st1.rxMissed == st0.rxMissed && st1.rxOverrun == st0.rxOverrun, "none dropped",
          fmt("%u missed, %u overrun", (unsigned)(st1.rxMissed - st0.rxMissed), (unsigned)(st1.rxOverrun - st0.rxOverrun)));
    commonChecks();
}

/**
 * The last crash, from the core dump ESP-IDF keeps in flash (FwUpdate.h): the
 * task watchdog's reset on the car of 2026-12-02 left one there. Read once at
 * boot before the bus is up (the read holds the CAN interrupt off), named on
 * the portal and in the serial log; Forget erases it - not while moving.
 */
static void scCrashReport() {
    sim::speedOverride = [](double) { return 60.0; };
    sim::resetReason = 6;                                // ESP_RST_TASK_WDT
    sim::coreDump.kept  = true;
    sim::coreDump.task  = "learner";
    sim::coreDump.pc    = 0x4201ABCD;
    sim::coreDump.bt    = {0x4201ABCD, 0x42023456, 0x40378ABC};
    sim::coreDump.build = "5f3a9c0d1e2b4a6f";            // this firmware's (the mock's ELF SHA-256)
    boot();
    check(sim::coreDumpReads == 1 && !sim::coreDumpReadBusUp, "read once at boot, before the CAN controller is installed",
          fmt("%d read(s)%s", sim::coreDumpReads, sim::coreDumpReadBusUp ? ", one with the bus up" : ""));
    CrashInfo ci; fwCrash(ci);
    check(ci.have && !std::strcmp(ci.task, "learner") && ci.pc == 0x4201ABCD && ci.depth == 3 &&
          ci.bt[2] == 0x40378ABC && !ci.corrupted && !std::strcmp(ci.build, "5f3a9c0d1e2b4a6f"),
          "the task, where, its backtrace and the firmware it was", fmt("%s at 0x%08x", ci.task, (unsigned)ci.pc));
    check(logHas("the last crash kept - task learner at 0x4201abcd, firmware 5f3a9c0d1e2b4a6f (this one); "
                 "backtrace 0x4201abcd 0x42023456 0x40378abc"), "and in the serial log");
    runUntil(15);
    char why[64] = "";
    check(!fwCrashForget(why, sizeof why) && !std::strcmp(why, "stop the car first") && sim::coreDumpErases == 0,
          "Forget refused while moving", why);
    sim::speedOverride = [](double) { return 0.0; };
    runUntil(20);
    why[0] = 0;
    check(fwCrashForget(why, sizeof why) && sim::coreDumpErases == 1 && !sim::coreDump.kept, "erased when standing", why);
    fwCrash(ci);
    check(!ci.have, "and no longer shown");
    commonChecks();
}

/** No core dump: nothing shown, nothing logged. One that will not read (a cut
 *  write, a bad checksum): said, and nothing shown. */
static void scCrashReportNone() {
    boot();
    runUntil(10);
    CrashInfo ci; fwCrash(ci);
    check(!ci.have && sim::coreDumpReads == 0 && !logHas("crash"), "none kept: nothing shown or logged");
    sim::coreDump.kept = true;
    sim::coreDump.unreadable = true;
    fwCrashRead();
    fwCrash(ci);
    check(!ci.have && logHas("a core dump is kept (12345 bytes) but will not read"), "an unreadable one: said, nothing shown");
    commonChecks();
}

/**
 * Readings of one quantity, every one looked for at once (PSRAM): on the
 * simulator 0x232 byte 0 is the throttle, and SSM2's accelerator opening and
 * the OBD-II pedal follow it exactly. A field serves one value (the owner's
 * rule, fieldClaimedByOther) - it goes to the throttle, ranked first, even
 * though the opening (asked more often) settles first; the others wait for it
 * and then find the field taken. PID 0x11 then stops being requested.
 */
static void scLearnAliasOrder() {
    sim::psramBytes = 8u << 20;
    boot();
    runUntil(90);
    const SigInfo thr = learnedFor(METRIC_ID_THROTTLE);
    check(thr.found && thr.s.canId == 0x232 && thr.s.startBit == 0 && thr.s.bitLength == 8 &&
          thr.s.mode == SIG_VERIFIED, "0x232 byte 0 goes to the throttle, verified", sigStr(thr));
    int sharing = 0;
    Cfg.lock();
    for (const auto &x : Cfg.signals)
        if (x.canId == 0x232 && x.metricId != METRIC_ID_THROTTLE && x.startBit < 8) sharing++;
    Cfg.unlock();
    check(sharing == 0, "no other reading of it on the same bits (one value per field)",
          fmt("%d others", sharing));
    check(txCount([](const twai_message_t &m) { return isObd(m, 0x11); }, 70, 90) <= 1,
          "PID 0x11 no longer requested (a re-check at most)");
    commonChecks();
}

/* ───────────────────────── the black box (RawRec, PSRAM) ─────────────────── */

/** What the portal downloads, read through @p sizeFn / @p readFn, as bytes. */
static std::vector<uint8_t> readAll(uint32_t (*sizeFn)(), bool (*readFn)(uint32_t, uint8_t *, size_t)) {
    const uint32_t n = sizeFn();
    std::vector<uint8_t> raw(n < 8192 ? 8192 : n, 0xFF);
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = std::min<uint32_t>(2048, n - at);
        if (!readFn(at, raw.data() + at, k)) { raw.resize(at < 8192 ? 8192 : at); break; }
        at += k;
    }
    return raw;
}

/** The recording's received frames against what the simulator delivered:
 *  from its first on, in order, to the byte, to @p untilS (less 10 ms). */
struct RxMatch { size_t n = 0, bad = 0, missing = 0; double fromS = 0, toS = 0; };
static RxMatch rxAgainstDelivered(const RecDecoded &r, double untilS) {
    RxMatch m;
    std::vector<const RecFrame *> rx;
    for (const auto &f : r.frames) if (!f.tx) rx.push_back(&f);
    m.n = rx.size();
    if (rx.empty()) return m;
    m.fromS = tOf(rx.front()->tUs);
    m.toS = tOf(rx.back()->tUs);
    size_t j = 0;
    while (j < sim::delivered.size() && sim::delivered[j].tUs + 2000 < rx[0]->tUs) j++;
    for (size_t k = j; k < j + 16 && k < sim::delivered.size(); k++)
        if (sameFrame(*rx[0], sim::delivered[k].msg)) { j = k; break; }
    for (const RecFrame *f : rx) {
        if (j >= sim::delivered.size() || !sameFrame(*f, sim::delivered[j].msg)) m.bad++;
        j++;
    }
    for (size_t k = j; k < sim::delivered.size(); k++)
        if (tOf(sim::delivered[k].tUs) < untilS - 0.01) m.missing++;
    return m;
}

static const char *BB_FILE = "/bb/blackbox.rec";

/**
 * The black box (PSRAM): every frame first into the ring in internal RAM, then
 * page by page on into PSRAM; the stream's last minutes are kept, the oldest
 * let go a sector at a time (each reads on its own). Downloaded from the
 * portal, it is the bus of those minutes - every frame, in order, to the
 * byte, none lost - and meanwhile the logs partition was not touched.
 */
static void scBlackBoxRolls() {
    sim::psramBytes = 3584u << 10;                  // a smaller one (~730 KB), round in two minutes
    sim::keepDelivered = true;
    boot();
    runUntil(2);
    const std::vector<uint8_t> partBefore = simfs::logsRawBytes();
    const uint64_t erasedBefore = simfs::logsErasedBytes;
    runUntil(300);
    RawRecStatus st;
    rawRecStatus(st);
    check(st.bbOn && st.bbState == BB_ROLLING && st.state == RR_OFF, "a black box, rolling; no recording",
          fmt("%u KB of PSRAM", st.bbSize / 1024));
    const double atS = tNow();
    const RecDecoded r = decodeRec(readAll(rawRecBbSize, rawRecBbRead));
    check(r.header && r.err.empty() && r.frames.size() > 10000, "downloaded, it reads back",
          r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);
    const RxMatch m = rxAgainstDelivered(r, atS);
    check(m.fromS > 30 && m.toS > atS - 1, "the oldest let go: its last minutes, not since the boot",
          fmt("%.0f s to %.0f s of %.0f", m.fromS, m.toS, atS));
    check(m.bad == 0 && m.missing == 0, "every frame received in them, in order, to the byte",
          fmt("%zu frames, %zu different, %zu missing", m.n, m.bad, m.missing));
    check(r.lostBuf == 0 && r.lostCtrl == 0 && st.lost == 0, "none lost on the way to PSRAM");
    check(simfs::logsRawBytes() == partBefore && simfs::logsErasedBytes == erasedBefore &&
          !simfs::files.count(simfs::logKey(BB_FILE)), "the logs partition left alone");
    commonChecks();
}

/**
 * Armed with the black box's minutes: the recording on the flash starts with
 * them (a sync of the black box, minutes before the arming), then the arming's
 * session and the live stream - every frame from its first on, in order, to
 * the byte. Written to the flash first, so a power cut loses only what is not
 * there yet.
 */
static void scBlackBoxRecordHistory() {
    sim::psramBytes = 4u << 20;
    sim::keepDelivered = true;
    sim::speedOverride = [](double) { return 0.0; };     // arming wants the car standing
    boot();
    runUntil(200);
    char why[160] = "";
    const double armS = tNow();
    check(rawRecArm(why, sizeof why, true), "armed, with the black box's minutes", why);
    check(recWait(RR_RECORDING, 30), "erased, recording");
    runUntil(tNow() + 40);
    const double stopS = tNow();
    rawRecStop();
    runUntil(stopS + 1);
    const RecDecoded r = decodeRec(simfs::logsRawBytes());
    check(r.header && r.stopped && r.err.empty() && r.stops == 1, "the recording reads back",
          r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);
    const RxMatch m = rxAgainstDelivered(r, stopS);
    check(m.n && m.fromS < armS - 60, "it starts with the black box's minutes",
          fmt("from %.0f s, armed at %.0f s", m.fromS, armS));
    check(!r.frames.empty() && r.frames.front().session < r.frames.back().session,
          "then the arming's session", fmt("sessions %u to %u", r.frames.front().session, r.frames.back().session));
    check(m.bad == 0 && m.missing == 0, "every frame received from its first to the stop, in order, to the byte",
          fmt("%zu frames, %zu different, %zu missing", m.n, m.bad, m.missing));
    check(r.lostBuf == 0, "none lost for room while the history went to the flash",
          fmt("%u buffer, %u controller", r.lostBuf, r.lostCtrl));
    commonChecks();
}

/**
 * The partition full: the recording goes on in the black box ("after the flash
 * is full, PSRAM"), and the download joins the two - one stream, every frame
 * from the recording's first to the stop, none lost across the join.
 */
static void scBlackBoxFlashFull() {
    sim::psramBytes = 4u << 20;
    simfs::logsBytes = 600 * 1024;                  // a small partition, full in a minute
    sim::keepDelivered = true;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(20);
    char why[160] = "";
    check(rawRecArm(why, sizeof why), "armed", why);
    check(recWait(RR_RECORDING, 30), "recording");
    check(recWait(RR_FULL, 300), "the partition full");
    RawRecStatus st;
    rawRecStatus(st);
    check(std::strstr(st.note, "black box") != nullptr, "...and the recording goes on in the black box", st.note);
    runUntil(tNow() + 30);
    rawRecStatus(st);
    check(st.tailBytes > 100 * 1024, "30 s more of it there", fmt("%u KB", st.tailBytes / 1024));
    const double stopS = tNow();
    rawRecStop();
    runUntil(stopS + 1);
    rawRecFlush();
    const std::vector<uint8_t> raw = readAll(rawRecSize, rawRecRead);
    const RecDecoded r = decodeRec(raw);
    check(r.err.empty() && raw.size() > simfs::logsBytes && r.stops == 1,
          "the download: the partition, then the black box, to the stop",
          r.err.empty() ? fmt("%zu KB, %zu frames", raw.size() / 1024, r.frames.size()) : r.err);
    const RxMatch m = rxAgainstDelivered(r, stopS);
    check(m.bad == 0 && m.missing == 0, "one stream across the join: every frame, in order, to the byte",
          fmt("%zu frames, %.0f s to %.0f s, %zu different, %zu missing", m.n, m.fromS, m.toS, m.bad, m.missing));
    commonChecks();
}

static double s_bbStopAt = 1e9;
/**
 * An event keeps it: the check-engine light comes on while driving - the
 * minute after it, then it holds (stops rolling); not saved while the car
 * moves; standing still, saved to /bb/blackbox.rec beside the drive logs,
 * which stay; then it rolls again. The file is the minutes before the lamp and
 * the minute after, the lamp marked in it. A second lamp in the same drive is
 * not kept again.
 */
static void scBlackBoxEventSaved() {
    storedConfig(R"({"log_on":true,"log_hz":10,"log_ids":[268,269]})");
    sim::psramBytes = 4u << 20;
    s_bbStopAt = 1e9;
    sim::speedOverride = [](double t) { return t < s_bbStopAt ? 40.0 : 0.0; };
    boot();
    runUntil(150);
    LogFileInfo li[8];
    const size_t drives = driveLogList(li, 8);
    ecu.ecmMilOn = true;
    double milS = tNow();
    RawRecStatus st;
    for (double until = milS + 30; tNow() < until; runUntil(tNow() + 0.5)) {
        rawRecStatus(st);
        if (st.bbState == BB_WINDOW) break;
    }
    milS = tNow();
    check(st.bbState == BB_WINDOW && st.bbWhy == BBW_MIL, "the lamp came on: kept, the minute after it coming",
          fmt("state %u why %u", st.bbState, st.bbWhy));
    runUntil(milS + 70);
    rawRecStatus(st);
    const uint32_t heldBytes = st.bbBytes;
    check(st.bbState == BB_HELD && heldBytes > 200 * 1024 && st.bbSpanMs > 120000, "then held, not rolling",
          fmt("state %u, %u KB, %.0f s of bus", st.bbState, heldBytes / 1024, st.bbSpanMs / 1000.0));
    check(!simfs::files.count(simfs::logKey(BB_FILE)), "not saved while the car moves");
    s_bbStopAt = tNow();
    for (double until = tNow() + 60; tNow() < until; runUntil(tNow() + 0.5)) {
        rawRecStatus(st);
        if (st.bbState == BB_ROLLING) break;
    }
    check(st.bbState == BB_ROLLING && simfs::files.count(simfs::logKey(BB_FILE)),
          "standing still: saved beside the drive logs, and rolling again", st.bbNote);
    const std::string &file = simfs::files[simfs::logKey(BB_FILE)];
    check(file.size() == heldBytes + 4096, "the file is what it held, with the header",
          fmt("%zu bytes for %u held", file.size(), heldBytes));
    const RecDecoded r = decodeRec(std::vector<uint8_t>(file.begin(), file.end()));
    bool lamp = false;
    for (const auto &e : r.events) lamp |= e[0] == (0x80 | BBW_MIL);
    const double from = r.frames.empty() ? 0 : tOf(r.frames.front().tUs);
    const double to = r.frames.empty() ? 0 : tOf(r.frames.back().tUs);
    check(r.err.empty() && lamp && from < milS - 60 && to > milS + 50 && to < milS + 75,
          "the minutes before the lamp and the minute after, the lamp in it",
          r.err.empty() ? fmt("%.0f s to %.0f s, lamp at %.0f s", from, to, milS) : r.err);
    check(driveLogList(li, 8) >= drives && drives > 0, "the drive logs still there",
          fmt("%zu before, %zu after", drives, driveLogList(li, 8)));
    ecu.ecmMilOn = false;
    runUntil(tNow() + 15);
    ecu.ecmMilOn = true;
    runUntil(tNow() + 15);
    rawRecStatus(st);
    check(st.bbState == BB_ROLLING, "a second lamp in the same drive is not kept again");
    commonChecks();
}

/** A black box held, then the car switched off before it stood still: saved
 *  before the master sleeps (PSRAM does not outlast it). */
static void scBlackBoxSleepSaves() {
    storedConfig(R"({"sleep_idle_s":10})");
    sim::psramBytes = 4u << 20;
    sim::speedOverride = [](double) { return 40.0; };   // never standing
    boot();
    runUntil(100);
    rawRecTrigger(BBW_MANUAL);
    runUntil(170);
    RawRecStatus st;
    rawRecStatus(st);
    check(st.bbState == BB_HELD && st.bbWhy == BBW_MANUAL, "kept from the portal, held");
    faults.silenceBus = true;                       // switched off: every module at once
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(tNow() + 120);
    check(sim::sleepEntered, "the master went to sleep");
    check(simfs::files.count(simfs::logKey(BB_FILE)) && simfs::files[simfs::logKey(BB_FILE)].size() == st.bbBytes + 4096,
          "the black box saved first", fmt("%zu bytes", simfs::files.count(simfs::logKey(BB_FILE))
                                                       ? simfs::files[simfs::logKey(BB_FILE)].size() : 0));
    commonChecks();
}

/** bb_on off: no black box - nothing taken from PSRAM for it. */
static void scBlackBoxOff() {
    storedConfig(R"({"bb_on":false})");
    sim::psramBytes = 8u << 20;
    boot();
    runUntil(5);
    RawRecStatus st;
    rawRecStatus(st);
    check(!st.bbOn && rawRecBbSize() == 0, "no black box");
    check(sim::psramUsed <= learnerPsramNeed() + 128 * 1024, "PSRAM: the learner's",
          fmt("%u KB used", sim::psramUsed / 1024));
    commonChecks();
}

/** Held while a stopped raw recording has the partition: it cannot be saved
 *  there - said - stays downloadable from PSRAM, and "Let it roll on" lets it
 *  go. */
static void scBlackBoxNoRoom() {
    sim::psramBytes = 4u << 20;
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(20);
    char why[160] = "";
    check(rawRecArm(why, sizeof why), "armed", why);
    check(recWait(RR_RECORDING, 30), "recording");
    runUntil(tNow() + 10);
    rawRecStop();
    runUntil(tNow() + 30);
    rawRecTrigger(BBW_MANUAL);
    runUntil(tNow() + 75);
    RawRecStatus st;
    rawRecStatus(st);
    check(st.bbState == BB_HELD && std::strstr(st.bbNote, "raw recording") != nullptr,
          "held: the logs partition holds a raw recording, said", st.bbNote);
    const RecDecoded r = decodeRec(readAll(rawRecBbSize, rawRecBbRead));
    check(r.err.empty() && r.frames.size() > 1000, "downloadable from PSRAM meanwhile",
          r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);
    rawRecBbResume();
    rawRecStatus(st);
    check(st.bbState == BB_ROLLING, "let roll on");
    commonChecks();
}

/** Run until the black box rolls again (a save done, or given up). */
static bool bbWaitRolling(double maxS) {
    RawRecStatus st;
    for (double until = tNow() + maxS; tNow() < until; runUntil(tNow() + 0.5)) {
        rawRecStatus(st);
        if (st.bbState == BB_ROLLING) return true;
    }
    return false;
}
static const char *BB_TMP_FILE = "/bb/blackbox.tmp";

/**
 * A black box saved while a drive is logged, on a full log space: the save
 * made its room once, at its start (oldest drives first, and 32 KB to spare),
 * and the drive log - writing meanwhile, up to 2 KB a second, through a save
 * of a minute on the car's flash - took it back: the save's last sectors did
 * not fit and the whole save was thrown away. Here the spare is used up as
 * the save begins, as a long save's drive does by its end. The drive log
 * leaves the save's room alone now (driveLogAuxOwe): it deletes its oldest
 * drive for itself instead.
 */
static void scBlackBoxBesideDriveLog() {
    std::string ids;
    for (int i = 0; i < 24; i++) ids += (i ? "," : "") + std::to_string(0x0104 + i);
    storedConfig(("{\"log_on\":true,\"log_hz\":20,\"log_ids\":[" + ids + "]}").c_str());
    sim::psramBytes = 8u << 20;                     // the N16R8's: a black box of about 5 MB
    s_bbStopAt = 1e9;
    sim::speedOverride = [](double t) { return t < s_bbStopAt ? 40.0 : 0.0; };
    simfs::logsBlank = false;                       // the log space in use for a while:
    const std::string old = simfs::logKey("/log/00001.tlg");
    simfs::files[old] = std::string("TLG1", 4) + std::string(4092, '\0');   // an older drive
    boot();
    runUntil(700);
    rawRecTrigger(BBW_MANUAL);
    runUntil(tNow() + 65);
    RawRecStatus st;
    rawRecStatus(st);
    const uint32_t held = st.bbBytes;
    check(st.bbState == BB_HELD && held > 2u << 20, "a black box of minutes held", fmt("%u KB", held / 1024));
    LogFileInfo li[8];
    const size_t drives = driveLogList(li, 8);
    const int noSpace0 = simfs::noSpace;
    s_bbStopAt = tNow();
    for (double until = tNow() + 30; tNow() < until; runUntil(tNow() + 0.1)) {
        rawRecStatus(st);
        if (st.bbState == BB_SAVING) break;
    }
    check(st.bbState == BB_SAVING, "standing still: saving");
    // The older drive grown until what is free is what the save has left to
    // write, and 8 KB: the drive log's next writes take it.
    const std::string tmpKey = simfs::logKey(BB_TMP_FILE);
    const size_t left = held + 4096 - (simfs::files.count(tmpKey) ? simfs::files[tmpKey].size() : 0);
    const long grow = (long)simfs::logsBytes - (long)(left + 8 * 1024) - (long)simfs::usedBytesOf("@logs");
    if (grow > 0) simfs::files[old].append((size_t)grow, '\0');
    check(bbWaitRolling(120), "the save finished");
    rawRecStatus(st);
    const std::string key = simfs::logKey(BB_FILE);
    check(simfs::files.count(key) && simfs::files[key].size() == held + 4096,
          "the whole black box saved, the drive log writing meanwhile",
          fmt("%zu bytes of %u: %s", simfs::files.count(key) ? simfs::files[key].size() : 0, held + 4096, st.bbNote));
    check(simfs::noSpace == noSpace0, "no write of it refused for want of space",
          fmt("%d refused", simfs::noSpace - noSpace0));
    check(!simfs::files.count(old) && driveLogList(li, 8) >= 1,
          "the drive log made room for itself: its oldest drive went, the drive in hand stays",
          fmt("%zu drives before, %zu after", drives, driveLogList(li, 8)));
    commonChecks();
}

/**
 * The saved black box downloaded from the portal (open) while a new one is
 * saved: esp_littlefs neither deletes nor renames over an open file, so the
 * new one could not take its place - it stayed blackbox.tmp, said "saved",
 * and the next boot threw it away as a leftover. It takes the place once the
 * download lets go now.
 */
static void scBlackBoxSavedWhileDownloading() {
    sim::psramBytes = 4u << 20;
    s_bbStopAt = 1e9;
    sim::speedOverride = [](double t) { return t < s_bbStopAt ? 40.0 : 0.0; };
    boot();
    runUntil(60);
    rawRecTrigger(BBW_MANUAL);
    runUntil(130);
    s_bbStopAt = tNow();
    check(bbWaitRolling(60), "a first black box saved");
    const std::string key = simfs::logKey(BB_FILE), tmp = simfs::logKey(BB_TMP_FILE);
    const std::string first = simfs::files[key];
    s_bbStopAt = 1e9;                               // driving on
    runUntil(tNow() + 20);
    simfs::held.insert(key);                        // the portal downloads the saved one
    rawRecTrigger(BBW_MANUAL);
    runUntil(tNow() + 70);
    RawRecStatus st;
    rawRecStatus(st);
    const uint32_t held = st.bbBytes;
    check(st.bbState == BB_HELD, "a second one held");
    s_bbStopAt = tNow();
    check(bbWaitRolling(60), "standing still: saved");
    check(simfs::files[key] == first, "the one being downloaded left alone");
    check(simfs::files.count(tmp) && simfs::files[tmp].size() == held + 4096,
          "the new one complete beside it, waiting",
          fmt("%zu bytes", simfs::files.count(tmp) ? simfs::files[tmp].size() : 0));
    simfs::held.clear();                            // the download ends
    runUntil(tNow() + 2);
    check(simfs::files[key].size() == held + 4096 && !simfs::files.count(tmp),
          "then it takes the old one's place", fmt("%zu bytes", simfs::files[key].size()));
    rawRecStatus(st);
    check(st.bbSavedBytes == held + 4096, "and the portal offers it", fmt("%u", st.bbSavedBytes));
    commonChecks();
}

/** A recording's file as the black box writes it: a header that gives the
 *  file's size, then @p pages of records (blank here). */
static std::string bbFileImage(uint8_t mark, size_t pages) {
    std::string f(4096 + 256 * pages, '\xFF');
    std::memcpy(&f[0], "CANREC1\0", 8);
    const uint32_t size = (uint32_t)f.size();
    f[8] = 3; f[9] = 0; f[10] = 0; f[11] = 1;                    // version 3, 256-byte pages
    f[12] = 0; f[13] = 0x10; f[14] = 0; f[15] = 0;               // data at 4096
    for (int i = 0; i < 4; i++) f[16 + i] = (char)(size >> (8 * i));
    f[4096] = (char)mark;                                         // which one it is
    return f;
}

/**
 * A boot finding blackbox.tmp beside blackbox.rec: a newer save that never
 * took the older one's place (the older one was being downloaded, then the
 * power went). Complete, it is the one kept; it used to be thrown away. Cut
 * short beside a complete older one, the older one stays.
 */
static void scBlackBoxTidyAtBoot() {
    sim::psramBytes = 4u << 20;
    simfs::logsBlank = false;
    const std::string key = simfs::logKey(BB_FILE), tmp = simfs::logKey(BB_TMP_FILE);
    const std::string older = bbFileImage(0xE5, 8), newer = bbFileImage(0xE2, 12);
    simfs::files[key] = older;
    simfs::files[tmp] = newer;
    boot();
    runUntil(5);
    check(simfs::files.count(key) && simfs::files[key] == newer && !simfs::files.count(tmp),
          "the newer one, complete, kept in its place",
          fmt("%zu bytes", simfs::files.count(key) ? simfs::files[key].size() : 0));
    commonChecks();
}

static bool s_answered = false;
static size_t s_bbFilesAtAnswer = 0;
/**
 * A restart from the portal (Reboot, Factory reset, Safe bus settings, a
 * firmware update) with a black box held: the page is answered first, then
 * the black box saved - up to ~5 MB, a minute on the flash - then the
 * restart. Answered after, the page's 8 s wait ran out and it said "Failed"
 * for a restart that still came (and a second press restarted it again).
 */
static void scRestartAnswersFirst() {
    sim::psramBytes = 4u << 20;
    sim::speedOverride = [](double) { return 40.0; };   // moving: held, not saved yet
    boot();
    sim::restartReturns = true;
    runUntil(100);
    rawRecTrigger(BBW_MANUAL);
    runUntil(170);
    RawRecStatus st;
    rawRecStatus(st);
    const uint32_t held = st.bbBytes;
    check(st.bbState == BB_HELD, "a black box held");
    masterPlannedRestart([]() {
        s_answered = true;
        s_bbFilesAtAnswer = simfs::files.count(simfs::logKey(BB_FILE)) +
                            simfs::files.count(simfs::logKey(BB_TMP_FILE));
    });
    check(s_answered && s_bbFilesAtAnswer == 0, "the page answered before the black box was saved");
    const std::string key = simfs::logKey(BB_FILE);
    check(simfs::files.count(key) && simfs::files[key].size() == held + 4096, "then the black box saved",
          fmt("%zu bytes", simfs::files.count(key) ? simfs::files[key].size() : 0));
    check(sim::restarts == 1, "then the restart", fmt("%d", sim::restarts));
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

static std::string elmCmd(const char *line, double stepS = 0.03) {
    elmSimClearTx();
    elmFeedBytes(line, std::strlen(line));
    const double deadline = tNow() + 1.2;
    std::string acc;
    while (tNow() < deadline) {
        runUntil(tNow() + stepS);
        char chunk[1024];
        if (elmSimReadTx(chunk, sizeof chunk) > 0) {
            acc += chunk;
            if (acc.find('>') != std::string::npos) break;
        }
    }
    return acc;
}

/**
 * Smart ELM327 Tier 1: passive CAN & recent MasterTelemetry synthesis.
 * In listen-only mode (0 CAN frames transmitted), an OBD app connects over BLE,
 * runs AT handshake, reads ATRV voltage, 0100 supported-PID bitmap, single PIDs
 * (010C RPM, 010D speed, 0105 coolant) and multi-PID requests (01 0C 0D 05 11)
 * 20 times in a row - all answered accurately with 0 frames put on the CAN bus.
 */
static void scElmZeroSpamCache() {
    storedConfig(R"({"elm_on":true,"diag_mode":4,"signals":[)"
        R"({"can_id":561,"start":16,"len":16,"be":false,"signed":false,"scale":0.25,"offset":0,"metric":268,"mode":1,"name":"RPM"},)"
        R"({"can_id":594,"start":16,"len":16,"be":true,"signed":false,"scale":0.05625,"offset":0,"metric":269,"mode":1,"name":"Speed"},)"
        R"({"can_id":562,"start":0,"len":8,"be":false,"signed":false,"scale":0.392157,"offset":0,"metric":273,"mode":1,"name":"Throttle"},)"
        R"({"can_id":864,"start":24,"len":8,"be":false,"signed":false,"scale":1.0,"offset":-40.0,"metric":261,"mode":1,"name":"Coolant"}]})");
    boot();
    elmSimConnect(true);
    runUntil(1.0);

    check(elmCmd("ATZ\r").find("ELM327 v1.5") != std::string::npos, "ATZ identifies ELM327 v1.5");
    check(elmCmd("ATE0\r\n").find("OK") != std::string::npos, "ATE0 accepted (CRLF)");
    check(elmCmd("ATS0\r").find("OK") != std::string::npos, "ATS0 compact hex enabled");
    check(elmCmd("ATSP0\r").find("OK") != std::string::npos, "ATSP0 auto protocol accepted");
    check(elmCmd("ATDPN\r").find("A6") != std::string::npos, "ATDPN reports CAN 11/500 (A6)");
    const std::string rv0 = elmCmd("ATRV\r");
    float vNow = 0; uint32_t vAge = 0; uint8_t vSrc = 0;
    if (!metricLookup(METRIC_ID_BATT_VOLTAGE, vNow, vAge, vSrc))
        check(rv0.find('?') != std::string::npos && rv0.find('V') == std::string::npos,
              "ATRV with no battery voltage known says ? (it used to make up 12.6 V)", rv0);
    publishMetric(METRIC_ID_BATT_VOLTAGE, 14.2f, SRC_RAW);
    const std::string rv = elmCmd("ATRV\r");
    check(rv.find("14.2V") != std::string::npos, "ATRV reads live battery voltage without CAN TX", rv);

    const std::string p00 = elmCmd("0100\r");
    check(p00.find("4100") != std::string::npos && p00 != "410000000000\r>",
          "0100 advertises passively-decoded PIDs even in listen-only mode", p00);

    std::string lastMulti;
    for (int i = 0; i < 20; i++) {
        publishMetric(METRIC_ID_BATT_VOLTAGE, 14.2f, SRC_RAW);
        lastMulti = elmCmd("01 0C 0D 05 11\r", 0.01);
    }
    check(lastMulti.find("410C") != std::string::npos, "multi-PID Mode 01 synthesized from memory", lastMulti);
    const std::string rep = elmCmd("\r", 0.01);
    check(rep.find("410C") != std::string::npos, "empty CR repeats previous ELM327 command", rep);

    check(sim::transmitted.empty(), "zero CAN frames transmitted across 25+ ELM327 queries",
          fmt("%zu frames", sim::transmitted.size()));
    ElmStatus es;
    elmGetStatus(es);
    check(es.connected && es.cacheHits >= 22 && es.busQueries == 0,
          "all data requests served from smart cache",
          fmt("hits=%u bus=%u", (unsigned)es.cacheHits, (unsigned)es.busQueries));
    commonChecks();
}

/**
 * Smart ELM327 Tier 2: coalesced on-demand passthrough & custom headers.
 * Uncached Mode 09 VIN (multi-frame), custom BIU KWP2000 `1A 80` (`ATSH 750`),
 * and unsupported PID `01FE` hit the bus once and coalesce rapid repeats.
 */
static void scElmPassthroughCoalesce() {
    sim::others.enabled  = true;
    sim::others.bmLegacy = true;
    storedConfig(R"({"elm_on":true,"diag_mode":1,"start_delay_s":0,"dtc_poll_s":0,"elm_fast_ms":200,"elm_slow_ms":2000})");
    boot();
    elmSimConnect(true);
    runUntil(1.5);

    elmCmd("ATZ\r");
    elmCmd("ATE0\r");

    // Multi-frame VIN in default reassembled mode (ATH0) and raw header mode (ATH1)
    const std::string vin0 = elmCmd("0902\r");
    check(vin0.find("49 02 01") != std::string::npos && vin0.find("1:") != std::string::npos,
          "0902 multi-frame VIN formatted as ELM327 0:/1:/2: blocks", vin0);
    elmCmd("ATH1\r");
    const uint64_t vinTxBefore = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && m.data[1] == 0x09;
    }, 0);
    const std::string vin1 = elmCmd("0902\r", 0.01);
    check(vin1.find("7E8 10") != std::string::npos && vin1.find("7E8 21") != std::string::npos,
          "ATH1 formats multi-frame ISO-TP with 7E8 10 / 7E8 21 headers", vin1);
    const uint64_t vinTxAfter = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && m.data[1] == 0x09;
    }, 0);
    check(vinTxAfter == vinTxBefore, "repeated 0902 served from cache (0 Mode-09 CAN TX)");

    // Custom header to Subaru BM Body Integrated Unit (0x750 -> 0x758): KWP 1A 80
    elmCmd("ATH0\r");
    check(elmCmd("ATSH 750\r").find("OK") != std::string::npos, "ATSH 750 accepted");
    const std::string biuId = elmCmd("1A80\r");
    check(biuId.find("5A 80") != std::string::npos, "custom-header KWP 1A 80 answered by BIU", biuId);
    const uint64_t txAfterFirstBiu = txCount([](const twai_message_t &m) { return m.identifier == 0x750; }, 0);
    for (int i = 0; i < 8; i++) elmCmd("1A80\r", 0.01);
    const uint64_t txAfterBurstBiu = txCount([](const twai_message_t &m) { return m.identifier == 0x750; }, 0);
    check(txAfterBurstBiu == txAfterFirstBiu,
          "8 rapid repeat queries to 0x750 answered from cache with 0 extra CAN frames",
          fmt("before=%llu after=%llu", (unsigned long long)txAfterFirstBiu, (unsigned long long)txAfterBurstBiu));

    // Unsupported PID hammered 6 times: probed once, coalesced 5 times
    elmCmd("ATD\r");
    elmCmd("ATE0\r");
    ElmStatus eb; elmGetStatus(eb);
    for (int i = 0; i < 6; i++) {
        const std::string r = elmCmd("01FE\r", 0.02);
        check(i > 0 || r.find("NO DATA") != std::string::npos, "unsupported PID 01FE returns NO DATA", r);
    }
    ElmStatus ea; elmGetStatus(ea);
    check((ea.busQueries - eb.busQueries) <= 1 && (ea.coalesced - eb.coalesced) >= 5,
          "unsupported PID spam coalesced after single probe",
          fmt("bus+%u coal+%u", (unsigned)(ea.busQueries - eb.busQueries), (unsigned)(ea.coalesced - eb.coalesced)));
    commonChecks();
}

/**
 * Smart ELM327 bus safety gates:
 *  1. `ATSH` targeting a live vehicle broadcast ID (0x231) is refused (`CAN ERROR`).
 *  2. `ATCRA 231` + `ATMA` reads passive broadcast frames from RAM with 0 ELM bus queries.
 *  3. Mode `04` Clear DTCs is refused (`7F 04 22`) while the car is moving, and
 *     allowed once stationary.
 */
static void scElmSafetyGates() {
    ecu.ecmStored = {0x0420};
    sim::speedOverride = [](double) { return 45.0; };
    storedConfig(R"({"elm_on":true,"start_delay_s":0,"dtc_poll_s":0})");
    boot();
    elmSimConnect(true);
    runUntil(1.5);
    publishMetric(METRIC_ID_SPEED, 45.0f, SRC_RAW);

    elmCmd("ATZ\r");
    elmCmd("ATE0\r");

    // 1. Refuse transmitting on periodic vehicle broadcast ID 0x231
    elmCmd("ATSH 231\r");
    const std::string badTx = elmCmd("0100\r");
    check(badTx.find("CAN ERROR") != std::string::npos,
          "ATSH onto periodic broadcast ID 0x231 refused with CAN ERROR", badTx);
    check(txCount([](const twai_message_t &m) { return m.identifier == 0x231; }, 0) == 0,
          "never transmitted on 0x231");

    // 2. Passive monitor via ATCRA + ATMA reads census with 0 ELM bus queries
    elmCmd("ATD\r");
    elmCmd("ATE0\r");
    elmCmd("ATH1\r");
    elmCmd("ATCRA 231\r");
    ElmStatus ma0, ma1;
    elmGetStatus(ma0);
    const std::string ma = elmCmd("ATMA\r", 0.01);
    elmGetStatus(ma1);
    check(ma.find("231 ") != std::string::npos && ma1.busQueries == ma0.busQueries,
          "ATCRA 231 + ATMA reads passive CAN census with 0 ELM bus queries", ma);

    // 3. Stationary gate on Mode 04 Clear DTCs
    elmCmd("ATD\r");
    elmCmd("ATE0\r");
    publishMetric(METRIC_ID_SPEED, 45.0f, SRC_RAW);
    const std::string clrMoving = elmCmd("04\r", 0.01);
    check(clrMoving.find("7F 04 22") != std::string::npos && !ecu.ecmStored.empty(),
          "Mode 04 Clear DTCs refused while moving (7F 04 22)", clrMoving);

    sim::speedOverride = [](double) { return 0.0; };
    publishMetric(METRIC_ID_SPEED, 0.0f, SRC_RAW);
    const std::string clrStopped = elmCmd("04\r");
    check(clrStopped.find("44") != std::string::npos && ecu.ecmStored.empty(),
          "Mode 04 Clear DTCs succeeds once stationary", clrStopped);
    commonChecks();
}

/**
 * Smart ELM327 real-world app quirks & Subaru SSM2 synthesis:
 *  1. ELM327 v1.3+ trailing frame-count digits (`010C1`, `01 0C 0D 2`, `09025`).
 *  2. Extended AT startup suite (`ATIGN`, `AT@2`, `ATCS`, `ATPP`/`ATPPS`, 29-bit `ATSP7`+`ATCP`).
 *  3. Zero-CAN-TX Subaru SSM2 `AA` init & multi-address `A8 00` synthesis (2-byte RPM,
 *     1-byte Coolant, and ECU switch byte `0x000062`) after switching to listen-only.
 */
static void scElmAppQuirksAndSsm() {
    storedConfig(R"({"elm_on":true,"start_delay_s":0,"dtc_poll_s":0,"elm_fast_ms":500,"elm_slow_ms":5000})");
    boot();
    elmSimConnect(true);
    runUntil(2.0);   // let SSM2 finish 0xAA init & populate Cfg.ecuSysId / ecuId / ecuFlags

    // Switch to listen-only (`diag_mode: 4`) so zero CAN frames can leave the master!
    portalPost(R"({"diag_mode":4})");
    runUntil(2.3);
    const size_t txAtSilent = sim::transmitted.size();

    publishMetric(METRIC_ID_RPM, 2400.0f, SRC_RAW);
    publishMetric(METRIC_ID_SPEED, 80.0f, SRC_RAW);
    publishMetric(METRIC_ID_COOLANT_TEMP, 92.0f, SRC_RAW);
    publishMetric(METRIC_ID_SW_AC, 1.0f, SRC_SSM);
    publishMetric(METRIC_ID_SW_NEUTRAL, 1.0f, SRC_SSM);

    elmCmd("ATZ\r");
    elmCmd("ATE0\r");
    elmCmd("ATS0\r");

    // 1. Extended AT startup commands used by Torque Pro / Car Scanner / OBD Fusion
    check(elmCmd("ATIGN\r").find("ON") != std::string::npos, "ATIGN reports ON while bus alive");
    check(elmCmd("AT@2\r").find("ELM327") != std::string::npos, "AT@2 returns identifier");
    check(elmCmd("ATCS\r").find("T:00 R:00") != std::string::npos, "ATCS reports clean CAN counters");
    check(elmCmd("ATPP0CSV23\r").find("OK") != std::string::npos, "ATPP programmable parameter accepted");
    check(elmCmd("ATPPS\r").find("00:FF N") != std::string::npos, "ATPPS prints PP table");
    check(elmCmd("ATSP7\r").find("OK") != std::string::npos &&
          elmCmd("ATCP18\r").find("OK") != std::string::npos &&
          elmCmd("ATSHDA10F1\r").find("OK") != std::string::npos &&
          elmCmd("ATDPN\r").find("7") != std::string::npos,
          "29-bit ATSP7 + ATCP18 + ATSHDA10F1 accepted");
    elmCmd("ATD\r");
    elmCmd("ATE0\r");
    elmCmd("ATS0\r");

    // 2. ELM327 v1.3+ trailing frame-count digits (`010C1` = 5 hex chars, `01 0C 0D 2` = 7 hex chars)
    publishMetric(METRIC_ID_RPM, 2400.0f, SRC_RAW);
    publishMetric(METRIC_ID_SPEED, 80.0f, SRC_RAW);
    const std::string r1 = elmCmd("010C1\r", 0.01);
    check(r1.find("410C2580") != std::string::npos,
          "010C1 (odd hex count with frame hint 1) encodes 2400 RPM (0x2580)", r1);
    const std::string r2 = elmCmd("01 0C 0D 2\r", 0.01);
    check(r2.find("410C25800D50") != std::string::npos,
          "01 0C 0D 2 encodes multi-PID RPM + 80 km/h with trailing frame hint", r2);

    // 3. Subaru SSM2 `AA` Init & `A8 00` multi-address + switch read synthesized with 0 CAN TX
    const std::string ssmInit = elmCmd("AA\r", 0.01);
    check(ssmInit.find("0:EAA110095B44") != std::string::npos,
          "SSM2 0xAA ECU init reconstructed from Cfg with 0 CAN TX", ssmInit);

    publishMetric(METRIC_ID_RPM, 2400.0f, SRC_RAW);
    publishMetric(METRIC_ID_COOLANT_TEMP, 92.0f, SRC_RAW);
    publishMetric(METRIC_ID_SW_AC, 1.0f, SRC_SSM);
    publishMetric(METRIC_ID_SW_NEUTRAL, 1.0f, SRC_SSM);
    // 00000E+00000F = 2-byte RPM (2400 * 4 = 9600 = 0x2580), 000008 = Coolant (92 + 40 = 132 = 0x84),
    // 000062 = Switch byte (bit 2 AC = 0x02, bit 8 Neutral = 0x80 -> 0x82)
    const std::string ssmRead = elmCmd("A8 00 00000E 00000F 000008 000062\r", 0.01);
    check(ssmRead.find("E825808482") != std::string::npos,
          "SSM2 0xA8 batch read (2B RPM + Coolant + Switch byte) synthesized from RAM", ssmRead);

    check(sim::transmitted.size() == txAtSilent,
          "zero CAN frames transmitted across fast-mode OBD + SSM2 AA/A8 session",
          fmt("delta=%zu", sim::transmitted.size() - txAtSilent));
    commonChecks();
}

/** A task that reported its stack (masterWatchStack): it was started. */
static bool taskStarted(const char *name) {
    StackView v[24];
    const size_t n = masterStacks(v, 24);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(v[i].name, name)) return true;
    return false;
}

/**
 * The Bluetooth bridge is off unless switched on (2026-12-04): it answers
 * anyone within Bluetooth range, shares the radio with Wi-Fi and ESP-NOW and
 * takes heap. Off, it takes nothing - no task, no tables (13 KB that were
 * static RAM, the learner's heap, on every master), no answer to bytes that
 * reach it - and its name is taken only as 1-15 plain characters.
 */
static void scElmOffByDefault() {
    boot();
    runUntil(4);
    ElmStatus es; elmGetStatus(es);
    check(!Cfg.elmOn && !es.enabled && !es.running, "the bridge is off out of the box",
          fmt("elm_on %d, enabled %d, running %d", Cfg.elmOn, es.enabled, es.running));
    check(!taskStarted("elm327"), "no task of its own");
    check(taskStarted("learner"), "(the stack table does list the tasks that run)");
    elmSimConnect(true);
    elmSimClearTx();
    elmFeedBytes("ATZ\r0100\r", 9);
    runUntil(5);
    char tx[256];
    check(elmSimReadTx(tx, sizeof tx) == 0, "bytes that reach it are not answered");
    check(sim::obdRequests > 0, "the master's own polling goes on (its answers pass the sniffer, which keeps nothing)",
          fmt("%llu requests", (unsigned long long)sim::obdRequests));

    portalPost(R"({"elm_name":"A name far too long for it"})");
    check(!strcmp(Cfg.elmName, "OBDII"), "a Bluetooth name over 15 characters is not cut short and taken",
          Cfg.elmName);
    portalPost("{\"elm_name\":\"Caf\xC3\xA9\"}");
    check(!strcmp(Cfg.elmName, "OBDII"), "nor one with characters outside plain ASCII", Cfg.elmName);
    portalPost(R"({"elm_name":"  Legacy B4"})");
    check(!strcmp(Cfg.elmName, "Legacy B4"), "a plain one is (leading spaces dropped)", Cfg.elmName);
    commonChecks();
}

/** The bridge's refusal of @p cmd: the computer's negative answer @p nrc
 *  (e.g. "7F 11 22") and not one frame of that service on @p txId. */
static void elmRefused(const char *cmd, const char *nrc, uint32_t txId, const char *what) {
    const double t0 = tNow();
    const std::string r = elmCmd(cmd, 0.01);
    const uint8_t sid = (uint8_t)strtoul(std::string(nrc + 3, 2).c_str(), nullptr, 16);
    const uint64_t sent = txCount([&](const twai_message_t &m) {
        return m.identifier == txId && (m.data[0] & 0xF0) == 0 && m.data[1] == sid; }, t0);
    check(r.find(nrc) != std::string::npos && sent == 0, what, fmt("%s -> %s, %llu sent", cmd,
          r.substr(0, r.find('\r')).c_str(), (unsigned long long)sent));
}

/** @p cmd was passed on: a frame of its service went to @p txId (what the
 *  simulator's engine computer answers - most of these it refuses with 11,
 *  as one that does not offer them would - is the computer's business). */
static void elmPassed(const char *cmd, uint8_t sid, uint32_t txId, const char *what) {
    const double t0 = tNow();
    const std::string r = elmCmd(cmd, 0.01);
    const uint64_t sent = txCount([&](const twai_message_t &m) {
        return m.identifier == txId && (m.data[0] & 0xF0) == 0 && m.data[1] == sid; }, t0);
    check(sent >= 1, what,
          fmt("%s -> %s, %llu sent", cmd, r.substr(0, r.find('\r')).c_str(), (unsigned long long)sent));
}

/**
 * What an app may ask through the bridge (elmGate, 2026-12-04). The PR held
 * back only a clear of the codes, and only with the speed known above 2 km/h:
 * any app within Bluetooth range could reset a computer, open its security,
 * write to it, run its routines, switch its outputs or silence it while the
 * car was driven, or start reprogramming it. Now reads pass at any speed, what
 * changes a computer waits for the car standing (speed heard within 3 s, at
 * most 2 km/h - unknown is not standing), and what reprograms one never passes.
 */
static void scElmServiceGate() {
    ecu.ecmStored = {0x0420};
    sim::speedOverride = [](double) { return 45.0; };
    storedConfig(R"({"elm_on":true,"start_delay_s":0,"dtc_poll_s":0})");
    boot();
    elmSimConnect(true);
    runUntil(2.0);
    check(taskStarted("elm327"), "switched on, its task runs");
    {
        ElmStatus st; elmGetStatus(st);
        check(st.enabled && st.running && !st.why[0], "and it is reported running before any app has talked to it",
              fmt("enabled %d, running %d, why '%s'", st.enabled, st.running, st.why));
    }
    publishMetric(METRIC_ID_SPEED, 45.0f, SRC_RAW);
    elmCmd("ATZ\r");
    elmCmd("ATE0\r");
    elmCmd("ATSH 7E0\r");

    elmRefused("1101\r",       "7F 11 22", 0x7E0, "moving: an ECU reset is refused");
    elmRefused("2701\r",       "7F 27 22", 0x7E0, "moving: security access is refused");
    elmRefused("2EF19041\r",   "7F 2E 22", 0x7E0, "moving: a write is refused");
    elmRefused("2F100003FF\r", "7F 2F 22", 0x7E0, "moving: an output by identifier is refused");
    elmRefused("300107FF\r",   "7F 30 22", 0x7E0, "moving: an output switched (KWP 30 xx 07) is refused");
    elmRefused("31010203\r",   "7F 31 22", 0x7E0, "moving: a routine is refused");
    elmRefused("280301\r",     "7F 28 22", 0x7E0, "moving: communication control is refused");
    elmRefused("8502\r",       "7F 85 22", 0x7E0, "moving: DTC setting control is refused");
    elmRefused("B800006101\r", "7F B8 22", 0x7E0, "moving: an SSM2 memory write is refused");
    elmRefused("14FFFFFF\r",   "7F 14 22", 0x7E0, "moving: a UDS clear is refused");
    elmRefused("04\r",         "7F 04 22", 0x7E0, "moving: an OBD-II clear is refused");
    check(!ecu.ecmStored.empty(), "the code is still there");
    elmPassed("300101\r", 0x30, 0x7E0, "moving: reading an output's state (30 xx 01) passes");
    elmPassed("1003\r",   0x10, 0x7E0, "moving: an extended diagnostic session passes");
    elmPassed("22F190\r", 0x22, 0x7E0, "moving: a read by identifier passes");

    sim::speedOverride = [](double) { return 0.0; };
    publishMetric(METRIC_ID_SPEED, 0.0f, SRC_RAW);
    runUntil(tNow() + 1.0);
    publishMetric(METRIC_ID_SPEED, 0.0f, SRC_RAW);
    elmRefused("1002\r",           "7F 10 11", 0x7E0, "standing: a programming session never passes");
    elmRefused("1085\r",           "7F 10 11", 0x7E0, "nor KWP's");
    elmRefused("3400000000000100\r", "7F 34 11", 0x7E0, "nor a download");
    elmRefused("3D14000000010000\r", "7F 3D 11", 0x7E0, "nor a write to memory by address");
    elmPassed("1101\r", 0x11, 0x7E0, "standing: an ECU reset passes");
    elmPassed("2701\r", 0x27, 0x7E0, "standing: security access passes");
    publishMetric(METRIC_ID_SPEED, 0.0f, SRC_RAW);
    const std::string clr = elmCmd("04\r");
    check(clr.find("44") != std::string::npos && ecu.ecmStored.empty(), "standing: the clear passes and clears",
          clr.substr(0, clr.find('\r')));

    // No speed heard for 3 s (both engines quiet): not standing.
    ecu.obdEnabled = false;
    ecu.ssmEnabled = false;
    runUntil(tNow() + 4.0);
    elmRefused("1101\r", "7F 11 22", 0x7E0, "speed not heard for 3 s: an ECU reset is refused");
    ElmStatus es; elmGetStatus(es);
    check(es.refused >= 16, "each refusal counted (the portal's Home line)", fmt("%u", (unsigned)es.refused));
    check(simBugs() == 0, "no misuse of the driver", fmt("%d", simBugs()));
}

/**
 * An exchange the bridge sends waits the longer of the app's ATST and the
 * master's P2CAN (obd_p2can), as obdAsk() does: the bus is freed when the wait
 * ends, and an answer after it used to arrive inside the next request's wait.
 * A transmission computer answering in 120 ms, an app asking ATST 0A (40 ms),
 * obd_p2can 150: answered, and nothing of the master's goes out meanwhile.
 * With obd_p2can 0 the app's 40 ms are all it waits, as before: NO DATA.
 */
static void scElmWaitFloor() {
    ecu.tcmUdsOnly   = true;
    ecu.tcmLatencyUs = 120000;
    storedConfig(R"({"elm_on":true,"start_delay_s":0,"dtc_poll_s":0,"obd_p2can":150})");
    boot();
    elmSimConnect(true);
    runUntil(2.0);
    elmCmd("ATZ\r");
    elmCmd("ATE0\r");
    elmCmd("ATS0\r");
    check(elmCmd("ATST0A\r").find("OK") != std::string::npos, "the app asks for a 40 ms wait (ATST 0A)");
    elmCmd("ATSH7E1\r");
    const double t0 = tNow();
    const std::string r = elmCmd("221017\r");
    check(r.find("621017") != std::string::npos, "the 120 ms answer is waited for (P2CAN 150 over ATST's 40)",
          r.substr(0, r.find('\r')));
    double tReq = -1;
    for (const auto &x : sim::transmitted)
        if (tOf(x.tUs) >= t0 && x.msg.identifier == 0x7E1 && x.msg.data[1] == 0x22) { tReq = tOf(x.tUs); break; }
    check(tReq >= 0, "the request went out");
    const uint64_t inside = txCount([](const twai_message_t &) { return true; }, tReq + 1e-6, tReq + 0.118);
    check(inside == 0, "and nothing else of the master's before its answer",
          fmt("%llu frames", (unsigned long long)inside));

    portalPost(R"({"obd_p2can":0})");
    runUntil(tNow() + 2.5);                    // the cached answer ages out
    const std::string r0 = elmCmd("221017\r");
    check(r0.find("NO DATA") != std::string::npos, "with obd_p2can 0, ATST's 40 ms alone: NO DATA",
          r0.substr(0, r0.find('\r')));
    commonChecks();
}

/**
 * "I don't see it on Bluetooth" (2026-12-04): the portal showed the bridge
 * only once an app had talked to it, so a bridge that never started looked
 * like one nobody had found. Bluetooth that will not start now leaves its
 * reason (ElmStatus::why, /api/live elm.why, the Home tab), no task and no
 * tables; one that starts is reported running before any app connects.
 */
static void scElmStartFails() {
    elmSimStartFails("Bluetooth did not start (41 KB free)");
    storedConfig(R"({"elm_on":true,"start_delay_s":0})");
    boot();
    runUntil(4);
    ElmStatus es; elmGetStatus(es);
    check(es.enabled && !es.running, "switched on, Bluetooth refusing: on but not running",
          fmt("enabled %d, running %d", es.enabled, es.running));
    check(!strcmp(es.why, "Bluetooth did not start (41 KB free)"), "with the reason for the portal", es.why);
    check(!taskStarted("elm327"), "and no task of its own");
    elmSimConnect(true);
    elmSimClearTx();
    elmFeedBytes("ATZ\r", 4);
    runUntil(5);
    char tx[64];
    check(elmSimReadTx(tx, sizeof tx) == 0, "nothing answers what reaches it");
    elmSimStartFails(nullptr);
    commonChecks();
}

/** What the phone paired with the simulated HC-05 gets back for @p line. */
static std::string hcCmd(const char *line, double stepS = 0.03) {
    elmSimClearTx();
    elmSimHc05App(line);
    const double deadline = tNow() + 1.5;
    std::string acc;
    while (tNow() < deadline) {
        runUntil(tNow() + stepS);
        char chunk[1024];
        if (elmSimReadTx(chunk, sizeof chunk) > 0) {
            acc += chunk;
            if (acc.find('>') != std::string::npos) break;
        }
    }
    return acc;
}

/** "Set up the HC-05", run to its end; @return its last word. */
static std::string hc05SetupRun() {
    char why[160] = "";
    if (!elmHc05Setup(why, sizeof why)) return std::string("refused: ") + why;
    ElmStatus es;
    for (int i = 0; i < 400; i++) {
        runUntil(tNow() + 0.1);
        elmGetStatus(es);
        if (!es.hc05Busy) break;
    }
    return es.hc05;
}

/**
 * "Advertise as a regular OBD-II adapter" (2026-12-04): the ESP32-S3 has only
 * Bluetooth LE, which a phone's own Bluetooth settings do not list; a
 * shop-bought adapter is Bluetooth Classic. elm_link 1 puts the bridge on an
 * HC-05 module on UART1 instead: the phone pairs with it (PIN 1234) and the
 * app's bytes reach the same ELM327 engine. The ESP32's own Bluetooth stays
 * off. Pins are taken only where they are free.
 */
static void scElmHc05Link() {
    elmSimHc05Reset(9600);                              // out of the box
    storedConfig(R"({"elm_on":true,"elm_link":1,"start_delay_s":0})");
    boot();
    runUntil(3);
    ElmStatus es; elmGetStatus(es);
    check(es.enabled && es.running && es.link == 1, "on an HC-05: running",
          fmt("enabled %d, running %d, link %u", es.enabled, es.running, (unsigned)es.link));
    check(!elmSimBleUp() && !es.why[0], "the ESP32's own Bluetooth not started", es.why);
    check(!es.connected && es.heardAgoMs == UINT32_MAX, "no app yet");
    check(elmSimHc05Pair("HC-05", "1234"), "a phone pairs with the module as it comes (HC-05, 1234)");
    const std::string z = hcCmd("ATZ\r");
    check(z.find("ELM327") != std::string::npos, "the app's ATZ is answered over the module", z.substr(0, 40));
    hcCmd("ATE0\r");
    const std::string p00 = hcCmd("0100\r");
    check(p00.find("41 00") != std::string::npos, "and 0100", p00.substr(0, 40));
    elmGetStatus(es);
    check(es.connected && es.heardAgoMs < 2000, "the app counts as connected while it talks",
          fmt("%u ms ago", (unsigned)es.heardAgoMs));
    check(elmClientConnected(), "and holds sleep off like a BLE client");

    portalPost(R"({"elm_rx":4})");
    check(Cfg.elmRxPin == 18, "a CAN pin is not taken for the HC-05", fmt("%d", Cfg.elmRxPin));
    portalPost(R"({"elm_rx":33,"elm_tx":17})");
    check(Cfg.elmRxPin == 18, "nor an octal PSRAM pin", fmt("%d", Cfg.elmRxPin));
    portalPost(R"({"elm_rx":17,"elm_tx":17})");
    check(Cfg.elmRxPin == 18 && Cfg.elmTxPin == 17, "nor one pin twice", fmt("%d/%d", Cfg.elmRxPin, Cfg.elmTxPin));
    portalPost(R"({"elm_rx":21,"elm_key":7})");
    check(Cfg.elmRxPin == 21 && Cfg.elmKeyPin == 7, "free ones are", fmt("%d, key %d", Cfg.elmRxPin, Cfg.elmKeyPin));
    portalPost(R"({"elm_baud":12345})");
    check(Cfg.elmBaud == 9600, "a data rate the module has not is not taken", fmt("%u", (unsigned)Cfg.elmBaud));
    commonChecks();
}

/**
 * The HC-05 made into "OBDII", PIN 1234, through its KEY pin: KEY high puts
 * the running module into "mini" AT mode at its data rate, AT+RESET with KEY
 * still high restarts it in full AT mode at 38400, the name, PIN, role and
 * 38400 baud are set, KEY low and AT+RESET put it back to passing data - at
 * the new rate, which the master saves as elm_baud and goes on at.
 */
static void scElmHc05SetupKey() {
    elmSimHc05Reset(9600);
    storedConfig(R"({"elm_on":true,"elm_link":1,"elm_key":7,"start_delay_s":0})");
    boot();
    runUntil(2);
    const std::string said = hc05SetupRun();
    char name[24], pin[12]; uint32_t baud = 0; int mode = -1;
    elmSimHc05Get(name, sizeof name, pin, sizeof pin, baud, mode);
    check(!strcmp(name, "OBDII") && !strcmp(pin, "1234"), "the module is OBDII, PIN 1234",
          fmt("%s / %s - %s", name, pin, said.c_str()));
    check(baud == 38400 && mode == 0, "back to passing data, at 38400", fmt("%u baud, mode %d", (unsigned)baud, mode));
    check(said.find("done") == 0, "the portal is told it is done", said);
    check(Cfg.elmBaud == 38400, "elm_baud follows the module", fmt("%u", (unsigned)Cfg.elmBaud));
    runUntil(tNow() + 3);
    check(simfs::files["/config.json"].find("\"elm_baud\":38400") != std::string::npos, "and is saved");
    check(elmSimHc05Pair("OBDII", "1234"), "a phone pairs with OBDII, 1234, like a shop-bought adapter");
    const std::string z = hcCmd("ATZ\r");
    check(z.find("ELM327") != std::string::npos, "and its app is answered at the new rate", z.substr(0, 40));
    commonChecks();
}

/**
 * Without a KEY wire: the module's button held while the master powers up
 * starts it in full AT mode, and Set up does the rest. Asked without it, the
 * page is told to hold the button. A firmware 3.0 module wants the PIN in
 * quotes (AT+PSWD="1234"); one that answers no AT at all is reported.
 */
static void scElmHc05SetupButton() {
    elmSimHc05Reset(9600, true);                        // firmware 3.0
    storedConfig(R"({"elm_on":true,"elm_link":1,"start_delay_s":0})");
    boot();
    runUntil(2);
    std::string said = hc05SetupRun();
    check(said.find("hold its button") != std::string::npos, "no KEY wire, no button: told to hold the button", said);
    elmSimHc05Button(true);                             // held at power-up...
    elmSimHc05Button(false);                            // ...and let go: still in AT mode
    said = hc05SetupRun();
    char name[24], pin[12]; uint32_t baud = 0; int mode = -1;
    elmSimHc05Get(name, sizeof name, pin, sizeof pin, baud, mode);
    check(!strcmp(name, "OBDII") && !strcmp(pin, "1234") && baud == 38400 && mode == 0,
          "with the button: OBDII, PIN 1234 (the quoted form), 38400, passing data",
          fmt("%s / %s, %u baud, mode %d - %s", name, pin, (unsigned)baud, mode, said.c_str()));
    check(elmSimHc05Pair("OBDII", "1234") && hcCmd("ATZ\r").find("ELM327") != std::string::npos,
          "and an app is answered through it");

    elmSimHc05Reset(38400, false, true);                // a module that answers no AT
    elmSimHc05Button(true);
    elmSimHc05Button(false);
    said = hc05SetupRun();
    check(said.find("did not answer") != std::string::npos, "one that answers no AT is reported", said);
    check(Cfg.elmBaud == 38400, "and the rate stays as it was", fmt("%u", (unsigned)Cfg.elmBaud));
    ElmStatus es; elmGetStatus(es);
    check(!es.hc05Busy, "the setup is over either way");
    commonChecks();
}

/**
 * The HC-05's STATE pin ("what about state?", 2026-12-04): high while a phone
 * is connected to the module. Wired (elm_state), the master knows a phone is
 * on it before its app sends a byte, and the moment it leaves - not 30 s after
 * the app's last message. A phone holds sleep off; Set up is refused while one
 * is connected (KEY high would drop it, and the module takes no AT commands
 * with a link up). A pin left unwired reads "no phone" (pulled down).
 */
static void scElmHc05State() {
    elmSimHc05Reset(9600);
    storedConfig(R"({"elm_on":true,"elm_link":1,"elm_key":7,"elm_state":8,"start_delay_s":0})");
    boot();
    runUntil(3);
    ElmStatus es; elmGetStatus(es);
    check(es.phone == 0 && !es.connected, "STATE wired, nobody paired: no phone",
          fmt("phone %d, connected %d", es.phone, es.connected));
    check(elmSimHc05Pair("HC-05", "1234"), "a phone pairs");
    runUntil(tNow() + 0.5);
    elmGetStatus(es);
    check(es.phone == 0, "STATE high for half a second is not yet a phone (a clone's LED blinks on it)",
          fmt("%d", es.phone));
    runUntil(tNow() + 0.8);
    elmGetStatus(es);
    check(es.phone == 1 && es.connected && es.heardAgoMs == UINT32_MAX,
          "high a whole second: a phone is connected - before its app has said anything",
          fmt("phone %d, connected %d", es.phone, es.connected));
    check(elmClientConnected(), "and it holds sleep off");
    char why[160] = "";
    check(!elmHc05Setup(why, sizeof why) && strstr(why, "phone is connected"),
          "Set up is refused while a phone is on the module", why);
    const std::string z = hcCmd("ATZ\r");
    check(z.find("ELM327") != std::string::npos, "its app is answered", z.substr(0, 30));
    elmSimHc05Unpair();
    runUntil(tNow() + 0.3);
    elmGetStatus(es);
    check(es.phone == 0, "the phone leaves: STATE says so at once", fmt("%d", es.phone));
    check(es.connected, "(the app's last message still counts for 30 s)");
    const std::string said = hc05SetupRun();
    check(said.find("done") == 0, "with nobody on it, Set up works", said);

    portalPost(R"({"elm_state":7})");
    check(Cfg.elmStatePin == 8, "STATE on the KEY pin is not taken", fmt("%d", Cfg.elmStatePin));
    portalPost(R"({"elm_state":5})");
    check(Cfg.elmStatePin == 8, "nor on a CAN pin", fmt("%d", Cfg.elmStatePin));
    commonChecks();
}

static void stepFor(double s) { runUntil(tNow() + s); }

/**
 * Packed multi-PID Service 01 (obd_multi): up to 6 due PIDs in one 0x7E0
 * single-frame request, reassembled via ISO-TP, feeding both the metric store
 * and the ELM327 sniff cache with >2.5x higher PID refresh rate than 1-by-1.
 */
static void scObdMultiPidPack() {
    sim::ecu.obdMultiPid = true;
    storedConfig(R"({"diag_mode":2,"learn":false,"elm_on":true,"start_delay_s":0,"signals":[]})");
    boot();
    runUntil(4.0);

    const uint64_t packed = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && (m.data[0] & 0xF0) == 0x00 &&
               (m.data[0] & 0x0F) >= 3 && m.data[1] == 0x01;
    }, 0.0, 4.0);
    check(packed >= 15, "packed multi-PID Mode 01 requests transmitted on 0x7E0",
          fmt("%llu packed requests", (unsigned long long)packed));

    std::string info;
    check(freshNear(METRIC_ID_RPM, sim::truth().rpm, 80, info), "RPM fresh from packed reply", info);
    check(freshNear(METRIC_ID_SPEED, sim::truth().speed, 5, info), "Speed fresh from packed reply", info);
    check(freshNear(METRIC_ID_COOLANT_TEMP, sim::truth().coolant, 2, info), "Coolant fresh from packed reply", info);
    check(shown(METRIC_ID_MIL) != nullptr && shown(METRIC_ID_FUEL_SYS) != nullptr,
          "4-byte PID 01 and 2-byte PID 03 unpacked with exact J1979 wire widths");

    // ELM327 sniff cache populated from unpacked multi-PID replies (zero bus spam).
    elmSimConnect(true);
    elmCmd("ATZ\r");
    elmCmd("ATE0\r");
    elmCmd("ATS0\r");
    const double tElm = tNow();
    const std::string r0c = elmCmd("010C\r", 0.02);
    const uint64_t singleSent = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && m.data[0] == 0x02 && m.data[1] == 0x01 && m.data[2] == 0x0C;
    }, tElm);
    check(r0c.find("410C") != std::string::npos && singleSent == 0,
          "phone app 010C served from multi-PID sniff cache with zero extra CAN frames",
          fmt("reply %s, %llu single-PID frames", r0c.substr(0, 12).c_str(), (unsigned long long)singleSent));

    // Measure both unconstrained bus efficiency and realistic 15 req/s throughput.
    portalPost(R"({"req_max_hz":15,"obd_multi":true})");
    stepFor(0.2);
    MasterStats s0, s1, s2;
    masterGetStats(s0);
    stepFor(2.0);
    masterGetStats(s1);
    const uint32_t multiDecoded = s1.obdRx - s0.obdRx;

    portalPost(R"({"obd_multi":false})");
    stepFor(0.2);
    masterGetStats(s1);
    stepFor(2.0);
    masterGetStats(s2);
    const uint32_t singleDecoded = s2.obdRx - s1.obdRx;
    check(multiDecoded >= singleDecoded * 3 && singleDecoded > 0,
          "at 15 req/s budget, packed multi-PID decodes >= 3x more PIDs/s than single-PID",
          fmt("multi %u vs single %u in 2 s", multiDecoded, singleDecoded));
    commonChecks();
}

/** Requests for several PIDs between two times. */
static uint64_t packedAsked(double a, double b) {
    return txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && (m.data[0] & 0xF0) == 0 && (m.data[0] & 0x0F) >= 3 && m.data[1] == 0x01; }, a, b);
}
/** The first answer to several PIDs at once lost (one answer in eleven was, on
 *  the car's drive of 2026-12-04): asked again two seconds later, not given up
 *  for the whole drive. */
static void scObdMultiFirstLost() {
    sim::ecu.obdMultiPid = true;
    sim::ecu.obdMultiLose = 2;
    storedConfig(R"({"diag_mode":2,"learn":false,"start_delay_s":0,"signals":[]})");
    boot();
    runUntil(20.0);
    check(packedAsked(0, 4.0) <= 2, "one try, then one value at a time for two seconds",
          fmt("%llu in 4 s", (unsigned long long)packedAsked(0, 4.0)));
    check(packedAsked(8, 20) >= 60, "then several at once, for the rest of the drive",
          fmt("%llu in 12 s", (unsigned long long)packedAsked(8, 20)));
    commonChecks();
}
/** An ECU that answers the first two PIDs of a request and passes over the rest:
 *  two a request from then on, and none of the others left behind. */
static void scObdMultiFew() {
    sim::ecu.obdMultiPid = true;
    sim::ecu.obdMultiMax = 2;
    storedConfig(R"({"diag_mode":2,"learn":false,"start_delay_s":0,"signals":[]})");
    boot();
    runUntil(20.0);
    const uint64_t more = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && (m.data[0] & 0xF0) == 0 && m.data[0] >= 4 && m.data[1] == 0x01; }, 4, 20);
    check(packedAsked(4, 20) >= 80 && more == 0, "two a request once that is known",
          fmt("%llu of two, %llu of more", (unsigned long long)packedAsked(4, 20), (unsigned long long)more));
    std::string info, late;
    int n = 0;
    MasterStats st;
    masterGetStats(st);
    Cfg.lock();
    for (const auto &p : Cfg.pids) {
        if (!p.enabled || !masterPidSupported(p.pid)) continue;
        double last = -1;
        for (const auto &r : sim::transmitted)
            if (r.msg.identifier == 0x7E0 && (r.msg.data[0] & 0xF0) == 0 && r.msg.data[1] == 0x01)
                for (int i = 2; i <= r.msg.data[0]; i++) if (r.msg.data[i] == p.pid) last = tOf(r.tUs);
        n++;
        if (last < 20 - std::max(3.0, p.periodMs * 2.5 / 1000)) late += fmt(" %02X", p.pid);
    }
    Cfg.unlock();
    check(n >= 10 && late.empty(), "every value still asked for", fmt("%d values; late:%s", n, late.c_str()));
    check(st.obdMulti == 2, "and the portal says so", fmt("%u PIDs a request", st.obdMulti));
    commonChecks();
}

/**
 * Automatic 1-shot fallback when an ECU refuses multi-PID Service 01 (7F 01 12).
 */
static void scObdMultiPidFallback() {
    sim::ecu.obdMultiPid = false;
    storedConfig(R"({"diag_mode":2,"learn":false,"start_delay_s":0,"signals":[]})");
    boot();
    runUntil(3.0);

    const uint64_t packed = txCount([](const twai_message_t &m) {
        return m.identifier == 0x7E0 && (m.data[0] & 0xF0) == 0x00 &&
               (m.data[0] & 0x0F) >= 3 && m.data[1] == 0x01;
    }, 0.0, 3.0);
    check(packed == 1, "tried multi-PID once, then switched cleanly to single-PID",
          fmt("%llu multi-PID frames", (unsigned long long)packed));
    check(logHas("does not answer multi-PID Mode 01"), "logged single-PID fallback once");
    std::string info;
    check(freshNear(METRIC_ID_RPM, sim::truth().rpm, 80, info), "RPM live via single-PID fallback", info);
    commonChecks();
}

/**
 * Event-driven < 5 ms ESP-NOW broadcast wakeup on discrete state transitions,
 * coalescing simultaneous switch bits, plus configurable ESP-NOW PHY rate.
 */
static void scBroadcastInstantState() {
    std::string cfg = sigFile({
        bodySig(METRIC_ID_TURN_LEFT, 16, 1),
        bodySig(METRIC_ID_REVERSE,   42, 1),
    });
    simfs::files["/config.json"] = cfg;
    portalPostBeforeBoot(R"({"diag_mode":4,"broadcast_ms":200,"start_delay_s":0})");
    sim::watchMetric = METRIC_ID_TURN_LEFT;
    WiFi.stations = 1;   // active phone on SoftAP -> 1 ms adaptive loop pacing
    boot();
    check(sim::espnowPhyRate == (int)WIFI_PHY_RATE_6M,
          "ESP-NOW defaults to 6 Mbps OFDM (~0.42 ms airtime)",
          fmt("phy %d", sim::espnowPhyRate));

    // Advance midway between 200 ms scheduled ticks so nextTickMs is >100 ms away.
    runUntil(1.0);
    const uint64_t pkt0 = sim::espPackets;
    while (sim::espPackets == pkt0 && tNow() < 1.5) stepFor(0.001);
    stepFor(0.060);

    sim::watchLog.clear();
    const uint64_t espBefore = sim::espPackets;
    const uint64_t tInjectUs = simrtos::nowUs();

    // Flip both TURN_LEFT (byte 2 bit 0 = bit 16) and REVERSE (byte 5 bit 2 = bit 42) in one frame.
    twai_message_t m = {};
    m.identifier = 0x3D1;
    m.data_length_code = 8;
    m.data[2] = 0x01;
    m.data[5] = 0x04;
    injectFrame(m);
    stepFor(0.005);

    const double latMs = sim::watchLog.empty() ? 999.0 : (sim::watchLog[0].tUs - tInjectUs) / 1e3;
    check(!sim::watchLog.empty() && sim::watchLog[0].value == 1.0f && latMs < 5.0,
          "turn-signal state transition broadcast to displays in < 5 ms",
          fmt("latency %.2f ms (broadcast_ms = 200)", latMs));
    const sim::Shown *rev = shown(METRIC_ID_REVERSE);
    const sim::Shown *lev = shown(METRIC_ID_GEAR_LEVER);
    check(rev && rev->value == 1.0f && lev && (char)lroundf(lev->value) == 'R',
          "simultaneous reverse switch + derived gear lever 'R' rode in the same wake");
    check(sim::espPackets - espBefore == 1,
          "simultaneous state changes coalesced into one ESP-NOW packet",
          fmt("%llu packets", (unsigned long long)(sim::espPackets - espBefore)));

    portalPost(R"({"espnow_rate":1})");
    stepFor(0.05);
    check(sim::espnowPhyRate == (int)WIFI_PHY_RATE_1M_L,
          "ESP-NOW 1 Mbps long-range applies live from portal",
          fmt("phy %d", sim::espnowPhyRate));
    commonChecks();
}

/**
 * O(1) hash-indexed CAN census + 64-bit word XOR edge counting across 80+
 * standard and extended IDs (past CENSUS_FIXED = 48) and across census resets.
 */
static void scCensusHashEdges() {
    storedConfig(R"({"diag_mode":4,"learn":false,"start_delay_s":0,"signals":[]})");
    boot();
    stepFor(0.05);

    // Inject 60 standard IDs and 20 extended IDs (including 0x410 in both 11-bit and 29-bit).
    for (uint32_t i = 0; i < 60; i++) {
        twai_message_t m = {};
        m.identifier = 0x400 + i;
        m.data_length_code = 8;
        m.data[0] = (uint8_t)i;
        injectFrame(m);
    }
    for (uint32_t i = 0; i < 20; i++) {
        twai_message_t m = {};
        m.identifier = (i == 0) ? 0x410 : (0x18FF0000u + i);
        m.extd = 1;
        m.data_length_code = 8;
        m.data[0] = (uint8_t)(0x80u + i);
        injectFrame(m);
    }
    stepFor(0.1);
    check(masterCensusCount() >= 80, "80+ standard and extended IDs indexed past fixed 48",
          fmt("%zu rows", masterCensusCount()));

    // Toggle bit 0 four times on 11-bit 0x410, and bit 63 twice on 29-bit 0x410.
    for (int k = 0; k < 4; k++) {
        twai_message_t m = {};
        m.identifier = 0x410;
        m.data_length_code = 8;
        m.data[0] = (uint8_t)((0x10u) ^ ((k & 1) ? 0 : 1));
        injectFrame(m);
    }
    for (int k = 0; k < 2; k++) {
        twai_message_t m = {};
        m.identifier = 0x410;
        m.extd = 1;
        m.data_length_code = 8;
        m.data[0] = 0x80u;
        m.data[7] = (k & 1) ? 0x00u : 0x80u;
        injectFrame(m);
    }
    stepFor(0.05);

    uint8_t edStd[64] = {}, edExt[64] = {};
    check(masterCensusEdges(0x410, false, edStd) && edStd[0] == 4 && edStd[63] == 0,
          "11-bit 0x410 edge counts exact and isolated from 29-bit 0x410",
          fmt("bit0=%u bit63=%u", edStd[0], edStd[63]));
    check(masterCensusEdges(0x410, true, edExt) && edExt[63] == 2 && edExt[0] == 0,
          "29-bit 0x410 edge counts exact via O(1) hash lookup",
          fmt("bit0=%u bit63=%u", edExt[0], edExt[63]));

    masterResetCensus();
    stepFor(0.05);
    uint8_t edAfter[64] = {};
    check(!masterCensusEdges(0x410, true, edAfter),
          "census reset clears hash index cleanly");
    commonChecks();
}

/**
 * Real-car regression guard for `can-master-config22.json` / `blackbox-20261205-2139.bin`:
 *  1. `ssm_batch: 8` steps down to single-address reads on `7F A8 12` and remembers
 *     single-address mode across transient ECU dropouts / re-inits of the same ROM.
 *  2. With `elm_on: true` (`elm_link: 1` HC-05 @ 9600, `elm_fast_ms: 100`), unsupported
 *     Mode 01 PIDs are answered with `NO DATA` and **0 CAN TX** once OBD support is known,
 *     and slow-polled SSM2 / 1 Hz passive `0x705` channels are served from RAM with 0 CAN TX.
 *  3. During an unguarded (`guard: false, rx_guard: false`) Bus-Off storm, `/evlog.json`
 *     flash writes coalesce after the initial urgent flush instead of erasing flash every 3 s,
 *     and cross-core ELM/poller activity produces 0 SJA1000 reset-window phantom frames.
 */
static void scConfig22Regression() {
    ecu.ssmMaxAddrs = 1;
    ecu.ssmSizeNrc  = 0x12;
    elmSimHc05Reset(9600);
    storedConfig(
        R"({"diag_mode":0,"guard":false,"rx_guard":false,"req_max_hz":40,)"
        R"("ssm_batch":8,"ssm_gap":200,"start_delay_s":0,"dtc_poll_s":0,)"
        R"("elm_on":true,"elm_link":1,"elm_baud":9600,"elm_fast_ms":100,"signals":[)"
        R"({"can_id":1797,"ext":false,"start":24,"len":16,"be":false,"signed":false,"scale":0.05,"offset":0,"metric":350,"mode":1,"ref":0,"learned":false,"name":"Fuel rate"}]})");
    boot();
    elmSimHc05Pair("HC-05", "1234");
    runUntil(8.0);

    Ssm2Status ss0; ssm2GetStatus(ss0);
    // (Two refusals: several addresses a read, and a block of them.)
    check(ss0.initOk && ss0.batch == 1 && ss0.nrcs == 2,
          "ssm_batch:8 stepped down cleanly to batch=1 after single 7F A8 12",
          fmt("init=%d batch=%u nrcs=%u", (int)ss0.initOk, ss0.batch, ss0.nrcs));

    // Transient SSM2 dropout forcing re-init: same ROM remembers batch=1 (0 new NRCs)
    // and recovers quickly without a 15 s blackout.
    ecu.ssmCutEveryN = 1;
    runUntil(14.0);
    ecu.ssmCutEveryN = 0;
    runUntil(17.5);
    Ssm2Status ss1; ssm2GetStatus(ss1);
    check(ss1.initOk && ss1.batch == 1 && ss1.nrcs == 2,
          "SSM2 re-init recovered within 3.5 s and remembered single-address mode (0 extra 7F A8 12)",
          fmt("init=%d batch=%u nrcs=%u", (int)ss1.initOk, ss1.batch, ss1.nrcs));

    // Inject 1 Hz passive 0x705 frame (Fuel Rate = 2.50 L/h) and check ELM327 zero-TX behavior
    twai_message_t f705 = {};
    f705.identifier = 0x705;
    f705.data_length_code = 8;
    f705.data[3] = 50; // 50 * 0.05 = 2.50 L/h
    injectFrame(f705);
    stepFor(0.8); // 800 ms old (> old 600 ms limit, <= 1500 ms 1 Hz raw window)

    hcCmd("ATZ\r");
    hcCmd("ATE0\r");
    hcCmd("ATS0\r");
    ElmStatus eb; elmGetStatus(eb);
    // 015C (Oil Temp) is unsupported on OBD Mode 01 by this Subaru ECM, yet read via
    // single-address SSM2 -> Smart ELM327 synthesizes 415C from SRC_SSM with 0 CAN TX!
    const std::string r5c = hcCmd("015C\r", 0.02);
    check(r5c.find("415C") != std::string::npos,
          "SSM2-backed Oil Temp (015C) synthesized for phone app despite slow single-address SSM2 round", r5c);
    // Hammer truly unsupported PIDs (015D, 01FE) across > 2.5 s (> elm_slow_ms) -> 0 CAN TX
    for (int k = 0; k < 4; k++) {
        const std::string r5d = hcCmd("015D\r", 0.02);
        const std::string rfe = hcCmd("01FE\r", 0.02);
        check(k > 0 || (r5d.find("NO DATA") != std::string::npos && rfe.find("NO DATA") != std::string::npos),
              "known-unsupported Mode 01 PIDs return NO DATA", r5d + " / " + rfe);
        injectFrame(f705);
        stepFor(0.7);
    }
    const std::string r5e = hcCmd("015E\r", 0.02);
    ElmStatus ea; elmGetStatus(ea);
    check(r5e.find("415E") != std::string::npos,
          "1 Hz passive 0x705 Fuel Rate (015E) synthesized from RAM without going stale at 700 ms", r5e);
    check(ea.busQueries == eb.busQueries,
          "zero ELM327 CAN bus queries fired for known-unsupported PIDs and 1 Hz passive signals",
          fmt("before=%u after=%u", (unsigned)eb.busQueries, (unsigned)ea.busQueries));

    // Unguarded Bus-Off storm: 15 Bus-Offs over 22.5 s -> /evlog.json writes coalesced, 0 junk frames
    Cfg.lock(); Cfg.learnEnabled = false; Cfg.unlock();
    stepFor(1.0);
    const int renamesBefore = simfs::renames;
    for (int b = 0; b < 15; b++) {
        faults.busOffNow = true;
        stepFor(1.5);
    }
    const int renamesDelta = simfs::renames - renamesBefore;
    check(renamesDelta <= 2,
          "unguarded Bus-Off storm coalesces /evlog.json flash writes instead of erasing every 3 s",
          fmt("renames+%d across 15 bus-offs", renamesDelta));
    check(sim::junkFrames == 0,
          "zero SJA1000 reset-window phantom frames across concurrent ELM327 + pollers + Bus-Offs",
          fmt("%llu junk frames", (unsigned long long)sim::junkFrames));
    bool zeroId = false;
    for (size_t i = 0; i < masterCensusCount(); i++) {
        CensusView v;
        if (masterCensusRow(i, v) && v.id == 0 && !v.extd) zeroId = true;
    }
    check(!zeroId, "no phantom 0x000 frame in census");
}

static volatile bool s_signedSimStop = false;
static double vvtProfileDeg(double t) {
    // 40 s cycle: 10 s plateau at -6 deg, 10 s smooth zero-crossing ramp to +34 deg,
    // 10 s plateau at +34 deg, 10 s smooth zero-crossing ramp back to -6 deg.
    const double p = std::fmod(t, 40.0);
    if (p < 10.0) return -6.0;
    if (p < 20.0) return -6.0 + 40.0 * (0.5 - 0.5 * std::cos(3.14159265 * (p - 10.0) / 10.0));
    if (p < 30.0) return 34.0;
    return 34.0 - 40.0 * (0.5 - 0.5 * std::cos(3.14159265 * (p - 30.0) / 10.0));
}

static double steerProfileDeg(double t) {
    const double p = std::fmod(t + 7.0, 32.0);
    if (p < 8.0)  return -80.0;
    if (p < 16.0) return -80.0 + 200.0 * ((p - 8.0) / 8.0);
    if (p < 24.0) return 120.0;
    return 120.0 - 200.0 * ((p - 24.0) / 8.0);
}

static double pedalProfilePct(double t) {
    // Sit at 0 % idle for first 165 s so pre-seeded SIG_AUTO look-alike piles up >750
    // agreements; then alternate steady cruise levels + ramps so verifier rejects it
    // via disagree >= 2 * verifyN and learner discovers the true field.
    if (t < 165.0) return 0.0;
    const double p = std::fmod(t - 165.0, 24.0);
    if (p < 6.0)  return 25.0;
    if (p < 12.0) return 25.0 + 25.0 * ((p - 6.0) / 6.0);
    if (p < 18.0) return 50.0;
    return 50.0 - 40.0 * ((p - 18.0) / 6.0);
}

static void signedCanEmitterTask(void *) {
    while (!s_signedSimStop) {
        const double t = tNow();
        // 0x374 @ 50 Hz:
        //  - bytes 0..1 LE: idle-zero torque look-alike (0 when t < 165 s, 900 when driving)
        //  - byte 2 signed int8_t: Intake VVT R (scale 0.5 deg/LSB, -6..+34 deg across zero)
        //  - byte 4 uint8_t: true Pedal D (scale 0.5 %/LSB)
        twai_message_t m374 = {};
        m374.identifier = 0x374;
        m374.data_length_code = 8;
        const uint16_t fakeTorque = (t < 165.0) ? 0u : (uint16_t)(900 + (int)(80.0 * std::sin(t)));
        m374.data[0] = (uint8_t)(fakeTorque & 0xFF);
        m374.data[1] = (uint8_t)(fakeTorque >> 8);
        const int8_t vvtRaw = (int8_t)std::lround(vvtProfileDeg(t) * 2.0);
        m374.data[2] = (uint8_t)vvtRaw;
        m374.data[4] = (uint8_t)std::lround(pedalProfilePct(t) * 2.0);
        injectFrame(m374);

        // 0x375 @ 50 Hz:
        //  - bytes 4..5 BE signed int16_t: Steering angle (scale 0.1 deg/LSB, -80..+120 deg)
        twai_message_t m375 = {};
        m375.identifier = 0x375;
        m375.data_length_code = 8;
        const int16_t stRaw = (int16_t)std::lround(steerProfileDeg(t) * 10.0);
        m375.data[4] = (uint8_t)((uint16_t)stRaw >> 8);
        m375.data[5] = (uint8_t)((uint16_t)stRaw & 0xFF);
        injectFrame(m375);

        vTaskDelay(pdMS_TO_TICKS(20));
    }
    for (;;) vTaskDelay(portMAX_DELAY);
}

static void slowRefPollTask(void *) {
    uint32_t lastVvtMs = 0, lastSteerMs = 0;
    while (!s_signedSimStop) {
        const double t = tNow();
        const uint32_t now = millis();
        // Pedal D polled every 200 ms (accumulates ~800 idle agreements before t = 165 s)
        publishMetric(METRIC_ID_ACCEL_PEDAL_D, (float)pedalProfilePct(t), SRC_OBD);
        // Single-address SSM2 VVT polled slowly once every 4.5 s (> old 4 s REF_CHAIN_MS!)
        if (!lastVvtMs || now - lastVvtMs >= 4500) {
            lastVvtMs = now ? now : 1;
            publishMetric(METRIC_ID_SSM_EVVT_R, (float)vvtProfileDeg(t), SRC_SSM);
        }
        // Signed 16-bit BE Steering Angle polled every 1.2 s
        if (!lastSteerMs || now - lastSteerMs >= 1200) {
            lastSteerMs = now ? now : 1;
            publishMetric(METRIC_ID_STEERING_ANGLE, (float)steerProfileDeg(t), SRC_SSM);
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    for (;;) vTaskDelay(portMAX_DELAY);
}

/**
 * Learner + Verifier overhaul verification:
 *  1. Signed `int8_t` LE (`0x374` byte 2, `-6..+34 deg`) polled slowly every `4.5 s`
 *     (single-address SSM2 cadence) promotes its signed twin on smooth zero-crossing,
 *     fits via rate-scaled fast-frame sampling, and verifies (`REF_CHAIN_MS = 12000`).
 *  2. Signed `int16_t` BE (`0x375` bytes 4..5, `-80..+120 deg`) is discovered with
 *     `isSigned = true, bigEndian = true` and verified.
 *  3. A `SIG_AUTO` look-alike (`Pedal D` on `0x374` start 0 len 16) that accumulated
 *     ~800 idle agreements (`60 * 10 <= 800`, which previously trapped `Pedal D` forever)
 *     is rejected once `disagree >= 2 * verifyN`, and the true field (`0x374` byte 4) is
 *     learned and verified in its place.
 */
static void scLearnSignedAndSlowPoll() {
    sim::psramBytes = 8u << 20;
    s_signedSimStop = false;
    simfs::files["/config.json"] = fmt(
        R"({"cfg_ver":%d,"diag_mode":4,"signals":[)"
        R"({"can_id":884,"ext":false,"start":0,"len":16,"be":false,"signed":false,"scale":0.1,"offset":0,)"
        R"("metric":329,"mode":2,"ref":329,"learned":true,"vtol":3.0,"vspread":15.0,"name":"learned 0149"}]})",
        (int)MasterConfig::CFG_VERSION);
    boot();
    xTaskCreatePinnedToCore(signedCanEmitterTask, "sig_emit", 4096, nullptr, 6, nullptr, 1);
    xTaskCreatePinnedToCore(slowRefPollTask, "slow_ref", 4096, nullptr, 5, nullptr, 1);

    // Phase 1: 165 s of idle (Pedal D look-alike accumulates ~800 agreements) while
    // signed 8-bit VVT (4.5 s cadence) and signed 16-bit BE Steering learn across zero.
    runUntil(165.0);
    // Phase 2: drive up to 420 s so Pedal D look-alike hits 60 disagreements, rejects,
    // and learns + verifies its real byte (`0x374` byte 4), while slow 4.5 s VVT finishes
    // its 30 verifier comparisons.
    runUntil(420.0);
    s_signedSimStop = true;
    stepFor(0.1);

    const SigInfo vvt = learnedFor(METRIC_ID_SSM_EVVT_R);
    check(vvt.found && vvt.s.canId == 0x374 && vvt.s.startBit == 16 && vvt.s.bitLength == 8 &&
          vvt.s.isSigned && std::fabs(vvt.s.scale - 0.5f) < 0.02f && vvt.s.mode == SIG_VERIFIED,
          "signed int8_t VVT (-6..+34 deg) learned & verified despite 4.5 s single-address poll interval",
          vvt.found ? fmt("%s signed=%d", sigStr(vvt).c_str(), (int)vvt.s.isSigned) : "not learned");

    const SigInfo st = learnedFor(METRIC_ID_STEERING_ANGLE);
    check(st.found && st.s.canId == 0x375 && st.s.startBit == 39 && st.s.bitLength == 16 &&
          st.s.bigEndian && st.s.isSigned && std::fabs(st.s.scale - 0.1f) < 0.005f && st.s.mode == SIG_VERIFIED,
          "signed int16_t BE Steering (-80..+120 deg) learned & verified across zero",
          st.found ? fmt("%s signed=%d", sigStr(st).c_str(), (int)st.s.isSigned) : "not learned");

    const SigInfo ped = learnedFor(METRIC_ID_ACCEL_PEDAL_D);
    check(ped.found && ped.s.canId == 0x374 && ped.s.startBit == 32 && ped.s.bitLength == 8 &&
          !ped.s.isSigned && std::fabs(ped.s.scale - 0.5f) < 0.02f && ped.s.mode == SIG_VERIFIED,
          "stuck-at-idle SIG_AUTO Pedal D look-alike rejected after ~800 idle agreements and real byte verified",
          ped.found ? sigStr(ped) : "not learned");

    commonChecks("REJECTED");
}

/* ── The Adafruit CAN Pal (TJA1051T/3) ─────────────────────────────────────
 * Its SLNT pin high switches the transceiver's transmitter off (the bus
 * recessive whatever TX does; it still receives). The master drives it from
 * the GPIO in `can_slnt` with `can_xcvr` 1, following the TX pad: high
 * whenever the pad is off the controller, low only while the controller is
 * live in normal mode. The SN65HVD230 (the default) has no such pin. */

/** Silent through the power-on wait and listen-only, transmitting in normal
 *  mode with every request the old board had, latched silent by a restart. */
static void scXcvrCanPal() {
    s_keepSettle = true;
    sim::xcvrSlntPin = 10;
    storedConfig(R"({"can_xcvr":1,"can_slnt":10})");
    boot();
    check(Cfg.canXcvr == XCVR_TJA1051 && Cfg.canSlntPin == 10, "the settings name the CAN Pal, SLNT on GPIO 10",
          fmt("xcvr %u, slnt %d", (unsigned)Cfg.canXcvr, (int)Cfg.canSlntPin));
    check(sim::pinLevel(10) == 1 && !sim::gpioHeld[10], "SLNT driven high at boot, any latch from before released",
          fmt("level %d", sim::pinLevel(10)));
    check(masterSlntState() == 1, "...and reported silent");
    check(logHas("TJA1051 (CAN Pal), SLNT on GPIO 10"), "the boot log names the transceiver");
    runUntil(8);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY && sim::pinLevel(10) == 1, "silent through the power-on wait");
    check(txCount(anyFrame, 0, 8) == 0, "nothing sent meanwhile");
    runUntil(20);
    check(controller().mode == TWAI_MODE_NORMAL && sim::pinLevel(10) == 0 && masterSlntState() == 0,
          "SLNT low once the controller is live in normal mode", fmt("level %d", sim::pinLevel(10)));
    check(txCount(isObdReq, 14, 20) > 0, "OBD-II requests go out through it",
          fmt("%llu", (unsigned long long)txCount(isObdReq, 14, 20)));
    std::string info;
    runUntil(30);
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "requested values reach the displays", info);
    portalPost(R"({"diag_mode":4})");
    runUntil(32);
    MasterStats a; masterGetStats(a);
    runUntil(36);
    MasterStats b; masterGetStats(b);
    check(controller().mode == TWAI_MODE_LISTEN_ONLY && sim::pinLevel(10) == 1 && masterSlntState() == 1,
          "listen-only from the portal: SLNT high again");
    check(txCount(anyFrame, 32, 36) == 0, "nothing sent while it listens");
    check(b.canRx - a.canRx > 1000, "the car's broadcast still received",
          fmt("%llu frames in 4 s", (unsigned long long)(b.canRx - a.canRx)));
    portalPost(R"({"diag_mode":0})");
    runUntil(46);
    check(controller().mode == TWAI_MODE_NORMAL && sim::pinLevel(10) == 0 && txCount(isObdReq, 42, 46) > 0,
          "back to normal: SLNT low, requests again");
    check(sim::txIntoSilentXcvr == 0, "no frame ever handed to a silent transceiver",
          fmt("%llu", (unsigned long long)sim::txIntoSilentXcvr));
    check(sim::slntLowOffBus == 0, "SLNT never low with the TX pad off the controller",
          fmt("%llu ticks", (unsigned long long)sim::slntLowOffBus));
    commonChecks();
    sim::restartReturns = true;
    masterBeforeRestart();                            // what every restart path calls first
    check(sim::pinLevel(10) == 1 && sim::gpioHeld[10], "a restart latches SLNT high, beside the TX pad",
          fmt("level %d, held %d", sim::pinLevel(10), (int)sim::gpioHeld[10]));
    check(!sim::txPadOnController() && gpioHoldEnabled > 0, "TX pad off the controller and latched as before");
}

/** The CAN Pal through a sleep: SLNT latched high with the TX pad. */
static void scXcvrCanPalSleep() {
    sim::xcvrSlntPin = 10;
    storedConfig(R"({"can_xcvr":1,"can_slnt":10,"sleep_idle_s":20})");
    boot();
    runUntil(15);
    check(controller().mode == TWAI_MODE_NORMAL && sim::pinLevel(10) == 0, "transmitting before the car goes off");
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(60);
    check(sleepEntered, "deep sleep after the bus went quiet", fmt("at %.1f s", tNow()));
    check(sim::pinLevel(10) == 1 && sim::gpioHeld[10], "SLNT latched high for the sleep",
          fmt("level %d, held %d", sim::pinLevel(10), (int)sim::gpioHeld[10]));
    check(sim::txIntoSilentXcvr == 0 && sim::slntLowOffBus == 0, "never low off the bus, never sent into it silent");
}

/** The default (the SN65HVD230) drives no pin of its own and asks the car as
 *  before; the CAN Pal's pin is taken only where it is free and left alone by
 *  Safe bus settings. */
static void scXcvrDefaultAndPins() {
    boot();
    check(Cfg.canXcvr == XCVR_SN65HVD230 && Cfg.canSlntPin == -1, "a file without the keys: the SN65HVD230, no SLNT");
    runUntil(20);
    check(masterSlntState() == -1, "SLNT reported not in use");
    check(sim::otherPinWrites == 0, "no pin but CAN TX driven",
          fmt("%llu writes", (unsigned long long)sim::otherPinWrites));
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 10, 20) > 0, "requests as before");

    // Pins: not the CAN pair, BOOT, the light sensor, above the RTC GPIOs
    // (the restart latch holds 0-21 only), nor one of the HC-05's.
    for (int pin : {CAN_TX_GPIO, CAN_RX_GPIO, 0, 6, 19, 20, 22, 38, 48, 17, 18}) {
        portalPost(fmt(R"({"can_xcvr":1,"can_slnt":%d})", pin).c_str());
        check(Cfg.canSlntPin == -1, fmt("GPIO %d refused for SLNT", pin).c_str(), fmt("took %d", (int)Cfg.canSlntPin));
    }
    portalPost(R"({"can_xcvr":1,"can_slnt":10})");
    check(Cfg.canXcvr == XCVR_TJA1051 && Cfg.canSlntPin == 10, "GPIO 10 taken");
    check(masterSlntState() == -1 && sim::pinLevel(10) == -1, "...from the next boot (a reboot setting)");
    portalPost(R"({"elm_link":1,"elm_rx":10})");
    check(Cfg.elmRxPin != 10, "the HC-05 cannot take SLNT's pin", fmt("elm_rx %d", (int)Cfg.elmRxPin));
    portalPost(R"({"can_slnt":-1})");
    check(Cfg.canSlntPin == -1, "-1 unwires it");
    portalPost(R"({"can_slnt":10})");
    Cfg.loadBusDefaults();                            // Safe bus settings
    check(Cfg.canXcvr == XCVR_TJA1051 && Cfg.canSlntPin == 10, "Safe bus settings keep the transceiver");
    Cfg.loadDefaults();                               // Factory reset
    check(Cfg.canXcvr == XCVR_SN65HVD230 && Cfg.canSlntPin == -1, "a factory reset goes back to the SN65HVD230");
    commonChecks();
}

/* ── The CAN pair on other GPIOs (can_tx, can_rx) ────────────────────────── */

/** Moved to GPIO 7 and 8: the first boot drives GPIO 5 recessive (no NVS
 *  entry yet), then the configured pin, lets 5 go and remembers 7; the driver
 *  gets 7/8 (the simulator's transceiver is wired there: any other pair is a
 *  SIM-BUG); a restart latches 7. */
static void scCanPinsMoved() {
    sim::canTxPin = 7; sim::canRxPin = 8;
    storedConfig(R"({"can_tx":7,"can_rx":8})");
    boot();
    check(Cfg.canTxPin == 7 && Cfg.canRxPin == 8, "the settings move the CAN pair to GPIO 7 and 8");
    check(masterCanTxPin() == 7 && masterCanRxPin() == 8, "the master runs on them");
    check(sim::nvs["can/tx"] == 7 && sim::nvsWrites == 1, "NVS remembers TX on 7 for the next boot's first moment",
          fmt("%d, %llu writes", sim::nvs["can/tx"], (unsigned long long)sim::nvsWrites));
    check(sim::pinLevel(5) == -1 && !sim::gpioHeld[5], "GPIO 5 let go (an input, as at reset)");
    check(logHas("CAN pins: TX on GPIO 7, RX on GPIO 8"), "the boot log says so");
    runUntil(30);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 15, 30) > 0, "requests go out on GPIO 7");
    std::string info;
    check(freshNear(METRIC_ID_COOLANT_TEMP, truth().coolant, 3, info), "the answers come back on GPIO 8", info);
    commonChecks();
    sim::restartReturns = true;
    masterBeforeRestart();
    check(!sim::txPadOnController() && txDrivenHigh && gpioHoldEnabled > 0, "a restart latches GPIO 7 recessive");
}

/** The boot after: NVS has 7, so GPIO 7 is driven from the first moment and
 *  GPIO 5 is never touched; nothing written to NVS again. Then a sleep. */
static void scCanPinsNextBoot() {
    sim::canTxPin = 7; sim::canRxPin = 8;
    sim::nvs["can/tx"] = 7;
    storedConfig(R"({"can_tx":7,"can_rx":8,"sleep_idle_s":20})");
    boot();
    check(sim::nvsWrites == 0, "NVS not written again");
    check(sim::pinLevel(5) == -1 && sim::otherPinWrites == 0, "no pin but GPIO 7 driven",
          fmt("%llu writes", (unsigned long long)sim::otherPinWrites));
    runUntil(15);
    check(controller().mode == TWAI_MODE_NORMAL && txCount(isObdReq, 5, 15) > 0, "requests from the start");
    faults.silenceBus = true;
    ecu.obdEnabled = ecu.ssmEnabled = ecu.tcmEnabled = false;
    runUntil(60);
    check(sleepEntered && txDrivenHigh && gpioHoldEnabled > 0, "asleep with GPIO 7 latched recessive");
    commonChecks();
}

/** The pins the CAN pair may not have, and the default untouched. */
static void scCanPinsRules() {
    boot();
    check(Cfg.canTxPin == CAN_TX_GPIO && Cfg.canRxPin == CAN_RX_GPIO && masterCanTxPin() == 5 && masterCanRxPin() == 4,
          "a file without the keys: TX 5, RX 4");
    check(sim::nvsWrites == 0 && sim::nvs.empty(), "nothing written to NVS for the default");
    const int bad[][2] = {{0, 4}, {5, 3}, {6, 4}, {5, 19}, {20, 4}, {22, 4}, {5, 38}, {5, 5},
                          {17, 4}, {5, 18}};               // BOOT, strapping, LDR, USB, not RTC, same, HC-05
    for (const auto &b : bad) {
        portalPost(fmt(R"({"can_tx":%d,"can_rx":%d})", b[0], b[1]).c_str());
        check(Cfg.canTxPin == 5 && Cfg.canRxPin == 4, fmt("TX %d / RX %d refused", b[0], b[1]).c_str(),
              fmt("took %d / %d", (int)Cfg.canTxPin, (int)Cfg.canRxPin));
    }
    portalPost(R"({"can_xcvr":1,"can_slnt":10})");
    portalPost(R"({"can_tx":10,"can_rx":4})");
    check(Cfg.canTxPin == 5, "not SLNT's pin");
    portalPost(R"({"can_tx":4,"can_rx":5})");
    check(Cfg.canTxPin == 4 && Cfg.canRxPin == 5, "swapped is taken (the wiring decides)");
    portalPost(R"({"can_tx":7,"can_rx":8})");
    check(Cfg.canTxPin == 7 && Cfg.canRxPin == 8, "7 and 8 taken");
    check(masterCanTxPin() == 5, "...from the next boot (a reboot setting)");
    portalPost(R"({"elm_link":1,"elm_rx":7})");
    check(Cfg.elmRxPin != 7, "the HC-05 cannot take a CAN pin");
    portalPost(R"({"can_slnt":8})");
    check(Cfg.canSlntPin == 10, "nor can SLNT");
    Cfg.loadBusDefaults();
    check(Cfg.canTxPin == 7 && Cfg.canRxPin == 8, "Safe bus settings keep the pins (wiring)");
    Cfg.loadDefaults();
    check(Cfg.canTxPin == 5 && Cfg.canRxPin == 4, "a factory reset goes back to 5 and 4");
    runUntil(5);
    commonChecks();
}

/* ── The road's slope and bank (the attitude indicator) ───────────────────
 * The stability unit's accelerometers feel gravity's share of the road; the
 * speed's slope and speed x yaw do not. The simulated unit (sim::Vdc) is
 * taught as the car's is: yaw rate, lateral and longitudinal G, and the
 * speed from a broadcast frame. */

static double s_attPhaseSpeed(double t) {
    if (t < 30) return 0;                    // parked on a slope
    if (t < 40) return (t - 30) * 5;         // 0-50 km/h in 10 s on the flat (0.14 g)
    if (t < 80) return 50;                   // a banked downhill, then a hard bend
    if (t < 85) return 50 - (t - 80) * 10;   // stop
    return 0;
}

static void scRoadAttitude() {
    sim::speedOverride = s_attPhaseSpeed;
    vdc.enabled = true;
    vdc.pitchDeg = 6;                        // nose up 6 deg (10.5 %)
    vdc.rollDeg = -2;                        // left side low
    boot();
    runUntil(8);
    check(!shown(METRIC_ID_ROAD_PITCH) && !shown(METRIC_ID_ROAD_ROLL),
          "no slope or bank before the stability unit's G fields are taught (the derived G is kinematic only)");
    portalPost(R"({"signals":[
      {"name":"Speed","can_id":594,"start":23,"len":16,"be":true,"signed":false,"scale":0.05625,"offset":0,"metric":269,"mode":1},
      {"name":"Yaw","can_id":212,"start":0,"len":16,"be":false,"signed":true,"scale":0.01,"offset":0,"metric":4110,"mode":1},
      {"name":"Lat G","can_id":212,"start":16,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4108,"mode":1},
      {"name":"Lon G","can_id":212,"start":32,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4109,"mode":1}]})");
    runUntil(28);
    const double grade6 = std::tan(6 * M_PI / 180) * 100;
    check(std::fabs(shownValue(METRIC_ID_ROAD_PITCH) - 6) < 0.3, "parked on a 6 deg slope: pitch 6",
          fmt("%.2f", shownValue(METRIC_ID_ROAD_PITCH)));
    check(std::fabs(shownValue(METRIC_ID_ROAD_GRADE) - grade6) < 0.6, "...a 10.5 % grade",
          fmt("%.2f %% (truth %.2f)", shownValue(METRIC_ID_ROAD_GRADE), grade6));
    check(std::fabs(shownValue(METRIC_ID_ROAD_ROLL) + 2) < 0.3, "...and the left side 2 deg low",
          fmt("%.2f", shownValue(METRIC_ID_ROAD_ROLL)));

    vdc.pitchDeg = 0; vdc.rollDeg = 0;       // drive off onto the flat
    runUntil(39);
    check(std::fabs(shownValue(METRIC_ID_ROAD_PITCH)) < 1.0,
          "speeding up at 0.14 g on the flat: no slope (the speed's slope is taken off)",
          fmt("%.2f deg", shownValue(METRIC_ID_ROAD_PITCH)));

    vdc.pitchDeg = -3; vdc.rollDeg = 4;      // a banked downhill
    runUntil(58);
    check(std::fabs(shownValue(METRIC_ID_ROAD_PITCH) + 3) < 0.4 && std::fabs(shownValue(METRIC_ID_ROAD_ROLL) - 4) < 0.4,
          "at 50 km/h down a 3 deg hill banked 4 deg right-low",
          fmt("pitch %.2f, roll %.2f", shownValue(METRIC_ID_ROAD_PITCH), shownValue(METRIC_ID_ROAD_ROLL)));

    vdc.pitchDeg = 0; vdc.rollDeg = 0;
    vdc.yawDegS = 12;                        // 0.30 g left-hand bend on the flat
    runUntil(78);
    check(std::fabs(shownValue(METRIC_ID_ROAD_ROLL)) < 1.0,
          "a 0.30 g bend on the flat: no bank (speed x yaw is taken off)",
          fmt("%.2f deg", shownValue(METRIC_ID_ROAD_ROLL)));
    char why[96] = "";
    check(!masterAttitudeLevel(why, sizeof why) && strstr(why, "standing"), "Level here refused while moving", why);
    vdc.yawDegS = 0;

    vdc.pitchDeg = 1.5; vdc.rollDeg = -1;    // stopped where the ground is (believed) level
    runUntil(95);
    check(masterAttitudeLevel(why, sizeof why), "Level here, standing", why);
    check(std::fabs(Cfg.attPitch0 - 1.5f) < 0.2f && std::fabs(Cfg.attRoll0 + 1.0f) < 0.2f,
          "...takes what the car reads there as level", fmt("%.2f / %.2f", Cfg.attPitch0, Cfg.attRoll0));
    runUntil(100);
    check(std::fabs(shownValue(METRIC_ID_ROAD_PITCH)) < 0.2 && std::fabs(shownValue(METRIC_ID_ROAD_ROLL)) < 0.2,
          "...and reads 0 there from then on",
          fmt("pitch %.2f, roll %.2f", shownValue(METRIC_ID_ROAD_PITCH), shownValue(METRIC_ID_ROAD_ROLL)));
    check(simfs::files["/config.json"].find("\"att_pitch0\":1.") != std::string::npos,
          "...saved (att_pitch0)", "");
    commonChecks();
}

/** A raw reading that means "not available" publishes nothing ("na"). */
static void scSignalNa() {
    boot();
    // 0x332 byte 2 is always 0 on the simulated bus: with 0 marked as
    // "not available" it never publishes, beside the same byte without.
    portalPost(R"({"signals":[
      {"name":"NA zero","can_id":818,"start":16,"len":8,"scale":1,"offset":0,"metric":12289,"mode":1,"na":[0,255]},
      {"name":"Plain","can_id":818,"start":16,"len":8,"scale":1,"offset":0,"metric":12290,"mode":1},
      {"name":"NA one","can_id":818,"start":16,"len":8,"scale":1,"offset":0,"metric":12291,"mode":1,"na":7}]})");
    runUntil(10);
    check(!shown(METRIC_ID_CUSTOM_1), "a field reading its 'not available' value publishes nothing");
    check(shown(METRIC_ID_CUSTOM_2) && shownValue(METRIC_ID_CUSTOM_2) == 0, "the same field without it: 0");
    check(shown(METRIC_ID_CUSTOM_3), "a field with another 'not available' value publishes");
    JsonDocument d;
    Cfg.toJson(d);
    bool listed = false, single = false;
    for (JsonObjectConst o : d["signals"].as<JsonArrayConst>()) {
        if (!strcmp(o["name"] | "", "NA zero")) listed = o["na"].size() == 2 && o["na"][1] == 255;
        if (!strcmp(o["name"] | "", "NA one"))  single = o["na"].size() == 1 && o["na"][0] == 7;
    }
    check(listed && single, "kept in the settings as a list (\"na\")");
    commonChecks();
}

/** A requested value whose row says "learn": false is never looked for on
 *  the bus; the rest are, as before. */
static void scLearnFlagOff() {
    storedConfig(R"({"pids":[{"pid":12,"enabled":true,"period":50,"learn":false},
                             {"pid":13,"enabled":true,"period":100}]})");
    boot();
    runUntil(90);
    check(!learnedFor(METRIC_ID_RPM).found, "engine speed (PID 0C, learn off) not learned",
          learnedFor(METRIC_ID_RPM).found ? sigStr(learnedFor(METRIC_ID_RPM)).c_str() : "");
    check(learnedFor(METRIC_ID_SPEED).found, "road speed (PID 0D) still learned from the bus");
    check(sourceOf(METRIC_ID_RPM) == SRC_OBD, "engine speed still requested", fmt("source %d", sourceOf(METRIC_ID_RPM)));
    JsonDocument d;
    Cfg.toJson(d);
    bool off = false, onOmitted = false;
    for (JsonObjectConst o : d["pids"].as<JsonArrayConst>()) {
        if (o["pid"] == 12) off = o["learn"].is<bool>() && !o["learn"].as<bool>();
        if (o["pid"] == 13) onOmitted = o["learn"].isNull();
    }
    check(off && onOmitted, "saved as \"learn\": false on its row only");
    commonChecks();
}

/** A switch byte listed in ssm_removed is never read; the others still are. */
static void scSsmSwitchRemoved() {
    storedConfig(R"({"diag_mode":3,"ssm_removed":[289]})");
    boot();
    runUntil(40);
    check(sim::ssmAddrReads[0x121] == 0, "0x121 (brake, stop light, clutch) never read",
          fmt("%llu", (unsigned long long)sim::ssmAddrReads[0x121]));
    check(sim::ssmAddrReads[0x62] > 20, "the other switch bytes still are",
          fmt("0x62 read %llu times", (unsigned long long)sim::ssmAddrReads[0x62]));
    commonChecks();
}

/** A frame's fields read from two 32-bit words (FrameBits.h) against the same
 *  read bit by bit: every start and length, both byte orders, every DLC. */
static void scFrameBits() {
    std::mt19937 rng(7);
    long n = 0, wrong = 0, wrongSigned = 0;
    std::string first;
    for (int round = 0; round < 45; round++) {
        uint8_t d[8];
        for (auto &b : d) b = (uint8_t)rng();
        const uint8_t dlc = (uint8_t)(round % 9);
        const Payload p = payloadOf(d, dlc);
        const auto bit = [&](int byte, int b) -> uint32_t { return byte < dlc ? (d[byte] >> b) & 1u : 0u; };
        for (int be = 0; be < 2; be++)
            for (int start = 0; start < 64; start++)
                for (int len = 1; len <= 32; len++) {
                    if (!be && start + len > 64) continue;       // the settings cut those short
                    uint32_t want = 0;
                    if (!be) {
                        for (int i = 0; i < len; i++) want |= bit((start + i) / 8, (start + i) % 8) << i;
                    } else {                                     // down the byte, then the next one from its top
                        int byte = start / 8, b = start % 8, i = 0;
                        for (; i < len && byte < 8; i++) {
                            want = want << 1 | bit(byte, b);
                            if (--b < 0) { b = 7; byte++; }
                        }
                        if (i < len) want = 0;                   // runs off the end
                    }
                    const uint32_t got = fieldOf(p, (uint8_t)start, (uint8_t)len, be);
                    const int64_t wantSigned = (want >> (len - 1)) & 1 ? (int64_t)want - (1LL << len) : (int64_t)want;
                    n++;
                    if (got != want) {
                        if (!wrong++) first = fmt("dlc %d start %d len %d %s: %X for %X", dlc, start, len, be ? "BE" : "LE", got, want);
                    } else if (signedField(got, (uint8_t)len) != wantSigned) {
                        wrongSigned++;
                    }
                }
    }
    check(wrong == 0, "every field as read bit by bit", wrong ? first : fmt("%ld fields", n));
    check(wrongSigned == 0, "and its sign", fmt("%ld wrong", wrongSigned));
}

/** LastSecond's sums, kept as samples come and go, against the same added up
 *  afresh in doubles; across the wrap of millis(). And MsClock against the
 *  division it stands for. */
static void scLastSecond() {
    std::mt19937 rng(11);
    LastSecond::Sample room[24];
    LastSecond ls(room, 24);
    std::deque<LastSecond::Sample> all;
    uint32_t now = 0xFFFFE000u;
    double v = 0, a = 0, worstMean = 0, worstSlope = 0;
    long slopes = 0, steady = 0, steadyNot0 = 0, wrongCount = 0;
    for (int i = 0; i < 300000; i++) {
        const uint32_t dt = i % 5000 == 4999 ? 300 + rng() % 1500 : 1 + rng() % 25;
        now += dt;
        if (rng() % 200 == 0) a = ((int)(rng() % 120) - 60) / 10.0;
        if (rng() % 150 == 0) a = 0;
        v = std::min(250.0, std::max(0.0, v + a * 3.6 * dt / 1000));
        if (rng() % 3) all.push_back({ now, (float)(std::floor(v / 0.05625) * 0.05625) });
        if (all.empty()) continue;
        while (all.size() > 24) all.pop_front();
        ls.update(now, all.back().t, all.back().v);
        double st = 0, sv = 0, stt = 0, stv = 0;
        int k = 0;
        bool same = true;
        for (size_t j = all.size(); j-- > 0 && now - all[j].t <= 1000; k++) {
            const double t = -(double)(now - all[j].t) / 1000, x = all[j].v;
            st += t; sv += x; stt += t * t; stv += t * x;
            same = same && all[j].v == all.back().v;
        }
        if (ls.count() != k) { wrongCount++; continue; }
        if (!k) continue;
        worstMean = std::max(worstMean, std::fabs(ls.mean() - sv / k) / std::max(1.0, sv / k));
        bool ok;
        const double slope = ls.slope(ok), den = k * stt - st * st;
        if (k < 3 || !ok || den < 1e-6) continue;
        slopes++;
        worstSlope = std::max(worstSlope, std::fabs(slope - (k * stv - st * sv) / den));
        if (same) { steady++; steadyNot0 += slope != 0; }
    }
    check(wrongCount == 0, "the samples of the last second, 24 at most", fmt("%ld of 300000 passes wrong", wrongCount));
    check(worstMean < 2e-7, "their mean", fmt("off by %.1e at most", worstMean));
    check(slopes > 100000 && worstSlope < 1e-6, "their slope", fmt("%ld of them, off by %.1e km/h a second at most", slopes, worstSlope));
    check(steady > 1000 && steadyNot0 == 0, "a steady speed's is 0, not nearly 0", fmt("%ld of %ld not", steadyNot0, steady));

    long wrongMs = 0;
    MsClock clock;
    uint64_t us = 0;
    for (int i = 0; i < 400000; i++) {
        us += i % 1000 == 999 ? (uint64_t)rng() * (rng() % 3) : rng() % 4000;    // up to two hours at once
        if (i == 200000) us = 0xFFFFFFFFull * 1000 - 500;                         // and millis() wraps
        wrongMs += clock.at(us) != (uint32_t)(us / 1000);
    }
    check(wrongMs == 0, "MsClock: millis() from micros(), as the division has it", fmt("%ld of 400000 wrong", wrongMs));
}

/** The receive task remembers where in the store a signal's value goes: a
 *  signal given another value in the portal feeds that one, and the old one
 *  is left alone. */
static void scSignalMoved() {
    boot();
    const auto post = [](int metric, int offset) {
        portalPost(fmt(R"({"signals":[
          {"name":"First","can_id":818,"start":16,"len":8,"scale":1,"offset":1,"metric":12291,"mode":1},
          {"name":"Moved","can_id":818,"start":16,"len":8,"scale":1,"offset":%d,"metric":%d,"mode":1}]})", offset, metric).c_str());
    };
    std::string info;
    post(METRIC_ID_CUSTOM_1, 5);
    runUntil(8);
    check(freshNear(METRIC_ID_CUSTOM_1, 5, 0, info) && !shown(METRIC_ID_CUSTOM_2), "mapped to one value", info);
    post(METRIC_ID_CUSTOM_2, 6);
    runUntil(16);
    check(freshNear(METRIC_ID_CUSTOM_2, 6, 0, info), "given another: that one has its readings", info);
    check(!freshNear(METRIC_ID_CUSTOM_1, 5, 100, info), "and the first gets none", info);
    post(METRIC_ID_CUSTOM_1, 7);
    runUntil(24);
    check(freshNear(METRIC_ID_CUSTOM_1, 7, 0, info) && !freshNear(METRIC_ID_CUSTOM_2, 6, 100, info), "and back", info);
    commonChecks();
}

/** What is worked out from other values is worked out before every packet; with
 *  packets a second apart also when an answer comes (masterUpdateDerived()),
 *  or its values would be too old by the next one. */
static void scDerivedSlowRadio() {
    storedConfig(R"({"start_delay_s":0,"broadcast_ms":1000,"diag_mode":2,"learn":false,"signals":[]})");
    boot();
    runUntil(5.3);
    const auto power = [] {
        float v; uint32_t age; uint8_t src;
        return metricLookup(METRIC_ID_POWER_KW, v, age, src) && age < 5 ? (double)v : NAN;
    };
    publishMetric(METRIC_ID_RPM, 3000.0f, SRC_RAW);
    publishMetric(METRIC_ID_TORQUE_NM, 150.0f, SRC_RAW);
    check(std::isnan(power()), "torque and engine speed just heard: no power yet");
    masterUpdateDerived();                    // as the pollers do after an answer
    check(std::fabs(power() - 47.1) < 0.3, "worked out at once when packets are a second apart", fmt("%.1f kW", power()));
    portalPost(R"({"broadcast_ms":20})");
    runUntil(8);                              // the old power has gone, nothing of it since
    publishMetric(METRIC_ID_RPM, 3000.0f, SRC_RAW);
    publishMetric(METRIC_ID_TORQUE_NM, 75.0f, SRC_RAW);
    masterUpdateDerived();
    check(std::isnan(power()), "fifty a second: left to the next packet");
    runUntil(8.1);
    check(std::fabs(shownValue(METRIC_ID_POWER_KW) - 23.6) < 0.3, "which has it",
          fmt("%.1f kW", shownValue(METRIC_ID_POWER_KW)));
    commonChecks();
}

/* Power from the engine's own torque figure (0x231's, kW = Nm x rpm / 9549)
 * and the torque converter's slip (engine speed less the CVT's input speed),
 * worked out by the master for the displays; neither without fresh inputs. */
static void scDerivedPowerSlip() {
    storedConfig(R"({"start_delay_s":0})");
    boot();
    runUntil(2.0);
    const double t0 = simrtos::nowUs() / 1e6;
    for (double t = t0; t < t0 + 2.0; t += 0.05) {
        publishMetric(METRIC_ID_RPM, 3000.0f, SRC_RAW);
        publishMetric(METRIC_ID_TORQUE_NM, 150.0f, SRC_RAW);
        publishMetric(METRIC_ID_TURBINE_RPM, 2880.0f, SRC_RAW);
        runUntil(t);
    }
    check(std::fabs(shownValue(METRIC_ID_POWER_KW) - 47.1) < 0.3, "150 Nm at 3000 rpm: 47.1 kW",
          fmt("%.2f", shownValue(METRIC_ID_POWER_KW)));
    check(std::fabs(shownValue(METRIC_ID_TC_SLIP) - 120) < 1, "engine 3000, turbine 2880: 120 rpm of slip",
          fmt("%.1f", shownValue(METRIC_ID_TC_SLIP)));
    // On the overrun the engine's torque is negative, and so is its power.
    for (double t = t0 + 2.0; t < t0 + 3.0; t += 0.05) {
        publishMetric(METRIC_ID_RPM, 2000.0f, SRC_RAW);
        publishMetric(METRIC_ID_TORQUE_NM, -4.0f, SRC_RAW);
        publishMetric(METRIC_ID_TURBINE_RPM, 2000.0f, SRC_RAW);
        runUntil(t);
    }
    check(shownValue(METRIC_ID_POWER_KW) < 0 && std::fabs(shownValue(METRIC_ID_TC_SLIP)) < 0.5,
          "overrun, locked: power below 0, no slip",
          fmt("%.2f kW, %.1f rpm", shownValue(METRIC_ID_POWER_KW), shownValue(METRIC_ID_TC_SLIP)));
    // Torque and turbine gone: no power or slip made up from old figures.
    runUntil(t0 + 6.0);
    check(std::isnan(shownValue(METRIC_ID_POWER_KW)) && std::isnan(shownValue(METRIC_ID_TC_SLIP)),
          "inputs gone: power and slip not published", fmt("%.2f / %.2f", shownValue(METRIC_ID_POWER_KW),
                                                           shownValue(METRIC_ID_TC_SLIP)));
}

/* ───────────────────────────── random input ───────────────────────────────
 *
 * What nobody would send, and what must not stop the master: garbled answers,
 * settings files with random damage, a phone app typing nonsense, files on the
 * flash that hold something else. Always the same in the suite; FUZZ_SEED=n
 * makes another run of each. Best run with --asan, which sees a write past a
 * buffer that does no visible harm.
 */
static std::mt19937 &fuzzGen() {
    static std::mt19937 g(std::getenv("FUZZ_SEED") ? (unsigned)std::atoi(std::getenv("FUZZ_SEED")) : 1u);
    return g;
}
static uint32_t rnd(uint32_t n) { return n ? fuzzGen()() % n : 0; }
static std::string rndBytes(size_t n) { std::string s; while (s.size() < n) s += (char)rnd(256); return s; }

/** Everything the portal's pages ask for, as they poll it. */
static void lookAtEverything() {
    CodesStatus cs; codesGetStatus(cs);
    CompStatus co; compGetStatus(co);
    static CompFound f; CompReadView rv;
    for (size_t i = 0; i < 20; i++) { compFoundAt(i, f); compReadAt(i, rv); }
    static BiuStatus bs; biuGetStatus(bs);
    Ssm2Status ss; ssm2GetStatus(ss);
    MasterStats st; masterGetStats(st);
    DriveLogStatus ds; driveLogStatus(ds);
    RawRecStatus rr; rawRecStatus(rr);
    ElmStatus es; elmGetStatus(es);
    uint8_t order[128], edges[64]; CensusView cv;
    const size_t n = masterCensusOrder(order, sizeof order);
    for (size_t i = 0; i < n; i++) masterCensusRow(order[i], cv, edges);
    static MetricViewM mv[192]; masterGetMetrics(mv, 192);
    ErrKindView ek[6]; masterErrorKinds(ek, 6);
    MissView mi[6]; masterMissedIds(mi, 6);
}

/** One thing the driver, the portal or a phone might do, whatever goes on. */
static void rndAction() {
    char why[160];
    switch (rnd(16)) {
        case 0: codesRequestRead(rnd(2)); break;
        case 1: compRequestScan(why, sizeof why); break;
        case 2: compRequestLearn(why, sizeof why); break;
        case 3: compRequestSearch(rnd(6), why, sizeof why); break;
        case 4: compRequestDids(rnd(6), why, sizeof why); break;
        case 5: compRequestOutputs(rnd(6), why, sizeof why); break;
        case 6: compAdd(0x6F0 + rnd(0x110), 0x700 + rnd(0x100), why, sizeof why); break;
        case 7: biuRequestProbe(0x750, 0x758, why, sizeof why); break;
        case 8: biuRequestRefresh(why, sizeof why); break;
        case 9: { const std::string b = rndBytes(1 + rnd(16));
                  biuRequestSend(0x740 + rnd(0x40), 0x748 + rnd(0x40), (const uint8_t *)b.data(), b.size(), why, sizeof why); break; }
        case 10: rawRecTrigger(1); break;
        case 11: driveLogFlush(); break;
        case 12: { LogFileInfo li[4]; driveLogList(li, 4); break; }
        case 13: { char c[24]; std::snprintf(c, sizeof c, "%02X%02X\r", (unsigned)rnd(256), (unsigned)rnd(256)); elmFeedBytes(c, std::strlen(c)); break; }
        case 14: rawRecBbResume(); break;
        default: lookAtEverything(); break;
    }
}

/** Alive and well at the end: frames, questions, the engine's own figures. */
static void stillWell(double fromS, bool rpm) {
    std::string info;
    check(txCount(isObdReq, fromS, tNow()) > 20, "still asking the car",
          fmt("%llu requests in %.0f s", (unsigned long long)txCount(isObdReq, fromS, tNow()), tNow() - fromS));
    if (rpm) check(freshNear(METRIC_ID_RPM, sim::truth().rpm, 250, info), "engine speed right again", info);
    // (A garbled answer may look like the start of a long one: the go-ahead for
    // it reaches a computer that sends none. A real one takes no notice.)
    int bugs = 0;
    std::string bug;
    for (const auto &l : sim::logLines)
        if (l.find("SIM-BUG") != std::string::npos && l.find("with no reply in progress") == std::string::npos) { bugs++; bug = l; }
    check(bugs == 0, "no misuse of RTOS/driver detected by the simulator", fmt("%d %s", bugs, bug.c_str()));
    check(sim::espBadPackets == 0 && sim::espSeqGaps == 0, "every ESP-NOW packet valid for the displays",
          fmt("%llu bad, %llu gaps", (unsigned long long)sim::espBadPackets, (unsigned long long)sim::espSeqGaps));
}

/**
 * A minute in which three answers in ten arrive as something else, other
 * computers' identifiers carry random frames, and everything is asked for at
 * once - the codes, the scan, the blocks, a phone app. Then quiet: all as before.
 */
static void scFuzzBus() {
    JsonDocument d;
    check(!deserializeJson(d, readFixture("car_config_2026-12-23.json")), "the car's settings of 2026-12-23");
    d["dtc_poll_s"] = 7;
    d["start_delay_s"] = 0;
    JsonArray rd = d["reads"].to<JsonArray>();
    for (int i = 0; i < 6; i++) {
        JsonObject r = rd.add<JsonObject>();
        r["tx"] = i < 4 ? 0x750 : 0x7C0; r["rx"] = i < 4 ? 0x758 : 0x7D0; r["ms"] = 300 + 200 * i;
        if (i & 1) r["did"] = 0x4101 + i; else r["lid"] = 0x30 + i;
    }
    std::string text;
    serializeJson(d, text);
    simfs::files["/config.json"] = text;
    wireAs(text);
    sim::others.enabled = true;
    ecu.ssmBlock = rnd(3) ? EcuConfig::BLOCK_YES : EcuConfig::BLOCK_NONE;
    ecu.ssmMaxAddrs = rnd(2) ? 1 : 0; ecu.ssmSizeNrc = 0x12;
    ecu.obdMultiPid = rnd(2);
    ecu.ecmStored = {0x0304, 0x0420}; ecu.tcmStored = {0x1718};
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(12);
    faults.answerGarble = 0.3;
    while (tNow() < 72) {
        for (uint32_t k = rnd(3); k > 0; k--) {
            twai_message_t m = {};
            const uint32_t w = rnd(5);
            m.extd = w == 0;
            m.identifier = w == 0 ? (rnd(2) ? 0x18DAF100u + rnd(256) : fuzzGen()() & 0x1FFFFFFFu)
                         : w == 1 ? 0x7E8 + rnd(8) : w == 2 ? rnd(0x800) | 0x600 : 0x700 + rnd(0x100);
            m.rtr = rnd(12) == 0;
            m.data_length_code = (uint8_t)(rnd(4) ? 8 : rnd(16));
            for (uint8_t &b : m.data) b = (uint8_t)fuzzGen()();
            if (rnd(2)) m.data[0] = (uint8_t)(rnd(4) << 4 | rnd(16));      // looks like the transport
            sim::injectFrame(m);
        }
        if (rnd(25) == 0) rndAction();
        loop();
    }
    faults.answerGarble = 0;
    runUntil(115);
    stillWell(100, false);                 // (his signals, on the simulator's frames, are other figures)
    lookAtEverything();
    const sim::Shown *r = shown(METRIC_ID_SSM_ROUGH_C4);
    check(r && simrtos::nowUs() - r->tUs < 10000000u, "the engine's SSM2 values come again");
    sim::speedOverride = nullptr;
}

/** A settings file with random damage: values that are none, too big, of
 *  another kind; characters gone, doubled, changed. */
static std::string damaged(std::string s) {
    static const char *T[] = {"-1", "0", "1", "7", "255", "256", "65535", "65536", "4294967295", "4294967296", "-2147483649",
        "1e38", "-1e38", "1e-38", "1e400", "0.0001", "null", "true", "false", "\"\"", "\"x\"", "[]", "{}", "[[[[[1]]]]]",
        "\"99999999999999999999\"", "\"\\u0000\"", "\"0123456789012345678901234567890123456789012345678901234567890123456789\"",
        "[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40]",
        "{\"a\":{\"b\":{\"c\":1}}}", "3.5", "13", "33", "64", "-0"};
    for (uint32_t n = 1 + rnd(6); n > 0 && s.size() > 8; n--) {
        const size_t at = rnd((uint32_t)s.size());
        const uint32_t w = rnd(10);
        if (w < 7) {                                   // another value for a key
            const size_t c = s.find(':', at);
            if (c == std::string::npos) continue;
            size_t e = c + 1;
            if (e < s.size() && s[e] == '"') { e = s.find('"', e + 1); e = e == std::string::npos ? s.size() : e + 1; }
            else while (e < s.size() && s[e] != ',' && s[e] != '}' && s[e] != ']') e++;
            s.replace(c + 1, e - c - 1, T[rnd(sizeof T / sizeof T[0])]);
        } else if (w == 7) s.erase(at, 1 + rnd(20));
        else if (w == 8) s.insert(at, s.substr(rnd((uint32_t)s.size()), 1 + rnd(60)));
        else s[at] = (char)rnd(256);
    }
    return s;
}

/**
 * Four hundred damaged settings files uploaded, one after the other, while the
 * master drives with whatever each left. None may stop it, and the good file
 * uploaded at the end must leave exactly its own settings.
 */
static void scFuzzSettings() {
    const std::string good = readFixture("car_config_2026-12-23.json");
    check(!good.empty(), "the car's settings of 2026-12-23");
    simfs::files["/config.json"] = good;
    wireAs(good);
    boot();
    runUntil(8);
    int taken = 0;
    for (int i = 0; i < 400; i++) {
        taken += portalPost(damaged(good).c_str());
        stepFor(rnd(8) ? 0.05 : 0.6);
        if (rnd(10) == 0) lookAtEverything();
        if (rnd(40) == 0) { Cfg.save(); stepFor(0.1); }
        if (rnd(50) == 0) portalPost(good.c_str());
    }
    check(taken > 40, "some of them read as settings", fmt("%d of 400", taken));
    std::string why;
    check(portalPost(good.c_str(), &why), "the good file taken at the end", why);
    JsonDocument want, have;
    deserializeJson(want, good);
    Cfg.toJson(have);
    // What the learner has proposed since is its own, not a leftover.
    JsonArray sigs = have["signals"];
    for (size_t i = 0; i < sigs.size();) {
        bool known = false;
        for (JsonVariantConst w : want["signals"].as<JsonArrayConst>()) known |= w == sigs[i];
        if (!known && (sigs[i]["learned"] | false) && (sigs[i]["mode"] | 0) == SIG_AUTO) sigs.remove(i);
        else i++;
    }
    std::vector<std::string> diffs;
    for (JsonPairConst kv : want.as<JsonObjectConst>()) {
        const std::string k = kv.key().c_str();
        if (k == "vin" || k.rfind("ecu_", 0) == 0) continue;       // read from the car, this one's
        jsonDiff(kv.value(), have[kv.key()], k, diffs);
    }
    for (size_t i = 0; i < diffs.size() && i < 20; i++) std::printf("      %s\n", diffs[i].c_str());
    for (JsonVariantConst h : have["signals"].as<JsonArrayConst>()) {
        bool known = false;
        for (JsonVariantConst w : want["signals"].as<JsonArrayConst>()) known |= w == h;
        std::string t;
        if (!known) { serializeJson(h, t); std::printf("      not in the file: %s\n", t.c_str()); }
    }
    check(diffs.empty(), "nothing of the others is left", fmt("%zu differences", diffs.size()));
    check(simBugs() == 0, "no misuse of RTOS/driver detected by the simulator", fmt("%d", simBugs()));
    check(sim::espBadPackets == 0, "every ESP-NOW packet valid for the displays");
}

/** What the flash holds at boot is something else: damaged settings, a damaged
 *  evidence log, drive logs and a black box of random bytes. It starts anyway. */
static void scFuzzStored() {
    std::string good = readFixture("car_config_2026-12-23.json");
    check(!good.empty(), "the car's settings of 2026-12-23");
    // Damaged settings that still read are taken for what they say, a wrong CAN
    // pin as well: here the pins stay the usual ones, whatever comes out.
    auto usualPins = [](const std::string &s) {
        JsonDocument d;
        if (deserializeJson(d, s) || !d.is<JsonObject>()) return s;
        for (const char *k : {"can_tx", "can_rx", "can_xcvr", "can_slnt"}) d.remove(k);
        std::string out;
        serializeJson(d, out);
        return out;
    };
    good = usualPins(good);
    simfs::files["/config.json"] = rnd(8) ? usualPins(damaged(good)) : rndBytes(rnd(5000));
    if (rnd(2)) simfs::files["/config.tmp"] = rnd(2) ? usualPins(damaged(good)) : rndBytes(rnd(300));
    if (rnd(2)) simfs::files["/config.bak"] = rnd(2) ? good : usualPins(damaged(good));
    if (rnd(4) == 0) simfs::files["/cfg_upload.json"] = damaged(good);
    simfs::files["/evlog.json"] = rnd(2) ? damaged(R"({"v":1,"seq":7,"ev":[1,0,3,1,5,2,1,3,0,0,900,5,2,128,1]})") : rndBytes(rnd(900));
    simfs::logsBlank = false;
    std::string log = rndBytes(200 + rnd(9000));
    if (rnd(2)) std::memcpy(&log[0], "TLG1", 4);
    simfs::files[simfs::logKey("/log/00001.tlg")] = log;
    simfs::files[simfs::logKey("/log/00002.tlg")] = "";
    simfs::files[simfs::logKey("/bb/blackbox.tmp")] = rndBytes(rnd(12000));
    simfs::files[simfs::logKey("/bb/blackbox.rec")] = rndBytes(rnd(12000));
    s_keepSettle = true;
    wireAs(good);
    boot();
    runUntil(10);
    for (int i = 0; i < 12; i++) { rndAction(); lookAtEverything(); stepFor(0.3); }
    portalPost(good.c_str());
    runUntil(40);
    size_t his = 0;                        // (what the learner has proposed since is its own)
    for (const auto &x : Cfg.signals) his += !(x.learned && x.mode == SIG_AUTO);
    check(his == 83 && sim::espPackets > 0, "with the good file uploaded it works",
          fmt("%zu signals, %llu packets", his, (unsigned long long)sim::espPackets));
    check(simBugs() == 0 && sim::espBadPackets == 0, "no misuse, no bad packet", fmt("%d", simBugs()));
}

/** A save the master asks for itself waits for the car to stand still - two
 *  minutes at most - and one from the portal does not. */
static void scAutosaveStandstill() {
    storedConfig(R"({"start_delay_s":0,"learn":false})");
    sim::speedOverride = [](double t) { return t < 10 || (t >= 40 && t < 50) ? 0.0 : 60.0; };
    boot();
    runUntil(15);
    auto stamp = [] { return simfs::files["/config.json"]; };
    auto change = [](uint16_t ms) { Cfg.lock(); Cfg.metricTtlMs = ms; Cfg.unlock(); Cfg.requestSave(); };
    const std::string a = stamp();
    change(1111);
    runUntil(39);
    check(stamp() == a, "on the move: not written");
    runUntil(42);
    check(stamp().find("1111") != std::string::npos, "at the lights: written");
    runUntil(55);
    change(2222);
    const double t0 = tNow();
    while (tNow() < 200 && stamp().find("2222") == std::string::npos) loop();
    check(tNow() - t0 > 110 && tNow() - t0 < 125, "no stop: written after two minutes", fmt("%.0f s", tNow() - t0));
    std::string why;
    check(portalPost(R"({"metric_ttl_ms":3333})", &why) && stamp().find("3333") != std::string::npos,
          "from the portal: at once", why);
    sim::speedOverride = nullptr;
    commonChecks();
}

/**
 * The engine computer's list of what it has, cut short on a re-connect: it is the
 * computer known from before, and the list known stands - the values past the
 * end of the short one were not asked for any more that drive.
 */
static void scSsmShortInit() {
    storedConfig(R"({"diag_mode":1,"start_delay_s":0,"learn":false})");
    ecu.ssmPartialCaps = true;
    boot();
    runUntil(12);
    Ssm2Status a, b;
    ssm2GetStatus(a);
    const std::string kept = Cfg.ecuFlags;
    check(a.initOk && a.flagCount == 96 && kept.size() == 192, "the whole list at first", fmt("%u bytes", a.flagCount));
    ecu.ssmShortInit = 13;
    ecu.ssmEnabled = false;                            // gone for a while, then back
    runUntil(40);
    ecu.ssmEnabled = true;
    runUntil(75);
    ssm2GetStatus(b);
    check(b.initOk && b.initAtMs > a.initAtMs, "connected again, with 13 bytes of it");
    check(b.flagCount == 96 && b.supported == a.supported && kept == Cfg.ecuFlags, "the list known stands",
          fmt("%u bytes, %u of %u values", b.flagCount, b.supported, b.total));
    // As long as ever, but half of it empty: the values it lacks were switched
    // off, for good (a random day, 2026-12-24: FUZZ_SEED 71053).
    auto on = [] { size_t n = 0; for (const auto &e : Cfg.ssm) n += e.enabled; return n; };
    const size_t had = on();
    ecu.ssmShortInit = 0;
    ecu.ssmDamagedInit = true;
    ecu.ssmEnabled = false;
    runUntil(105);
    ecu.ssmEnabled = true;
    runUntil(140);
    Ssm2Status c;
    ssm2GetStatus(c);
    check(c.initOk && c.initAtMs > b.initAtMs, "connected again, half of the list empty");
    check(c.supported == a.supported && kept == Cfg.ecuFlags && on() == had, "it stands again, and no value is switched off",
          fmt("%u of %u values, %zu of %zu asked for", c.supported, c.total, on(), had));
    commonChecks();
}

/** An app that asks for one thing after another the car does not answer, with
 *  the longest wait an ELM327 has: half the channel stays the master's. */
static void scElmFairShare() {
    storedConfig(R"({"elm_on":true,"start_delay_s":0})");
    ecu.ignoreIso = [](bool, uint8_t svc) { return svc == 0x22; };
    boot();
    runUntil(10);
    const uint64_t alone = txCount(isObdReq, 5, 10);
    elmSimConnect(true);
    elmCmd("ATZ\r"); elmCmd("ATE0\r"); elmCmd("ATSH7E0\r"); elmCmd("ATSTFF\r");
    const double t0 = tNow();
    int asked = 0;
    while (tNow() < t0 + 30) {
        char q[12];
        std::snprintf(q, sizeof q, "22F1%02X\r", (unsigned)(asked++ & 0xFF));
        elmFeedBytes(q, std::strlen(q));
        const double by = tNow() + 5;
        for (std::string a; tNow() < by && a.find('>') == std::string::npos;) {
            char c[128];
            stepFor(0.02);
            if (elmSimReadTx(c, sizeof c) > 0) a += c;
        }
    }
    const double share = txCount(isObdReq, t0, t0 + 30) / 30.0 / (alone / 5.0);
    check(asked >= 10, "the app keeps asking", fmt("%d questions in 30 s, none answered", asked));
    check(share >= 0.4, "the master's own questions keep their half", fmt("%.0f %% of their usual pace", share * 100));
    commonChecks();
}

/**
 * A request longer than a frame to a computer that is not there: its first
 * frame waits half a second for a go-ahead nobody gives. To whoever had asked
 * that was "the bus is busy, not sent": the portal's console asked again for
 * ever, with most of the diagnostic channel, and an app's questions had no
 * wait between them. (A random day found it, 2026-12-24: FUZZ_SEED 70012.)
 */
static void scLongRequestNobody() {
    storedConfig(R"({"elm_on":true,"start_delay_s":0,"dtc_poll_s":0})");
    sim::speedOverride = [](double) { return 0.0; };
    boot();
    runUntil(15);
    const double usual = txCount(isObdReq, 10, 15) / 5.0;
    auto toNobody = [](const twai_message_t &m) { return m.identifier == 0x74A; };
    char why[96] = "";
    const uint8_t fourIds[9] = {0x22, 0xF1, 0x00, 0xF1, 0x01, 0xF1, 0x02, 0xF1, 0x03};
    check(biuRequestSend(0x74A, 0x752, fourIds, sizeof fourIds, why, sizeof why), "the console sends nine bytes", why);
    runUntil(18);
    BiuStatus bs;
    biuGetStatus(bs);
    check(!bs.busy && bs.cmd.done && !bs.cmd.ok && std::strstr(bs.cmd.note, "No reply"), "and says that nobody answers", bs.cmd.note);
    check(txCount(toNobody, 0, 18) == 1, "asked once", fmt("%llu frames", (unsigned long long)txCount(toNobody, 0, 18)));
    runUntil(23);
    const double after = txCount(isObdReq, 18, 23) / 5.0;
    check(after > usual * 0.9, "the master's own questions as before", fmt("%.0f a second, %.0f before", after, usual));

    elmSimConnect(true);
    elmCmd("ATZ\r"); elmCmd("ATE0\r"); elmCmd("ATSH74A\r");
    const double t0 = tNow();
    int asked = 0;
    while (tNow() < t0 + 30) {
        char q[24];
        std::snprintf(q, sizeof q, "22F100F101F102F1%02X\r", (unsigned)(asked++ & 0xFF));
        elmFeedBytes(q, std::strlen(q));
        const double by = tNow() + 5;
        for (std::string a; tNow() < by && a.find('>') == std::string::npos;) {
            char c[128];
            stepFor(0.02);
            if (elmSimReadTx(c, sizeof c) > 0) a += c;
        }
    }
    const double share = txCount(isObdReq, t0, t0 + 30) / 30.0 / usual;
    check(asked >= 10 && txCount(toNobody, t0, t0 + 30) >= 10, "an app asks for the like, over and over",
          fmt("%d questions in 30 s, none answered", asked));
    check(share >= 0.4, "and leaves the master its half", fmt("%.0f %% of its usual pace", share * 100));
    commonChecks();
    sim::speedOverride = nullptr;
}

/** A phone app typing nonsense: AT commands and hex, whole and broken, long
 *  lines, control characters - and then a real question. */
static void scFuzzElm() {
    storedConfig(R"({"elm_on":true,"start_delay_s":0})");
    boot();
    runUntil(8);
    elmSimConnect(true);
    static const char *AT[] = {"ATZ", "ATI", "ATE0", "ATE1", "ATH1", "ATH0", "ATS1", "ATS0", "ATL1", "ATSP0", "ATSP6", "ATSPA6",
        "ATDP", "ATDPN", "ATRV", "ATSH", "ATSH7E0", "ATSH18DB33F1", "ATSHDA10F1", "ATCRA", "ATCRA7E8", "ATCRA231", "ATMA", "ATST",
        "ATST01", "ATSTFF", "ATAT1", "ATFCSH7E0", "ATFCSD300000", "ATFCSM1", "ATCAF0", "ATCAF1", "ATAL", "ATPC", "ATWS", "ATD",
        "AT@1", "ATCEA", "ATCF", "ATCM", "ATCP18", "ATTA F1", "STI", "STDI", "0100", "010C", "010C1", "010C0D0B", "0902", "03",
        "07", "0A", "04", "AA", "A8000000080000", "22F190", "2101", "1A90", "3E00", "10C0", "A000000007", "\r", ">", "?"};
    for (int i = 0; i < 900; i++) {
        std::string line = AT[rnd(sizeof AT / sizeof AT[0])];
        const uint32_t w = rnd(10);
        if (w == 0) line = rndBytes(rnd(60));
        else if (w == 1) { line.clear(); for (uint32_t k = rnd(600); k > 0; k--) line += "0123456789ABCDEF"[rnd(16)]; }
        else if (w == 2 && !line.empty()) line[rnd((uint32_t)line.size())] = (char)rnd(256);
        else if (w == 3) { line += AT[rnd(sizeof AT / sizeof AT[0])]; }
        if (rnd(12)) line += '\r';
        elmFeedBytes(line.data(), line.size());
        stepFor(0.01 * (1 + rnd(12)));
        char out[512];
        while (elmSimReadTx(out, sizeof out) > 0) {}
        if (rnd(60) == 0) { elmSimConnect(false); stepFor(0.05); elmSimConnect(true); }
    }
    // What is still in its line is answered first, however long that takes.
    elmFeedBytes("\r", 1);
    for (double quiet = tNow(); tNow() < quiet + 5 && tNow() < 400;) {
        char out[512];
        stepFor(0.1);
        while (elmSimReadTx(out, sizeof out) > 0) quiet = tNow();
    }
    elmCmd("\r");                                    // (what did not fit is gone, its end too)
    elmCmd("ATZ\r"); elmCmd("ATE0\r"); elmCmd("ATSP0\r");
    const std::string r = elmCmd("010C\r");
    check(r.find("41 0C") != std::string::npos || r.find("410C") != std::string::npos, "and it still answers a real one",
          r.substr(0, 30));
    stillWell(tNow() - 8, true);
}

/* ─────────────────────── the portal, over HTTP ───────────────────────────
 *
 * The portal's own server code (WebPortal.cpp) and every handler, asked as a
 * phone asks: a request on the wire, an answer on it (sim_http.cpp). Not one
 * line of it was under test before 2026-12-23.
 */
struct Answer {
    int code = 0;                                  ///< 0: none came.
    std::map<std::string, std::string> head;       ///< Names in lower case.
    std::string body;
    bool whole = false;                            ///< As long as it said it would be.
    double s = 0;                                  ///< Until the master closed.
};
static Answer readAnswer(const HttpConn &c) {
    Answer a;
    const size_t end = c.out.find("\r\n\r\n");
    if (end == std::string::npos) return a;
    a.code = std::atoi(c.out.c_str() + 9);
    for (size_t at = c.out.find("\r\n") + 2; at < end;) {
        const size_t e = c.out.find("\r\n", at), d = c.out.find(':', at);
        std::string k = c.out.substr(at, d - at);
        for (char &x : k) x = (char)std::tolower((unsigned char)x);
        a.head[k] = c.out.substr(d + 2, e - d - 2);
        at = e + 2;
    }
    a.body = c.out.substr(end + 4);
    a.whole = a.head.count("content-length") && a.body.size() == (size_t)std::atoll(a.head["content-length"].c_str());
    return a;
}
/** A phone's request: its head in a segment of its own and the body in
 *  segments of 1436 bytes, @p everyMs apart, as a browser sends an upload. */
static std::shared_ptr<HttpConn> phoneAsks(const std::string &head, const std::string &body = "", double everyMs = 1) {
    auto c = std::make_shared<HttpConn>();
    uint64_t t = simrtos::nowUs() + 1000;
    c->segs.push_back({t, head});
    for (size_t at = 0; at < body.size(); at += c->segs.back().bytes.size()) {
        t += (uint64_t)(everyMs * 1000);
        c->segs.push_back({t, body.substr(at, body.size() - at < 1460 ? std::string::npos : 1436)});
    }
    httpOpen(c);
    return c;
}
static std::string headOf(const char *method, const std::string &uri, const std::string &type = "", size_t length = 0) {
    std::string h = std::string(method) + " " + uri + " HTTP/1.1\r\nHost: 192.168.4.1\r\nUser-Agent: a phone\r\nAccept: */*\r\n";
    if (!type.empty()) h += "Content-Type: " + type + "\r\n";
    if (length || !std::strcmp(method, "POST")) h += "Content-Length: " + std::to_string(length) + "\r\n";
    return h + "\r\n";
}
/** The Arduino loop, until the master has let go of @p c. @return seconds. */
static double untilClosed(const std::shared_ptr<HttpConn> &c, double atMost = 60) {
    const double t0 = tNow();
    while (!c->closed && tNow() < t0 + atMost) loop();
    return tNow() - t0;
}
static Answer ask(const char *method, const std::string &uri, const std::string &type = "", const std::string &body = "") {
    auto c = phoneAsks(headOf(method, uri, type, body.size()), body);
    const double s = untilClosed(c);
    Answer a = readAnswer(*c);
    a.s = s;
    return a;
}
static const char BOUNDARY[] = "----WebKitFormBoundary7MA4YWxkTrZu0gW";
/** What the page's FormData with one file in it looks like. */
static std::string formFile(const std::string &data, const char *field = "cfg", const char *name = "config.json") {
    return std::string("--") + BOUNDARY + "\r\nContent-Disposition: form-data; name=\"" + field + "\"; filename=\"" + name +
           "\"\r\nContent-Type: application/json\r\n\r\n" + data + "\r\n--" + BOUNDARY + "--\r\n";
}
static std::string formType() { return std::string("multipart/form-data; boundary=") + BOUNDARY; }
static Answer uploadFile(const char *uri, const std::string &data, const char *field = "cfg", const char *name = "config.json") {
    return ask("POST", uri, formType(), formFile(data, field, name));
}
/** The answer to a request the portal should have an answer for: whole, and JSON. */
static bool goodJson(const Answer &a, int code, JsonDocument &d, std::string &why) {
    if (a.code != code) { why = fmt("%d, expected %d: %.80s", a.code, code, a.body.c_str()); return false; }
    if (!a.whole) { why = fmt("%zu bytes, said %s", a.body.size(), a.head.count("content-length") ? a.head.at("content-length").c_str() : "nothing"); return false; }
    const DeserializationError e = deserializeJson(d, a.body);
    if (e) { why = std::string("not JSON: ") + e.c_str(); return false; }
    why = fmt("%zu bytes", a.body.size());
    return true;
}

/**
 * Every answer the pages ask for, with the car's own settings and the car on:
 * whole, as long as it says, JSON, and with what the page reads in it. The page
 * itself comes compressed, once per firmware. The settings downloaded, changed
 * in one place and uploaded as the browser does it leave everything else as it was.
 */
static void scPortalAnswers() {
    const std::string cfg = readFixture("car_config_2026-12-23.json");
    check(!cfg.empty(), "the car's settings of 2026-12-23");
    simfs::files["/config.json"] = cfg;
    wireAs(cfg);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    ecu.ecmStored = {0x0304};
    WiFi.stations = 1;
    boot();
    check(WiFi.apSsid == Cfg.apSsid && WiFi.apChannel == Cfg.wifiChannel, "the access point is up on the displays' channel",
          fmt("'%s', channel %d", WiFi.apSsid.c_str(), WiFi.apChannel));
    runUntil(30);

    Answer a = ask("GET", "/");
    check(a.code == 200 && a.whole && a.head["content-encoding"] == "gzip" && a.body.compare(0, 2, "\x1f\x8b") == 0,
          "the page, compressed", fmt("%zu bytes in %.2f s", a.body.size(), a.s));
    const std::string tag = a.head["etag"];
    auto c = phoneAsks("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\nIf-None-Match: " + tag + "\r\n\r\n");
    untilClosed(c);
    a = readAnswer(*c);
    check(a.code == 304 && a.body.empty() && !tag.empty(), "asked for again: not sent again", tag);
    a = ask("GET", "/generate_204");
    check(a.code == 302 && a.head["location"] == "http://192.168.4.1/", "a phone's own question for the internet: the page");

    static const struct { const char *uri; std::vector<const char *> has; } PAGES[] = {
        {"/api/live", {"uptime", "heap", "heap_min", "stacks", "mac", "make", "vehicle", "mode", "settle", "elm", "bus", "guard",
                       "obd", "ssm", "esp", "learn", "learn_load", "ssm_sup", "pid_sup", "metrics"}},
        {"/api/bus", {"census"}}, {"/api/bus?e=1&m=258,269,4102", {"census", "m"}},
        {"/api/config", {"cfg_ver", "signals", "pids", "ssm", "wifi_channel"}},
        {"/api/evlog", {"now", "events"}}, {"/api/codes", {"read", "lists", "ecus", "codes", "ident", "service", "att"}},
        {"/api/logs", {"on", "rec", "file", "used_kb", "files"}}, {"/api/computers", {"phase", "found", "reads"}},
        {"/api/biu", {"conn", "blocks", "cmd", "act"}}, {"/api/rawrec", {"state", "used", "cap"}},
        {"/api/update", {"version", "build", "slot", "allowed", "mem"}}};
    // Every route is here, or among the downloads and the page below.
    std::string missing;
    for (const HttpRoute &r : httpRoutes) {
        bool known = r.post;
        for (const auto &p : PAGES) known |= r.uri == p.uri;
        for (const char *u : {"/", "/api/log", "/api/rawrec/file", "/api/rawrec/bb", "/api/rawrec/bb/saved"}) known |= r.uri == u;
        if (!known) missing += " " + r.uri;
    }
    check(missing.empty() && httpRoutes.size() > 50, "every GET the portal has is asked here", fmt("%zu routes%s", httpRoutes.size(), missing.c_str()));
    for (const auto &p : PAGES) {
        JsonDocument d;
        std::string why;
        a = ask("GET", p.uri);
        bool ok = goodJson(a, 200, d, why);
        for (const char *k : p.has) if (ok && d[k].isNull()) { ok = false; why = std::string("no \"") + k + "\""; }
        check(ok, p.uri, why);
    }
    JsonDocument live, codes, logs;
    std::string why;
    goodJson(ask("GET", "/api/live"), 200, live, why);
    check(live["bus"]["alive"] == true && live["obd"]["answers"] == 1 && live["metrics"].size() > 60,
          "the car as it is", fmt("%zu values, %s", live["metrics"].size(), live["vehicle"]["name"] | "?"));
    goodJson(ask("GET", "/api/codes"), 200, codes, why);
    check(codes["codes"][0]["code"] == "P0304", "its trouble code", codes["codes"][0]["text"] | "none");

    // The settings: down, one change, up - as the page's Upload does it.
    a = ask("GET", "/api/config");
    std::string text = a.body;
    const size_t at = text.find("\"metric_ttl_ms\":");
    check(at != std::string::npos, "the settings downloaded", fmt("%zu bytes", text.size()));
    text.replace(at, text.find(',', at) - at, "\"metric_ttl_ms\":1234");
    a = uploadFile("/api/config", text);
    check(a.code == 200 && Cfg.metricTtlMs == 1234, "changed and uploaded", fmt("%d in %.2f s", a.code, a.s));
    JsonDocument was, now;
    deserializeJson(was, text);
    deserializeJson(now, ask("GET", "/api/config").body);
    std::vector<std::string> diffs;
    for (JsonPairConst kv : was.as<JsonObjectConst>()) jsonDiff(kv.value(), now[kv.key()], kv.key().c_str(), diffs);
    for (size_t i = 0; i < diffs.size() && i < 10; i++) std::printf("      %s\n", diffs[i].c_str());
    check(diffs.empty() && now["signals"].size() == was["signals"].size(), "everything else as it was",
          fmt("%zu differences, %zu signals", diffs.size(), now["signals"].size()));
    a = ask("POST", "/api/config", "application/json", R"({"metric_ttl_ms":1000})");
    check(a.code == 200 && Cfg.metricTtlMs == 1000, "a bare body (curl)", fmt("%.1f s", a.s));
    auto refused = [](const Answer &x, int code, const char *what) {
        JsonDocument d;
        std::string w;
        const bool ok = goodJson(x, code, d, w) && d["error"].is<const char *>();
        check(ok, what, ok ? d["error"].as<std::string>() : w);
    };
    refused(uploadFile("/api/config", text.substr(0, text.size() / 2)), 400, "half a settings file: refused, and why");
    refused(uploadFile("/api/config", "[1,2]"), 400, "a file of something else: refused");
    refused(ask("POST", "/api/config"), 400, "nothing in it: refused");
    refused(uploadFile("/api/config", std::string(140000, ' ') + "{}"), 400, "far too big: refused");
    check(Cfg.signals.size() == 83 && Cfg.metricTtlMs == 1000, "and nothing changed");
    check(!simfs::files.count("/cfg_upload.json"), "and nothing of it left on the flash");

    // The drive log so far, as the page downloads it.
    goodJson(ask("GET", "/api/logs"), 200, logs, why);
    const std::string name = logs["files"][0]["name"] | "";
    a = ask("GET", "/api/log?f=" + name);
    check(a.code == 200 && a.whole && a.body.compare(0, 4, "TLG1") == 0, "a drive log", fmt("%s, %zu bytes", name.c_str(), a.body.size()));
    refused(ask("GET", "/api/log?f=../config.json"), 404, "a file that is none of them");
    if (Cfg.bbOn && memPsram()) {
        a = ask("GET", "/api/rawrec/bb");
        check(a.code == 200 && a.whole && a.body.size() > 50000, "the black box", fmt("%zu bytes in %.2f s", a.body.size(), a.s));
    }
    refused(ask("GET", "/api/rawrec/file"), 404, "no raw recording");
    refused(ask("GET", "/api/rawrec/bb/saved"), 404, "no black box saved");
    check(httpWdtBites == 0 && httpSpinMaxUs < 2500000, "the web server never kept core 0 to itself for long",
          fmt("%.1f s at most", httpSpinMaxUs / 1e6));
    commonChecks();
}

/** What a scenario's other phone finds: the page, at once. */
static bool portalAnswers(std::string &info) {
    const Answer a = ask("GET", "/api/rawrec");
    info = fmt("%d after %.2f s", a.code, a.s);
    return a.code == 200 && a.whole && a.s < 0.5;
}

/**
 * The phone is gone - out of range, another Wi-Fi - in the middle of something.
 * To the master it still looks connected. An upload was waited for until TCP's
 * keep-alive asked after two hours, an answer cost ten seconds a piece, a drive
 * log's download went on through the whole file, and the loop task did nothing
 * else meanwhile; a request that had come in part kept core 0 so busy waiting
 * that the watchdog would have restarted the master.
 */
static void scPortalPhoneGone() {
    const std::string cfg = readFixture("car_config_2026-12-23.json");
    simfs::files["/config.json"] = cfg;
    wireAs(cfg);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    WiFi.stations = 1;
    boot();
    runUntil(20);
    std::string info;
    check(portalAnswers(info), "the portal answers", info);
    const std::string before = simfs::files["/config.json"];

    // Uploading the settings, 1.4 KB every 10 ms.
    std::string body = formFile(cfg);
    auto c = phoneAsks(headOf("POST", "/api/config", formType(), body.size()), body, 10);
    c->goneUs = simrtos::nowUs() + 150000;
    double s = untilClosed(c, 600);
    check(s < 16, "gone while it uploaded settings: given up within seconds", fmt("%.1f s", s));
    check(!simfs::files.count("/cfg_upload.json") && simfs::files["/config.json"] == before, "nothing of it kept, the settings as they were");
    check(portalAnswers(info), "the next phone is answered", info);

    // A firmware update.
    sim::speedOverride = [](double) { return 0.0; };
    stepFor(4);
    std::string image(300000, '\xE9');
    body = formFile(image, "fw", "firmware.bin");
    c = phoneAsks(headOf("POST", "/api/update", formType(), body.size()), body, 5);
    c->goneUs = simrtos::nowUs() + 400000;
    s = untilClosed(c, 600);
    FwStatus fs;
    fwStatus(fs);
    check(s < 16 && !fs.busy && !sim::otaSwitched, "gone while it sent a firmware: dropped, and the master free again",
          fmt("%.1f s, %u bytes had come", s, (unsigned)fs.received));
    check(portalAnswers(info), "the next phone is answered", info);

    // An answer of 40 KB, a drive log, the page.
    for (const char *uri : {"/api/config", "/api/live", "/"}) {
        c = phoneAsks(headOf("GET", uri));
        c->goneAfterOut = 3000;
        s = untilClosed(c, 900);
        check(s < 15, fmt("gone in the middle of %s", uri).c_str(), fmt("%.1f s", s));
        check(portalAnswers(info), "the next phone is answered", info);
    }
    simfs::files[simfs::logKey("/log/00001.tlg")] = "TLG1" + std::string(2000000, 'x');
    c = phoneAsks(headOf("GET", "/api/log?f=00001.tlg"));
    c->goneAfterOut = 100000;
    s = untilClosed(c, 900);
    check(s < 15 && c->out.size() < 110000, "gone in the middle of a drive log's download", fmt("%.1f s", s));
    check(portalAnswers(info), "the next phone is answered", info);

    // A request that came in part: the first line, half the headings, all of them and no body.
    const std::string whole = headOf("POST", "/api/config", formType(), body.size());
    for (size_t n : {(size_t)20, whole.find("\r\n") + 2, whole.find("\r\n") + 12, whole.size() - 1, whole.size()}) {
        c = phoneAsks(whole.substr(0, n));
        s = untilClosed(c, 60);
        check(s < 6, fmt("%zu of a request's %zu bytes, then nothing", n, whole.size()).c_str(), fmt("let go after %.1f s", s));
    }
    c = phoneAsks("");                                       // connected ahead of need, says nothing
    c->segs.clear();
    s = 0;
    check(portalAnswers(info) && c->closed, "one that only connected does not hold up the next", info);
    // The rest of a request a moment later is waited for.
    c = phoneAsks("GET /api/raw");
    c->segs.push_back({simrtos::nowUs() + 900000, "rec HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n"});
    s = untilClosed(c);
    check(readAnswer(*c).code == 200, "the rest of a request 0.9 s later: answered", fmt("%.1f s", s));
    c = phoneAsks(whole);                                    // ...an upload's body, too
    c->segs.push_back({simrtos::nowUs() + 1500000, body});
    s = untilClosed(c);
    check(readAnswer(*c).code != 0, "an upload whose body begins 1.5 s later: answered", fmt("%d after %.1f s", readAnswer(*c).code, s));

    check(httpWdtBites == 0 && httpSpinMaxUs < 2500000, "core 0's watchdog was never near",
          fmt("%.1f s of waiting for a byte at most", httpSpinMaxUs / 1e6));
    sim::speedOverride = nullptr;
    commonChecks();
}

/**
 * Fifteen hundred requests of every kind the portal takes and some it does not:
 * any route, with arguments that are none, bodies damaged, cut and of the wrong
 * kind, and phones that close or disappear on the way. Each gets an answer or is
 * let go; the car is read all along; and the good settings come back at the end.
 * (Not the routes that restart the master: portal_restarts.)
 */
static void scFuzzPortal() {
    const std::string good = readFixture("car_config_2026-12-23.json");
    check(!good.empty(), "the car's settings of 2026-12-23");
    simfs::files["/config.json"] = good;
    wireAs(good);
    sim::others.enabled = true;
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    ecu.ecmStored = {0x0304, 0x0420};
    sim::speedOverride = [](double t) { return std::fmod(t, 60) < 40 ? 0.0 : 40.0; };
    WiFi.stations = 1;
    boot();
    runUntil(10);
    static const char *ARG[] = {"i", "m", "f", "tx", "rx", "hex", "id", "val", "ms", "e", "all", "slot", "history", "", "plain"};
    static const char *VAL[] = {"0", "1", "2", "7", "-1", "255", "256", "65535", "65536", "99999999999999", "0x750", "0x758", "0x7DF", "0x18DA30F1",
        "00001.tlg", "../config.json", "/config.json", "%2e%2e%2f", "%", "%0", "%00", "+", "21 30", "2130", "10 02", "30 07 01", "xyz",
        "269,4102", ",,,,,,,,,,,,", "1e9", "nan", "&&", "=", "%ff%fe"};
    int answered = 0, codes[600] = {}, wrong = 0;
    double longest = 0;
    std::string worst, bad;
    for (int i = 0; i < 1500; i++) {
        const HttpRoute *r;
        do r = &httpRoutes[rnd((uint32_t)httpRoutes.size())];
        while (r->uri == "/api/reboot" || r->uri == "/api/defaults" || r->uri == "/api/bus_defaults" ||
               (r->uri == "/api/rawrec/arm" && rnd(20)));
        std::string uri = r->uri;
        for (uint32_t n = rnd(4), k = 0; k < n; k++) {
            uri += (k ? "&" : "?") + std::string(ARG[rnd(sizeof ARG / sizeof ARG[0])]);
            if (rnd(12)) uri += std::string("=") + (rnd(30) ? VAL[rnd(sizeof VAL / sizeof VAL[0])] : std::string(rnd(900), 'A').c_str());
        }
        const char *method = rnd(25) ? r->post ? "POST" : "GET" : rnd(2) ? "PUT" : "HEAD";
        std::string type, body;
        if (r->post) switch (rnd(8)) {
            case 0: type = "application/x-www-form-urlencoded"; body = "i=1&m=4102&tx=0x750&rx=0x758"; break;
            case 1: type = "application/json"; body = damaged(good); break;
            case 2: type = "application/octet-stream"; body = rndBytes(rnd(6000)); break;
            case 3: type = formType(); body = formFile(rndBytes(rnd(6000)), "fw", "firmware.bin"); break;
            case 4: type = formType(); body = rndBytes(rnd(3000)); break;
            case 5: type = formType(); body = formFile(damaged(good)); break;
            default: break;
        }
        if (body.empty()) type.clear();
        std::string head = headOf(method, uri, type, body.size());
        if (rnd(60) == 0) { head = rndBytes(rnd(700)); body.clear(); }             // not a request at all
        else if (rnd(60) == 0) head[rnd((uint32_t)head.size())] = (char)rnd(256);
        auto c = phoneAsks(head, body, rnd(4) ? 0.5 : 20);
        const uint32_t w = rnd(12);
        const uint64_t at = simrtos::nowUs() + rnd(200000);
        if (w == 0) c->goneUs = at;
        else if (w == 1) c->closeUs = at;
        else if (w == 2) c->goneAfterOut = rnd(20000);
        else if (w == 3) c->outBytesPerS = 20000 + rnd(400000);
        const double s = untilClosed(c, 120);
        if (w != 3 && s > longest) { longest = s; worst = std::string(method) + " " + uri.substr(0, 60); }
        const Answer a = readAnswer(*c);
        if (a.code) { answered++; if (a.code < 600) codes[a.code]++; }
        else if (w > 2 && s < 0.05 && head.size() > 60 && !type.empty()) {}        // a body that does not read: let go
        const bool json = a.code && a.head.count("content-type") && a.head.at("content-type") == "application/json";
        JsonDocument d;
        if (w > 2 && json && a.code != 304 && (!a.whole || deserializeJson(d, a.body))) {
            wrong++;
            bad = std::string(method) + " " + uri.substr(0, 60) + fmt(" -> %d, %zu bytes", a.code, a.body.size());
        }
        if (rnd(40) == 0) Cfg.save();
        stepFor(rnd(10) ? 0.01 : 0.7);
    }
    std::string by;
    for (int k = 0; k < 600; k++) if (codes[k]) by += fmt(" %d:%d", k, codes[k]);
    check(answered > 900, "most of them answered", fmt("%d of 1500 -%s", answered, by.c_str()));
    check(wrong == 0, "every answer in JSON is whole JSON", fmt("%d not%s%s", wrong, wrong ? ": " : "", bad.c_str()));
    check(longest < 16, "none held the portal for long", fmt("%.1f s: %s", longest, worst.c_str()));
    // Four waits of 0.8 s for a form that is none: the most it can come to.
    check(httpWdtBites == 0 && httpSpinMaxUs < 3500000, "core 0's watchdog was never near", fmt("%.1f s at most", httpSpinMaxUs / 1e6));
    rawRecStop();
    for (int k = 0; k < 100 && (rawRecOwnsPartition() || Cfg.saveWaitsMs()); k++) { ask("POST", "/api/rawrec/release"); stepFor(0.5); }
    Answer a = uploadFile("/api/config", good);
    check(a.code == 200 && Cfg.signals.size() == 83, "the good settings uploaded at the end", a.body);
    const double from = tNow() + 15;
    sim::speedOverride = nullptr;
    runUntil(from + 20);
    stillWell(from, false);
    std::string info;
    check(portalAnswers(info), "and the portal answers", info);
}

/** The buttons that restart the master: the phone has its answer before it goes,
 *  and what each promises is in the settings the next boot reads. */
static void scPortalRestarts() {
    const std::string good = readFixture("car_config_2026-12-23.json");
    simfs::files["/config.json"] = good;
    wireAs(good);
    sim::restartReturns = true;
    WiFi.stations = 1;
    boot();
    runUntil(15);
    int n = 0;
    auto restarted = [&](const Answer &a, const char *what) {
        n++;
        check(a.code == 200 && a.whole && sim::restarts == n, what, fmt("%d %s, %d restarts", a.code, a.body.c_str(), sim::restarts));
    };
    restarted(ask("POST", "/api/reboot"), "Reboot");
    JsonDocument was, now;
    deserializeJson(was, simfs::files["/config.json"]);
    restarted(ask("POST", "/api/bus_defaults"), "Safe bus settings");
    deserializeJson(now, simfs::files["/config.json"]);
    check(now["signals"].size() == was["signals"].size() && now["tx_passive"] == true && now["can_tx"] == was["can_tx"],
          "...the bus alone: signals and wiring kept", fmt("%zu signals, TX on GPIO %d", now["signals"].size(), now["can_tx"] | -1));
    // A firmware of the wrong kind, and one that is right - as the page sends it,
    // and as a bare body (curl), which used to be a null reference: a restart.
    sim::speedOverride = [](double) { return 0.0; };
    stepFor(5);
    Answer a = uploadFile("/api/update", std::string(250000, 'x'), "fw", "firmware.bin");
    check(a.code == 409 && !sim::otaSwitched && sim::restarts == n, "a file that is no firmware: refused", a.body);
    a = ask("POST", "/api/update", "application/octet-stream", std::string(20000, 'x'));
    check(a.code == 409 && !sim::otaSwitched && sim::restarts == n, "...as a bare body too", a.body);
    a = ask("POST", "/api/update");
    check(a.code == 409 && sim::restarts == n, "nothing in it: refused", a.body);
    FwStatus fs;
    fwStatus(fs);
    const std::string image = "\xE9" + std::string(200000, '\x55') + fs.mark + std::string(50000, '\x55');
    for (bool form : {true, false}) {
        sim::otaSwitched = false;
        a = form ? uploadFile("/api/update", image, "fw", "firmware.bin")
                 : ask("POST", "/api/update", "application/octet-stream", image);
        restarted(a, form ? "a firmware" : "a firmware as a bare body");
        check(sim::otaSwitched && sim::otaImage.size() == image.size(), "...written whole, and the next boot is into it",
              fmt("%zu bytes in %.1f s", sim::otaImage.size(), a.s));
    }
    restarted(ask("POST", "/api/defaults"), "Factory reset");
    now.clear();
    deserializeJson(now, simfs::files["/config.json"]);
    check(now["signals"].size() == 0, "...the signals gone with it, as it says", fmt("%zu", now["signals"].size()));
    check(sim::bugUninstallWhileWaiting == 0 && simBugs() == 0, "no misuse of RTOS/driver detected by the simulator", fmt("%d", simBugs()));
    sim::speedOverride = nullptr;
}

/**
 * A day with the car, a quarter or half an hour of it on the clock. The key off
 * and on again at random moments - for a crank's dip or for minutes - the engine computer or
 * the gearbox's away, bus errors, a bus-off, a phone on the portal, an upload
 * cut off, a recording, an app, codes and scans. Every time the car has then
 * been on and left alone for a while, all must be as on the first drive; and
 * nothing is ever sent into a car that is off.
 */
static void scFuzzDay() {
    storedConfig(R"({"start_delay_s":3,"dtc_poll_s":20,"elm_on":true})");
    ecu.ecmStored = {0x0420};
    ecu.obdMultiPid = rnd(2);
    ecu.ssmMaxAddrs = rnd(2) ? 1 : 0;
    ecu.ssmBlock = rnd(2) ? EcuConfig::BLOCK_YES : EcuConfig::BLOCK_NONE;
    sim::others.enabled = true;
    static double s_speed = 0;
    sim::speedOverride = [](double) { return s_speed; };
    WiFi.stations = 1;
    boot();
    runUntil(45);
    const double usual = txCount(isObdReq, 35, 45) / 10.0;
    std::string story, info;
    int bad = 0, days = 0, offs = 0;
    uint64_t intoOff = 0;
    auto note = [&](const std::string &t) { story += " " + t; };
    auto fail = [&](const std::string &t) {
        if (bad++ < 6) std::printf("      at %.0f s: %s | after%s\n", tNow(), t.c_str(), story.size() > 700 ? story.substr(story.size() - 700).c_str() : story.c_str());
    };
    check(usual > 15 && freshNear(METRIC_ID_RPM, sim::truth().rpm, 250, info), "the first drive", fmt("%.0f requests a second, %s", usual, info.c_str()));
    const double until = std::getenv("FUZZ_SEED") ? 1800 : 900;            // (the suite's own is half as long)
    while (tNow() < until) {
        for (uint32_t n = 1 + rnd(4); n > 0; n--) {
            const double wait = 0.1 + rnd(1000) / 1000.0 * (rnd(3) ? 3 : 20);
            const uint32_t w = rnd(14);
            char why[160];
            switch (w) {
                case 0: case 1: case 2: {                          // the key
                    const double off = rnd(3) == 0 ? 0.05 + rnd(600) / 1000.0 : rnd(3) ? 1 + rnd(40) : 60 + rnd(180);
                    note(fmt("off %.2f s,", off));
                    offs++;
                    carOff();
                    const double t = tNow();
                    stepFor(off);
                    if (off > 0.4) intoOff += txCount(anyFrame, t + 0.35, tNow());
                    carOn();
                    break;
                }
                case 3: note("engine computer away,"); ecu.obdEnabled = ecu.ssmEnabled = false; stepFor(wait); ecu.obdEnabled = ecu.ssmEnabled = true; break;
                case 4: note("no SSM2,"); ecu.ssmEnabled = false; stepFor(wait * 3); ecu.ssmEnabled = true; break;
                case 5: note("gearbox away,"); ecu.tcmEnabled = false; stepFor(wait); ecu.tcmEnabled = true; break;
                case 6: note("errors,"); faults.errorPerOwnFrame = 0.02 + rnd(40) / 100.0; stepFor(wait); faults.errorPerOwnFrame = 0; break;
                case 7: note("bus-off,"); faults.busOffNow = true; break;
                case 8: note("answers lost,"); ecu.dropReplyEveryN = 2 + rnd(4); ecu.ssmLoseEveryN = 2 + rnd(4); stepFor(wait); ecu.dropReplyEveryN = ecu.ssmLoseEveryN = 0; break;
                case 9: s_speed = rnd(3) ? 0 : 10 + rnd(100); note(fmt("%.0f km/h,", s_speed)); break;
                case 10: {
                    static const char *U[] = {"/api/live", "/api/config", "/api/codes", "/api/bus?e=1", "/api/computers", "/api/logs", "/api/rawrec", "/"};
                    note("the page,");
                    for (int k = 0; k < 6; k++) {
                        auto c = phoneAsks(headOf("GET", U[rnd(8)]));
                        if (rnd(6) == 0) c->goneAfterOut = rnd(9000);
                        untilClosed(c);
                    }
                    break;
                }
                case 11: {
                    note("a recording,");
                    ask("POST", "/api/rawrec/arm?history=" + std::to_string(rnd(2)));
                    stepFor(wait);
                    ask("POST", "/api/rawrec/stop");
                    stepFor(1);
                    ask("POST", "/api/rawrec/release");
                    break;
                }
                case 12: note("scans,"); for (int k = 0; k < 3; k++) rndAction(); break;
                default:
                    note("codes and an app,");
                    codesRequestRead(rnd(2));
                    elmSimConnect(true);
                    for (const char *q : {"ATZ\r", "0100\r", "010C\r", "0902\r"}) { elmFeedBytes(q, std::strlen(q)); stepFor(0.2); }
                    if (rnd(2)) codesRequestClearModule(-1, why, sizeof why);
                    elmSimConnect(false);
                    break;
            }
            stepFor(rnd(2) ? 0.1 : wait);
        }
        // Left alone: as on the first drive again. (A guard that has latched
        // listen-only waits for Resume on the portal, as it says there.)
        s_speed = rnd(2) ? 0 : 20 + rnd(80);
        stepFor(15);
        MasterStats st;
        masterGetStats(st);
        if (st.guardSilent || st.rxGuardSilent || st.busOffStorm) { note("Resume,"); ask("POST", "/api/guard/reset"); }
        stepFor(45);
        // (A scan or a search that was asked for has its share of the bus until it is through.)
        std::string what;
        auto working = [&what] {
            CompStatus co; compGetStatus(co);
            static CodesStatus cs; codesGetStatus(cs);
            static BiuStatus bs; biuGetStatus(bs);
            what = fmt("computers' phase %d at %X (%u %%), codes %d, one computer %d", (int)co.phase, (unsigned)co.at,
                       (unsigned)co.pct, (int)cs.busy, (int)bs.busy);
            return co.phase || cs.busy || bs.busy;
        };
        for (int k = 0; k < 400 && working(); k++) stepFor(1);
        if (working()) fail("a scan that does not end: " + what);
        stepFor(10);
        days++;
        const double from = tNow() - 10;
        const double rate = txCount(isObdReq, from, tNow()) / 10.0;
        if (rate < usual * 0.5) fail(fmt("%.1f requests a second, not %.0f", rate, usual));
        if (!freshNear(METRIC_ID_RPM, sim::truth().rpm, 250, info)) fail("engine speed " + info);
        if (!freshNear(METRIC_ID_COOLANT_TEMP, sim::truth().coolant, 4, info)) fail("coolant " + info);
        Ssm2Status ss;
        ssm2GetStatus(ss);
        if (!ss.active) fail(fmt("SSM2 silent: %s", ss.lastErr));
        const Answer a = ask("GET", "/api/live");
        if (a.code != 200 || !a.whole || a.s > 0.5) fail(fmt("the portal: %d after %.1f s", a.code, a.s));
        if (bad > 6) break;
        story.clear();
    }
    check(bad == 0, "left alone, everything comes back every time", fmt("%d times, the key off %d times, %d wrong", days, offs, bad));
    check(intoOff == 0, "nothing sent into a car that is off", fmt("%llu frames", (unsigned long long)intoOff));
    int bugs = 0;
    std::string bug;
    for (const auto &l : sim::logLines) if (l.find("SIM-BUG") != std::string::npos) { bugs++; bug = l; }
    check(bugs == 0, "no misuse of RTOS/driver detected by the simulator", fmt("%d %s", bugs, bug.c_str()));
    check(sim::espBadPackets == 0 && sim::espSeqGaps == 0, "every ESP-NOW packet valid for the displays");
    sim::speedOverride = nullptr;
}

/**
 * The portal for a real browser (portal_live.py; not a test, so not in the
 * list): requests come on stdin as the browser sent them, the master's answers
 * go to stdout as it gave them - each behind its length - and the simulated car
 * drives on in step with the clock on the wall.
 */
static void scPortalServe() {
    const std::string cfg = [] {
        const char *path = std::getenv("PORTAL_CFG");
        if (!path) return readFixture("car_config_2026-12-23.json");
        std::string t;
        if (FILE *f = std::fopen(path, "rb")) {
            char b[4096];
            for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) t.append(b, n);
            std::fclose(f);
        }
        return t;
    }();
    if (!cfg.empty()) { simfs::files["/config.json"] = cfg; wireAs(cfg); }
    sim::others.enabled = true;
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    ecu.ssmBlock = EcuConfig::BLOCK_YES;
    WiFi.stations = 1;
    boot();
    static std::mutex m;
    static std::deque<std::string> asked;
    static bool over = false;
    std::thread([] {
        char line[32];
        while (std::fgets(line, sizeof line, stdin)) {
            std::string r((size_t)std::atoll(line), '\0');
            if (!r.empty() && std::fread(&r[0], 1, r.size(), stdin) != r.size()) break;
            std::lock_guard<std::mutex> l(m);
            asked.push_back(std::move(r));
        }
        std::lock_guard<std::mutex> l(m);
        over = true;
    }).detach();
    runUntil(12);                                  // the car is on already
    if (std::getenv("PORTAL_NODE")) {              // portal_live.py --node: one at home asks every few seconds
        sim::toStation = [](const uint8_t *, const uint8_t *, size_t) {};
        xTaskCreatePinnedToCore([](void *) {
            static const uint8_t MAC[6] = {0x24, 0x6F, 0x28, 0x0A, 0x1B, 0x2C};
            for (uint16_t tag = 1;; tag++) {
                AirAsk a = {};
                airHead(a.head, AIR_ASK, tag);
                a.pieces = AIR_BURST;
                std::strcpy(a.path, "/api/logs");
                sim::toMaster(MAC, (const uint8_t *)&a, AIR_ASK_HEAD + std::strlen(a.path) + 1);
                vTaskDelay(pdMS_TO_TICKS(4000));
            }
        }, "a_node", 4096, nullptr, 1, nullptr, 1);
    }
    const auto wall0 = std::chrono::steady_clock::now();
    const double sim0 = tNow();
    for (;;) {
        std::string r;
        {
            std::lock_guard<std::mutex> l(m);
            if (over) return;
            if (!asked.empty()) { r = std::move(asked.front()); asked.pop_front(); }
        }
        if (!r.empty()) {
            const size_t end = r.find("\r\n\r\n");
            const size_t n = end == std::string::npos ? r.size() : end + 4;
            auto c = phoneAsks(r.substr(0, n), r.substr(n));
            untilClosed(c, 120);
            std::printf("%zu\n", c->out.size());
            std::fwrite(c->out.data(), 1, c->out.size(), stdout);
            std::fflush(stdout);
            continue;
        }
        const double due = sim0 + std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
        if (tNow() < due) runUntil(std::min(due, tNow() + 0.25));
        else { std::this_thread::sleep_for(std::chrono::milliseconds(3)); loop(); }
    }
}

/* ───────────── the portal's API by radio: the node at home (AirApi.h) ───────────── */

/** The node's side of it, with the node's own client; its messages go over the
 *  simulated radio. */
struct AirNode : AirClient::Radio, AirClient::Taker {
    uint8_t mac[6] = {0x24, 0x6F, 0x28, 0x0A, 0x1B, 0x2C};
    AirClient client;
    std::string got;                               ///< The answer: bytes, or rows as in the file.
    uint8_t cols = 0, hz = 10;                     ///< Set for rows=1.
    bool bad = false;
    size_t pieces = 0;
    double s = 0;                                  ///< How long the last question took.
    AirNode() {
        sim::toStation = [this](const uint8_t *to, const uint8_t *d, size_t n) {
            if (!std::memcmp(to, mac, 6)) { pieces++; client.heard(d, (int)n, millis()); }
        };
    }
    ~AirNode() { sim::toStation = nullptr; }
    void send(const uint8_t *d, size_t n) override { sim::toMaster(mac, d, n); }
    bool take(const AirPiece &p, size_t len) override {
        if (!cols) { got.append((const char *)p.data, len); return true; }
        bad |= !AirRows::unpack(p.data, len, p.count, cols, hz, [&](uint32_t ms, const uint8_t *v) {
            const char t[4] = {(char)ms, (char)(ms >> 8), (char)(ms >> 16), (char)(ms >> 24)};
            got.append(t, 4).append((const char *)v, 4u * cols);
        });
        return !bad;
    }
    /** @return as HTTP has it; 0: no answer at all. */
    int ask(const char *path, uint8_t columns = 0) {
        got.clear();
        cols = columns;
        const double t0 = tNow();
        client.get(path, this, millis());
        while (client.busy()) { client.step(*this, millis()); loop(); }
        s = tNow() - t0;
        return client.state() == AirClient::State::Done ? 200 : client.state() == AirClient::State::Refused ? client.status() : 0;
    }
};

/** The same answer as over Wi-Fi, less what opens the owner's Wi-Fi or names the
 *  car; what moves between the two askings (counters, ages) is not compared. */
static bool sameAnswer(const std::string &air, const std::string &wifi, std::string &why, std::initializer_list<const char *> without = {}) {
    JsonDocument a, w;
    if (deserializeJson(a, air)) { why = "not JSON: " + air.substr(0, 60); return false; }
    deserializeJson(w, wifi);
    for (const char *k : without) w.remove(k);
    if (w["ident"].is<JsonObject>()) w["ident"].remove("vin");
    std::string keysA, keysW;
    for (JsonPairConst kv : a.as<JsonObjectConst>()) keysA += std::string(kv.key().c_str()) + " ";
    for (JsonPairConst kv : w.as<JsonObjectConst>()) keysW += std::string(kv.key().c_str()) + " ";
    why = keysA == keysW ? fmt("%zu bytes", air.size()) : keysA + "/ " + keysW;
    return keysA == keysW;
}

/** The node at home reads the portal's API over ESP-NOW: only the one the owner
 *  has allowed, only reading, the same answers, drives only with the car
 *  standing - and nothing goes out for anybody else. */
static void scAirApi() {
    const std::string cfg = readFixture("car_config_2026-12-23.json");
    simfs::files["/config.json"] = cfg;
    portalPostBeforeBoot(R"({"log_on":true,"log_hz":10,"log_ids":[268,269,272,273,4097,4110]})");
    wireAs(cfg);
    ecu.ssmMaxAddrs = 1; ecu.ssmSizeNrc = 0x12;
    WiFi.stations = 0;
    sim::speedOverride = [](double t) { return t < 40 ? 0.0 : 50.0; };
    AirNode node;
    boot();
    runUntil(20);
    std::string why;
    check(node.ask("/api/live") == 0 && !sim::unicasts, "not allowed: no answer, nothing sent", fmt("%.1f s, %llu messages", node.s, (unsigned long long)sim::unicasts));
    AirApiStatus st;
    airApiStatus(st);
    check(!std::strcmp(st.asking, "24:6F:28:0A:1B:2C") && !st.allowed && st.agoS < 3, "...but the portal says who asks", st.asking);
    check(!airApiBusy(), "...and it keeps nothing awake");

    check(portalPost(R"({"air_node":"24:6f:28:0a:1b"})") && !Cfg.airNode[0], "half an address is none");
    check(portalPost(R"({"air_node":"24:6f:28:0a:1b:2c"})") && Cfg.airNode[0], "allowed, in the settings", Cfg.airNode);
    int code = node.ask("/api/config");
    const Answer cfgWifi = ask("GET", "/api/config");
    check(code == 200 && sameAnswer(node.got, cfgWifi.body, why, {"ap_pass", "phone_key", "vin"}), "the settings, as the page gets them",
          why + fmt(" in %.2f s, %zu messages", node.s, node.pieces));
    check(node.got.find("ap_pass") == std::string::npos && node.got.find("JF1BM5LC2") == std::string::npos &&
              cfgWifi.body.find("ap_pass") != std::string::npos, "...without the Wi-Fi password and the car's number");
    for (const char *p : {"/api/live", "/api/bus", "/api/bus?e=1&m=258,269", "/api/evlog", "/api/codes", "/api/logs", "/api/computers",
                          "/api/biu", "/api/rawrec", "/api/update"}) {
        code = node.ask(p);
        check(code == 200 && sameAnswer(node.got, ask("GET", p).body, why) && node.got.find("JF1BM5LC2") == std::string::npos, p,
              why + fmt(", %.2f s", node.s));
    }
    const uint64_t requests = sim::transmitted.size();
    const uint32_t reboots = (uint32_t)simBugs();
    for (const char *p : {"/api/reboot", "/api/reset", "/api/logs/delete", "/", "/api/rawrec/file", "/api/nothing", "/config.json"})
        check(node.ask(p) == 404, "nothing but the reading pages", p);
    check(simBugs() == (int)reboots && sim::transmitted.size() >= requests, "...and none of it did anything");

    /* The drive it is recording, standing. */
    simfs::logsBlank = false;
    runUntil(30);
    code = node.ask("/api/log?f=00001.tlg");
    const std::string path = simfs::logKey("/log/00001.tlg");
    check(code == 200 && node.got.size() > 5000 && simfs::files[path].compare(0, node.got.size(), node.got) == 0, "a recording, byte for byte",
          fmt("%zu bytes in %.2f s", node.got.size(), node.s));
    const std::string bytes = node.got;
    node.pieces = 0;
    code = node.ask("/api/log?f=00001.tlg&rows=1", 6);
    const size_t head = 16 + 2 * 6;
    check(code == 200 && !node.bad && node.got.size() >= bytes.size() - head && node.got.compare(0, bytes.size() - head, bytes, head) == 0,
          "...and its rows packed: bit for bit the same", fmt("%zu rows in %zu messages, %.1f bytes a row of 28", node.got.size() / 28, node.pieces,
                                                             node.pieces * 232.0 / (node.got.size() / 28.0)));
    check(node.ask("/api/log?f=00077.tlg") == 404 && node.ask("/api/log?f=../config.json") == 404 && node.ask("/api/log") == 404, "no such recording: 404");

    /* On the road. */
    runUntil(50);
    check(node.ask("/api/log?f=00001.tlg&rows=1", 6) == 503, "the car moving: no recordings, 503");
    check(node.ask("/api/live") == 200, "...but the values, like any phone");

    /* It drives away in the middle of an answer. */
    sim::speedOverride = [](double) { return 0.0; };
    runUntil(56);
    node.client.get("/api/log?f=00001.tlg", &node, millis());
    node.client.step(node, millis());
    for (int i = 0; i < 4; i++) loop();
    sim::stationLoss = 1.0;
    const uint64_t before = sim::unicasts;
    runUntil(tNow() + 1);
    check(sim::unicasts - before <= 6, "out of reach: the master stops at once, the radio is the displays'", fmt("%llu more messages", (unsigned long long)(sim::unicasts - before)));
    runUntil(tNow() + 12);
    check(!airApiBusy() && driveLogDelete("00001.tlg"), "...and has let go of the recording");
    sim::stationLoss = 0;
    check(node.ask("/api/logs") == 200, "back in reach: it answers");
    check(portalPost(R"({"air_node":""})") && node.ask("/api/live") == 0, "taken off the settings: no more answers");
    commonChecks();
}

/** With a tenth and with a third of the messages lost, either way: slower, and
 *  not a byte different. */
static void scAirApiLossy() {
    storedConfig(R"({"log_on":true,"log_hz":10,"start_delay_s":0,"air_node":"24:6F:28:0A:1B:2C","log_ids":[268,269,272,273,261,262,263,4097]})");
    AirNode node;
    boot();
    runUntil(8);
    sim::speedOverride = [](double t) { return t < 200 ? 30 + 20 * std::sin(t / 5) : 0.0; };
    runUntil(210);
    const std::string path = simfs::logKey("/log/00001.tlg");
    int code = node.ask("/api/log?f=00001.tlg");
    const std::string bytes = node.got;
    check(code == 200 && bytes.size() > 60000, "a recording of three minutes", fmt("%zu bytes, %.2f s", bytes.size(), node.s));
    for (double loss : {0.0, 0.1, 0.33}) {
        sim::stationLoss = loss;
        node.pieces = 0;
        code = node.ask("/api/log?f=00001.tlg&rows=1", 8);
        const size_t head = 16 + 2 * 8;
        check(code == 200 && !node.bad && node.got.size() >= bytes.size() - head && node.got.compare(0, bytes.size() - head, bytes, head) == 0,
              loss == 0 ? "every message through" : loss < 0.2 ? "one in ten lost, either way" : "one in three lost",
              fmt("%zu rows, %zu messages, %.2f s", node.got.size() / 36, node.pieces, node.s));
        code = node.ask("/api/config");
        JsonDocument d;
        check(code == 200 && !deserializeJson(d, node.got) && d["pids"].size() > 5, "...and the settings whole", fmt("%zu bytes, %.2f s", node.got.size(), node.s));
    }
    sim::stationLoss = 0;
    sim::speedOverride = nullptr;
    commonChecks();
}

/** The whole node at home (nodes/home-assistant, its own code) and the car
 *  driving off, round the block and back: the drive is in the node's book,
 *  as far, as long and when it was. */
static double homeSpeed(double t) {                    // out at 40 s, back at 400
    if (t < 40 || t > 400) return 0;
    return t < 50 ? (t - 40) * 5 : t > 390 ? (400 - t) * 5 : 50;
}
static void scAirHome() {
    storedConfig(R"({"log_on":true,"log_hz":10,"start_delay_s":0,"log_ids":[268,269,272,261,4110,4108,4109],"signals":[
      {"name":"Speed","can_id":594,"start":23,"len":16,"be":true,"signed":false,"scale":0.05625,"offset":0,"metric":269,"mode":1},
      {"name":"Knock sum","can_id":212,"start":48,"len":8,"be":false,"signed":false,"scale":1,"offset":0,"metric":12307,"mode":1},
      {"name":"Yaw","can_id":212,"start":0,"len":16,"be":false,"signed":true,"scale":0.01,"offset":0,"metric":4110,"mode":1},
      {"name":"Lat G","can_id":212,"start":16,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4108,"mode":1},
      {"name":"Lon G","can_id":212,"start":32,"len":16,"be":false,"signed":true,"scale":0.001,"offset":0,"metric":4109,"mode":1}]})");
    sim::speedOverride = homeSpeed;
    vdc.enabled = true;
    static const uint8_t MAC[6] = {0x24, 0x6F, 0x28, 0x0A, 0x1B, 0x2C};
    static bool inReach;
    inReach = true;
    const int64_t NOON = 1798113600;                   // 2026-12-24 12:00 UTC
    airhome::begin(NOON, [](const uint8_t *d, size_t n) { if (inReach) sim::toMaster(MAC, d, n); });
    sim::toStation = [](const uint8_t *to, const uint8_t *d, size_t n) {
        if (inReach && ((to[0] & 1) || !std::memcmp(to, MAC, 6))) airhome::heard(d, n, millis());
    };
    boot();
    auto until = [](double t) {
        double next = 0;
        while (tNow() < t) {
            loop();
            if (airhome::busy() || tNow() >= next) { airhome::step(millis()); next = tNow() + 0.05; }
        }
    };
    until(45);
    check(airhome::values() > 30 && airhome::told().count("cartelem/car/speed"), "the car at home, its engine running: all it says is heard",
          fmt("%d values, %zu topics told Home Assistant", airhome::values(), airhome::told().size()));
    inReach = false;                                   // round the corner
    for (int i = 0; i < 34; i++) {
        vdc.yawDegS = i % 8 == 3 ? 9 : 0;              // a left turn every 80 s: round the block
        until(50 + i * 10);
    }
    inReach = true;
    vdc.yawDegS = 0;
    until(420);
    check(airhome::drives().empty(), "back, the engine running still: no drive yet");
    carOff();
    until(445);
    check(airhome::drives().empty() && !airhome::allowed(), "off: it asks, and is not let", airhome::says());
    check(portalPost(R"({"air_node":"24:6F:28:0A:1B:2C"})"), "the owner allows it on the master's page");
    until(520);
    const auto d = airhome::drives();
    double km = 0;
    for (double t = 0; t < 420; t += 0.01) km += homeSpeed(t) / 3600 * 0.01;
    check(d.size() == 1 && std::fabs(d[0].km - km) < 0.03, "the drive is in its book, the whole way", d.empty() ? airhome::says() : fmt("%.2f km of %.2f", d[0].km, km));
    if (d.empty()) return;
    check(std::fabs((double)(d[0].started - NOON) - s_t0 / 1e6) < 6 && std::fabs((double)(d[0].ended - d[0].started) - 424) < 6, "...when it was",
          fmt("%lld s to %lld s", (long long)(d[0].started - NOON), (long long)(d[0].ended - NOON)));
    check(d[0].topKmh > 49.5 && d[0].topKmh < 50.6 && d[0].litres > 0.05 && airhome::track() > 100, "...how fast, what it burned, which way",
          fmt("%.1f km/h, %.2f L, %zu points", d[0].topKmh, d[0].litres, airhome::track()));
    const auto &t = airhome::told();
    auto said = [&](const char *k) { const auto it = t.find(k); return it == t.end() ? std::string("-") : it->second; };
    check(said("cartelem/car/drive_picture").find("<path") != std::string::npos && said("cartelem/car/drives/attributes").find("\"km\":") != std::string::npos,
          "Home Assistant has its picture and the list", said("cartelem/car/drives/attributes").substr(0, 90));
    check(said("cartelem/car/status") == "Parked" && said("cartelem/car/drive_distance").substr(0, 1) == fmt("%.1f", km).substr(0, 1),
          "...and says where the car is", said("cartelem/car/status") + ", " + said("cartelem/car/drive_distance") + " km");
    check(said("homeassistant/sensor/car/extra_3013/config").find("Knock sum") != std::string::npos, "...and what its own values are called");
    const uint64_t n = sim::unicasts;
    until(700);
    check(sim::unicasts == n, "then nothing more is asked");
    sim::toStation = nullptr;
    commonChecks();
}

/* ───────────── the phone in the car: the recorder's stream as it is recorded (PhoneLink.h) ───────────── */

/** The phone's side of it: what the app does, and what it must not. */
struct ShakePhone {
    std::shared_ptr<sim::Phone> line;
    size_t at = 0;                       ///< Of line->out, read up to here.
    std::string random, firmware;
    uint8_t version = 0;
    uint32_t boot = 0;
    bool in = false, refused = false;
    std::vector<std::pair<uint64_t, uint64_t>> gone;
    std::vector<uint8_t> file;           ///< A recording: a header, then the pages.
    uint64_t first = 0, next = 0, pages = 0;
    int jumps = 0, statuses = 0, unknown = 0;
    std::string status;

    ShakePhone() { file.assign(4096, 0xFF); std::memcpy(file.data(), "CANREC1\0\3\0\0\1\0\x10\0\0", 16); file[64] = 0; }
    static std::string msg(char type, const std::string &body = "") {
        return std::string(1, type) + (char)(body.size() & 255) + (char)(body.size() >> 8) + body;
    }
    static std::string num(uint64_t v, int n) { std::string s; for (int i = 0; i < n; i++) s += (char)(v >> 8 * i); return s; }
    static uint64_t un(const std::string &s, size_t p, int n) { uint64_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | (uint8_t)s[p + (size_t)i]; return v; }
    void connect(double outBytesPerS = 0) {
        line = std::make_shared<sim::Phone>();
        line->outBytesPerS = outBytesPerS;
        at = 0;
        in = false;
        random.clear();
        sim::phoneConnect(line);
    }
    void read() {
        const std::string &o = line->out;
        while (o.size() - at >= 3 && o.size() - at >= 3 + un(o, at + 1, 2)) {
            const char type = o[at];
            const std::string b = o.substr(at + 3, un(o, at + 1, 2));
            at += 3 + b.size();
            switch (type) {
                case 'H': version = (uint8_t)b[0]; random = b.substr(1, 16); boot = (uint32_t)un(b, 17, 4); firmware = b.substr(21); break;
                case 'O': in = true; break;
                case 'N': refused = true; break;
                case 'P': {
                    const uint64_t place = un(b, 0, 8);
                    if (!pages) first = place;
                    else if (place != next) jumps++;
                    next = place + 256;
                    pages++;
                    file.insert(file.end(), b.begin() + 8, b.end());
                    break;
                }
                case 'G': gone.push_back({un(b, 0, 8), un(b, 8, 8)}); if (pages) next = un(b, 8, 8); break;
                case 'I': status = b; statuses++; break;
                default: unknown++;
            }
        }
    }
    /** Connected and let in with @p key. */
    bool open(const char *key, double outBytesPerS = 0) {
        connect(outBytesPerS);
        for (double u = tNow() + 3; tNow() < u && random.empty(); runUntil(tNow() + 0.02)) read();
        line->send(msg('A', sim::hmacSha256(key, random)));
        for (double u = tNow() + 1; tNow() < u && !in && !line->closed; runUntil(tNow() + 0.02)) read();
        return in;
    }
    void start(uint64_t from = UINT64_MAX) { line->send(msg('S', num(from, 8) + "session")); }
    void run(double s) { for (double u = tNow() + s; tNow() < u;) { runUntil(std::min(u, tNow() + 0.25)); if (line) read(); } }
};
static constexpr const char *PHONE_CFG = R"({"phone_link":true,"phone_key":"abcd2345"})";

/** Off, as every master is until its owner switches it on: nothing listens. */
static void scPhoneOff() {
    sim::psramBytes = 4u << 20;
    storedConfig(R"({"bb_on":true})");
    boot();
    runUntil(5);
    PhoneStatus st;
    phoneLinkStatus(st);
    check(!Cfg.phoneLink && !Cfg.phoneKey[0] && Cfg.markerPin == -1, "a settings file without the keys: off, no key, no button");
    check(!st.on && !st.why[0] && sim::netSockets == 0, "nothing listens", fmt("%d sockets", sim::netSockets));
    StackView v[16];
    bool task = false;
    for (size_t i = 0, n = masterStacks(v, 16); i < n; i++) task |= !std::strcmp(v[i].name, "phone");
    check(!task, "no task of it");
    commonChecks();
}

/**
 * The stream: from the sector in hand on, in order, the very bytes the black
 * box has - and that recording reads back whole: every frame of the bus, the
 * master's own, the phone's marker where it was set.
 */
static void scPhoneStream() {
    sim::psramBytes = 4u << 20;
    sim::keepDelivered = true;
    storedConfig(PHONE_CFG);
    boot();
    runUntil(20);
    ShakePhone p;
    check(p.open("abcd2345"), "let in with its key");
    check(p.version == PHONE_VERSION && p.firmware == "host" && p.boot, "greeted: the version, the firmware, this boot",
          fmt("v%u %s %08x", p.version, p.firmware.c_str(), p.boot));
    p.run(3);
    check(p.pages == 0 && p.statuses >= 3, "nothing but its status until it asks", fmt("%llu pages, %d", (unsigned long long)p.pages, p.statuses));
    const double t0 = tNow();
    p.start();
    p.run(20);
    p.line->send(ShakePhone::msg('M', ShakePhone::num(7, 2)));
    p.run(20);
    PhoneStatus st;
    phoneLinkStatus(st);
    check(st.on && st.in && st.recording && st.markers == 1 && st.behindKb <= 1, "the master says so", fmt("%u KB behind", st.behindKb));
    const double s = tNow() - t0;
    check(p.jumps == 0 && p.gone.empty() && p.unknown == 0 && p.first % 4096 == 0, "every page, in order, from a sync on",
          fmt("%llu pages in %.0f s, %d jumps", (unsigned long long)p.pages, s, p.jumps));
    check(p.statuses >= 41 && p.statuses <= 46, "its status every second", fmt("%d in 43 s", p.statuses));
    const uint64_t lo = ShakePhone::un(p.status, 0, 8), hi = ShakePhone::un(p.status, 8, 8);
    const int perS = (int)ShakePhone::un(p.status, 26, 2);
    check(p.status.size() == 33 && lo < p.first && hi >= p.next - 512 && hi <= p.next && perS > 500 && ShakePhone::un(p.status, 20, 2) == 1 && p.status[32] == 0,
          "...what is kept, frames a second, the markers", fmt("%d frames/s", perS));
    // The same bytes as the black box's own download.
    const std::vector<uint8_t> own = readAll(rawRecBbSize, rawRecBbRead);
    uint64_t from = 0;
    { RawRecLive l; rawRecLive(l); from = l.hi - (own.size() - 4096); }
    size_t same = 0, other = 0;
    for (uint64_t a = std::max(from, p.first); a + 256 <= p.next; a += 256)
        (std::memcmp(&own[4096 + (size_t)(a - from)], &p.file[4096 + (size_t)(a - p.first)], 256) ? other : same)++;
    check(same > 500 && !other, "to the byte what the portal's download has", fmt("%zu pages the same, %zu not", same, other));
    const RecDecoded r = decodeRec(p.file);
    int marks = 0, begins = 0;
    for (const auto &e : r.events) { marks += e[0] == PHONE_EV_MARKER && e[1] == 7; begins += e[0] == PHONE_EV_SESSION && e[1] == 1; }
    check(r.err.empty() && marks == 1 && begins == 1, "the marker and the recording's start are in it, once",
          r.err.empty() ? fmt("%zu frames, %d, %d", r.frames.size(), marks, begins) : r.err);
    const RxMatch m = rxAgainstDelivered(r, r.frames.empty() ? 0 : tOf(r.frames.back().tUs));
    check(m.n > 15000 && !m.bad && !m.missing, "every frame the bus had, in order, to the byte",
          fmt("%zu frames, %zu different, %zu missing", m.n, m.bad, m.missing));
    p.line->send(ShakePhone::msg('E'));
    p.run(1);
    const uint64_t had = p.pages;
    p.run(5);
    phoneLinkStatus(st);
    check(p.pages == had && !st.recording && st.in, "it says the end: no more pages, still connected");
    p.line->close();
    p.run(2);
    phoneLinkStatus(st);
    check(!st.in && p.line->closed && sim::netSockets == 2, "gone: its socket is closed", fmt("%d open", sim::netSockets));
    commonChecks();
}

/** Who has not the key gets nothing: no page, no time, nobody in for a second. */
static void scPhoneWrongKey() {
    sim::psramBytes = 4u << 20;
    storedConfig(PHONE_CFG);
    boot();
    runUntil(10);
    const std::string ask = std::string("T") + std::string(12, '\x11');
    ShakePhone p, q;
    check(!p.open("abcd2346") && p.line->closed, "a wrong key: hung up");
    p.read();
    check(p.refused, "and told that it is the key");
    check(!p.random.empty() && !p.in && p.pages == 0, "nothing but the greeting", fmt("%zu bytes", p.line->out.size()));
    q.connect();
    q.run(0.3);
    check(q.line->closed && q.random.empty(), "nobody for a second after it: no quick guessing");
    q.run(1.5);
    sim::phoneAsksTime(q.line->ip, ask);
    q.run(0.5);
    check(sim::udpSent.empty(), "the time is not told either");
    check(q.open("abcd2345"), "the right one, a second later");
    check(q.random != p.random, "greeted with other random bytes");
    // A page is not to be had without the answer, whatever is asked first.
    ShakePhone r;
    r.connect();
    r.run(0.2);
    r.line->send(ShakePhone::msg('S', ShakePhone::num(0, 8)));
    r.run(1);
    check(r.line->closed && r.pages == 0, "asked before the key: hung up");
    ShakePhone s;
    s.connect();
    s.run(4);
    check(s.line->closed && !s.refused && !r.refused, "silent: hung up after 3 s, and not told it was the key", fmt("%.1f s", (double)s.line->closedUs / 1e6));
    q.start();
    q.run(3);
    check(q.pages > 30 && !q.line->closed, "the phone that is in has not noticed", fmt("%llu pages", (unsigned long long)q.pages));
    PhoneStatus st;
    phoneLinkStatus(st);
    check(st.refused == 1, "a wrong key is counted", fmt("%u", st.refused));
    commonChecks();
}

/**
 * Out of range in the middle of a recording. The phone is back before the
 * master knows it was gone, goes on from the page it had last, and nothing is
 * missing. Gone longer than the black box is long: told what is gone, and on
 * from there.
 */
static void scPhoneDropout() {
    sim::psramBytes = 4u << 20;
    storedConfig(PHONE_CFG);
    boot();
    runUntil(15);
    ShakePhone p;
    check(p.open("abcd2345"), "in");
    p.start();
    p.run(10);
    p.line->goneUs = simrtos::nowUs();
    auto old = p.line;
    const uint64_t next = p.next;
    p.run(6);
    check(!old->closed, "out of range: the master does not know yet");
    check(p.open("abcd2345"), "back: let in beside it");
    check(old->closed, "...and the old connection is dropped for it");
    p.start(next);
    p.run(10);
    check(p.jumps == 0 && p.gone.empty() && p.next > next + 60000, "it goes on where it was: not a page missing",
          fmt("%d jumps, %llu pages", p.jumps, (unsigned long long)p.pages));
    RecDecoded r = decodeRec(p.file);
    check(r.err.empty() && r.lostBuf == 0, "and it reads back in one", r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);

    p.line->goneUs = simrtos::nowUs();
    old = p.line;
    const uint64_t before = p.next;
    p.run(30);
    check(old->closed, "gone for good: noticed by the keep-alive", fmt("after %.0f s", (double)(old->closedUs - old->goneUs) / 1e6));
    PhoneStatus st;
    phoneLinkStatus(st);
    check(!st.in && !st.recording, "...and nobody is recording any more");
    for (RawRecLive l = {}; l.lo <= before + 4096 && tNow() < 3000; rawRecLive(l)) p.run(5);     // the whole ring over
    check(p.open("abcd2345"), "back after the black box went round");
    p.start(before);
    p.run(20);
    check(p.gone.size() == 1 && p.gone[0].first == before && p.gone[0].second % 4096 == 0, "told what is gone",
          p.gone.empty() ? "nothing" : fmt("%llu KB", (unsigned long long)(p.gone[0].second - p.gone[0].first) / 1024));
    check(p.jumps == 0, "then every page from there on");
    commonChecks();
}

/** A phone too slow for the bus: it falls behind, is told what it lost, and the
 *  master goes on as if it were not there. */
static void scPhoneSlow() {
    sim::psramBytes = 4u << 20;
    storedConfig(R"({"phone_link":true,"phone_key":"abcd2345","bb_on":true})");
    boot();
    runUntil(15);
    MasterStats a, b;
    masterGetStats(a);
    runUntil(25);
    masterGetStats(b);
    const double asked = b.canTx - a.canTx, heard = b.canRx - a.canRx;
    ShakePhone p;
    check(p.open("abcd2345", 2000), "in, taking 2 KB a second");
    p.start();
    p.run(5);
    masterGetStats(a);
    p.run(10);
    masterGetStats(b);
    check(std::fabs((b.canTx - a.canTx) / asked - 1) < 0.05 && std::fabs((b.canRx - a.canRx) / heard - 1) < 0.02,
          "the car is asked and heard as before", fmt("%u requests, %.0f before", b.canTx - a.canTx, asked));
    p.run(60);
    PhoneStatus st;
    phoneLinkStatus(st);
    check(st.behindKb > 50 && p.jumps == 0 && p.gone.empty() && !p.line->closed, "it falls behind, every page still in order",
          fmt("%u KB behind", st.behindKb));
    p.line->outBytesPerS = 1000000;
    p.run(20);
    phoneLinkStatus(st);
    check(st.behindKb <= 1 && p.jumps == 0 && p.gone.empty(), "faster again: caught up, nothing lost", fmt("%u KB behind", st.behindKb));
    // Not a byte taken any more, though it is there.
    p.line->outBytesPerS = 1e-6;
    const double t0 = tNow();
    p.run(40);
    check(p.line->closed && (double)p.line->closedUs / 1e6 - t0 < 25, "it takes nothing any more: hung up",
          fmt("after %.0f s", (double)p.line->closedUs / 1e6 - t0));
    commonChecks();
}

/** What the recorder's clock reads, to the microsecond, and only to the phone that is in. */
static void scPhoneTime() {
    sim::psramBytes = 4u << 20;
    storedConfig(PHONE_CFG);
    boot();
    runUntil(10);
    ShakePhone p;
    check(p.open("abcd2345"), "in");
    p.start();
    int good = 0, n = 0;
    for (int i = 0; i < 40; i++) {
        sim::udpSent.clear();
        const uint64_t t1 = 0x1122334455667788ull + (uint64_t)i, due = simrtos::nowUs() + 700;
        sim::phoneAsksTime(p.line->ip, "T" + ShakePhone::num(0, 4) + ShakePhone::num(t1, 8), 700);
        p.run(0.1 + 0.007 * i);
        for (const auto &d : sim::udpSent) {
            n++;
            const uint64_t t2 = ShakePhone::un(d.bytes, 13, 8), t3 = ShakePhone::un(d.bytes, 21, 8);
            good += d.bytes.size() == 29 && d.bytes[0] == 'T' && ShakePhone::un(d.bytes, 1, 4) == p.boot && ShakePhone::un(d.bytes, 5, 8) == t1 &&
                    t2 >= due && t2 <= due + 100 && t3 >= t2 && t3 <= d.atUs;
        }
    }
    check(n == 40 && good == 40, "forty questions, each answered with when it came and when the answer went", fmt("%d answers, %d right", n, good));
    sim::udpSent.clear();
    sim::phoneAsksTime(p.line->ip + 0x01000000, "T" + std::string(12, '\1'));
    sim::phoneAsksTime(p.line->ip, "T1234");
    sim::phoneAsksTime(p.line->ip, std::string(200, 'x'));
    p.run(1);
    check(sim::udpSent.empty(), "not to another phone, nor to what is no question");
    commonChecks();
}

/** The check-engine light during a recording: the stream goes on, and the black
 *  box is held for it once the phone is done - then saved and rolling again. */
static void scPhoneHold() {
    storedConfig(R"({"phone_link":true,"phone_key":"abcd2345","log_on":true,"log_hz":10,"log_ids":[268,269]})");
    sim::psramBytes = 4u << 20;
    s_bbStopAt = 1e9;
    sim::speedOverride = [](double t) { return t < s_bbStopAt ? 40.0 : 0.0; };
    boot();
    runUntil(60);
    ShakePhone p;
    check(p.open("abcd2345"), "in");
    p.start();
    p.run(5);
    ecu.ecmMilOn = true;
    RawRecStatus st;
    for (double u = tNow() + 30; tNow() < u; p.run(0.5)) { rawRecStatus(st); if (st.bbState == BB_WINDOW) break; }
    check(st.bbState == BB_WINDOW, "the lamp came on");
    const uint64_t had = p.pages;
    p.run(90);
    rawRecStatus(st);
    check(p.pages - had > 90 * 15 && p.jumps == 0 && !(p.status.back() & PHONE_HELD), "a minute later the stream still runs",
          fmt("%llu pages in 90 s", (unsigned long long)(p.pages - had)));
    check(st.bbState == BB_WINDOW, "the black box waits");
    p.line->send(ShakePhone::msg('E'));
    p.run(2);
    rawRecStatus(st);
    check(st.bbState == BB_HELD, "the phone is done: held");
    check((p.status.back() & PHONE_HELD) != 0, "...which the phone is told");
    s_bbStopAt = tNow();
    for (double u = tNow() + 60; tNow() < u; p.run(0.5)) { rawRecStatus(st); if (st.bbState == BB_ROLLING) break; }
    check(st.bbState == BB_ROLLING && simfs::files.count(simfs::logKey(BB_FILE)), "standing: saved, and rolling again", st.bbNote);
    commonChecks();
}

/** The button on marker_pin: one press, one marker, however it bounces; and
 *  only on a pin that is free. */
static void scPhoneButton() {
    sim::psramBytes = 4u << 20;
    storedConfig(R"({"phone_link":true,"phone_key":"abcd2345","marker_pin":14})");
    boot();
    runUntil(15);
    check(Cfg.markerPin == 14, "on GPIO 14");
    ShakePhone p;
    check(p.open("abcd2345"), "in");
    p.start();
    p.run(2);
    sim::setPinLevel(14, 0); p.run(0.02); sim::setPinLevel(14, 1); p.run(1);           // a spike
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 4; k++) { sim::setPinLevel(14, k & 1); p.run(0.004); }    // it bounces
        sim::setPinLevel(14, 0); p.run(0.4);
        sim::setPinLevel(14, 1); p.run(1);
    }
    p.run(3);
    const RecDecoded r = decodeRec(p.file);
    std::string got;
    for (const auto &e : r.events) if (e[0] == PHONE_EV_BUTTON) got += fmt("%u ", e[1]);
    check(got == "1 2 3 ", "three presses, three markers in the stream", got);
    auto pin = [](const char *json) {
        JsonDocument d;
        deserializeJson(d, json);
        Cfg.fromJson(d.as<JsonVariantConst>());
        return (int)Cfg.markerPin;
    };
    check(pin(R"({"marker_pin":5})") == 14 && pin(R"({"marker_pin":33})") == 14 && pin(R"({"marker_pin":0})") == 14,
          "not the CAN pair's, the PSRAM's or BOOT's");
    check(pin(R"({"marker_pin":21})") == 21 && pin(R"({"elm_rx":21})") == -1, "another module given its pin: no button there");
    check(pin(R"({"marker_pin":-1})") == -1, "-1: none");
    Cfg.phoneKey[0] = '\0';
    pin(R"({"phone_link":true})");
    const std::string made = Cfg.phoneKey;
    check(made.size() == 10, "switched on without a key: one is made up", made);
    pin(R"({"phone_key":"short"})");
    pin(R"({"phone_key":"has a space in it"})");
    check(made == Cfg.phoneKey, "a key of 5, or with a space, is not taken");
    pin(R"({"phone_key":"Q7mmmmmm"})");
    check(!std::strcmp(Cfg.phoneKey, "Q7mmmmmm"), "eight letters and digits are");
    commonChecks("config:");
}

/** No black box, no stream: said, not silent. Nor without the master's Wi-Fi. */
static void scPhoneNoBox() {
    sim::psramBytes = 0;                           // (--psram gives every scenario some)
    storedConfig(PHONE_CFG);
    boot();
    runUntil(10);
    ShakePhone p;
    check(p.open("abcd2345"), "in");
    p.start();
    p.run(5);
    check(p.pages == 0 && p.gone.empty() && p.status.size() == 33 && (p.status[32] & PHONE_NO_BOX), "no black box here: the status says so",
          fmt("flags %d", p.status.empty() ? -1 : p.status.back()));
    commonChecks();
}

/** Whatever comes on its port: garbage, half messages, many connections. The
 *  car is asked and heard as before, and the right phone still gets in. */
static void scFuzzPhone() {
    sim::psramBytes = 4u << 20;
    storedConfig(PHONE_CFG);
    boot();
    runUntil(10);
    std::vector<std::shared_ptr<sim::Phone>> all;
    int let = 0;
    for (int i = 0; i < 400; i++) {
        ShakePhone p;
        const bool known = rnd(3) == 0;
        if (known) let += p.open("abcd2345");
        else { p.connect(rnd(3) ? 0 : rnd(3000)); p.run(0.05); }
        for (uint32_t k = rnd(8); k; k--) {
            std::string m;
            switch (rnd(6)) {
                case 0: m = rndBytes(rnd(400)); break;
                case 1: m = ShakePhone::msg("ASMEIPOGH"[rnd(9)], rndBytes(rnd(120))); break;
                case 2: m = ShakePhone::msg('S', ShakePhone::num(rnd(2) ? rnd(1u << 22) : ((uint64_t)rnd(~0u) << 32 | rnd(~0u)), 8)); break;
                case 3: m = ShakePhone::msg('M', rndBytes(rnd(4))); break;
                case 4: m = ShakePhone::msg("SX"[rnd(2)], rndBytes(rnd(5000))); break;
                default: m = ShakePhone::msg('S', ShakePhone::num(UINT64_MAX, 8)) + ShakePhone::msg('I') + ShakePhone::msg('E'); break;
            }
            if (rnd(4) == 0) m.resize(rnd((uint32_t)m.size() + 1));
            while (!m.empty()) { const size_t n = 1 + rnd((uint32_t)m.size()); p.line->send(m.substr(0, n), rnd(20000)); m.erase(0, n); }
            if (rnd(3) == 0) sim::phoneAsksTime(rnd(2) ? p.line->ip : rnd(~0u), rnd(2) ? "T" + rndBytes(12) : rndBytes(rnd(60)));
            p.run(rnd(100) / 1000.0);
        }
        if (rnd(3)) p.line->close(); else if (rnd(2)) p.line->goneUs = simrtos::nowUs();
        all.push_back(p.line);
    }
    runUntil(tNow() + 40);
    ShakePhone p;
    check(let > 60, "a phone with the key was let in now and again", fmt("%d of 400", let));
    check(sim::netSockets <= 4, "no connection left open for good", fmt("%d sockets", sim::netSockets));
    check(p.open("abcd2345"), "the right phone still gets in");
    p.start();
    p.run(20);
    const RecDecoded r = decodeRec(p.file);
    check(p.jumps == 0 && r.err.empty() && r.frames.size() > 10000, "...and has the stream", r.err.empty() ? fmt("%zu frames", r.frames.size()) : r.err);
    commonChecks("phone:");
}

/**
 * The phone link for a real phone (phone_live.py; not a test): this computer's
 * own sockets, the simulated car driving in step with the clock on the wall.
 */
static void scPhoneServe() {
    sim::psramBytes = 8u << 20;
    sim::netReal = true;
    const char *key = std::getenv("PHONE_KEY");
    const std::string cfg = readFixture("car_config_2026-12-23.json");
    if (!cfg.empty()) { simfs::files["/config.json"] = cfg; wireAs(cfg); }
    WiFi.stations = 1;
    if (cfg.empty()) storedConfig("{}");
    std::string &f = simfs::files["/config.json"];
    f.insert(f.find('{') + 1, fmt("\"phone_link\":true,\"phone_key\":\"%s\"%s", key ? key : "abcd2345", f.size() > 4 ? "," : ""));
    boot();
    const auto wall0 = std::chrono::steady_clock::now();
    const double sim0 = tNow();
    for (int shown = 0;;) {
        const double due = sim0 + std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
        if (tNow() < due) runUntil(std::min(due, tNow() + 0.02));
        else { std::this_thread::sleep_for(std::chrono::milliseconds(1)); loop(); }
        if ((int)(tNow() / 5) > shown) {
            shown = (int)(tNow() / 5);
            PhoneStatus st;
            phoneLinkStatus(st);
            std::printf("%.0f s: %s, %u KB sent, %u KB behind, %u markers, %u refused\n", tNow(),
                        st.recording ? "recording" : st.in ? "a phone is in" : st.on ? "listening" : st.why, st.sentKb, st.behindKb, st.markers, st.refused);
            std::fflush(stdout);
        }
    }
}

static const Scenario SCENARIOS[] = {
    {"auto", scAuto, 0}, {"silent", scSilent, 0}, {"mode_switch", scModeSwitch, 0},
    {"guard", scGuard, 0}, {"guard_off", scGuardOff, 0}, {"idle_errors", scIdleErrors, 0},
    {"bus_off", scBusOff, 0}, {"ssm_bad_address", scSsmBadAddress, 0},
    {"ssm_size_limit", scSsmSizeLimit, 0}, {"obd_functional", scObdFunctional, 0},
    {"obd_29bit_car", scObd29Car, 0}, {"obd_29bit_set", scObd29Set, 0},
    {"obd_11bit_no_29", scObd11NoTry29, 0}, {"other_make_ssm_refused", scOtherMakeSsmRefused, 0},
    {"no_vin_ssm_silent", scNoVinSsmSilent, 0}, {"subaru_ssm_keeps_trying", scSubaruSsmKeepsTrying, 0},
    {"bitrate_find_250", scBitrateFind250, 0}, {"bitrate_remembered", scBitrateRemembered, 0},
    {"bitrate_moved_car", scBitrateMovedCar, 0}, {"bitrate_old_file", scBitrateOldFile, 0},
    {"bitrate_new_master", scBitrateNewMaster, 0},
    {"fork_owner_defaults", scForkOwnerDefaults, 0}, {"fork_subaru", scForkSubaru, 0},
    {"fork_generic_on_subaru", scForkGenericOnSubaru, 0},
    {"gateway_off_means_off", scGatewayOffMeansOff, 0}, {"gateway_by_voltage", scGatewayByVoltage, 0},
    {"gateway_timer_wake_off", scGatewayTimerWakeOff, 0}, {"gateway_timer_wake_running", scGatewayTimerWakeRunning, 0},
    {"gateway_switched_supply", scGatewaySwitchedSupply, 0}, {"quiet_port_rules", scQuietPortRules, 0},
    {"chip_kline_car", scChipKLineCar, 0}, {"chip_j1850_search", scChipJ1850Search, 0},
    {"kline_iso9141", scKlineIso9141, 0}, {"kline_kwp_fast", scKlineKwpFast, 0},
    {"kline_kwp_slow", scKlineKwpSlow, 0}, {"kline_rules", scKlineRules, 0},
    {"kline_car_off", scKlineCarOff, 0}, {"kline_j1850_refused", scKlineJ1850Refused, 0},
    {"chip_can_car", scChipCanCar, 0}, {"chip_absent", scChipAbsent, 0}, {"chip_car_off", scChipCarOff, 0},
    {"chip_rules", scChipRules, 0}, {"gateway_settle_wait", scGatewaySettleWait, 0},
    {"obd_drops", scObdDrops, 0}, {"config_migration", scConfigMigration, 0},
    {"config_faults", scConfigFaults, 0}, {"config_tmp_only", scConfigTmpOnly, 0},
    {"config_mount_glitch", scConfigMountGlitch, 0}, {"config_unreadable", scConfigUnreadable, 0},
    {"autosave_standstill", scAutosaveStandstill, 0}, {"config_save_out_of_memory", scConfigSaveOutOfMemory, 0},
    {"config_upload_file", scConfigUploadFile, 0},
    {"config_doc_snapshot", scConfigDocSnapshot, 0},
    {"learner_sizes_last", scLearnerSizesLast, 0}, {"config_first_mount", scConfigFirstMount, 0},
    {"sleep", scSleep, 0}, {"clock_wrap", scClockWrap, 0}, {"both", scBoth, 0},
    {"obd_only", scObdOnly, 0}, {"ecu_off", scEcuOff, 0}, {"ssm_stmin", scSsmStmin, 0},
    {"ssm_stmin_reserved", scSsmStminReserved, 0}, {"ssm_cut", scSsmCut, 0}, {"ssm_dead", scSsmDead, 0},
    {"portal_actions", scPortalActions, 0}, {"census_full", scCensusFull, 0},
    {"census_rows", scCensusRows, 0}, {"verify_carry", scVerifyCarry, 0}, {"stack_watch", scStackWatch, 0}, {"rx_flood", scRxFlood, 0},
    {"timing_250", scTiming250, 0}, {"timing_125", scTiming125, 0}, {"timing_500", scTiming500, 0},
    {"timing_1m", scTiming1M, 0}, {"sleep_held", scSleepHeld, 0},
    {"settle", scSettle, 0}, {"settle_restart", scSettleRestart, 0}, {"settle_portal", scSettlePortal, 0},
    {"device_config", scDeviceConfig, 0},
    {"tcm_p1718", scTcmP1718, 0}, {"tcm_p1718_optout", scTcmP1718Optout, 0},
    {"rx_guard_trickle", scRxGuardTrickle, 0}, {"rx_guard_moderate", scRxGuardModerate, 0},
    {"rx_guard_prompt", scRxGuardPrompt, 0},
    {"lom_erratum_silent", scLomErratumSilent, 0}, {"lom_erratum_drive", scLomErratumDrive, 0},
    {"normal_confinement", scNormalConfinement, 0},
    {"lom_rec_drift", scLomRecDrift, 0}, {"passive_marginal", scPassiveMarginal, 0},
    {"lom_tec_hold", scLomTecHold, 0}, {"lom_tec_drain", scLomTecDrain, 0},
    {"lom_counters_real", scLomCountersReal, 0}, {"rx_odd_frames", scRxOddFrames, 0},
    {"passive_off", scPassiveOff, 0}, {"passive_busoff", scPassiveBusOff, 0},
    {"error_frames_never", scErrorFramesNever, 0}, {"passive_tec_verified", scPassiveTecVerified, 0}, {"bus_defaults", scBusDefaults, 0},
    {"link_misses", scLinkMisses, 0}, {"link_radio", scLinkRadio, 0},
    {"no_driver_retry", scNoDriverRetry, 0}, {"tec_write_not_ours", scTecWriteNotOurs, 0},
    {"link_bursts", scLinkBursts, 0}, {"timing_default", scTimingDefault, 0},
    {"portal_ap_safe", scPortalApSafe, 0}, {"portal_rescue", scPortalRescue, 0},
    {"timing_idf", scTimingIdf, 0}, {"timing_sp875_legacy", scTimingSp875Legacy, 0},
    {"error_kinds", scErrorKinds, 0}, {"radio_power", scRadioPower, 0}, {"busoff_guard_off", scBusOffGuardOff, 0}, {"busoff_latch_no_normal", scBusOffLatchNoNormal, 0}, {"install_pad_latched", scInstallPadLatched, 0}, {"busoff_latch_after_settle", scBusOffLatchAfterSettle, 0},
    {"pacing_p2can", scPacingP2can, 0}, {"pacing_p2can_auto", scPacingP2canAuto, 0},
    {"budget", scBudget, 0}, {"no_functional", scNoFunctional, 0},
    {"crank_reset", scCrankReset, 0}, {"evlog", scEvlog, 0},
    {"tx_hold", scTxHold, 0}, {"tx_hold_off", scTxHoldOff, 0},
    {"teach_flips", scTeachFlips, 0}, {"signal_table", scSignalTable, 0},
    {"derived_lever", scDerivedLever, 0}, {"derived_doors", scDerivedDoors, 0},
    {"signal_bits", scSignalBits, 0}, {"lamp_radio_loss", scLampRadioLoss, 0},
    {"lever_tolerant", scLeverTolerant, 0},
    {"turn_gated", scTurnGated, 0},
    {"lever_own_field", scLeverOwnField, 0},
    {"candidate_judged", scCandidateJudged, 0}, {"candidate_second_look", scCandidateSecondLook, 0},
    {"learn_not_coarse", scLearnNotCoarse, 0},
    {"learn_needs_steps", scLearnNeedsSteps, 0},
    {"verify_slow_value", scVerifySlowValue, 0},
    {"learn_recheck", scLearnRecheck, 0}, {"learn_recheck_setting", scLearnRecheckSetting, 0},
    {"learn_excl_kept", scLearnExclKept, 0},
    {"learn_off_respected", scLearnOffRespected, 0},
    {"learn_slow_frame", scLearnSlowFrame, 0},
    {"learn_late_field", scLearnLateField, 0},
    {"learn_full_width", scLearnFullWidth, 0}, {"learn_car_speed", scLearnCarSpeed, 0},
    {"dbc_preset", scDbcPreset, 0},
    {"car_off_tx", scCarOffTx, 0}, {"car_off_tx_nosettle", scCarOffTxNoSettle, 0},
    {"ecu_gone_quiet", scEcuGoneQuiet, 0}, {"restart_off_bus", scRestartOffBus, 0},
    {"busoff_cycles", scBusOffCycles, 0},
    {"dtc_read", scDtcRead, 0},
    {"dtc_clear", scDtcClear, 0},
    {"dtc_tcm_functional", scDtcTcmFunctional, 0},
    {"dtc_silent", scDtcSilent, 0},
    {"dtc_partial_read", scDtcPartialRead, 0},
    {"dtc_poll_resume", scDtcPollResume, 0},
    {"dtc_ident_refused", scDtcIdentRefused, 0},
    {"obd_two_ecus", scObdTwoEcus, 0}, {"obd_self_tests", scObdSelfTests, 0}, {"obd_pending", scObdPending, 0},
    {"dtc_functional_fc", scDtcFunctionalFlowControl, 0}, {"dtc_tcm_silent", scDtcTcmSilent, 0},
    {"obd_poll_order", scObdPollOrder, 0}, {"obd_poll_all", scObdPollAll, 0},
    {"obd_resume_old_clock", scObdResumeOldClock, 0},
    {"metric_store_full", scMetricStoreFull, 0},
    {"drive_log_held_file", scDriveLogHeldFile, 0},
    {"service_due", scServiceDue, 0},
    {"service_unset", scServiceUnset, 0},
    {"g_derived", scGDerived, 0},
    {"g_taught", scGTaught, 0},
    {"drive_log", scDriveLog, 0},
    {"stamp_races", scStampRaces, 0},
    {"drive_log_no_holes", scDriveLogNoHoles, 0}, {"drive_log_restart", scDriveLogRestart, 0},
    {"drive_log_full", scDriveLogFull, 0},
    {"log_own_partition", scLogOwnPartition, 0}, {"log_own_full", scLogOwnFull, 0},
    {"log_old_table", scLogOldTable, 0}, {"log_move_old", scLogMoveOld, 0},
    {"rawrec_roundtrip", scRawRecRoundtrip, 0}, {"rawrec_resume", scRawRecResume, 0},
    {"rawrec_stopped_kept", scRawRecStoppedKept, 0}, {"rawrec_full", scRawRecFull, 0},
    {"rawrec_refused", scRawRecRefused, 0}, {"rawrec_lost_marked", scRawRecLostMarked, 0},
    {"rawrec_everything", scRawRecEverything, 0},
    {"log_move_cut", scLogMoveCut, 0}, {"log_move_fails", scLogMoveFails, 0},
    {"fw_update", scFwUpdate, 0}, {"fw_update_moving", scFwUpdateMoving, 0},
    {"fw_update_wrong_image", scFwUpdateWrongImage, 0}, {"fw_update_cut", scFwUpdateCut, 0},
    {"fw_trial", scFwTrial, 0}, {"fw_trial_late_clock", scFwTrialLateClock, 0},
    {"fw_trial_sleep", scFwTrialSleep, 0}, {"fw_rolled_back", scFwRolledBack, 0},
    {"sleep_busy_bus_race", scSleepBusyBusRace, 0},
    {"comp_scan", scCompScan, 0}, {"comp_search", scCompSearch, 0},
    {"comp_reader", scCompReader, 0}, {"comp_off", scCompOff, 0},
    {"ecc_isr_capture", scEccIsrCapture, 0}, {"busoff_storm", scBusOffStorm, 0},
    {"busoff_guards_off", scBusOffGuardsOff, 0},
    {"comp_learn", scCompLearn, 0},
    {"ssm_power_steer", scSsmPowerSteer, 0},
    {"comp_outputs", scCompOutputs, 0},
    {"comp_dids", scCompDids, 0}, {"comp_did_read", scCompDidRead, 0}, {"comp_add", scCompAdd, 0},
    {"comp_tool_hello", scCompToolHello, 0}, {"comp_learn_all", scCompLearnAll, 0},
    {"psram_learner", scPsramLearner, 0}, {"psram_absent", scPsramAbsent, 0}, {"psram_json", scPsramJson, 0},
    {"psram_too_small", scPsramTooSmall, 0}, {"psram_look_alikes", scPsramLookAlikes, 0},
    {"learn_all_psram", scLearnAllPsram, 0}, {"learn_all_internal", scLearnAllInternal, 0},
    {"learner_rests", scLearnerRests, 0}, {"crash_report", scCrashReport, 0}, {"crash_report_none", scCrashReportNone, 0},
    {"reset_window_no_junk", scResetWindowNoJunk, 0}, {"rx_never_waits_on_settings", scRxNeverWaitsOnSettings, 0},
    {"learn_alias_order", scLearnAliasOrder, 0},
    {"blackbox_rolls", scBlackBoxRolls, 0}, {"blackbox_record_history", scBlackBoxRecordHistory, 0},
    {"blackbox_flash_full", scBlackBoxFlashFull, 0}, {"blackbox_event_saved", scBlackBoxEventSaved, 0},
    {"blackbox_sleep_saves", scBlackBoxSleepSaves, 0}, {"blackbox_off", scBlackBoxOff, 0},
    {"blackbox_no_room", scBlackBoxNoRoom, 0},
    {"blackbox_beside_drive_log", scBlackBoxBesideDriveLog, 0},
    {"blackbox_saved_while_downloading", scBlackBoxSavedWhileDownloading, 0},
    {"blackbox_tidy_at_boot", scBlackBoxTidyAtBoot, 0}, {"restart_answers_first", scRestartAnswersFirst, 0},
    {"ssm_nrc12_batch1", scSsmNrc12Batch1, 0}, {"ssm_alert_pace", scSsmAlertPace, 0}, {"ssm_alert_upload", scSsmAlertUpload, 0},
    {"ssm_switch_room", scSsmSwitchRoom, 0},
    {"ssm_block_reads", scSsmBlockReads, 0}, {"ssm_block_refused", scSsmBlockRefused, 0},
    {"ssm_silent_address", scSsmSilentAddress, 0}, {"ssm_silent_alone", scSsmSilentAlone, 0},
    {"ssm_silent_block", scSsmSilentBlock, 0}, {"ssm_block_silent", scSsmBlockSilent, 0}, {"ssm_block_wrong", scSsmBlockWrong, 0},
    {"ssm_block_hole", scSsmBlockHole, 0}, {"ssm_block_moving", scSsmBlockMoving, 0},
    {"ssm_lost_answers", scSsmLostAnswers, 0}, {"ssm_slow_answer", scSsmSlowAnswer, 0},
    {"ssm_slow_answer_alone", scSsmSlowAnswerAlone, 0},
    {"comp_scan_dedup", scCompScanDedup, 0},
    {"learn_guards_and_arb", scLearnGuardsAndArb, 0},
    {"auto_disable_unsupported", scAutoDisableUnsupported, 0},
    {"preset_legacy_b4", scPresetLegacyB4, 0},
    {"multi_ecu_dtc", scMultiEcuDtc, 0},
    {"biu_bm_legacy", scBiuBmLegacy, 0},
    {"elm_zero_spam", scElmZeroSpamCache, 0},
    {"elm_passthrough_coalesce", scElmPassthroughCoalesce, 0},
    {"elm_safety_gates", scElmSafetyGates, 0},
    {"elm_app_quirks_and_ssm", scElmAppQuirksAndSsm, 0},
    {"elm_off_by_default", scElmOffByDefault, 0},
    {"elm_service_gate", scElmServiceGate, 0},
    {"elm_wait_floor", scElmWaitFloor, 0},
    {"elm_start_fails", scElmStartFails, 0},
    {"elm_hc05_link", scElmHc05Link, 0},
    {"elm_hc05_setup_key", scElmHc05SetupKey, 0},
    {"elm_hc05_setup_button", scElmHc05SetupButton, 0},
    {"elm_hc05_state", scElmHc05State, 0},
    {"obd_multi_pid_pack", scObdMultiPidPack, 0},
    {"obd_multi_pid_fallback", scObdMultiPidFallback, 0},
    {"obd_multi_first_lost", scObdMultiFirstLost, 0}, {"obd_multi_few", scObdMultiFew, 0},
    {"broadcast_instant_state", scBroadcastInstantState, 0},
    {"census_hash_edges", scCensusHashEdges, 0},
    {"config22_regression", scConfig22Regression, 0},
    {"learn_signed_and_slow_poll", scLearnSignedAndSlowPoll, 0},
    {"xcvr_can_pal", scXcvrCanPal, 0}, {"xcvr_can_pal_sleep", scXcvrCanPalSleep, 0},
    {"xcvr_default_and_pins", scXcvrDefaultAndPins, 0},
    {"can_pins_moved", scCanPinsMoved, 0}, {"can_pins_next_boot", scCanPinsNextBoot, 0},
    {"can_pins_rules", scCanPinsRules, 0},
    {"road_attitude", scRoadAttitude, 0}, {"signal_na", scSignalNa, 0},
    {"learn_flag_off", scLearnFlagOff, 0}, {"ssm_switch_removed", scSsmSwitchRemoved, 0},
    {"derived_power_slip", scDerivedPowerSlip, 0}, {"derived_slow_radio", scDerivedSlowRadio, 0},
    {"frame_bits", scFrameBits, 0}, {"last_second", scLastSecond, 0}, {"signal_moved", scSignalMoved, 0},
    {"fuzz_bus", scFuzzBus, 0}, {"fuzz_settings", scFuzzSettings, 0}, {"fuzz_stored", scFuzzStored, 0},
    {"fuzz_elm", scFuzzElm, 0}, {"elm_fair_share", scElmFairShare, 0}, {"long_request_nobody", scLongRequestNobody, 0},
    {"ssm_short_init", scSsmShortInit, 0},
    {"air_api", scAirApi, 0}, {"air_api_lossy", scAirApiLossy, 0}, {"air_home", scAirHome, 0},
    {"portal_answers", scPortalAnswers, 0}, {"portal_phone_gone", scPortalPhoneGone, 0},
    {"portal_restarts", scPortalRestarts, 0}, {"fuzz_portal", scFuzzPortal, 0}, {"fuzz_day", scFuzzDay, 0},
    {"phone_off", scPhoneOff, 0}, {"phone_stream", scPhoneStream, 0}, {"phone_wrong_key", scPhoneWrongKey, 0},
    {"phone_dropout", scPhoneDropout, 0}, {"phone_slow", scPhoneSlow, 0}, {"phone_time", scPhoneTime, 0},
    {"phone_hold", scPhoneHold, 0}, {"phone_button", scPhoneButton, 0}, {"phone_no_box", scPhoneNoBox, 0},
    {"fuzz_phone", scFuzzPhone, 0},
    {"_phone_serve", scPhoneServe, 0},             // (_: run by phone_live.py)
    {"_portal_serve", scPortalServe, 0},           // (_: run by portal_live.py, not by run.py)
};

static const Scenario *s_sc = nullptr;

static void mainTask() {
    s_sc->fn();
    std::printf("%s: %d/%d checks passed\n", s_sc->name, s_checks - s_fails, s_checks);
    if (s_fails && !sim::verbose) {
        std::printf("--- last log lines ---\n");
        const size_t from = logLines.size() > 40 ? logLines.size() - 40 : 0;
        for (size_t i = from; i < logLines.size(); i++) std::printf("%s\n", logLines[i].c_str());
    }
    std::fflush(stdout);
    { extern void simTraceWrite(const char *, int); simTraceWrite(s_sc->name, s_fails); }
    std::_Exit(s_fails ? 1 : 0);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        std::printf("usage: sim <scenario> [-v]\n");
        for (const auto &s : SCENARIOS) if (s.name[0] != '_') std::printf("  %s\n", s.name);
        return 2;
    }
    for (const auto &s : SCENARIOS) if (!std::strcmp(s.name, argv[1])) s_sc = &s;
    if (!s_sc) { std::printf("unknown scenario %s\n", argv[1]); return 2; }
    sim::verbose = argc > 2 && !std::strcmp(argv[2], "-v");
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    simrtos::startWatchdog(20);
    simrtos::runMain(mainTask, 1);
    return 0;
}

/* Debug aid: what the master transmitted in a window, by kind. */
void dumpTx(double fromS, double toS) {
    std::map<std::string, int> k;
    for (const auto &r : sim::transmitted) {
        const double t = tOf(r.tUs);
        if (t < fromS || t >= toS) continue;
        const auto &m = r.msg;
        std::string key;
        if (isObd(m)) key = fmt("OBD pid %02X", m.data[2]);
        else if (m.identifier == 0x7E0) {
            const uint8_t pci = m.data[0] & 0xF0;
            key = pci == 0x00 ? fmt("SSM SF %02X", m.data[1]) : pci == 0x10 ? "SSM FF" : pci == 0x20 ? "SSM CF" : "SSM FC";
        } else key = fmt("other %03X", m.identifier);
        k[key]++;
    }
    for (auto &e : k) std::printf("    %-14s %.1f/s\n", e.first.c_str(), e.second / (toS - fromS));
}
