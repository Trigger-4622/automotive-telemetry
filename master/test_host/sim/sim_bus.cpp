/**
 * @file sim_bus.cpp
 * @brief The simulated CAN world: a TWAI controller with the ESP-IDF 4.4
 *        semantics the master relies on, a car broadcasting frames the master
 *        has to learn, an engine ECU answering OBD-II and SSM2 (real ISO-TP,
 *        flow control included), a transmission ECU, and bus faults.
 */
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <cstdlib>
#include <random>

#include "Arduino.h"
#include "sim.h"
#include "hal/twai_ll.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "CanDecoderConfig.h"
#include "MasterTelemetry.h"

namespace sim {
EcuConfig ecu;
BusFaults faults;
std::vector<TxRecord> transmitted;
bool keepDelivered = false;
std::vector<TxRecord> delivered;
uint64_t obdRequests = 0, ssmRequests = 0, ssmReadsWithBad = 0;
std::map<uint32_t, uint64_t> ssmAddrReads;
int reinstalls = 0, bugUninstallWhileWaiting = 0;
uint64_t deadBusTxUs = 0;
int txInReset = 0;
int resetReason = 1;   // ESP_RST_POWERON
}
using namespace sim;

static std::mt19937 rng(std::getenv("SIM_SEED") ? (unsigned)std::atoi(std::getenv("SIM_SEED")) : 12345);
static uint64_t s_startUs = 0;
double sim::elapsedS() { return (simrtos::nowUs() - s_startUs) / 1e6; }

double sim::valueOf(int k) {
    // Up and down in steps of 10 as a real value moves, each at its own pace
    // (a level every 1.3 to 4 s, never a whole number of the scenarios' half
    // second readings) and phase, so no two follow each other.
    const long step = (long)(elapsedS() / (1.3 + 0.07 * k));
    return 100.0 + 10.0 * (20 + std::lround(19.0 * std::sin(step * 0.6 + 0.7 * k)));
}
static double urand() { return std::uniform_real_distribution<double>(0, 1)(rng); }

/* ═════════════════════════════ the controller ═══════════════════════════ */

static struct Ctrl {
    bool installed = false;
    twai_mode_t mode = TWAI_MODE_NORMAL;
    twai_state_t state = TWAI_STATE_STOPPED;
    uint32_t alertsEnabled = 0, alerts = 0;
    size_t rxLen = 5;
    std::deque<twai_message_t> rx;
    uint32_t tec = 0, rec = 0, busErrors = 0, rxMissed = 0, rxOverrun = 0;
    uint32_t rateKbps = 500;                            ///< As installed.
    simrtos::Waitable rxw, alertw;
    int waitingRx = 0, waitingAlerts = 0;
    uint64_t recoveryDoneAt = 0;
    bool txAttached = false;   ///< The controller's TX signal drives the pad.
    bool txRouted = false;     ///< The GPIO matrix routes it there (a hold may still latch the pad).
    uint64_t rxHoldUntil = 0;  ///< Frames stay queued until then (a stall).
    bool inReset = false;      ///< Reset mode: off the bus, error counters writable.
    /** A frame in the transmit buffer not yet acknowledged (faults.nobodyAcks),
     *  and the driver's queue behind it - msgs_to_tx counts both. */
    bool txPending = false;
    twai_message_t txFrame = {};
    uint64_t txLastUs = 0;     ///< Retransmission time counted up to here.
    bool txAbort = false;      ///< Abort command: no retransmission after this attempt.
    std::deque<twai_message_t> txq;
    uint32_t txFailed = 0;
} C;

static void flagCheck();
static bool masterFlagsActive();
static void masterDetects(bool flaggedActive);

/* ── the master's radio, on air (the ESP-NOW mock hands packets over) ── */
static uint64_t s_airFrom = 0, s_airUntil = 0;
struct AirDone { uint64_t at; esp_now_send_cb_t cb; bool toOne; uint8_t mac[6]; std::vector<uint8_t> data; };
static std::deque<AirDone> s_airDone;
uint64_t sim::radioMisreads = 0;
static void onAir(size_t len) {
    const uint64_t now = simrtos::nowUs();
    const uint64_t air = 300 + (uint64_t)len * 8;      // 1 Mbit/s, plus preamble
    if (now >= s_airUntil) s_airFrom = now;
    s_airUntil = std::max(now, s_airUntil) + air;
}
void sim::radioQueue(size_t len, esp_now_send_cb_t cb) {
    onAir(len);
    if (cb) s_airDone.push_back({s_airUntil, cb, false, {}, {}});
}

/* ── a station of its own beside the displays: the node at home ── */
std::function<void(const uint8_t *, const uint8_t *, size_t)> sim::toStation;
double   sim::stationLoss = 0;
uint64_t sim::unicasts = 0, sim::unicastsLost = 0;
static std::mt19937 s_stationRng(777);                 // its own: the car's traffic stays what it was
static bool stationLost() {
    return sim::stationLoss > 0 && std::uniform_real_distribution<double>(0, 1)(s_stationRng) < sim::stationLoss;
}
bool sim::unicastQueue(const uint8_t *mac, const uint8_t *data, size_t len, esp_now_send_cb_t cb) {
    size_t waiting = 0;
    for (const AirDone &d : s_airDone) waiting += d.toOne;
    if (waiting >= 7) return false;                    // the Wi-Fi driver's own queue is full
    onAir(len);
    AirDone d{s_airUntil, cb, true, {}, std::vector<uint8_t>(data, data + len)};
    std::memcpy(d.mac, mac, 6);
    s_airDone.push_back(std::move(d));
    sim::unicasts++;
    return true;
}
struct ToMaster { uint64_t at; uint8_t mac[6]; std::vector<uint8_t> data; };
static std::deque<ToMaster> s_toMaster;
void sim::toMaster(const uint8_t *mac, const uint8_t *data, size_t len) {
    if (stationLost()) { sim::unicastsLost++; return; }
    ToMaster m{simrtos::nowUs() + 600, {}, std::vector<uint8_t>(data, data + len)};
    std::memcpy(m.mac, mac, 6);
    s_toMaster.push_back(std::move(m));
}
esp_now_recv_cb_t simRecvCb();
static bool radioOnAir(uint64_t now) { return now >= s_airFrom && now < s_airUntil; }
/** The send callbacks due by @p now, as the Wi-Fi task would call them. */
static void radioCallbacks(uint64_t now) {
    static const uint8_t BC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    while (!s_airDone.empty() && s_airDone.front().at <= now) {
        const AirDone d = std::move(s_airDone.front());
        s_airDone.pop_front();
        const bool lost = d.toOne && (!sim::toStation || stationLost());
        if (lost) sim::unicastsLost++;
        else if (d.toOne) sim::toStation(d.mac, d.data.data(), d.data.size());
        if (d.cb) d.cb(d.toOne ? d.mac : BC, lost ? ESP_NOW_SEND_FAIL : ESP_NOW_SEND_SUCCESS);
    }
    while (!s_toMaster.empty() && s_toMaster.front().at <= now) {
        const ToMaster m = std::move(s_toMaster.front());
        s_toMaster.pop_front();
        if (const esp_now_recv_cb_t cb = simRecvCb()) cb(m.mac, m.data.data(), (int)m.data.size());
    }
}

static void txGlitch(const char *why) {
    sim::txGlitches++;
    simLog('E', "SIM-BUG: CAN TX driven dominant by a GPIO - %s", why);
}

/** What the pad shows: the controller when routed to it, unless the pad hold
 *  (gpio_hold_en) has latched it - a held pad changes with nothing. */
static void padUpdate() {
    C.txAttached = C.txRouted && !sim::txHeld;
    flagCheck();
}
void sim::txPadFromGpio() {
    if (!sim::txHeld && !sim::txDrivenHigh) txGlitch("pad switched to a GPIO output while its latch is low");
    C.txRouted = false;
    padUpdate();
}
void sim::txHoldChanged(bool held) {
    if (!held && sim::txHeld && !C.txRouted && !sim::txDrivenHigh)
        txGlitch("pad hold released onto a GPIO latch that is low");
    sim::txHeld = held;
    padUpdate();
}
bool sim::txPadOnController() { return C.txAttached; }

uint64_t sim::txIntoSilentXcvr = 0;
uint64_t sim::slntLowOffBus = 0;
bool sim::xcvrSilentNow() { return xcvrSlntPin >= 0 && pinLevel(xcvrSlntPin) == 1; }
/** The master's controller drives the bus: its pad routed to it, and the
 *  transceiver not silent (the CAN Pal's SLNT low, or another transceiver). */
static bool masterDrives() { return C.txAttached && !sim::xcvrSilentNow(); }

CtrlView sim::controller() { return { C.installed, C.mode, C.state, C.tec, C.rec, C.rxLen }; }

static void raiseAlert(uint32_t a) {
    C.alerts |= a;
    if (C.alertsEnabled & a) simrtos::notify(&C.alertw);
}

esp_err_t twai_driver_install(const twai_general_config_t *g, const twai_timing_config_t *t,
                              const twai_filter_config_t *) {
    if (C.installed) return ESP_ERR_INVALID_STATE;
    if ((int)g->tx_io != sim::canTxPin || (int)g->rx_io != sim::canRxPin)
        simLog('E', "SIM-BUG: TWAI installed on TX %d / RX %d, the transceiver is wired to %d / %d",
               (int)g->tx_io, (int)g->rx_io, sim::canTxPin, sim::canRxPin);
    if (faults.installFailures > 0) {
        faults.installFailures--;
        return ESP_ERR_NO_MEM;
    }
    // The timing must give the bitrate the master thinks it set (APB 80 MHz).
    const uint32_t tq = 1u + t->tseg_1 + t->tseg_2;
    const uint32_t rate = 80000000u / (t->brp * tq);
    if (rate != 125000 && rate != 250000 && rate != 500000 && rate != 1000000) {
        simLog('E', "SIM-BUG: timing gives %u bit/s (brp %u tseg1 %u tseg2 %u)", rate,
               (unsigned)t->brp, t->tseg_1, t->tseg_2);
        return ESP_ERR_INVALID_ARG;
    }
    if (t->brp < 2 || (t->brp & 1)) {
        simLog('E', "SIM-BUG: BRP %u not allowed on the S3 (even, >= 2)", (unsigned)t->brp);
        return ESP_ERR_INVALID_ARG;
    }
    C = Ctrl();
    C.installed = true;
    C.rateKbps = rate / 1000;
    // twai_configure_gpio(): gpio_config() makes the pad a GPIO output - showing
    // the GPIO latch's level for a moment - then routes the controller onto it.
    if (!sim::txHeld) sim::installsUnheld++;
    if (!sim::txHeld && !sim::txDrivenHigh) txGlitch("twai_driver_install with the TX GPIO latch low");
    C.txRouted = true;
    padUpdate();
    C.inReset = true;
    C.mode = g->mode;
    C.alertsEnabled = g->alerts_enabled;
    C.rxLen = g->rx_queue_len;
    reinstalls++;
    sim::timing = { 100.0 * (1 + t->tseg_1) / tq, (int)t->sjw, t->triple_sampling };
    flagCheck();
    simLog('D', "SIM: TWAI installed, %s, %u bit/s, sample %.1f%%",
           g->mode == TWAI_MODE_LISTEN_ONLY ? "listen-only" : "normal", rate,
           100.0 * (1 + t->tseg_1) / tq);
    return ESP_OK;
}

esp_err_t twai_driver_uninstall() {
    if (!C.installed) return ESP_ERR_INVALID_STATE;
    if (C.state != TWAI_STATE_STOPPED && C.state != TWAI_STATE_BUS_OFF) return ESP_ERR_INVALID_STATE;
    // The real driver deletes the semaphores its waiters block on.
    if (C.waitingAlerts || C.waitingRx) {
        bugUninstallWhileWaiting++;
        simLog('E', "SIM-BUG: driver uninstalled while a task waits inside it (%d alerts, %d rx)",
               C.waitingAlerts, C.waitingRx);
    }
    C.installed = false;
    simrtos::notify(&C.rxw);
    simrtos::notify(&C.alertw);
    return ESP_OK;
}

esp_err_t twai_start() {
    if (!C.installed || C.state != TWAI_STATE_STOPPED) return ESP_ERR_INVALID_STATE;
    C.state = TWAI_STATE_RUNNING;
    // twai_hal_start(): TEC and REC cleared, reset mode left. (With ESP-IDF's
    // listen-only erratum fix it would set REC to 128 instead; the Arduino core
    // is built without it.)
    C.tec = C.rec = 0;
    C.inReset = false;
    flagCheck();
    return ESP_OK;
}

esp_err_t twai_stop() {
    if (!C.installed || C.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;
    C.state = TWAI_STATE_STOPPED;
    C.inReset = true;
    C.rx.clear();
    // twai_stop(): reset mode aborts the frame in the buffer, and the driver
    // empties its transmit queue and count.
    C.txPending = C.txAbort = false;
    C.txq.clear();
    flagCheck();
    return ESP_OK;
}

esp_err_t twai_initiate_recovery() {
    if (!C.installed || C.state != TWAI_STATE_BUS_OFF) return ESP_ERR_INVALID_STATE;
    C.state = TWAI_STATE_RECOVERING;
    C.recoveryDoneAt = simrtos::nowUs() + 3000;      // 128 x 11 recessive bits
    return ESP_OK;
}

esp_err_t twai_get_status_info(twai_status_info_t *s) {
    if (!C.installed) return ESP_ERR_INVALID_STATE;
    *s = {};
    s->state = C.state;
    s->msgs_to_rx = (uint32_t)C.rx.size();
    s->msgs_to_tx = (C.txPending ? 1u : 0u) + (uint32_t)C.txq.size();
    s->tx_failed_count = C.txFailed;
    // As ESP-IDF v4.4.7's driver (twai.c, twai_get_status_info): a driver
    // installed listen-only reports TEC = REC = 0 whatever the registers
    // hold - "frozen ... thus are meaningless". Only twai_ll_get_tec/rec read
    // the controller itself.
    const bool lom = C.mode == TWAI_MODE_LISTEN_ONLY;
    s->tx_error_counter = lom ? 0 : C.tec;
    s->rx_error_counter = lom ? 0 : C.rec;
    s->rx_missed_count = C.rxMissed;
    s->rx_overrun_count = C.rxOverrun;
    s->bus_error_count = C.busErrors;
    return ESP_OK;
}

esp_err_t twai_receive(twai_message_t *m, TickType_t ticks) {
    const uint64_t deadline = ticks == portMAX_DELAY ? simrtos::FOREVER : simrtos::nowUs() + simTicksUs(ticks);
    for (;;) {
        if (!C.installed) return ESP_ERR_INVALID_STATE;
        const uint64_t now = simrtos::nowUs();
        if (!C.rx.empty() && now >= C.rxHoldUntil) { *m = C.rx.front(); C.rx.pop_front(); return ESP_OK; }
        if (ticks == 0 || now >= deadline) return ESP_ERR_TIMEOUT;
        // Held (a stall): wake when it ends, or at the deadline.
        uint64_t until = deadline;
        if (!C.rx.empty() && C.rxHoldUntil > now) until = std::min(until, C.rxHoldUntil);
        C.waitingRx++;
        simrtos::block(&C.rxw, until == simrtos::FOREVER ? until : until - now);
        C.waitingRx--;
    }
}

esp_err_t twai_read_alerts(uint32_t *alerts, TickType_t ticks) {
    const uint64_t deadline = ticks == portMAX_DELAY ? simrtos::FOREVER : simrtos::nowUs() + simTicksUs(ticks);
    for (;;) {
        if (!C.installed) return ESP_ERR_INVALID_STATE;
        if (C.alerts & C.alertsEnabled) {
            *alerts = C.alerts & C.alertsEnabled;
            C.alerts = 0;
            return ESP_OK;
        }
        if (ticks == 0 || simrtos::nowUs() >= deadline) { *alerts = 0; return ESP_ERR_TIMEOUT; }
        C.waitingAlerts++;
        simrtos::block(&C.alertw, deadline == simrtos::FOREVER ? deadline : deadline - simrtos::nowUs());
        C.waitingAlerts--;
    }
}

/* ═════════════════════════ scheduled bus traffic ═════════════════════════ */

static std::multimap<uint64_t, twai_message_t> s_pending;

static twai_message_t frame(uint32_t id, std::initializer_list<uint8_t> b) {
    twai_message_t m = {};
    m.identifier = id;
    m.data_length_code = 8;
    size_t i = 0;
    for (uint8_t v : b) if (i < 8) m.data[i++] = v;
    return m;
}

int sim::busKbps = 500;

static void schedule(uint64_t atUs, const twai_message_t &m) {
    // A 29-bit car: the engine and gearbox answer on 0x18DAF110 / 0x18DAF118.
    if (ecu.obd29 && !m.extd && (m.identifier == 0x7E8 || m.identifier == 0x7E9)) {
        twai_message_t x = m;
        x.identifier = m.identifier == 0x7E8 ? 0x18DAF110 : 0x18DAF118;
        x.extd = 1;
        s_pending.emplace(atUs, x);
        return;
    }
    s_pending.emplace(atUs, m);
}
void sim::injectFrame(const twai_message_t &m) { schedule(simrtos::nowUs(), m); }

/** A frame on its way is an answer to a request (scheduled), not the car's own
 *  traffic: what a gateway (ecu.gateway) lets through to the OBD port. */
static bool s_isReply = false;
/* A flash erase holds the driver's interrupt off (sim::flashStall). */
static uint64_t s_flashDeafUntil = 0;
static int s_flashFifo = 0;
namespace sim {
uint32_t flashStalls = 0, flashLost = 0, flashLostAnswers = 0;
void flashStall(uint64_t us) {
    const uint64_t now = simrtos::nowUs();
    if (now >= s_flashDeafUntil) s_flashFifo = 0;
    s_flashDeafUntil = now + us;
    flashStalls++;
}
}
static void deliver(const twai_message_t &sent) {
    twai_message_t m = sent;
    if (s_isReply && faults.answerGarble > 0 && urand() < faults.answerGarble) {
        switch (rng() % 7) {
            case 0: m.data[rng() % 8] ^= (uint8_t)(1u << (rng() % 8)); break;
            case 1: for (uint8_t &b : m.data) b = (uint8_t)rng(); break;
            case 2: m.data_length_code = (uint8_t)(rng() % 16); break;
            case 3: m.data[0] = (uint8_t)rng(); break;
            case 4: m.data[1] = (uint8_t)rng(); break;
            case 5: m.data[2] = (uint8_t)rng(); m.data[3] = (uint8_t)rng(); break;
            default: m.rtr = 1; break;
        }
    }
    if (ecu.gateway && !s_isReply) return;              // behind the gateway: never on the port
    if (!C.installed || C.state != TWAI_STATE_RUNNING || C.inReset) return;
    if ((int)C.rateKbps != sim::busKbps) {             // the wrong bitrate: errors, no frames
        const bool active = masterFlagsActive();
        if (active) sim::wrongRateFlags++;             // the car's frame destroyed
        masterDetects(active);
        return;
    }
    if (faults.radioCorruptRate > 0 && radioOnAir(simrtos::nowUs()) && urand() < faults.radioCorruptRate) {
        sim::radioMisreads++;
        masterDetects(masterFlagsActive());   // errors let pass: lost to the master only
        return;
    }
    // A frame received without a bus error winds the receive-error counter back
    // down, as a real controller does (ISO 11898-1: by 1, or from above 127 to
    // 119..127) - so a trickle of stray errors keeps REC near zero, and only a
    // storm drives it up. Listen-only mode freezes the counters.
    if (C.mode != TWAI_MODE_LISTEN_ONLY || faults.lomRecCounts) {
        if (C.rec > 127) C.rec = 120;
        else if (C.rec) C.rec--;
        flagCheck();
    }
    if (C.mode == TWAI_MODE_LISTEN_ONLY && faults.lomTecDrain && C.tec) {
        C.tec--;
        flagCheck();
    }
    if (simrtos::nowUs() < s_flashDeafUntil && ++s_flashFifo > 5) {
        C.rxOverrun++;
        sim::flashLost++;
        if (s_isReply) sim::flashLostAnswers++;
        return;
    }
    if (C.rx.size() >= C.rxLen) { C.rxMissed++; raiseAlert(TWAI_ALERT_RX_QUEUE_FULL); return; }
    C.rx.push_back(m);
    if (sim::keepDelivered) sim::delivered.push_back({simrtos::nowUs(), m});
    simrtos::notify(&C.rxw);
}

/**
 * The transmission ECU (TCM) and the master's effect on the ECM's broadcasts.
 *
 * These frames are what the TCM needs; P1718 is it not getting them.
 */
static const uint32_t ECM_TO_TCM[] = { 0x231, 0x232 };
static bool isEcmToTcm(uint32_t id) {
    for (uint32_t x : ECM_TO_TCM) if (x == id) return true;
    return false;
}

static struct Tcm {
    bool     p1718 = false, p0700 = false, armed = false;
    uint32_t rx = 0, lost = 0, destroyed = 0, misreads = 0;
    std::deque<uint64_t> recent;   // arrival times, for the sliding window
} T;

/* The engine ECU as a CAN transmitter, with the protocol's fault confinement:
 * +8 on its transmit error counter for every attempt destroyed, -1 for every
 * frame that gets through, bus-off at 256. Recovery is quick for the first few
 * bus-offs and slow after that, the way automotive ECUs treat a bus they keep
 * losing (AUTOSAR CanSM: fast then slow recovery). While it is bus-off nobody
 * receives its broadcasts - the TCM included. */
static struct Ecm {
    uint32_t tec = 0;
    uint64_t offUntil = 0, last = 0;
    int      recent = 0;
    uint32_t total = 0;
} E;

static void ecmBusOff(uint64_t now) {
    if (now - E.last > 10000000) E.recent = 0;        // 10 s clean: quick recovery again
    E.recent++; E.total++; E.last = now; E.tec = 0;
    E.offUntil = now + (E.recent <= 5 ? 10000 : 1000000);
    simLog('W', "SIM-ECM: driven bus-off (#%u, %s recovery)", (unsigned)E.total,
           E.recent <= 5 ? "quick" : "slow");
}

static constexpr uint64_t TCM_WINDOW_US = 1500000;  // 1.5 s
static constexpr size_t   TCM_MIN_RX    = 30;       // ~150/s healthy; a real gap is far below

TcmView sim::tcm() {
    return { T.p1718, T.p0700, (uint32_t)T.rx, (uint32_t)T.lost, (uint32_t)T.recent.size(), T.armed,
             T.destroyed, E.total, T.misreads };
}

/** Would the master's controller put an ACTIVE (dominant) error flag on the
 *  wire for an error it detected in a frame it only receives? */
static bool masterFlagsActive() {
    if (!C.installed || C.state != TWAI_STATE_RUNNING || C.inReset || !masterDrives()) return false;
    if (C.rec >= 128 || C.tec >= 128) return false;      // error-passive: recessive flags only
    // NORMAL: as the standard says. LISTEN_ONLY: the erratum - it flags anyway.
    return C.mode == TWAI_MODE_NORMAL || C.mode == TWAI_MODE_LISTEN_ONLY;
}

int sim::activeFlagStarts = 0;
uint64_t sim::resetModeEntries = 0;
uint64_t sim::junkFrames = 0;
int sim::installsUnheld = 0;
int sim::isoAbandoned = 0;
static bool s_couldFlag = false;
/** Count each time the controller becomes able to flag actively. Called
 *  wherever its state, counters or pad routing change. */
static void flagCheck() {
    const bool could = masterFlagsActive();
    if (could && !s_couldFlag) sim::activeFlagStarts++;
    s_couldFlag = could;
}

/** Latch an error in the error-code-capture register, as the controller does,
 *  then model __wrap_twai_hal_get_events() capturing ECC inside the TWAI ISR
 *  before ESP-IDF's twai_ll_clear_err_code_cap() clears it on running errors. */
static void eccLatch(int errc, int dir, int seg, bool busOff = false) {
    const uint8_t code = (uint8_t)((errc << 6) | (dir << 5) | seg);
    TWAI.error_code_capture_reg.val = code;
    masterIsrCaptureEcc(code);
    if (faults.idfClearsEcc && !busOff) TWAI.error_code_capture_reg.val = 0;
}

/** The master's controller detected an error in a frame it was receiving. */
static void masterDetects(bool flaggedActive) {
    C.busErrors++;
    eccLatch(2, 1, 0x0A);                              // stuff error, receiving, data field
    raiseAlert(TWAI_ALERT_BUS_ERROR);
    if (C.mode == TWAI_MODE_LISTEN_ONLY) {
        // An error-active listen-only controller with its TX pad detached
        // flags into a line that stays recessive: a bit error in its own
        // flag, and again, each round counted (see faults.lomRecCounts).
        if (faults.lomRecCounts && !C.txAttached) {
            for (int round = 0; round < 32 && C.rec < 128 && C.tec < 128; round++) {
                C.busErrors++;
                eccLatch(0, 1, 0x11);                  // bit error in its own active flag
                C.rec += 8;
            }
        }
        if (!faults.lomRecCounts) return;              // counters frozen in listen-only
    }
    // +1 for the error, +8 more when after its own (primary) flag it sees the
    // other nodes' secondary flags: the rule that makes the node which alone
    // sees an error the first to go error-passive.
    C.rec += flaggedActive ? 9 : 1;
    if (C.rec >= 96)  raiseAlert(TWAI_ALERT_ABOVE_ERR_WARN);
    if (C.rec >= 128) raiseAlert(TWAI_ALERT_ERR_PASS);
}

/**
 * One ECM broadcast frame goes onto the bus, as the TCM (and the master) see
 * it. On a marginal link the master misreads it - and every retransmission of
 * it. While the master's error flags are active and reach the wire, each
 * attempt is destroyed for every module and the ECM retransmits; the loop ends
 * when the master goes error-passive (its REC outruns the ECM's TEC) or the ECM
 * is driven bus-off (a frozen REC never does).
 * @return true if the master receives the frame (deliver it to the controller).
 */
static bool tcmSee(const twai_message_t &m) {
    if (!isEcmToTcm(m.identifier)) return true;
    const uint64_t now = simrtos::nowUs();
    if (now < E.offUntil) { T.lost++; return false; }  // the ECM is bus-off
    const bool misread = faults.rxCorruptRate > 0 && C.installed && C.state == TWAI_STATE_RUNNING &&
                         !C.inReset && urand() < faults.rxCorruptRate;
    if (misread) {
        T.misreads++;
        while (masterFlagsActive()) {                  // this attempt destroyed on the wire
            masterDetects(true);
            T.destroyed++;
            E.tec += 8;
            if (E.tec >= 256) { ecmBusOff(now); T.lost++; return false; }
        }
        masterDetects(false);      // flagged recessively, or not at all: the frame gets through
    }
    if (E.tec) E.tec--;
    T.rx++;
    T.recent.push_back(now);
    return !misread;               // the master did not get the frame it misread
}

/** Latch P1718 when the ECM's broadcasts thin out on an otherwise live bus. */
static void tcmEvaluate(uint64_t now) {
    while (!T.recent.empty() && T.recent.front() + TCM_WINDOW_US < now) T.recent.pop_front();
    if (faults.silenceBus) return;          // car asleep: no broadcasts expected
    if (T.recent.size() >= TCM_MIN_RX) T.armed = true;
    if (T.armed && T.recent.size() < TCM_MIN_RX) {
        if (!T.p1718) simLog('W', "SIM-TCM: P1718 - ECM broadcasts lost (%zu in %llu ms)",
                              T.recent.size(), (unsigned long long)(TCM_WINDOW_US / 1000));
        T.p1718 = T.p0700 = true;
    }
}

/* ═════════════════════════════════ the car ══════════════════════════════ */

static double profile(const double *lv, int n, double holdS, double t) {
    const double per = holdS + 0.6;
    const long i = (long)(t / per);
    const double ph = t - i * per;
    const double a = lv[i % n], b = lv[(i + 1) % n];
    return ph < holdS ? a : a + (b - a) * (ph - holdS) / 0.6;
}

/* SIM_SEED=n varies the drive: every level moved by a random amount, so no
 * run depends on round numbers (RPM at exact hundreds, say). */
static void levels(double *rpm, double *spd, double *thr) {
    static const double R[] = {800, 2100, 3300, 1500, 2700, 1100, 3800, 1900};
    static const double S[] = {0, 30, 55, 20, 80, 45, 10, 65};
    static const double T[] = {0, 18, 42, 8, 65, 25, 0, 35};
    const char *e = std::getenv("SIM_SEED");
    std::mt19937 g(e ? (unsigned)std::atoi(e) : 0);
    for (int i = 0; i < 8; i++) {
        const double k = e ? 1 : 0;
        rpm[i] = R[i] + k * std::uniform_real_distribution<double>(-140, 140)(g);
        spd[i] = std::max(0.0, S[i] + k * std::uniform_real_distribution<double>(-6, 6)(g));
        thr[i] = std::max(0.0, T[i] + k * std::uniform_real_distribution<double>(-4, 4)(g));
    }
}

double (*sim::speedOverride)(double) = nullptr;
double (*sim::rpmOverride)(double) = nullptr;

Truth sim::truth() {
    const double t = elapsedS();
    static double RPM[8], SPD[8], THR[8];
    static bool init = false;
    if (!init) { levels(RPM, SPD, THR); init = true; }
    Truth r;
    r.rpm = rpmOverride ? rpmOverride(t) : t < 8 ? 800 : profile(RPM, 8, 2.5, t);
    r.speed = speedOverride ? speedOverride(t) : t < 8 ? 0 : profile(SPD, 8, 3.0, t);
    r.throttle = t < 8 ? 0 : profile(THR, 8, 2.2, t);
    r.coolant = 20 + std::min(70.0, t * 0.5);
    if (ecu.coolantCycle) r.coolant = t < 130 ? 20 + t * 0.5 : 85 + 4 * std::sin((t - 130) * 2 * M_PI / 50);
    r.gear = r.speed < 15 ? 1 : r.speed < 30 ? 2 : r.speed < 50 ? 3 : r.speed < 70 ? 4 : 5;
    r.brake = std::fmod(t, 7.0) < 1.2;
    r.lights = t >= 60 && t < 120;
    return r;
}

double sim::timingNow() {
    const Truth v = truth();
    if (!ecu.ownTiming) return 10 + v.rpm / 200;
    static const double L[] = {10, 24, 16, 32, 12, 28, 20, 36};
    return elapsedS() < 8 ? 10 : profile(L, 8, 3.1, elapsedS());
}
double sim::battVolts() {
    // Held at a level for 8 s at a time, as loads switch in and out.
    static const double L[] = {12.8, 13.6, 14.4, 13.2, 14.0, 12.9, 14.3, 13.5,
                               13.0, 14.2, 13.3, 12.7, 13.9, 13.4, 14.1, 13.7};
    return L[(int)(elapsedS() / 8) & 15];
}
double sim::iatNow() {
    if (ecu.iatWithCoolantS <= 0) return 25;
    const double t = elapsedS(), warm = 0.4 * truth().coolant + 7;
    if (t < ecu.iatWithCoolantS) return warm;
    return std::max(25.0, warm - (warm - 25) * std::min(1.0, (t - ecu.iatWithCoolantS) / 30));
}

static uint8_t s_cnt = 0;

sim::Body sim::body;
static double s_turnSince = -1;       ///< When the lamp's flashing started.
bool sim::turnLampLit() {
    if (!body.turnLeft && !body.turnRight) { s_turnSince = -1; return false; }
    const double t = elapsedS();
    if (s_turnSince < 0) s_turnSince = t;
    return std::fmod(t - s_turnSince, 0.7) < 0.35;   // lit first, like a flasher
}

/** The body/transmission frame (see Body); due every 50 ms while enabled. */
static void bodyFrame(uint64_t now) {
    static uint64_t due = 0;
    if (!body.enabled) { due = 0; return; }
    if (due > now) return;
    due = due && now - due < 50250 ? due + 50250 : now + 50250;
    static uint8_t cnt = 0;
    uint8_t lever = 7;
    switch (body.lever) { case 'P': lever = 0; break; case 'R': lever = 1; break;
                          case 'N': lever = 2; break; case 'D': lever = 4; break; default: break; }
    // The same lever as scattered bits too: P bit 24, D bit 30, N bit 39 held
    // low only in N, R bit 42 - and bit 27, which flips every 1.5 s by itself.
    const char lv = body.lever;
    const uint8_t b3 = (uint8_t)((lv == 'P' ? 0x01 : 0) | (lv == 'D' ? 0x40 : 0) |
                                 (((int)(elapsedS() / 1.5)) & 1 ? 0x08 : 0));
    const uint8_t b4 = lv == 'N' ? 0x00 : 0x80;
    const uint8_t b5 = lv == 'R' ? 0x04 : 0x00;
    const bool lit = turnLampLit();
    const uint8_t b2 = (uint8_t)((lit && body.turnLeft ? 1 : 0) | (lit ? 2 : 0) | (body.turnRight ? 4 : 0));
    const twai_message_t m = frame(0x3D1, {(uint8_t)(lever << 4), body.doors, b2, b3, b4, b5, 0, cnt++});
    if (tcmSee(m)) deliver(m);
}

sim::Gearbox sim::gearbox;
/** What the gearbox is doing (see Gearbox): byte 6 of 0x253, and bit 54 of 0x252. */
static uint8_t gearboxState() {
    if (gearbox.lever == 'R') return 0x40;
    if (gearbox.lever == 'D' && truth().speed > gearbox.lockKmh) return 0x40;
    return 0x1B;
}
/** The gearbox frame (see Gearbox); due every 20 ms while enabled. */
static void gearboxFrame(uint64_t now) {
    static uint64_t due = 0;
    if (!gearbox.enabled) { due = 0; return; }
    if (due > now) return;
    due = due && now - due < 20100 ? due + 20100 : now + 20100;
    static uint8_t cnt = 0;
    const char lv = gearbox.lever;
    const uint8_t field = lv == 'P' ? 3 : lv == 'R' ? 2 : lv == 'N' ? 1 : 0;
    const uint8_t b1 = (lv == 'P' || lv == 'N') ? 0x02 : 0x00;
    // Byte 2: the engine torque the gearbox works with - or, as on the car,
    // something that follows the ignition timing in steps of 1.66 degrees.
    const uint8_t torque = ecu.ownTiming ? (uint8_t)std::lround((timingNow() + 65.66) / 1.66)
                                         : (uint8_t)(40 + truth().throttle * 0.25);
    const twai_message_t m = frame(0x253, {cnt++, b1, torque, (uint8_t)(field << 4), 0, 0, gearboxState(), 0});
    if (tcmSee(m)) deliver(m);
}

sim::Vdc sim::vdc;
sim::OtherCar sim::otherCar;
/** The stability control frame (see Vdc); due every 20 ms while enabled. */
static void vdcFrame(uint64_t now) {
    static uint64_t due = 0;
    if (!vdc.enabled) { due = 0; return; }
    if (due > now) return;
    due = due && now - due < 20100 ? due + 20100 : now + 20100;
    const double t = elapsedS(), v = truth().speed / 3.6;
    const double dv = (truth().speed - (speedOverride ? speedOverride(t - 0.05)
                                                      : truth().speed)) / 3.6 / 0.05;
    const double lon = dv / 9.80665 + std::sin(vdc.pitchDeg * M_PI / 180.0),
                 lat = v * vdc.yawDegS * M_PI / 180.0 / 9.80665 + std::sin(vdc.rollDeg * M_PI / 180.0);
    const int16_t y = (int16_t)std::lround(vdc.yawDegS * 100), la = (int16_t)std::lround(lat * 1000),
                  lo = (int16_t)std::lround(lon * 1000);
    const twai_message_t m = frame(0x0D4, {(uint8_t)y, (uint8_t)(y >> 8), (uint8_t)la, (uint8_t)(la >> 8),
                                           (uint8_t)lo, (uint8_t)(lo >> 8), 0, 0});
    if (tcmSee(m)) deliver(m);
}

/** @return When the next broadcast is due. */
static uint64_t carFrames(uint64_t now, std::map<uint32_t, uint64_t> &next) {
    bodyFrame(now);
    gearboxFrame(now);
    vdcFrame(now);
    const Truth v = truth();
    struct Def { uint32_t id; uint32_t periodUs; };
    static const Def DEFS[] = {{0x002, 10000}, {0x231, 10000}, {0x232, 20000}, {0x252, 20000},
                               {0x3B1, 50000}, {0x360, 100000}, {0x491, 100000}, {0x331, 100000},
                               {0x332, 100000}, {0x705, 1000000}, {0x706, 1000000}};
    for (const Def &d : DEFS) {
        uint64_t &due = next[d.id];
        if (due > now) continue;
        // On its own clock, as an ECU sends it; a clock more than a period
        // behind (the bus was silenced) starts again from now. The car's
        // modules run on their own crystals, not the master's: 0.5 % apart
        // here, so the master's radio does not lock to the car's frames the
        // way a single simulated clock would make it.
        const uint64_t per = d.periodUs * 1005 / 1000;
        due = due && now - due < per ? due + per : now + per;
        s_cnt++;
        twai_message_t m = {};
        const double t = elapsedS();
        switch (d.id) {
            case 0x002: {
                const int16_t st = (int16_t)(std::sin(t / 3.0) * 900);   // steering x0.1 deg
                m = frame(0x002, {(uint8_t)st, (uint8_t)(st >> 8), s_cnt, 0x70, 0x09, 0x7A, 0, 0});
                break;
            }
            case 0x231: {
                const uint16_t r4 = otherCar.enabled ? 0 : (uint16_t)(v.rpm * 4);
                m = frame(0x231, {s_cnt, 0x00, (uint8_t)r4, (uint8_t)(r4 >> 8),
                                  (uint8_t)(rng() & 0xFF), 0x49, 0x27, (uint8_t)(s_cnt & 0x0F)});
                break;
            }
            case 0x232:
                m = frame(0x232, {(uint8_t)std::lround(v.throttle / 0.392157), 0x10,
                                  (uint8_t)((int)v.gear | 0x40), 0, 0, 0, 0, (uint8_t)(s_cnt & 0x0F)});
                break;
            case 0x252: {
                const uint16_t s = otherCar.enabled ? 0 : (uint16_t)(v.speed / 0.05625);
                const uint8_t b6 = gearbox.enabled ? (uint8_t)(0x81 | (gearboxState() & 0x40)) : 0x81;
                m = frame(0x252, {0x80, 0x00, (uint8_t)(s >> 8), (uint8_t)s, 0x68,
                                  (uint8_t)(rng() & 3), b6, (uint8_t)(s_cnt & 7)});
                break;
            }
            case 0x3B1:
                m = frame(0x3B1, {0, (uint8_t)(v.lights ? 0x10 : 0), 0xFD, 0, 0,
                                  (uint8_t)(0x01 | (v.brake ? 0x04 : 0)), 0, 0});
                break;
            case 0x360:
                m = frame(0x360, {0, 0, 0, (uint8_t)(v.coolant + 40), 0, 0, 0, 0});
                break;
            case 0x491:
                m = frame(0x491, {0, 0, 0, (uint8_t)(120 - t * 0.02), 0, 0, 0, 0});
                break;
            case 0x331: m = frame(0x331, {(uint8_t)(t * 2.5), 0, 0, 0, 0, 0, 0, 0}); break;
            case 0x332: m = frame(0x332, {s_cnt, (uint8_t)(s_cnt * 7), 0, 0, 0, 0, 0, 0}); break;
            case 0x705:
                if (ecu.maf705) {
                    uint16_t q = (uint16_t)std::lround(v.rpm * v.throttle / 1000.0 / 0.005);
                    if (ecu.dfco705 && v.rpm > 1000.0 && ((int)t % 7) == 0) q = 0;
                    m = frame(0x705, {0x11, 0x60, 0x33, (uint8_t)q, (uint8_t)(q >> 8), 0x66, 0x77, 0x88});
                } else {
                    m = frame(d.id, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88});
                }
                break;
            default:    m = frame(d.id, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}); break;
        }
        if (tcmSee(m)) deliver(m);      // the TCM watches the ECM's broadcasts
    }
    uint64_t soonest = UINT64_MAX;
    for (const Def &d : DEFS) soonest = std::min(soonest, next[d.id]);
    if (body.enabled) soonest = std::min<uint64_t>(soonest, now + 50250);
    if (vdc.enabled) soonest = std::min<uint64_t>(soonest, now + 20100);
    if (gearbox.enabled) soonest = std::min<uint64_t>(soonest, now + 20100);
    // Another car's layout (sim::otherCar): engine speed, the car's speed, four wheels.
    if (otherCar.enabled) {
        static const Def ODEFS[] = {{0x140, 10000}, {0x0D4, 20000}, {0x0D1, 20000}};
        for (const Def &d : ODEFS) {
            uint64_t &due = next[d.id];
            if (due <= now) {
                const uint64_t per = d.periodUs * 1005 / 1000;
                due = due && now - due < per ? due + per : now + per;
                s_cnt++;
                const double t = elapsedS();
                twai_message_t m = {};
                if (d.id == 0x140) {
                    const uint32_t mask = (1u << otherCar.rpmBits) - 1;
                    const uint32_t flag = ((int)(t / 0.7) & 1) ? 1u << otherCar.rpmBits : 0u;
                    const uint32_t w = ((uint32_t)std::lround(v.rpm) & mask) | flag;
                    m = frame(0x140, {s_cnt, 0x00, (uint8_t)w, (uint8_t)(w >> 8), 0x3C, 0, 0,
                                      (uint8_t)(s_cnt & 0x0F)});
                } else if (d.id == 0x0D1) {
                    const uint16_t s = (uint16_t)std::lround(v.speed / 0.05625);
                    m = frame(0x0D1, {(uint8_t)s, (uint8_t)(s >> 8), s_cnt, 0, 0, 0, 0, 0});
                } else {
                    const double turn = 0.005 * std::sin(t / 3.0);  // as the steering (0x002) turns
                    const double k[4] = {1 - turn, 1 + turn, 1 - 0.8 * turn, 1 + 0.8 * turn};
                    uint8_t b[8];
                    for (int w = 0; w < 4; w++) {
                        const uint16_t s = (uint16_t)std::lround(std::max(0.0, v.speed * k[w]) / 0.05625);
                        b[2 * w] = (uint8_t)s;
                        b[2 * w + 1] = (uint8_t)(s >> 8);
                    }
                    m = frame(0x0D4, {b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]});
                }
                if (tcmSee(m)) deliver(m);
            }
            soonest = std::min(soonest, next[d.id]);
        }
    }
    // Stress: many more identifiers than the census holds, each at 20 Hz,
    // spread over time as a real bus would carry them (not in one burst).
    static uint64_t extraLast = 0;
    static int extraNext = 0;
    if (faults.extraIds) {
        const uint64_t dt = extraLast ? now - extraLast : 0;
        extraLast = now;
        const int n = (int)std::min<uint64_t>(faults.extraIds, dt * faults.extraIds / 50000 + 1);
        for (int k = 0; k < n; k++, extraNext = (extraNext + 1) % faults.extraIds) {
            uint16_t e = 0;
            if (faults.extraEngine) {
                const double t = elapsedS();
                e = (uint16_t)std::max(0.0, truth().rpm * (1.0 + 0.002 * extraNext) +
                                            600.0 * std::sin(t / (2.0 + 0.37 * extraNext)));
            }
            deliver(frame(0x500 + extraNext, {(uint8_t)extraNext, s_cnt, (uint8_t)e, (uint8_t)(e >> 8), 0, 0, 0, 0}));
        }
    }
    // Frames that each carry a value of their own (valueOf), at 20 Hz each.
    static uint64_t valueLast = 0;
    static int valueNext = 0;
    if (faults.valueIds) {
        const uint64_t dt = valueLast ? now - valueLast : 0;
        valueLast = now;
        const int n = (int)std::min<uint64_t>(faults.valueIds, dt * faults.valueIds / 50000 + 1);
        for (int k = 0; k < n; k++, valueNext = (valueNext + 1) % faults.valueIds) {
            const uint16_t val = (uint16_t)valueOf(valueNext);
            deliver(frame(0x600 + valueNext, {(uint8_t)valueNext, 0, (uint8_t)val, (uint8_t)(val >> 8), 0, 0, 0, 0}));
        }
        soonest = std::min<uint64_t>(soonest, now + 50000 / faults.valueIds + 1);
    }
    return soonest;
}

/* ═══════════════════════════ OBD-II responders ═══════════════════════════ */

static const uint8_t ECM_PIDS[] = {0x01, 0x03, 0x04, 0x05, 0x06, 0x07, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
                                   0x10, 0x11, 0x13, 0x14, 0x15, 0x1C, 0x1F, 0x20, 0x21, 0x2E, 0x2F,
                                   0x30, 0x31, 0x33, 0x3C, 0x40, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
                                   0x49, 0x4A, 0x4C};
static const uint8_t TCM_PIDS[] = {0x01, 0x05, 0x0D, 0x20, 0x21};

static const uint8_t FEW_PIDS[] = {0x05, 0x0C, 0x0D, 0x11};

template <size_t N>
static bool has(const uint8_t (&set)[N], uint8_t pid) {
    if (ecu.fewPids && N > 8) {                  // the engine ECU's list only
        for (uint8_t p : FEW_PIDS) if (p == pid) return true;
        return false;
    }
    for (uint8_t p : set) if (p == pid) return true;
    // (The engine ECU's list only: the TCM's stays as it is.)
    return ecu.supportAllPids && N > 8 && pid >= 1 && pid <= 0xA6;
}

template <size_t N>
static void bitmap(const uint8_t (&set)[N], uint8_t base, uint8_t out[4]) {
    std::memset(out, 0, 4);
    if (ecu.fewPids && N > 8) {
        for (uint8_t p : FEW_PIDS)
            if (p > base && p <= base + 32) out[(p - base - 1) / 8] |= (uint8_t)(0x80 >> ((p - base - 1) % 8));
        return;
    }
    for (uint8_t p : set)
        if (p > base && p <= base + 32) {
            const int i = p - base - 1;
            out[i / 8] |= (uint8_t)(0x80 >> (i % 8));
        }
    if (ecu.supportAllPids && N > 8)
        for (int p = base + 1; p <= base + 32 && p <= 0xA6; p++) {
            const int i = p - base - 1;
            out[i / 8] |= (uint8_t)(0x80 >> (i % 8));
        }
}

/** Service-01 data bytes for @p pid from the car's state; returns the count. */
static int obdData(uint8_t pid, uint8_t *d) {
    const Truth v = truth();
    const double t = elapsedS();
    auto pct = [](double p) { return (uint8_t)std::lround(std::max(0.0, std::min(100.0, p)) * 2.55); };
    switch (pid) {
        case 0x01: d[0] = 0x00; d[1] = (uint8_t)(ecu.selfTests >> 16); d[2] = (uint8_t)(ecu.selfTests >> 8); d[3] = (uint8_t)ecu.selfTests; return 4;
        case 0x03: d[0] = 2; d[1] = 0; return 2;
        case 0x04: d[0] = pct(v.throttle * 0.8 + 15); return 1;
        case 0x05: d[0] = (uint8_t)(v.coolant + 40); return 1;
        case 0x06: case 0x07: d[0] = 128 + 3; return 1;
        case 0x0B: d[0] = (uint8_t)(30 + v.throttle * 0.8); return 1;
        case 0x0C: { const uint16_t r = (uint16_t)(v.rpm * 4); d[0] = r >> 8; d[1] = r & 0xFF; return 2; }
        case 0x0D: d[0] = otherCar.enabled ? (uint8_t)std::floor(v.speed) : (uint8_t)std::lround(v.speed); return 1;
        case 0x0E: d[0] = ecu.ownTiming ? (uint8_t)std::lround((timingNow() + 64) * 2)
                                        : (uint8_t)((10 + v.rpm / 200 + 64) * 2);
                   return 1;
        case 0x0F: d[0] = (uint8_t)std::lround(iatNow() + 40); return 1;
        case 0x10: { const uint16_t m = (uint16_t)(v.rpm * v.throttle / 10); d[0] = m >> 8; d[1] = m & 0xFF; return 2; }
        case 0x11: d[0] = pct(v.throttle); return 1;
        case 0x13: d[0] = 0x03; return 1;
        case 0x14: case 0x15: d[0] = 90; d[1] = 0xFF; return 2;
        case 0x1C: d[0] = 1; return 1;
        case 0x1F: { const uint16_t s = (uint16_t)t; d[0] = s >> 8; d[1] = s & 0xFF; return 2; }
        case 0x21: d[0] = 0; d[1] = 0; return 2;
        case 0x2E: d[0] = 20; return 1;
        case 0x2F: d[0] = pct(60 - t * 0.01); return 1;
        case 0x30: d[0] = 12; return 1;
        case 0x31: d[0] = 0x04; d[1] = 0xD2; return 2;
        case 0x33: d[0] = 101; return 1;
        case 0x3C: { const uint16_t c = (uint16_t)((500 + 40) * 10); d[0] = c >> 8; d[1] = c & 0xFF; return 2; }
        case 0x42: { const uint16_t mv = sim::others.battRamp ? (uint16_t)std::lround(sim::battVolts() * 1000)
                                                               : (uint16_t)(14100 + 200 * std::sin(t)); d[0] = mv >> 8; d[1] = mv & 0xFF; return 2; }
        case 0x43: { const uint16_t l = pct(v.throttle); d[0] = 0; d[1] = (uint8_t)l; return 2; }
        case 0x44: d[0] = 0x80; d[1] = 0x00; return 2;
        case 0x45: case 0x47: case 0x49: case 0x4A: case 0x4C: d[0] = pct(v.throttle); return 1;
        case 0x46: d[0] = 22 + 40; return 1;
        default:
            if (ecu.supportAllPids) { std::memset(d, 0x40, 4); return 4; }
            return 0;
    }
}

static void obdReply(uint32_t fromId, uint8_t pid, const uint8_t *data, int n, uint64_t at) {
    twai_message_t m = {};
    m.identifier = fromId;
    m.data_length_code = 8;
    m.data[0] = (uint8_t)(2 + n);
    m.data[1] = 0x41;
    m.data[2] = pid;
    std::memcpy(&m.data[3], data, n);
    schedule(at, m);
}

/** The ECU is on a slow SSM2 answer until then (ecu.ssmSlow): what is
 *  asked meanwhile is answered after it. */
static uint64_t s_ecmBusyUntil = 0;

static void obdRequest(uint32_t id, uint8_t pid) {
    obdRequests++;
    const uint64_t now = simrtos::nowUs();
    const bool functional = id == 0x7DF;
    static int n = 0;
    const bool drop = ecu.dropReplyEveryN && ++n % ecu.dropReplyEveryN == 0;
    // Engine ECU.
    if (ecu.obdEnabled && (functional || ecu.obdPhysical) && !drop) {
        uint8_t d[4];
        const uint64_t from = std::max(now, s_ecmBusyUntil);
        if ((pid & 0x1F) == 0 && pid <= 0xC0) {
            if (pid == 0 || has(ECM_PIDS, pid)) { bitmap(ECM_PIDS, pid, d); obdReply(0x7E8, pid, d, 4, from + ecu.replyLatencyUs); }
        } else if (has(ECM_PIDS, pid)) {
            const int k = obdData(pid, d);
            if (pid == 0x01 && ecu.ecmMilOn) d[0] = 0x81;          // lamp on, one code
            uint64_t at = from + ecu.replyLatencyUs;
            if (!functional && ecu.pendingPid && pid == ecu.pendingPid) {
                // "Still working" first, the value later.
                schedule(at, frame(0x7E8, {0x03, 0x7F, 0x01, 0x78, 0, 0, 0, 0}));
                at += ecu.pendingUs;
            }
            obdReply(0x7E8, pid, d, k, at);
        } else if (!functional && ecu.obdNrcUnsupported) {
            schedule(now + ecu.replyLatencyUs, frame(0x7E8, {0x03, 0x7F, 0x01, 0x31, 0, 0, 0, 0}));
        }
    }
    // Transmission ECU: functional requests only, and FIRST (faster).
    if (functional && ecu.tcmEnabled) {
        uint8_t d[4];
        if ((pid & 0x1F) == 0 && pid <= 0xC0) {
            if (pid == 0 || has(TCM_PIDS, pid)) { bitmap(TCM_PIDS, pid, d); obdReply(0x7E9, pid, d, 4, now + ecu.tcmLatencyUs); }
        } else if (has(TCM_PIDS, pid)) {
            const int k = obdData(pid, d);
            obdReply(0x7E9, pid, d, k, now + ecu.tcmLatencyUs);
        }
    }
}

int sim::ecmPidAnswer(uint8_t pid, uint8_t *d) {
    if ((pid & 0x1F) == 0 && pid <= 0xC0) {
        if (pid != 0 && !has(ECM_PIDS, pid)) return -1;
        bitmap(ECM_PIDS, pid, d);
        return 4;
    }
    if (!has(ECM_PIDS, pid)) return -1;
    return obdData(pid, d);
}

/* ═══════════════════════════ SSM2 responder ══════════════════════════════ */

/* One ISO 15765-2 node per computer: the engine ECU (0x7E0 -> 0x7E8, SSM2 and
 * the OBD-II services that need more than a single frame) and the TCM (0x7E1
 * -> 0x7E9). Each assembles a request, answers it, and sends a long answer
 * as a first frame whose consecutive frames follow the master's flow control. */
struct IsoNode {
    const char *name;
    uint32_t reqId, rspId;
    struct { std::vector<uint8_t> buf; size_t total = 0; uint8_t sn = 0; bool active = false; } rx;
    struct { std::vector<uint8_t> msg; size_t off = 0; uint8_t sn = 1; bool waitingFc = false; } tx;
};
static IsoNode s_ecmNode{"ECM", 0x7E0, 0x7E8}, s_tcmNode{"TCM", 0x7E1, 0x7E9};
static IsoNode s_biuNode{"BIU", 0x750, 0x758}, s_meterNode{"meter", 0x7C0, 0x7D0};
static IsoNode s_vdcNode{"VDC", 0x7DE, 0x764}, s_vdc7b0Node{"VDC7B0", 0x7B0, 0x7B8};
static IsoNode s_srsNode{"SRS", 0x780, 0x788};
static IsoNode s_epsNode{"EPS", 0x18DA30F1, 0x18DAF130};
sim::OthersSim sim::others;
std::map<uint32_t, int> sim::isoRequests;
int sim::codesCleared = 0;
int sim::ssmInits = 0;
int sim::wrongRateFlags = 0;
int sim::wrongRateTx = 0;
int sim::obd29Requests = 0;

static uint8_t ssmByte(uint32_t a) {
    if (ecu.ssmOverride) {
        const int own = ecu.ssmOverride(a);
        if (own >= 0) return (uint8_t)own;
    }
    const Truth v = truth();
    const uint16_t rpm4 = (uint16_t)(v.rpm * 4);
    const uint16_t odo2 = (uint16_t)(ecu.odometerKm / 2);
    switch (a) {
        case 0x07: return (uint8_t)std::lround((v.throttle * 0.8 + 15) * 2.55);
        case 0x08: return (uint8_t)(v.coolant + 40);
        case 0x0A:
            if (ecu.trimDither) {       // a step either side of zero, changing every 0.7 s
                static const int8_t D[] = {0, 1, 0, -1, 0, 0, 1, -1, 0, 1, 0, -1, -1, 0, 1, 0};
                return (uint8_t)(128 + D[(int)(elapsedS() / 0.7) & 15]);
            }
            return 128;
        case 0x09: case 0x0B: case 0x0C: return 128;
        case 0x0D: return (uint8_t)(30 + v.throttle * 0.8);
        case 0x0E: return rpm4 >> 8;
        case 0x0F: return rpm4 & 0xFF;
        case 0x10: return (uint8_t)std::lround(v.speed);
        case 0x11: return ecu.ownTiming ? (uint8_t)std::lround(timingNow() * 2 + 128)
                                        : (uint8_t)((10 + v.rpm / 200) * 2 + 128);
        case 0x12: return (uint8_t)std::lround(iatNow() + 40);
        case 0x15: return (uint8_t)std::lround(v.throttle * 2.55);
        case 0x1C: return (uint8_t)std::lround((sim::others.battRamp ? sim::battVolts() : 14.1) / 0.08);
        case 0x20: return 20;
        case 0x22: return v.rpm > 3500 ? 125 : 128;           // knock correction
        case 0x23: return 101;
        case 0x24: return (uint8_t)(128 - 70 + v.throttle);
        case 0x29: return (uint8_t)std::lround(v.throttle * 2.55);
        case 0x3C: return 65;                                 // Intake VVT R
        case 0x3D: return 65;                                 // Intake VVT L
        case 0x46: return 128;                                // lambda 1.0
        case 0x4A: return (uint8_t)(v.gear - 1);
        case 0x10E: return odo2 >> 8;                        // odometer, 2 km a count
        case 0x10F: return odo2 & 0xFF;
        case 0x113: return 95 + 40;
        case 0x62: return ecu.psSwitch ? 0x04 : 0;            // bit 3 = power steering switch
        case 0x64: return v.lights ? 0x08 : 0;                // bit 4 = lights
        case 0x121: return v.brake ? 0x48 : 0;                // brake + stop light
        default: return 0;
    }
}

/** A frame from node @p n: 29-bit when its reply ID is above 0x7FF. */
static twai_message_t nodeFrameOut(const IsoNode &n) {
    twai_message_t m = frame(n.rspId, {});
    m.extd = n.rspId > 0x7FF;
    return m;
}

static void nodeSend(IsoNode &n, const std::vector<uint8_t> &msg, uint64_t at) {
    // Still waiting for our flow control for its last long answer: that one
    // was abandoned.
    if (n.tx.waitingFc) { sim::isoAbandoned++; n.tx.waitingFc = false; }
    if (msg.size() <= 7) {
        twai_message_t m = nodeFrameOut(n);
        m.data[0] = (uint8_t)msg.size();
        std::memcpy(&m.data[1], msg.data(), msg.size());
        schedule(at, m);
        return;
    }
    twai_message_t m = nodeFrameOut(n);
    m.data[0] = (uint8_t)(0x10 | ((msg.size() >> 8) & 0x0F));
    m.data[1] = (uint8_t)(msg.size() & 0xFF);
    std::memcpy(&m.data[2], msg.data(), 6);
    schedule(at, m);
    n.tx.msg = msg; n.tx.off = 6; n.tx.sn = 1; n.tx.waitingFc = true;   // CFs follow our flow control
}

uint32_t sim::ssmLost = 0, sim::ssmSlowed = 0, sim::ssmBlocks = 0;
/** @return false when the answer to this read never comes (ecu.ssmLoseEveryN);
 *          else @p at put off if it is a slow one (ecu.ssmSlow). */
static bool ssmReadGoes(uint32_t addr, uint32_t n, uint64_t &at) {
    static int lose = 0;
    if (ecu.ssmIgnore && addr <= ecu.ssmIgnore && ecu.ssmIgnore < addr + n) return false;
    if (ecu.ssmLoseEveryN && ++lose % ecu.ssmLoseEveryN == 0) { sim::ssmLost++; return false; }
    if (const uint32_t us = ecu.ssmSlow ? ecu.ssmSlow(addr) : 0) {
        sim::ssmSlowed++;
        at = s_ecmBusyUntil = std::max(simrtos::nowUs(), s_ecmBusyUntil) + us;
    }
    return true;
}
static void ssmHandle(const std::vector<uint8_t> &req) {
    ssmRequests++;
    uint64_t at = std::max(simrtos::nowUs(), s_ecmBusyUntil) + (ecu.ssmLatencyUs ? ecu.ssmLatencyUs : ecu.replyLatencyUs);
    if (req[0] == 0xAA) {
        std::vector<uint8_t> r = {0xEA, 0xA1, 0x10, 0x09, 0x5B, 0x44, 0x3C, 0x41, 0x07};
        if (ecu.ssmPartialCaps) {
            // Real 2009 Legacy B4 5B443C4107 capability flags (96 bytes):
            // 0x113 Oil temp (cap 35, bit 5) = 0; 0x03C VVT R (cap 7, bit 8) = 1.
            static const uint8_t CAPS[96] = {
                0xF3,0xFA,0xC9,0x8C,0x82,0x06,0xFC,0xA8,0x00,0x10,0x00,0x4E,0xCE,0x54,0xFD,0xB8,
                0x00,0x00,0x0F,0x20,0x00,0x00,0x00,0x00,0x00,0xDC,0x00,0x00,0x5D,0x1F,0x70,0x80,
                0xF0,0xE4,0x00,0x00,0x53,0xFB,0x00,0xF5,0xE9,0x8E,0x00,0x00,0x00,0x01,0x2D,0xF1,
                0xA0,0x00,0xA8,0x00,0x00,0x00,0x00,0x00,0xE0,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
                0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
                0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
            };
            r.insert(r.end(), CAPS, CAPS + 96);
        } else {
            for (int i = 0; i < 96; i++) r.push_back(0xFF);   // every parameter supported
        }
        if (ecu.ssmShortInit) r.resize(9 + ecu.ssmShortInit);
        if (ecu.ssmDamagedInit) for (size_t i = 9; i < r.size(); i += 2) r[i] = 0;
        nodeSend(s_ecmNode, r, at);
        return;
    }
    if (req[0] == 0xA8 && req.size() >= 5 && (req.size() - 2) % 3 == 0) {
        const size_t n = (req.size() - 2) / 3;
        bool bad = false;
        std::vector<uint8_t> r = {0xE8};
        for (size_t i = 0; i < n; i++) {
            const uint32_t a = (uint32_t)req[2 + 3 * i] << 16 | req[3 + 3 * i] << 8 | req[4 + 3 * i];
            sim::ssmAddrReads[a]++;
            if (ecu.ssmBadAddress && a == ecu.ssmBadAddress) bad = true;
            r.push_back(ssmByte(a));
        }
        if (bad || (ecu.ssmMaxAddrs && (int)n > ecu.ssmMaxAddrs)) {
            if (bad) ssmReadsWithBad++;
            const uint8_t nrc = (!bad && ecu.ssmMaxAddrs && (int)n > ecu.ssmMaxAddrs) ? ecu.ssmSizeNrc : 0x31;
            nodeSend(s_ecmNode, {0x7F, 0xA8, nrc}, at);
            return;
        }
        if (ssmReadGoes((uint32_t)req[2] << 16 | req[3] << 8 | req[4], 1, at)) nodeSend(s_ecmNode, r, at);
        return;
    }
    if (req[0] == 0xA0) {
        sim::ssmBlocks++;
        if (ecu.ssmBlock == EcuConfig::BLOCK_SILENT) return;
        if (ecu.ssmBlock != EcuConfig::BLOCK_NONE && req.size() == 6) {
            const uint32_t a = (uint32_t)req[2] << 16 | req[3] << 8 | req[4];
            const int n = req[5] + 1;
            if (ecu.ssmBlockHole && a <= ecu.ssmBlockHole && ecu.ssmBlockHole < a + n) {
                nodeSend(s_ecmNode, {0x7F, 0xA0, 0x31}, at);
                return;
            }
            std::vector<uint8_t> r = {0xE0};
            for (int i = 0; i < n; i++) {
                sim::ssmAddrReads[a + i]++;
                r.push_back(ecu.ssmBlock == EcuConfig::BLOCK_WRONG ? (uint8_t)(0x0C + 29 * i) : ssmByte(a + i));
            }
            if (ssmReadGoes(a, (uint32_t)n, at)) nodeSend(s_ecmNode, r, at);
            return;
        }
    }
    nodeSend(s_ecmNode, {0x7F, req[0], 0x11}, at);       // service not supported
}

/** The codes a computer holds now: its own list, and what the TCM model
 *  latched (P1718 in the TCM, P0700 in the ECM). */
static std::vector<uint16_t> codesOf(bool tcm, uint8_t svc) {
    std::vector<uint16_t> c;
    if (svc == 0x03) {
        c = tcm ? ecu.tcmStored : ecu.ecmStored;
        if (tcm && T.p1718)  c.push_back(0x1718);
        if (!tcm && T.p0700) c.push_back(0x0700);
    } else if (svc == 0x07) {
        c = tcm ? ecu.tcmPending : ecu.ecmPending;
    }
    return c;
}

/** The OBD-II services carried by ISO-TP: codes, clear, vehicle information. */
static void obdIsoHandle(IsoNode &n, const std::vector<uint8_t> &req, bool functional) {
    const bool tcm = &n == &s_tcmNode;
    const uint8_t svc = req[0];
    const uint64_t at = simrtos::nowUs() + (tcm ? ecu.tcmLatencyUs : ecu.replyLatencyUs);
    auto refuse = [&](uint8_t code) { if (!functional) nodeSend(n, {0x7F, svc, code}, at); };
    if (ecu.ignoreIso && ecu.ignoreIso(tcm, svc)) return;
    if (svc == 0x3E && ecu.skipTesterPresent) return;
    if (svc == 0x01 && tcm && req.size() >= 2 && req[1] == 0x00) {
        uint8_t d[4];
        bitmap(TCM_PIDS, 0x00, d);
        nodeSend(n, {0x41, 0x00, d[0], d[1], d[2], d[3]}, at);
        return;
    }
    if (svc == 0x01 && !tcm && !functional && req.size() >= 3 && req.size() <= 7) {
        obdRequests++;
        if (!ecu.obdMultiPid) { refuse(0x12); return; }
        static int dropMulti = 0;
        if (ecu.dropReplyEveryN && ++dropMulti % ecu.dropReplyEveryN == 0) return;
        if (ecu.obdMultiLose > 0) { ecu.obdMultiLose--; return; }
        std::vector<uint8_t> r = {0x41};
        for (size_t i = 1; i < req.size() && (int)i <= ecu.obdMultiMax; i++) {
            const uint8_t pid = req[i];
            uint8_t d[4];
            if ((pid & 0x1F) == 0 && pid <= 0xC0) {
                if (pid == 0 || has(ECM_PIDS, pid)) {
                    bitmap(ECM_PIDS, pid, d);
                    r.push_back(pid);
                    r.insert(r.end(), d, d + 4);
                }
            } else if (has(ECM_PIDS, pid)) {
                const int k = obdData(pid, d);
                if (k > 0) {
                    if (pid == 0x01 && ecu.ecmMilOn) d[0] = 0x81;
                    r.push_back(pid);
                    r.insert(r.end(), d, d + k);
                }
            }
        }
        if (r.size() == 1) {
            if (ecu.obdNrcUnsupported) refuse(0x31);
            return;
        }
        nodeSend(n, r, at);
        return;
    }
    if (tcm && !functional && (sim::others.bmLegacy || ecu.tcmUdsOnly)) {
        if (svc == 0x22 && req.size() == 3) {
            if (req[1] == 0x10 && req[2] == 0x17) {
                nodeSend(n, {0x62, 0x10, 0x17, (uint8_t)std::clamp(ecu.cvtfTempC + 50, 0, 255)}, at);
                return;
            }
            if (req[1] == 0xF1 && req[2] == 0x87) {
                std::vector<uint8_t> r = {0x62, 0xF1, 0x87};
                for (char ch : std::string("31711AJ250 CVT")) r.push_back((uint8_t)ch);
                nodeSend(n, r, at);
                return;
            }
            refuse(0x31);
            return;
        }
        if (ecu.tcmUdsOnly && svc == 0x19 && req.size() >= 3 && req[1] == 0x02) {
            std::vector<uint8_t> r = {0x59, 0x02, 0xFF};
            for (uint16_t x : codesOf(true, 0x03)) { r.push_back(x >> 8); r.push_back(x & 0xFF); r.push_back(0x00); r.push_back(0x08); }
            for (uint16_t x : codesOf(true, 0x07)) { r.push_back(x >> 8); r.push_back(x & 0xFF); r.push_back(0x00); r.push_back(0x04); }
            nodeSend(n, r, at);
            return;
        }
        if (ecu.tcmUdsOnly && svc == 0x14 && req.size() == 4) {
            if (ecu.clearNeedsEngineOff && truth().rpm > 0) { refuse(0x22); return; }
            ecu.tcmStored.clear(); ecu.tcmPending.clear(); T.p1718 = false;
            sim::codesCleared++;
            nodeSend(n, {0x54}, at);
            return;
        }
        if (ecu.tcmUdsOnly && (svc == 0x03 || svc == 0x07 || svc == 0x0A || svc == 0x04)) {
            refuse(0x11);
            return;
        }
    }
    if (svc == 0x03 || svc == 0x07 || svc == 0x0A) {
        if (svc == 0x0A && !ecu.permanentCodes) { refuse(0x11); return; }
        const std::vector<uint16_t> c = codesOf(tcm, svc);
        std::vector<uint8_t> r = {(uint8_t)(svc + 0x40), (uint8_t)c.size()};
        for (uint16_t x : c) { r.push_back(x >> 8); r.push_back(x & 0xFF); }
        nodeSend(n, r, at);
        return;
    }
    if (svc == 0x04) {
        if (ecu.clearNeedsEngineOff && truth().rpm > 0) { refuse(0x22); return; }
        if (tcm) { ecu.tcmStored.clear(); ecu.tcmPending.clear(); T.p1718 = false; }
        else     { ecu.ecmStored.clear(); ecu.ecmPending.clear(); T.p0700 = false; }
        sim::codesCleared++;
        nodeSend(n, {0x44}, at);
        return;
    }
    if (svc == 0x09 && req.size() >= 2 && !tcm && ecu.vehicleInfo) {
        std::vector<uint8_t> r = {0x49, req[1]};
        if (req[1] == 0x02) {
            r.push_back(1);
            for (char ch : ecu.vin) r.push_back((uint8_t)ch);
        } else if (req[1] == 0x04) {
            r.push_back(1);
            const std::string cal = "A2WC522N";
            for (int i = 0; i < 16; i++) r.push_back(i < (int)cal.size() ? (uint8_t)cal[i] : 0);
        } else if (req[1] == 0x06) {
            r.push_back(1);
            for (uint8_t b : {0x1A, 0x2B, 0x3C, 0x4D}) r.push_back(b);
        } else { refuse(0x12); return; }
        nodeSend(n, r, at);
        return;
    }
    refuse(0x11);                                       // service not supported
}

/** The other computers (sim::others): present, who they are, their blocks. */
static void otherHandle(IsoNode &n, const std::vector<uint8_t> &req, bool functional) {
    sim::OthersSim &o = sim::others;
    o.asked.push_back((uint64_t)n.reqId << 8 | req[0]);
    const uint64_t at = simrtos::nowUs() + ecu.replyLatencyUs;
    auto refuse = [&](uint8_t code) { nodeSend(n, {0x7F, req[0], code}, at); };
    if (o.hidden7DE && &n == &s_vdcNode) {
        if (req[0] == 0x3E || functional) return;            // never "are you there"
        if (req[0] == 0xAA) { nodeSend(n, {0xEA, 0xB2, 0x04, 0xFF, 0x0B, 0x24, 0x88, 0x00, 0x07}, at); return; }
        if (req[0] == 0x21 && req.size() == 2 && req[1] == 0x10) {
            o.reads++;
            nodeSend(n, {0x61, 0x10, (uint8_t)(o.doorDriver ? 1 : 0), 0x00, 0x5A}, at);
            return;
        }
        if (req[0] == 0x22 && o.quiet7DE) return;
        refuse(0x12);
        return;
    }
    if (req[0] == 0x3E) { nodeSend(n, {0x7E, 0x00}, at); return; }
    if (functional) return;                      // the rest only to its own address
    const bool biu = &n == &s_biuNode, meter = &n == &s_meterNode,
               vdc = (&n == &s_vdcNode || &n == &s_vdc7b0Node), srs = &n == &s_srsNode;

    // DiagnosticSessionControl (10 <mode> -> 50 <mode>) in BM Legacy mode
    if (o.bmLegacy && req[0] == 0x10 && req.size() >= 2) {
        if (biu) o.biuExtSession = (req[1] != 0x01 && req[1] != 0x81);
        nodeSend(n, {0x50, req[1]}, at);
        return;
    }
    // KWP2000 ReadDTCByStatus (18 ...) on BIU, SRS, Meter in BM Legacy mode
    if (o.bmLegacy && req[0] == 0x18 && (biu || srs || meter)) {
        if (req.size() == 4 && req[1] != 0x00 && req[1] != 0x02) { refuse(0x12); return; }
        const auto &dtcs = biu ? o.biuDtcs : srs ? o.srsDtcs : o.meterDtcs;
        std::vector<uint8_t> r = {0x58, (uint8_t)dtcs.size()};
        for (const auto &p : dtcs) { r.push_back(p.first >> 8); r.push_back(p.first & 0xFF); r.push_back(p.second); }
        nodeSend(n, r, at);
        return;
    }
    // UDS ReadDTCInformation (19 02 ...) on VDC (0x7B0) & EPS in BM Legacy mode
    if (o.bmLegacy && req[0] == 0x19 && (vdc || &n == &s_epsNode)) {
        if (req.size() < 3 || req[1] != 0x02) { refuse(0x12); return; }
        std::vector<uint8_t> r = {0x59, 0x02, 0xFF};
        if (vdc) {
            for (const auto &p : o.vdcDtcs) {
                r.push_back(p.first >> 8); r.push_back(p.first & 0xFF); r.push_back(0x00); r.push_back(p.second);
            }
        }
        nodeSend(n, r, at);
        return;
    }
    // DTC Clear (14 ...) in BM Legacy mode
    if (o.bmLegacy && req[0] == 0x14) {
        if ((vdc || &n == &s_epsNode) && req.size() == 4) {
            if (vdc) { o.vdcDtcs.clear(); o.vdcCleared++; }
            nodeSend(n, {0x54}, at);
            return;
        }
        if ((biu || srs || meter) && req.size() == 3) {
            // Simulate Subaru BIU accepting group 0x4000 (or 0xFF00 for SRS/Meter)
            if (biu && req[1] == 0xFF && req[2] == 0x00) { refuse(0x31); return; } // forces fallback to 14 40 00!
            if (biu)   { o.biuDtcs.clear();   o.biuCleared++; }
            if (srs)   { o.srsDtcs.clear();   o.srsCleared++; }
            if (meter) { o.meterDtcs.clear(); o.meterCleared++; }
            nodeSend(n, {0x54, req[1], req[2]}, at);
            return;
        }
        refuse(0x13);
        return;
    }

    if (req[0] == 0x1A && req.size() == 2 && req[1] == 0x80 && (biu || meter || vdc || srs)) {
        std::vector<uint8_t> r = {0x5A, 0x80};
        const char *tag = biu ? "88281AJ000 BIU" : meter ? "85002AJ000 METER" : srs ? "98221AJ000 SRS" : "27596AJ000 VDC";
        for (char ch : std::string(tag)) r.push_back((uint8_t)ch);
        nodeSend(n, r, at);
        return;
    }
    // BIU Customization Write (3B 8A / 3B 8C) in BM Legacy mode
    if (o.bmLegacy && biu && req[0] == 0x3B && req.size() >= 4) {
        if (o.biuNeedsSession && !o.biuExtSession) { refuse(0x7F); return; }
        if (req[1] == 0x8A && req.size() == 5) {
            std::memcpy(o.biu52, &req[2], 3);
            o.biuWrites++;
            nodeSend(n, {0x7B, 0x8A}, at);
            return;
        }
        if (req[1] == 0x8C && req.size() == 7) {
            std::memcpy(o.biu53, &req[2], 5);
            o.biuWrites++;
            nodeSend(n, {0x7B, 0x8C}, at);
            return;
        }
        refuse(0x31);
        return;
    }
    if (req[0] == 0x30 && req.size() >= 3) {
        o.ioAsked.push_back({req[1], req[2]});
        if (!biu) { refuse(0x11); return; }                // no output control
        if (req[1] != 0x01 && req[1] != 0x02 && req[1] != 0x10) { refuse(0x31); return; }
        if (o.bmLegacy && req[2] == 0x07) {
            if (o.biuNeedsSession && !o.biuExtSession) { refuse(0x7F); return; }
            o.actuated++;
            o.lastOutId  = req[1];
            o.lastOutVal = req.size() >= 4 ? req[3] : 0;
            o.outHolding = true;
            nodeSend(n, {0x70, req[1], 0x07}, at);
            return;
        }
        if (o.bmLegacy && req[2] == 0x00) {
            o.outHolding = false;
            o.outReleased++;
            nodeSend(n, {0x70, req[1], 0x00}, at);
            return;
        }
        if (req[2] != 0x01) { o.actuated++; nodeSend(n, {0x70, req[1], req[2]}, at); return; }
        const uint8_t st = req[1] == 0x10 ? (o.defogOn ? 1 : 0) : req[1] == 0x01 ? 0x03 : 0;
        nodeSend(n, {0x70, req[1], 0x01, st}, at);
        return;
    }
    if (req[0] == 0x21 && req.size() == 2 && (biu || meter)) {
        if (biu && o.bmLegacy) {
            if (req[1] == 0x30) {
                std::vector<uint8_t> r = {0x61, 0x30};
                r.insert(r.end(), o.biu30, o.biu30 + 8);
                o.reads++; nodeSend(n, r, at); return;
            }
            if (req[1] == 0x40) {
                const uint8_t vBatt = (uint8_t)std::lround(13.8 / 0.0843);
                const uint8_t vBack = (uint8_t)std::lround(12.6 / 0.0843);
                const uint8_t vIgn  = (uint8_t)std::lround(13.7 / 0.0843);
                const uint8_t vAcc  = (uint8_t)std::lround(13.6 / 0.0843);
                const uint8_t amb   = (uint8_t)std::clamp((int)std::lround((o.ambientC + 40.0) * 2.0), 0, 255);
                o.reads++;
                nodeSend(n, {0x61, 0x40, vBatt, vBack, vIgn, vAcc, 100, 150, 120, amb, 80, 110, 160, 2}, at);
                return;
            }
            if (req[1] == 0x41) {
                const Truth tv = truth();
                const uint16_t ws = (uint16_t)std::lround(tv.speed / 0.05625);
                const uint16_t fc = 450;
                o.reads++;
                nodeSend(n, {0x61, 0x41, (uint8_t)(ws & 0xFF), (uint8_t)(ws >> 8), 0, 0, 3, 0, 0,
                             (uint8_t)(fc & 0xFF), (uint8_t)(fc >> 8), (uint8_t)(tv.coolant + 40), 0, o.cvtStage, 4}, at);
                return;
            }
            if (req[1] == 0x52) {
                o.reads++;
                nodeSend(n, {0x61, 0x52, o.biu52[0], o.biu52[1], o.biu52[2]}, at);
                return;
            }
            if (req[1] == 0x53) {
                std::vector<uint8_t> r = {0x61, 0x53};
                r.insert(r.end(), o.biu53, o.biu53 + 5);
                o.reads++; nodeSend(n, r, at); return;
            }
            if (req[1] == 0x54) {
                o.reads++;
                nodeSend(n, {0x61, 0x54, (uint8_t)(o.factoryMode ? 1 : 0)}, at);
                return;
            }
        }
        if (biu && req[1] == 0x50) {
            std::vector<uint8_t> r = {0x61, 0x50};
            std::vector<uint8_t> d(16, 0);
            d[0] = (uint8_t)(o.lightsSw ? 0x10 : 0);
            d[1] = (uint8_t)((o.doorDriver ? 1 : 0) | (o.doorPass ? 2 : 0) | (o.doorRR ? 4 : 0) |
                             (o.doorRL ? 8 : 0) | (o.boot ? 0x10 : 0) |
                             (o.cvtPaddleUp ? 0x20 : 0) | (o.cvtPaddleDown ? 0x40 : 0));
            d[4] = (uint8_t)(o.handbrake ? 1 : 0);
            d[5] = 0x40;                                  // something that never moves
            d[7] = (uint8_t)(o.cvtfLamp ? 0x10 : 0);
            if (o.battRamp) d[8] = (uint8_t)std::lround(sim::battVolts() * 10);   // the battery, 0.1 V a count
            r.insert(r.end(), d.begin(), d.end());
            o.reads++;
            nodeSend(n, r, at);
            return;
        }
        if (biu && req[1] == 0x51) {
            o.reads++;
            nodeSend(n, {0x61, 0x51, (uint8_t)(o.lightsSw ? 1 : 0), (uint8_t)(o.lightsSw ? 1 : 0), 0}, at);
            return;
        }
        if (meter && req[1] == 0x01) {
            o.reads++;
            nodeSend(n, {0x61, 0x01, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC}, at);
            return;
        }
        refuse(0x31);                                     // no such block
        return;
    }
    if (o.acDids && biu && req[0] == 0x22 && req.size() == 3) {
        static const struct { uint16_t did; uint8_t b[4]; } LISTS[] = {
            {0x0000, {0x00, 0x01, 0x00, 0x00}}, {0x4100, {0xC0, 0x01, 0xFD, 0x01}}, {0x4120, {0xE4, 0x00, 0xD8, 0x01}},
            {0x4140, {0x00, 0x01, 0xC0, 0x01}}, {0x4160, {0xDC, 0x01, 0x00, 0x01}}, {0x4180, {0x40, 0x00, 0x60, 0x01}},
            {0x41A0, {0x00, 0x00, 0x00, 0x00}}};
        const uint16_t did = (uint16_t)(req[1] << 8 | req[2]);
        for (const auto &l : LISTS) {
            if (l.did != did) continue;
            nodeSend(n, {0x62, req[1], req[2], l.b[0], l.b[1], l.b[2], l.b[3]}, at);
            return;
        }
        for (const auto &l : LISTS) {
            if (l.did < 0x4100 || did <= l.did || did > l.did + 31) continue;
            const int k = did - l.did - 1;
            if (!(l.b[k / 8] & (0x80 >> (k % 8)))) break;
            o.reads++;
            if (did == 0x4101) nodeSend(n, {0x62, req[1], req[2], o.acBlower}, at);
            else nodeSend(n, {0x62, req[1], req[2], (uint8_t)(did & 0xFF), 0x40}, at);
            return;
        }
        refuse(0x31);
        return;
    }
    if (req[0] == 0x22 && req.size() == 3 && &n == &s_epsNode) {
        if (req[1] == 0xF1 && req[2] == 0x97) { nodeSend(n, {0x62, 0xF1, 0x97, 'E', 'P', 'S'}, at); return; }
        refuse(0x31);
        return;
    }
    refuse(0x11);                                         // service not supported
}

/** Does this node answer @p svc? */
static void nodeHandle(IsoNode &n, const std::vector<uint8_t> &req, bool functional) {
    if (req.empty()) return;
    if (&n == &s_biuNode || &n == &s_meterNode || &n == &s_vdcNode || &n == &s_vdc7b0Node ||
        &n == &s_srsNode || &n == &s_epsNode) {
        otherHandle(n, req, functional);
        return;
    }
    const bool tcm = &n == &s_tcmNode;
    if (!tcm && (req[0] == 0xAA || req[0] == 0xA8 || req[0] == 0xA0)) {
        if (!functional && ecu.ssmEnabled) ssmHandle(req);
        else if (!functional && ecu.ssmRefuse)
            nodeSend(n, {0x7F, req[0], 0x11}, simrtos::nowUs() + ecu.replyLatencyUs);
        if (req[0] == 0xAA) sim::ssmInits++;
        return;
    }
    if (tcm  && (!ecu.tcmEnabled || (!functional && !ecu.tcmPhysical))) return;
    if (!tcm && (!ecu.obdEnabled || (!functional && !ecu.obdPhysical))) return;
    obdIsoHandle(n, req, functional);
}

/** A frame the master sent to this node (or to everyone, @p functional). */
static void nodeFrame(IsoNode &n, const twai_message_t &m, bool functional) {
    const uint64_t now = simrtos::nowUs();
    const uint8_t pci = m.data[0] & 0xF0;
    if (pci == 0x30) {                                    // our flow control for its reply
        if (functional) return;
        if (!n.tx.waitingFc) { simLog('E', "SIM-BUG: flow control to the %s with no reply in progress", n.name); return; }
        if ((m.data[0] & 0x0F) == 2) { n.tx.waitingFc = false; return; }   // overflow: abort
        n.tx.waitingFc = false;
        const bool ecm = &n == &s_ecmNode;
        uint64_t t = now + (ecm ? ecu.cfFirstUs : 500);
        static int replies = 0;
        size_t end = n.tx.msg.size();
        // Cut: after its first consecutive frame - or, for a reply that would
        // be complete with that one, before it. (The fixed "6 + 7" read past a
        // reply of 12 bytes or fewer, and never ended.)
        if (&n == &s_ecmNode && ecu.ssmCutEveryN && ++replies % ecu.ssmCutEveryN == 0)
            end = n.tx.msg.size() > 6 + 7 ? 6 + 7 : std::min<size_t>(end, 6);
        while (n.tx.off < end) {
            twai_message_t cf = nodeFrameOut(n);
            cf.data[0] = (uint8_t)(0x20 | (n.tx.sn++ & 0x0F));
            const size_t k = std::min((size_t)7, n.tx.msg.size() - n.tx.off);
            std::memcpy(&cf.data[1], &n.tx.msg[n.tx.off], k);
            n.tx.off += k;
            schedule(t, cf);
            t += ecm ? ecu.cfGapUs : 600;
        }
        return;
    }
    if (pci == 0x00) {
        const uint8_t len = m.data[0] & 0x0F;
        if (len >= 1 && len <= 7) nodeHandle(n, std::vector<uint8_t>(m.data + 1, m.data + 1 + len), functional);
        return;
    }
    if (functional) { simLog('E', "SIM-BUG: a multi-frame request to 0x7DF"); return; }
    if (pci == 0x10) {
        n.rx.total = (size_t)(m.data[0] & 0x0F) << 8 | m.data[1];
        n.rx.buf.assign(m.data + 2, m.data + 8);
        n.rx.sn = 1;
        n.rx.active = true;
        twai_message_t fc = nodeFrameOut(n);
        fc.data[0] = 0x30; fc.data[2] = ecu.ssmStmin;
        schedule(now + 1000, fc);
        return;
    }
    if (pci == 0x20) {
        if (!n.rx.active) { simLog('E', "SIM-BUG: consecutive frame to the %s with no first frame", n.name); return; }
        if ((m.data[0] & 0x0F) != (n.rx.sn & 0x0F)) {
            simLog('E', "SIM-BUG: consecutive frame out of order (got %u, want %u)",
                   m.data[0] & 0x0F, n.rx.sn & 0x0F);
            n.rx.active = false;
            return;
        }
        n.rx.sn++;
        const size_t k = std::min((size_t)7, n.rx.total - n.rx.buf.size());
        n.rx.buf.insert(n.rx.buf.end(), m.data + 1, m.data + 1 + k);
        if (n.rx.buf.size() >= n.rx.total) {
            n.rx.active = false;
            nodeHandle(n, n.rx.buf, false);
        }
    }
}

/* ═════════════════════════ our transmissions ═════════════════════════════ */

esp_err_t twai_transmit(const twai_message_t *m, TickType_t) {
    if (!C.installed) return ESP_ERR_INVALID_STATE;
    if (C.mode == TWAI_MODE_LISTEN_ONLY) return ESP_ERR_NOT_SUPPORTED;
    if (!C.txAttached) {
        simLog('E', "SIM-BUG: transmit with the TX pad routed away from the controller");
        return ESP_FAIL;
    }
    if (C.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;
    if (C.inReset) {
        // The driver still says RUNNING (a TEC write of ours put the controller
        // in reset mode): in reset mode the transmit-buffer addresses are the
        // acceptance filter, so the frame overwrites the filter, the transmit
        // command is ignored, and the driver waits for a completion that never
        // comes - every later transmit queues behind it.
        sim::txInReset++;
        simLog('E', "SIM-BUG: transmit while the controller is in reset mode");
        return ESP_FAIL;
    }
    if (C.txPending) {                                   // the buffer is taken: queue it
        if (C.txq.size() >= 16) return ESP_ERR_TIMEOUT;
        C.txq.push_back(*m);
        return ESP_OK;
    }
    if (sim::xcvrSilentNow()) {
        // The CAN Pal's transmitter is off (SLNT high): the controller sends,
        // the transceiver drives nothing, and the start bit reads back
        // recessive - a bit error, the frame lost. The master must never get
        // here: SLNT is low whenever the pad is live.
        sim::txIntoSilentXcvr++;
        simLog('E', "SIM-BUG: frame 0x%03X handed over with the CAN Pal silent (SLNT high)",
               (unsigned)m->identifier);
        C.busErrors++;
        C.tec += 8;
        eccLatch(0, 0, 0x03, C.tec > 255);                 // bit error, sending, start of frame
        raiseAlert(TWAI_ALERT_BUS_ERROR);
        if (C.tec > 255) { C.tec = 128; C.state = TWAI_STATE_BUS_OFF; raiseAlert(TWAI_ALERT_BUS_OFF); }
        return ESP_OK;
    }
    if ((int)C.rateKbps != sim::busKbps) sim::wrongRateTx++;
    if (faults.nobodyAcks || (int)C.rateKbps != sim::busKbps) {   // nobody to acknowledge it
        transmitted.push_back({simrtos::nowUs(), *m});
        C.txPending = true;
        C.txFrame = *m;
        C.txLastUs = simrtos::nowUs();
        return ESP_OK;
    }
    transmitted.push_back({simrtos::nowUs(), *m});
    if (faults.errorPerOwnFrame > 0 && urand() < faults.errorPerOwnFrame) {
        C.busErrors++;
        C.tec += 8;
        const bool bo = C.tec > 255;
        eccLatch(0, 0, 0x0A, bo);                          // bit error, sending, data field
        raiseAlert(TWAI_ALERT_BUS_ERROR);
        if (C.tec >= 128) raiseAlert(TWAI_ALERT_ERR_PASS);
        if (bo) {
            C.tec = 128;                                   // SJA1000 bus-off recovery counter
            C.state = TWAI_STATE_BUS_OFF;
            raiseAlert(TWAI_ALERT_BUS_OFF);
            return ESP_OK;                                  // the frame is lost
        }
    } else if (C.tec) {
        C.tec--;
    }
    flagCheck();
    // A 29-bit car hears OBD-II only in that form, and answers it as an
    // 11-bit one would (schedule() puts the answers on 0x18DAF1xx).
    twai_message_t asked = *m;
    if (ecu.obd29) {
        if (!m->extd && (m->identifier == 0x7DF || m->identifier == 0x7E0 || m->identifier == 0x7E1))
            asked.identifier = 0;                          // not this car's form: ignored
        else if (m->extd && m->identifier == 0x18DB33F1) { asked.identifier = 0x7DF; asked.extd = 0; }
        else if (m->extd && m->identifier == 0x18DA10F1) { asked.identifier = 0x7E0; asked.extd = 0; }
        else if (m->extd && m->identifier == 0x18DA18F1) { asked.identifier = 0x7E1; asked.extd = 0; }
        if (asked.identifier != m->identifier || asked.extd != m->extd) sim::obd29Requests++;
        m = &asked;
    }
    if (!m->extd && (m->identifier == 0x7DF || m->identifier == 0x7E0 || m->identifier == 0x7E1)) {
        // What was asked of whom (single-frame OBD-II services but 01).
        if ((m->data[0] & 0xF0) == 0 && m->data[1] != 0x01 && m->data[1] < 0x10)
            sim::isoRequests[(m->identifier << 8) | m->data[1]]++;
        if (m->identifier != 0x7E1 && m->data[0] == 0x02 && m->data[1] == 0x01)
            obdRequest(m->identifier, m->data[2]);
        else if (m->identifier == 0x7E0) nodeFrame(s_ecmNode, *m, false);
        else if (m->identifier == 0x7E1) nodeFrame(s_tcmNode, *m, false);
        else { nodeFrame(s_ecmNode, *m, true); nodeFrame(s_tcmNode, *m, true); }
    } else if (sim::others.enabled) {
        if (!m->extd && m->identifier == s_biuNode.reqId)   nodeFrame(s_biuNode, *m, false);
        if (!m->extd && m->identifier == s_meterNode.reqId) nodeFrame(s_meterNode, *m, false);
        if (!m->extd && sim::others.bmLegacy && m->identifier == s_vdc7b0Node.reqId)
            nodeFrame(s_vdc7b0Node, *m, false);
        if (!m->extd && sim::others.bmLegacy && m->identifier == s_srsNode.reqId)
            nodeFrame(s_srsNode, *m, false);
        if (!m->extd && (sim::others.func700 || sim::others.hidden7DE) && m->identifier == s_vdcNode.reqId)
            nodeFrame(s_vdcNode, *m, false);
        if (!m->extd && sim::others.func700 && m->identifier == 0x700) {
            nodeFrame(s_biuNode, *m, true);
            nodeFrame(s_vdcNode, *m, true);
        }
        if (!m->extd && sim::others.injectStrayOn720 && m->identifier == 0x720) {
            sim::others.injectStrayOn720 = false;          // one-shot stray reply: fails PH_VERIFY
            schedule(simrtos::nowUs() + 2000, frame(0x76E, {0x02, 0x7E, 0x00, 0, 0, 0, 0, 0}));
        }
        if (m->extd && m->identifier == s_epsNode.reqId)    nodeFrame(s_epsNode, *m, false);
        if (m->extd && m->identifier == 0x18DB33F1)         nodeFrame(s_epsNode, *m, true);
    }
    return ESP_OK;
}

esp_err_t twai_clear_transmit_queue() {
    if (!C.installed) return ESP_ERR_INVALID_STATE;
    C.txq.clear();                    // the frame in the buffer stays
    return ESP_OK;
}

/**
 * A frame in the transmit buffer with nobody to acknowledge it: retransmitted
 * back to back for as long as the controller is on the bus. Each attempt
 * (about 130 bit times with its error frame) is an acknowledgement error,
 * which raises TEC by 8 only while error-active. Once someone acknowledges
 * it, or the abort command lets the attempt end, the buffer frees and the
 * driver loads the next queued frame.
 */
static void txService(uint64_t now) {
    if (!C.installed || !C.txPending) return;
    const uint64_t dt = now - C.txLastUs;
    C.txLastUs = now;
    if (C.state != TWAI_STATE_RUNNING || C.inReset || !C.txAttached) return;
    if (faults.nobodyAcks && !C.txAbort) {
        sim::deadBusTxUs += dt;
        const uint32_t attempts = std::max<uint32_t>(1, (uint32_t)(dt / 260));
        C.busErrors += attempts;
        eccLatch(3, 0, 0x19);                              // other error, sending, ACK slot
        for (uint32_t i = 0; i < attempts && C.tec < 128; i++) C.tec += 8;
        raiseAlert(TWAI_ALERT_BUS_ERROR);
        if (C.tec >= 128) raiseAlert(TWAI_ALERT_ERR_PASS);
        flagCheck();
        return;
    }
    if (C.txAbort) { sim::deadBusTxUs += std::min<uint64_t>(dt, 260); C.txFailed++; }
    C.txPending = C.txAbort = false;
    if (!C.txq.empty()) {
        C.txFrame = C.txq.front();
        C.txq.pop_front();
        C.txPending = true;
        transmitted.push_back({now, C.txFrame});
    }
}

/* ═════════════════════════════ the bus task ═════════════════════════════ */

static void busTask(void *) {
    std::map<uint32_t, uint64_t> next;
    uint64_t lastIdle = 0;
    for (;;) {
        const uint64_t now = simrtos::nowUs();
        // The CAN Pal: SLNT goes high with the TX pad off the controller, and
        // low only with it on (txPadRecessive / txPadAttach).
        if (sim::xcvrSlntPin >= 0 && C.installed && !C.txAttached && sim::pinLevel(sim::xcvrSlntPin) == 0)
            sim::slntLowOffBus++;
        while (!s_pending.empty() && s_pending.begin()->first <= now) {
            const twai_message_t m = s_pending.begin()->second;
            s_pending.erase(s_pending.begin());
            s_isReply = true;
            deliver(m);
            s_isReply = false;
        }
        radioCallbacks(now);
        txService(now);
        if (faults.rxStallEveryMs && faults.rxStallMs) {
            static uint64_t nextStall = 0;
            if (!nextStall) nextStall = now + faults.rxStallEveryMs * 1000ull;
            if (now >= nextStall) {
                nextStall = now + faults.rxStallEveryMs * 1000ull;
                C.rxHoldUntil = now + faults.rxStallMs * 1000ull;
                masterBusStall();                  // as the master's own flash writes do
            }
        }
        const uint64_t nextCar = faults.silenceBus ? UINT64_MAX : carFrames(now, next);
        tcmEvaluate(now);
        for (int i = 0; i < faults.burstFramesPerMs * 5; i++)          // 5 ms per pass
            deliver(frame(0x600 + (i & 0x3F), {(uint8_t)i, 0, 0, 0, 0, 0, 0, 0}));
        if (faults.idleErrorsPerSec > 0 && C.installed && C.state == TWAI_STATE_RUNNING &&
            urand() < faults.idleErrorsPerSec * (now - lastIdle) / 1e6) {
            C.busErrors++;
            eccLatch(1, 1, 0x1B);                          // form error, receiving, ACK delimiter
            if (C.mode != TWAI_MODE_LISTEN_ONLY) C.rec++;    // frozen in listen-only
            raiseAlert(TWAI_ALERT_BUS_ERROR);
        }
        lastIdle = now;
        if (faults.busOffNow && C.installed && C.mode == TWAI_MODE_NORMAL && C.state == TWAI_STATE_RUNNING) {
            faults.busOffNow = false;
            C.tec = 128;
            C.state = TWAI_STATE_BUS_OFF;
            eccLatch(0, 0, 0x03, true);                    // bit error sending SOF, frozen by bus-off
            raiseAlert(TWAI_ALERT_BUS_OFF);
            flagCheck();
        }
        if (C.installed && C.state == TWAI_STATE_RECOVERING && now >= C.recoveryDoneAt) {
            C.state = TWAI_STATE_STOPPED;
            C.tec = C.rec = 0;
            raiseAlert(TWAI_ALERT_BUS_RECOVERED);
            flagCheck();
        }
        uint64_t wake = std::min(now + (C.txPending ? 1000 : 5000), nextCar);
        if (!s_pending.empty()) wake = std::min(wake, s_pending.begin()->first);
        if (!s_airDone.empty()) wake = std::min(wake, s_airDone.front().at);
        if (!s_toMaster.empty()) wake = std::min(wake, s_toMaster.front().at);
        simrtos::sleepUs(std::max<uint64_t>(wake, now + 100) - now);
    }
}

void sim::start() {
    s_startUs = simrtos::nowUs();
    simrtos::createTask(busTask, "bus", nullptr, 20);
}

/* ── register-level access (hal/twai_ll.h), as the master's erratum fix uses ── */
twai_dev_t TWAI;
static bool s_tecWrittenInReset = false;
void twai_ll_enter_reset_mode(twai_dev_t *) {
    // On the chip reset mode aborts a transmission without the interrupt the
    // driver waits for: its transmit state would be stuck from then on.
    if (C.txPending && C.state == TWAI_STATE_RUNNING)
        simLog('E', "SIM-BUG: reset mode entered with a frame of ours in the transmit buffer");
    // Each one is a moment the controller is off the bus: deaf to it.
    if (C.installed && C.state == TWAI_STATE_RUNNING) sim::resetModeEntries++;
    /*
     * With interrupts on, the driver's interrupt can run before the exit: in
     * reset mode the receive window's addresses are the acceptance filter
     * (all zero to accept everything), read as a standard frame, ID 0x000, no
     * data, and handed over as received (the car, 2026-12-03). Modelled every
     * time, not only when a frame happens to arrive in those microseconds.
     */
    if (C.installed && C.state == TWAI_STATE_RUNNING && simrtos::g_criticalDepth == 0) {
        simLog('E', "SIM-BUG: reset mode entered with interrupts on - the TWAI interrupt can take "
                    "the acceptance filter for a frame (ID 0x000)");
        if (C.rx.size() < C.rxLen) {
            C.rx.push_back(twai_message_t{});
            sim::junkFrames++;
            simrtos::notify(&C.rxw);
        }
    }
    C.inReset = true;
}
void twai_ll_set_cmd_abort_tx(twai_dev_t *) { if (C.txPending) C.txAbort = true; }
void twai_ll_exit_reset_mode(twai_dev_t *)  {
    C.inReset = false;
    // The S3 on the car: a TEC written in reset mode reads back one lower
    // once the controller has left it (faults.tecExitDrop).
    if (s_tecWrittenInReset) C.tec -= std::min(C.tec, faults.tecExitDrop);
    s_tecWrittenInReset = false;
    flagCheck();
}

/**
 * The GPIO matrix routing the TX pad back to the controller, as
 * twai_driver_install() does it (gpio_config, then this call with the TWAI TX
 * signal). The master uses it once the controller is in its bus state.
 */
void esp_rom_gpio_pad_select_gpio(uint32_t) {}

void esp_rom_gpio_connect_out_signal(uint32_t gpio, uint32_t signal, bool outInv, bool oenInv) {
    if ((int)gpio != sim::canTxPin || signal != TWAI_TX_IDX || outInv || oenInv) {
        simLog('E', "SIM-BUG: unexpected GPIO routing (pad %u, signal %u, inv %d/%d)",
               (unsigned)gpio, (unsigned)signal, outInv, oenInv);
        return;
    }
    if (!C.installed) simLog('E', "SIM-BUG: TX pad given to an uninstalled controller");
    if (C.installed && C.mode == TWAI_MODE_LISTEN_ONLY)
        simLog('E', "SIM-BUG: TX pad given to a listen-only controller (the erratum reaches the bus)");
    C.txRouted = true;
    padUpdate();
}
bool twai_ll_is_in_reset_mode(twai_dev_t *) { return C.inReset; }
uint32_t twai_ll_get_rec(twai_dev_t *)      { return C.rec; }
uint32_t twai_ll_get_tec(twai_dev_t *)      { return C.tec; }
void twai_ll_set_tec(twai_dev_t *, uint32_t tec) {
    if (!C.inReset) { simLog('E', "SIM-BUG: TEC written outside reset mode (ignored by the hardware)"); return; }
    if (faults.tecWriteIgnored > 0) { faults.tecWriteIgnored--; return; }
    C.tec = tec;
    s_tecWrittenInReset = true;
}
void twai_ll_set_rec(twai_dev_t *, uint32_t rec) {
    if (!C.inReset) { simLog('E', "SIM-BUG: REC written outside reset mode (ignored by the hardware)"); return; }
    C.rec = rec;
}
