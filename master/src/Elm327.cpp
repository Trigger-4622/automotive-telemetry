/**
 * @file Elm327.cpp
 * @brief Smart Bluetooth LE ELM327 server with zero-spam telemetry synthesis
 *        and coalesced ISO-TP passthrough - see Elm327.h.
 */
#include "Elm327.h"

#include "CanDecoderConfig.h"
#include "Computers.h"
#include "DiagCodes.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Mem.h"
#include "Ssm2.h"

#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_wifi.h>
#endif

/* ═══════════════════════════ BLE radio boundary ═══════════════════════════
 *
 * Kept behind plain C entry points so `test_qemu` can wrap them (`-Wl,--wrap`)
 * without touching anything in `src/`, and `test_host` can drive the exact
 * same byte stream in memory.
 */
extern "C" {
bool elmBleStart(const char *name);
void elmBleStop();
void elmBleSend(const uint8_t *data, size_t len);
bool elmBleIsConnected();
}

/** Why elmBleStart() said no, for the portal (ElmStatus::why): the bridge
 *  switched on and nothing advertising used to look like nothing at all. */
static char s_bleWhy[48] = "";

#ifdef ESP_PLATFORM

static constexpr const char *UUID_SVC_FFF0 = "0000fff0-0000-1000-8000-00805f9b34fb";
static constexpr const char *UUID_CHR_FFF1 = "0000fff1-0000-1000-8000-00805f9b34fb";
static constexpr const char *UUID_CHR_FFF2 = "0000fff2-0000-1000-8000-00805f9b34fb";

static constexpr const char *UUID_SVC_FFE0 = "0000ffe0-0000-1000-8000-00805f9b34fb";
static constexpr const char *UUID_CHR_FFE1 = "0000ffe1-0000-1000-8000-00805f9b34fb";

static BLEServer         *s_bleSrv      = nullptr;
static BLECharacteristic *s_chrFff1     = nullptr;
static BLECharacteristic *s_chrFfe1     = nullptr;
static BLE2902           *s_cccdFff1    = nullptr;
static BLE2902           *s_cccdFfe1    = nullptr;
static volatile bool      s_bleConn     = false;
static volatile bool      s_bleInited   = false;
static volatile uint16_t  s_peerMtu     = 23;
static volatile uint8_t   s_lastProfile = 0;   // 1 = FFF0, 2 = FFE0

class ElmServerCb : public BLEServerCallbacks {
    void onConnect(BLEServer *, esp_ble_gatts_cb_param_t *param) override {
        s_peerMtu = 23;
        s_bleConn = true;
        (void)param;
    }
    void onDisconnect(BLEServer *) override {
        s_bleConn = false;
        s_peerMtu = 23;
        if (s_bleInited) BLEDevice::startAdvertising();
    }
    void onMtuChanged(BLEServer *, esp_ble_gatts_cb_param_t *param) override {
        if (param && param->mtu.mtu >= 23) s_peerMtu = param->mtu.mtu;
    }
};

class ElmWriteCb : public BLECharacteristicCallbacks {
public:
    explicit ElmWriteCb(uint8_t prof) : _prof(prof) {}
    void onWrite(BLECharacteristic *chr) override {
        s_lastProfile = _prof;
        const std::string v = chr->getValue();
        if (!v.empty()) elmFeedBytes(v.data(), v.size());
    }
private:
    uint8_t _prof;
};

static ElmServerCb s_srvCb;
static ElmWriteCb  s_wrFff2(1);
static ElmWriteCb  s_wrFfe1(2);

extern "C" bool elmBleStart(const char *name) {
    if (s_bleInited) return true;
    // ESP32-S3 shares one 2.4 GHz radio between Wi-Fi/ESP-NOW and BLE: software
    // coexistence requires modem power-save on Wi-Fi.
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    const uint32_t heapBefore = ESP.getFreeHeap();
    BLEDevice::init(name && name[0] ? name : "OBDII");
    // BLEDevice::init() says nothing when the controller or the host stack
    // will not start (out of memory, mostly): ask them.
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED ||
        esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
        snprintf(s_bleWhy, sizeof s_bleWhy, "Bluetooth did not start (%u KB free)",
                 (unsigned)(heapBefore / 1024));
        log_e("ELM327 BLE: %s - controller %d, host %d", s_bleWhy,
              (int)esp_bt_controller_get_status(), (int)esp_bluedroid_get_status());
        return false;
    }
    BLEDevice::setMTU(247);
    s_bleSrv = BLEDevice::createServer();
    if (!s_bleSrv) {
        snprintf(s_bleWhy, sizeof s_bleWhy, "no Bluetooth server (%u KB free)",
                 (unsigned)(ESP.getFreeHeap() / 1024));
        log_e("ELM327 BLE: %s", s_bleWhy);
        return false;
    }
    s_bleSrv->setCallbacks(&s_srvCb);

    // Profile 1: Veepeak / Vgate iCar Pro / Viecar (FFF0: FFF1 notify, FFF2 write)
    BLEService *svc1 = s_bleSrv->createService(UUID_SVC_FFF0);
    s_chrFff1 = svc1->createCharacteristic(
        UUID_CHR_FFF1, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
    s_cccdFff1 = new BLE2902();
    s_chrFff1->addDescriptor(s_cccdFff1);
    BLECharacteristic *chrFff2 = svc1->createCharacteristic(
        UUID_CHR_FFF2, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
    chrFff2->setCallbacks(&s_wrFff2);
    svc1->start();

    // Profile 2: HM-10 / LELink / Torque BLE / Car Scanner (FFE0: FFE1 notify+write)
    BLEService *svc2 = s_bleSrv->createService(UUID_SVC_FFE0);
    s_chrFfe1 = svc2->createCharacteristic(
        UUID_CHR_FFE1, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY |
                       BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
    s_cccdFfe1 = new BLE2902();
    s_chrFfe1->addDescriptor(s_cccdFfe1);
    s_chrFfe1->setCallbacks(&s_wrFfe1);
    svc2->start();

    BLEAdvertising *adv = BLEDevice::getAdvertising();
    adv->addServiceUUID(UUID_SVC_FFF0);
    adv->addServiceUUID(UUID_SVC_FFE0);
    adv->setScanResponse(true);
    adv->setMinPreferred(0x06);
    adv->setMaxPreferred(0x12);
    BLEDevice::startAdvertising();
    s_bleInited = true;
    log_i("ELM327 BLE: advertising as '%s' (services FFF0 + FFE0; Bluetooth took %u KB, %u KB left)",
          name && name[0] ? name : "OBDII", (unsigned)((heapBefore - ESP.getFreeHeap()) / 1024),
          (unsigned)(ESP.getFreeHeap() / 1024));
    return true;
}

extern "C" void elmBleStop() {
    if (!s_bleInited) return;
    s_bleConn   = false;
    s_bleInited = false;
    BLEDevice::deinit(false);
}

extern "C" bool elmBleIsConnected() { return s_bleConn; }

extern "C" void elmBleSend(const uint8_t *data, size_t len) {
    if (!s_bleInited || !s_bleConn || !data || !len) return;
    const uint16_t mtu = s_peerMtu;
    const size_t chunkMax = mtu > 23 ? (size_t)(mtu - 3) : 20;
    const bool sub1 = s_cccdFff1 && s_cccdFff1->getNotifications();
    const bool sub2 = s_cccdFfe1 && s_cccdFfe1->getNotifications();
    const bool send1 = sub1 || (!sub2 && s_lastProfile != 2);
    const bool send2 = sub2 || (!sub1 && s_lastProfile == 2);

    for (size_t off = 0; off < len; off += chunkMax) {
        const size_t n = (len - off < chunkMax) ? (len - off) : chunkMax;
        if (send1 && s_chrFff1) {
            s_chrFff1->setValue(const_cast<uint8_t *>(data + off), n);
            s_chrFff1->notify();
        }
        if (send2 && s_chrFfe1) {
            s_chrFfe1->setValue(const_cast<uint8_t *>(data + off), n);
            s_chrFfe1->notify();
        }
        if (off + n < len) vTaskDelay(pdMS_TO_TICKS(2));
    }
}

#else  // !ESP_PLATFORM — host simulator

static bool   s_simBleUp   = false;
static bool   s_simBleConn = false;
static char   s_simTx[8192];
static size_t s_simTxLen   = 0;
static portMUX_TYPE s_simMux = portMUX_INITIALIZER_UNLOCKED;

static const char *s_simStartFails = nullptr;
extern "C" bool elmBleStart(const char *) {
    if (s_simStartFails) { strlcpy(s_bleWhy, s_simStartFails, sizeof s_bleWhy); return false; }
    s_simBleUp = true;
    return true;
}
void elmSimStartFails(const char *why) { s_simStartFails = why; }
extern "C" void elmBleStop()              { s_simBleUp = false; s_simBleConn = false; }
extern "C" bool elmBleIsConnected()       { return s_simBleUp && s_simBleConn; }

extern "C" void elmBleSend(const uint8_t *data, size_t len) {
    if (!data || !len) return;
    portENTER_CRITICAL(&s_simMux);
    for (size_t i = 0; i < len && s_simTxLen + 1 < sizeof(s_simTx); i++)
        s_simTx[s_simTxLen++] = (char)data[i];
    s_simTx[s_simTxLen] = '\0';
    portEXIT_CRITICAL(&s_simMux);
}

void elmSimConnect(bool connected) { s_simBleConn = connected; }

size_t elmSimReadTx(char *out, size_t cap) {
    if (!out || !cap) return 0;
    portENTER_CRITICAL(&s_simMux);
    const size_t n = s_simTxLen < (cap - 1) ? s_simTxLen : (cap - 1);
    memcpy(out, s_simTx, n);
    out[n] = '\0';
    s_simTxLen = 0;
    s_simTx[0] = '\0';
    portEXIT_CRITICAL(&s_simMux);
    return n;
}

void elmSimClearTx() {
    portENTER_CRITICAL(&s_simMux);
    s_simTxLen = 0;
    s_simTx[0] = '\0';
    portEXIT_CRITICAL(&s_simMux);
}

#endif  // ESP_PLATFORM

/* ═══════════════════════════ state & caches ═══════════════════════════════ */

static constexpr size_t RX_RING_CAP     = 1024;
static constexpr size_t CMD_LINE_MAX    = 256;
static constexpr size_t RAW_CACHE_SLOTS = 16;
static constexpr uint32_t MISS_HOLD_MS  = 2000;   // suppress repeated unsupported/silent polls

struct ObdSniffSlot {
    uint32_t atMs  = 0;
    uint32_t rxId  = 0x7E8;
    uint8_t  len   = 0;      // data bytes after `41 <pid>` (1..4)
    uint8_t  d[4]  = {};
    bool     valid = false;
};

struct RawCacheSlot {
    bool     used    = false;
    uint32_t atMs    = 0;
    uint32_t txId    = 0;
    uint32_t rxId    = 0;
    uint8_t  reqLen  = 0;
    uint8_t  req[64] = {};
    IsoResult res    = ISO_NO_REPLY;
    uint8_t  rspLen  = 0;
    uint8_t  rsp[160] = {};
};

struct ElmSession {
    bool     echo      = true;
    bool     linefeeds = false;
    bool     spaces    = true;
    bool     headers   = false;
    bool     autoFmt   = true;   // ATCAF1
    bool     showDlc   = false;  // ATD0
    bool     autoProto = true;   // ATSP0 / ATSPA6
    bool     extProto  = false;  // ATSP7 / ATSP9 (29-bit CAN)
    uint8_t  canPrio   = 0x18;   // ATCP hh (top 5/8 bits of 29-bit header)
    uint32_t txId      = 0;      // 0 = standard OBD-II (0x7E0 / 0x7DF)
    uint32_t rxFilter  = 0;      // 0 = auto from txId
    uint32_t fcTxId    = 0;      // 0 = auto from txId
    uint32_t timeoutMs = 150;    // ATST
    char     lastCmd[CMD_LINE_MAX] = "";

    void resetDefaults() {
        echo      = true;
        linefeeds = false;
        spaces    = true;
        headers   = false;
        autoFmt   = true;
        showDlc   = false;
        autoProto = true;
        extProto  = false;
        canPrio   = 0x18;
        txId      = 0;
        rxFilter  = 0;
        fcTxId    = 0;
        timeoutMs = 150;
    }
};

/* ═══════════════════════════ output helpers ═══════════════════════════════ */

struct OutBuf {
    char   buf[2048];
    size_t len = 0;

    void clear() { len = 0; }
    void putc(char c) {
        if (len + 1 < sizeof(buf)) buf[len++] = c;
    }
    void puts(const char *s) {
        while (s && *s && len + 1 < sizeof(buf)) buf[len++] = *s++;
    }
    void eol(bool lf) {
        putc('\r');
        if (lf) putc('\n');
    }
    void hexByte(uint8_t b, bool trailingSpace = false) {
        static const char HEXC[] = "0123456789ABCDEF";
        putc(HEXC[(b >> 4) & 0xF]);
        putc(HEXC[b & 0xF]);
        if (trailingSpace) putc(' ');
    }
    void hexId(uint32_t id, bool trailingSpace) {
        char tmp[12];
        if (id > 0x7FF) snprintf(tmp, sizeof tmp, "%08X", (unsigned)id);
        else            snprintf(tmp, sizeof tmp, "%03X",  (unsigned)(id & 0x7FF));
        puts(tmp);
        if (trailingSpace) putc(' ');
    }
};

/*
 * Everything the bridge keeps, about 13 KB, taken from the heap when it starts
 * (PSRAM first) and only when elm_on is set. As static tables it took that from
 * every master, bridge on or off - and static RAM is the learner's heap
 * (CLAUDE.md). Nothing here is touched from an interrupt: the receive task
 * writes the sniffed answers, the BLE task the incoming bytes.
 */
struct ElmMem {
    char         rxRing[RX_RING_CAP];
    ObdSniffSlot obdSniff[256];
    uint32_t     pidMissAt[256];
    bool         pidMissed[256];
    RawCacheSlot rawCache[RAW_CACHE_SLOTS];
    ElmSession   sess;
    OutBuf       outBuf;
};

static portMUX_TYPE      s_rxMux    = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE      s_sniffMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_rxSem    = nullptr;
static SemaphoreHandle_t s_statMux  = nullptr;

static ElmMem  *s_m = nullptr;               /**< nullptr: the bridge is off. */
static size_t   s_rxHead = 0, s_rxTail = 0;
static ElmStatus s_status;

/* ═══════════════════════════ passive sniff tap ════════════════════════════ */

void elmSniffObdFrame(uint32_t rxId, const uint8_t *data, uint8_t dlc) {
    if (!s_m || !data || dlc < 4 || (data[0] & 0xF0) != 0) return;
    const uint8_t pciLen = data[0] & 0x0F;
    if (pciLen < 3 || data[1] != 0x41) return;
    const uint8_t pid = data[2];
    const int avail = ((int)pciLen - 2 < (int)dlc - 3) ? ((int)pciLen - 2) : ((int)dlc - 3);
    if (avail < 1 || avail > 4) return;
    // Prefer ECM (0x7E8) when both ECM and TCM answer a shared PID.
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_sniffMux);
    ObdSniffSlot &sl = s_m->obdSniff[pid];
    if (!sl.valid || rxId == 0x7E8 || sl.rxId != 0x7E8) {
        sl.rxId = rxId;
        sl.len  = (uint8_t)avail;
        for (int i = 0; i < avail; i++) sl.d[i] = data[3 + i];
        sl.atMs  = now;
        sl.valid = true;
    }
    portEXIT_CRITICAL(&s_sniffMux);
}

static bool lookupSniffedPid(uint8_t pid, uint8_t out[4], uint8_t &outLen, uint32_t &rxId, uint32_t maxAgeMs) {
    ObdSniffSlot snap;
    portENTER_CRITICAL(&s_sniffMux);
    snap = s_m->obdSniff[pid];
    portEXIT_CRITICAL(&s_sniffMux);
    if (!snap.valid) return false;
    const uint32_t age = millis() - snap.atMs;
    if (age > maxAgeMs) return false;
    memcpy(out, snap.d, snap.len);
    outLen = snap.len;
    rxId   = snap.rxId;
    return true;
}

/** Format one ISO 15765-2 response payload according to active ELM327 flags. */
static void formatIsoReply(OutBuf &out, uint32_t rxId, const uint8_t *rsp, size_t len) {
    if (!len) return;
    const bool sp = s_m->sess.spaces;
    const bool lf = s_m->sess.linefeeds;

    if (!s_m->sess.headers && s_m->sess.autoFmt) {
        if (len <= 7) {
            for (size_t i = 0; i < len; i++)
                out.hexByte(rsp[i], sp && (i + 1 < len));
            out.eol(lf);
            return;
        }
        // Multi-frame ELM327 reassembled view: 3-hex-digit byte count + `0:`, `1:`, ...
        char hdr[8];
        snprintf(hdr, sizeof hdr, "%03X", (unsigned)len);
        out.puts(hdr);
        out.eol(lf);
        size_t off = 0;
        uint8_t seq = 0;
        while (off < len) {
            const size_t chunk = (seq == 0) ? 6 : 7;
            const size_t n = (len - off < chunk) ? (len - off) : chunk;
            snprintf(hdr, sizeof hdr, "%X:", (unsigned)(seq & 0xF));
            out.puts(hdr);
            if (sp) out.putc(' ');
            for (size_t i = 0; i < n; i++)
                out.hexByte(rsp[off + i], sp && (i + 1 < n));
            out.eol(lf);
            off += n;
            seq++;
        }
        return;
    }

    // Raw CAN / Headered view (`ATH1` or `ATCAF0`): emit actual ISO-TP frames.
    if (len <= 7) {
        if (s_m->sess.headers) out.hexId(rxId, sp);
        if (s_m->sess.showDlc) { out.putc('8'); if (sp) out.putc(' '); }
        out.hexByte((uint8_t)(len & 0x0F), sp);
        for (size_t i = 0; i < len; i++)
            out.hexByte(rsp[i], sp && (i + 1 < len || !s_m->sess.autoFmt));
        if (!s_m->sess.autoFmt) {
            for (size_t pad = len + 1; pad < 8; pad++)
                out.hexByte(0x00, sp && (pad + 1 < 8));
        }
        out.eol(lf);
        return;
    }

    // First Frame (`10 <len>` + 6 bytes) + Consecutive Frames (`21`, `22`, ... + 7 bytes)
    if (s_m->sess.headers) out.hexId(rxId, sp);
    if (s_m->sess.showDlc) { out.putc('8'); if (sp) out.putc(' '); }
    out.hexByte((uint8_t)(0x10 | ((len >> 8) & 0x0F)), sp);
    out.hexByte((uint8_t)(len & 0xFF), sp);
    for (size_t i = 0; i < 6; i++)
        out.hexByte(rsp[i], sp && i < 5);
    out.eol(lf);

    size_t off = 6;
    uint8_t sn = 1;
    while (off < len) {
        const size_t n = (len - off < 7) ? (len - off) : 7;
        if (s_m->sess.headers) out.hexId(rxId, sp);
        if (s_m->sess.showDlc) { out.putc('8'); if (sp) out.putc(' '); }
        out.hexByte((uint8_t)(0x20 | (sn & 0x0F)), sp);
        for (size_t i = 0; i < n; i++)
            out.hexByte(rsp[off + i], sp && (i + 1 < n || !s_m->sess.autoFmt));
        if (!s_m->sess.autoFmt) {
            for (size_t pad = n + 1; pad < 8; pad++)
                out.hexByte(0x00, sp && (pad + 1 < 8));
        }
        out.eol(lf);
        off += n;
        sn++;
    }
}

/**
 * How long an exchange the bridge sends waits for its answer: the app's ATST,
 * but never less than the master's own P2CAN (obd_p2can). isoExchange() frees
 * the bus when its wait ends; an answer that comes after it - an ECU taking
 * 35 ms against an app's ATST of 40, or of its own default 150 against the
 * TCM's slower one - would then arrive inside the next request's wait, the
 * mix-up "Asking the car" (CLAUDE.md) is about. An answer that comes sooner
 * still ends the wait at once.
 */
static uint32_t elmWaitMs() {
    const uint32_t p2 = Cfg.obdP2CanMs;
    return s_m->sess.timeoutMs > p2 ? s_m->sess.timeoutMs : p2;
}

/* ═══════════════════════ smart telemetry synthesis ════════════════════════ */

/** Look up a metric or its direct Subaru SSM2 / BIU equivalent. */
static bool lookupMetricSmart(uint16_t id, float &val, uint32_t &ageMs, uint8_t &src) {
    if (metricLookup(id, val, ageMs, src)) return true;
    switch (id) {
        case METRIC_ID_BATT_VOLTAGE:
            if (metricLookup(METRIC_ID_ALT_VOLTAGE, val, ageMs, src)) return true;
            return metricLookup(METRIC_ID_RAIL_12V, val, ageMs, src);
        case METRIC_ID_BARO:
            return metricLookup(METRIC_ID_SSM_ATMOS, val, ageMs, src);
        case METRIC_ID_ODOMETER:
            return metricLookup(METRIC_ID_SSM_ODOMETER, val, ageMs, src);
        default:
            return false;
    }
}

static bool pidIsFast(uint8_t pid) {
    for (size_t i = 0; i < sizeof(OBD_POLL_TABLE) / sizeof(OBD_POLL_TABLE[0]); i++) {
        const ObdPidDef &def = OBD_POLL_TABLE[i];
        if (def.pid == pid && def.period_ms > 0) return def.period_ms <= 250;
    }
    return false;
}

static uint32_t pidFreshLimitMs(uint8_t pid) {
    return pidIsFast(pid) ? (uint32_t)Cfg.elmFastMs : (uint32_t)Cfg.elmSlowMs;
}

static bool metricFreshEnough(uint32_t ageMs, uint8_t src, uint32_t limitMs) {
    // Passive broadcast CAN frames (SRC_RAW) cost zero bus load; accept them up
    // to 250 ms even when elm_fast_ms is set tighter (e.g. 100 ms) so 10 Hz
    // body/chassis broadcast frames never trigger unnecessary OBD-II polls.
    if (src == SRC_RAW && diagBusAlive()) {
        const uint32_t rawLim = limitMs < 250 ? 250 : limitMs;
        return ageMs <= rawLim;
    }
    return ageMs <= limitMs;
}

/**
 * @brief Synthesize SAE J1979 Mode-01 data bytes for @p pid directly from
 *        `MasterTelemetry` using the exact inverse of `OBD_POLL_TABLE`.
 */
static bool encodePidFromTelemetry(uint8_t pid, uint8_t out[4], uint8_t &outLen, uint32_t limitMs) {
    // Seed from any previously sniffed raw frame so readiness/secondary bytes
    // not modelled as separate metrics retain the car's real bits.
    ObdSniffSlot prev;
    portENTER_CRITICAL(&s_sniffMux);
    prev = s_m->obdSniff[pid];
    portEXIT_CRITICAL(&s_sniffMux);

    if (prev.valid) memcpy(out, prev.d, 4);
    else {
        memset(out, 0, 4);
        // Narrowband O2 PIDs 0x14-0x1B: B = 0xFF means not used for fuel trim.
        if ((pid >= 0x14 && pid <= 0x1B)) out[1] = 0xFF;
    }

    bool primaryOk = false;
    bool anyOk     = false;
    uint8_t width  = prev.valid ? prev.len : 0;

    for (size_t i = 0; i < sizeof(OBD_POLL_TABLE) / sizeof(OBD_POLL_TABLE[0]); i++) {
        const ObdPidDef &def = OBD_POLL_TABLE[i];
        if (def.pid != pid) continue;

        const uint8_t endByte = (uint8_t)(def.off + def.bytes);
        if (endByte > width) width = endByte;

        float val = 0;
        uint32_t age = 0;
        uint8_t src = 0;
        const bool have = lookupMetricSmart(def.metric_id, val, age, src) &&
                          metricFreshEnough(age, src, limitMs);
        if (!have) continue;

        anyOk = true;
        if (def.period_ms > 0) primaryOk = true;

        const double scaled = ((double)val - (double)def.offset) / (double)def.scale;
        uint32_t rawField = 0;
        if (def.is_signed && !def.mask) {
            const uint8_t nb = (uint8_t)(def.bytes * 8 - def.shift);
            const int64_t lo = -(1LL << (nb - 1));
            const int64_t hi = (1LL << (nb - 1)) - 1;
            int64_t iv = (int64_t)llround(scaled);
            if (iv < lo) iv = lo;
            if (iv > hi) iv = hi;
            const uint64_t maskBits = (nb >= 32) ? 0xFFFFFFFFULL : ((1ULL << nb) - 1ULL);
            rawField = (uint32_t)((uint64_t)iv & maskBits);
        } else {
            const uint8_t nb = (uint8_t)(def.bytes * 8 - def.shift);
            const uint64_t hi = def.mask ? (uint64_t)def.mask
                              : ((nb >= 32) ? 0xFFFFFFFFULL : ((1ULL << nb) - 1ULL));
            int64_t iv = (int64_t)llround(scaled);
            if (iv < 0) iv = 0;
            if ((uint64_t)iv > hi) iv = (int64_t)hi;
            rawField = (uint32_t)iv;
        }

        // Read existing big-endian field, splice shifted/masked bits, write back.
        uint32_t cur = 0;
        for (uint8_t b = 0; b < def.bytes; b++) cur = (cur << 8) | out[def.off + b];
        if (def.mask) {
            const uint32_t clr = ~(def.mask << def.shift);
            cur = (cur & clr) | ((rawField & def.mask) << def.shift);
        } else {
            cur = rawField << def.shift;
        }
        for (int b = (int)def.bytes - 1; b >= 0; b--) {
            out[def.off + b] = (uint8_t)(cur & 0xFF);
            cur >>= 8;
        }
    }

    if (pid == 0x01 && anyOk) {
        outLen = 4;   // SAE J1979 PID 01 is always 4 bytes (A B C D)
        return true;
    }
    if (!primaryOk) return false;
    if (pid == 0x03 && width < 2) width = 2;   // Fuel system status: 2 bytes (bank 1 & 2)
    outLen = width;
    return outLen > 0;
}

/** Build the 32-bit supported-PID bitmap for `01 00` / `20` / `40` ... */
static uint32_t buildSupportedBitmap(uint8_t base, bool &anyKnown) {
    bool probed = false;
    uint32_t mask = masterObdSupportMask(base, probed);
    anyKnown = probed;

    // Also advertise every PID currently live in MasterTelemetry (e.g. passive
    // CAN broadcast or SSM2 in SILENT / SSM2-only mode) so OBD apps can read it!
    for (size_t i = 0; i < sizeof(OBD_POLL_TABLE) / sizeof(OBD_POLL_TABLE[0]); i++) {
        const ObdPidDef &def = OBD_POLL_TABLE[i];
        if (def.period_ms == 0) continue;
        float v; uint32_t age; uint8_t src;
        if (!lookupMetricSmart(def.metric_id, v, age, src) || age > 15000) continue;
        anyKnown = true;
        if (def.pid > base && def.pid <= (uint16_t)base + 0x20) {
            const uint8_t bit = (uint8_t)(32 - (def.pid - base));
            mask |= (1UL << bit);
        } else if (def.pid > (uint16_t)base + 0x20) {
            mask |= 1UL;   // bit 0: another supported-PID range follows
        }
    }
    if (base == 0x00) {
        // PID 01 (MIL + DTC count) is always synthesized from DiagCodes / metrics.
        mask |= (1UL << 31);
    }
    return mask;
}

/* ═══════════════════════════ raw exchange cache ═══════════════════════════ */

static bool sidIsCacheableRead(uint8_t sid) {
    switch (sid) {
        case 0x01: case 0x02: case 0x03: case 0x07: case 0x09: case 0x0A:
        case 0x18: case 0x19: case 0x1A: case 0x21: case 0x22: case 0x3E:
        case 0xA8: case 0xAA:
            return true;
        default:
            return false;
    }
}

static uint32_t sidCacheTtlMs(uint8_t sid) {
    switch (sid) {
        case 0x01: case 0x21: case 0x22: case 0xA8:
            return (uint32_t)Cfg.elmFastMs;
        case 0x09: case 0x1A: case 0xAA:
            return 30000;   // ECU / VIN identity does not change mid-drive
        default:
            return (uint32_t)Cfg.elmSlowMs;
    }
}

static RawCacheSlot *findRawCache(uint32_t txId, uint32_t rxId, const uint8_t *req, size_t reqLen, uint32_t ttlMs) {
    if (reqLen > sizeof(s_m->rawCache[0].req)) return nullptr;
    for (size_t i = 0; i < RAW_CACHE_SLOTS; i++) {
        RawCacheSlot &c = s_m->rawCache[i];
        if (!c.used || c.txId != txId || c.rxId != rxId || c.reqLen != reqLen) continue;
        if (memcmp(c.req, req, reqLen) != 0) continue;
        const uint32_t window = (c.res == ISO_OK) ? ttlMs : MISS_HOLD_MS;
        const uint32_t age = millis() - c.atMs;
        if (age <= window) return &c;
    }
    return nullptr;
}

static void putRawCache(uint32_t txId, uint32_t rxId, const uint8_t *req, size_t reqLen,
                        IsoResult res, const uint8_t *rsp, size_t rspLen) {
    if (reqLen > sizeof(s_m->rawCache[0].req) || rspLen > sizeof(s_m->rawCache[0].rsp)) return;
    if (res == ISO_BUSY) return;
    RawCacheSlot *slot = nullptr;
    uint32_t oldestAge = 0;
    for (size_t i = 0; i < RAW_CACHE_SLOTS; i++) {
        RawCacheSlot &c = s_m->rawCache[i];
        if (c.used && c.txId == txId && c.rxId == rxId && c.reqLen == reqLen &&
            memcmp(c.req, req, reqLen) == 0) {
            slot = &c;
            break;
        }
        if (!c.used) { slot = &c; oldestAge = UINT32_MAX; continue; }
        const uint32_t age = millis() - c.atMs;
        if (oldestAge != UINT32_MAX && age >= oldestAge) { oldestAge = age; slot = &c; }
    }
    if (!slot) slot = &s_m->rawCache[0];
    slot->used   = true;
    slot->atMs   = millis();
    slot->txId   = txId;
    slot->rxId   = rxId;
    slot->reqLen = (uint8_t)reqLen;
    memcpy(slot->req, req, reqLen);
    slot->res    = res;
    slot->rspLen = (uint8_t)rspLen;
    if (rsp && rspLen) memcpy(slot->rsp, rsp, rspLen);
}

static void invalidateDtcRawCache() {
    for (size_t i = 0; i < RAW_CACHE_SLOTS; i++) {
        if (!s_m->rawCache[i].used || !s_m->rawCache[i].reqLen) continue;
        const uint8_t sid = s_m->rawCache[i].req[0];
        if (sid == 0x03 || sid == 0x07 || sid == 0x0A || sid == 0x18 || sid == 0x19)
            s_m->rawCache[i].used = false;
    }
}

/* ═══════════════════════════ bus safety helpers ═══════════════════════════ */

/** True if another module on the car broadcasts periodic frames on 11-bit @p id. */
static bool idHeardOnBus(uint32_t id) {
    if (id > 0x7FF) return false;
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    for (size_t i = 0; i < n; i++) {
        CensusView c;
        if (!masterCensusRow(order[i], c)) continue;
        if (!c.extd && c.id == id && (id < 0x7DF || id > 0x7EF)) return true;
    }
    return false;
}

static uint32_t resolveRxId(uint32_t txId) {
    if (s_m->sess.rxFilter) return s_m->sess.rxFilter;
    if (txId == 0 || txId == 0x7DF || txId == 0x7E0) return 0x7E8;
    if (txId > 0x7FF) return 0x18DAF100u | ((txId >> 8) & 0xFFu);
    CompFound cf;
    for (size_t i = 0; compFoundAt(i, cf); i++)
        if (cf.tx == txId && cf.rx) return cf.rx;
    return txId + 8;   // covers 7E0..7E7, 750->758 BIU, 7B0->7B8 ABS, 746->74E EPS, 7C0->7C8, 7C4->7CC
}

static void bumpStat(uint32_t ElmStatus::*field) {
    if (!s_statMux) return;
    xSemaphoreTake(s_statMux, portMAX_DELAY);
    (s_status.*field)++;
    xSemaphoreGive(s_statMux);
}

/* ═══════════════════════════ OBD / UDS handlers ═══════════════════════════ */

static void handleMode01(OutBuf &out, const uint8_t *req, size_t reqLen) {
    if (reqLen < 2 || reqLen > 7) { out.puts("?\r"); return; }

    uint8_t combined[40];
    size_t  combLen = 0;
    combined[combLen++] = 0x41;

    bool anyAnswered = false;
    bool hitCache    = false;
    bool hitCoalesce = false;
    bool askedBus    = false;
    uint32_t replyRxId = 0x7E8;

    for (size_t k = 1; k < reqLen; k++) {
        const uint8_t pid = req[k];

        // Supported-PID bitmaps: 00, 20, 40, 60, 80, A0, C0, E0
        if ((pid & 0x1F) == 0) {
            bool known = false;
            uint32_t mask = buildSupportedBitmap(pid, known);
            bool probed = false;
            masterObdSupportMask(pid, probed);
            if (!probed && diagGuardOk() && masterHeardWithin(250)) {
                const bool missedRecently = s_m->pidMissed[pid] && (millis() - s_m->pidMissAt[pid] <= MISS_HOLD_MS);
                if (!missedRecently) {
                    const uint8_t r = masterObdQueryPid(pid, s_m->sess.timeoutMs);
                    askedBus = true;
                    if (r == 1 || r == 2) { s_m->pidMissed[pid] = true; s_m->pidMissAt[pid] = millis(); }
                    mask = buildSupportedBitmap(pid, known);
                } else {
                    hitCoalesce = true;
                }
            } else if (known) {
                hitCache = true;
            }
            if (known || mask != 0) {
                if (combLen + 5 <= sizeof(combined)) {
                    combined[combLen++] = pid;
                    combined[combLen++] = (uint8_t)((mask >> 24) & 0xFF);
                    combined[combLen++] = (uint8_t)((mask >> 16) & 0xFF);
                    combined[combLen++] = (uint8_t)((mask >> 8) & 0xFF);
                    combined[combLen++] = (uint8_t)(mask & 0xFF);
                    anyAnswered = true;
                }
            }
            continue;
        }

        const uint32_t limitMs = pidFreshLimitMs(pid);
        uint8_t d[4] = {};
        uint8_t dLen = 0;

        // Tier 1: Live MasterTelemetry store (SRC_RAW passive CAN / Learner / recent OBD or SSM2)
        if (encodePidFromTelemetry(pid, d, dLen, limitMs)) {
            hitCache = true;
        } else if (lookupSniffedPid(pid, d, dLen, replyRxId, limitMs)) {
            // Tier 2: Passively sniffed 0x7E8-0x7EF single-frame Mode-01 reply
            hitCache = true;
        } else {
            // Tier 3: Coalesced on-demand bus poll
            const bool missedRecently = s_m->pidMissed[pid] && (millis() - s_m->pidMissAt[pid] <= MISS_HOLD_MS);
            if (missedRecently) {
                hitCoalesce = true;
            } else if (diagGuardOk() && masterHeardWithin(250)) {
                const uint8_t r = masterObdQueryPid(pid, s_m->sess.timeoutMs);
                askedBus = true;
                if (r == 0) {
                    s_m->pidMissed[pid] = false;
                    if (!encodePidFromTelemetry(pid, d, dLen, 1000))
                        lookupSniffedPid(pid, d, dLen, replyRxId, 1000);
                } else if (r == 1 || r == 2) {
                    s_m->pidMissed[pid] = true;
                    s_m->pidMissAt[pid] = millis();
                }
            }
        }

        if (dLen > 0 && combLen + 1 + dLen <= sizeof(combined)) {
            combined[combLen++] = pid;
            memcpy(combined + combLen, d, dLen);
            combLen += dLen;
            anyAnswered = true;
        }
    }

    if (askedBus)         bumpStat(&ElmStatus::busQueries);
    else if (hitCache)    bumpStat(&ElmStatus::cacheHits);
    else if (hitCoalesce) bumpStat(&ElmStatus::coalesced);

    if (!anyAnswered) {
        out.puts("NO DATA");
        out.eol(s_m->sess.linefeeds);
        return;
    }
    formatIsoReply(out, replyRxId, combined, combLen);
}

static bool handleMode09Cached(OutBuf &out, const uint8_t *req, size_t reqLen) {
    if (reqLen < 2) return false;
    const uint8_t inf = req[1];
    CodesStatus cs;
    codesGetStatus(cs);
    const char *vin = cs.vin[0] ? cs.vin : Cfg.vin;
    const char *cal = cs.calId[0][0] ? cs.calId[0] : Cfg.ecuCalId;

    if (inf == 0x00 && (vin[0] || cal[0])) {
        const uint8_t rsp[6] = {0x49, 0x00, 0x54, 0x00, 0x00, 0x00};   // 02, 04, 06 supported
        bumpStat(&ElmStatus::cacheHits);
        formatIsoReply(out, 0x7E8, rsp, sizeof rsp);
        return true;
    }
    if (inf == 0x02 && strlen(vin) >= 17) {
        uint8_t rsp[20];
        rsp[0] = 0x49; rsp[1] = 0x02; rsp[2] = 0x01;
        memcpy(rsp + 3, vin, 17);
        bumpStat(&ElmStatus::cacheHits);
        formatIsoReply(out, 0x7E8, rsp, sizeof rsp);
        return true;
    }
    if (inf == 0x04 && cal[0]) {
        uint8_t rsp[19];
        memset(rsp, 0, sizeof rsp);
        rsp[0] = 0x49; rsp[1] = 0x04; rsp[2] = 0x01;
        const size_t n = strlen(cal) < 16 ? strlen(cal) : 16;
        memcpy(rsp + 3, cal, n);
        bumpStat(&ElmStatus::cacheHits);
        formatIsoReply(out, 0x7E8, rsp, sizeof rsp);
        return true;
    }
    if (inf == 0x06 && strlen(cs.cvn[0]) == 8) {
        uint8_t rsp[7] = {0x49, 0x06, 0x01, 0, 0, 0, 0};
        for (int i = 0; i < 4; i++) {
            char b[3] = {cs.cvn[0][i * 2], cs.cvn[0][i * 2 + 1], '\0'};
            rsp[3 + i] = (uint8_t)strtoul(b, nullptr, 16);
        }
        bumpStat(&ElmStatus::cacheHits);
        formatIsoReply(out, 0x7E8, rsp, sizeof rsp);
        return true;
    }
    return false;
}

static bool handleModeDtcCached(OutBuf &out, uint8_t sid, uint32_t effTxId) {
    const int kind = (sid == 0x03) ? 0 : (sid == 0x07) ? 1 : 2;
    CodesStatus cs;
    codesGetStatus(cs);
    const uint32_t maxAge = Cfg.elmSlowMs > 2000 ? (uint32_t)Cfg.elmSlowMs : 2000u;
    if (!cs.haveRead || cs.busy || cs.readAgeMs > maxAge) return false;

    const bool wantEcm = (effTxId == 0 || effTxId == 0x7DF || effTxId == 0x7E0);
    const bool wantTcm = (effTxId == 0 || effTxId == 0x7DF || effTxId == 0x7E1);
    if (!wantEcm && !wantTcm) return false;
    if (wantEcm && cs.list[0][kind] != LIST_ANSWERED) return false;

    bool emitted = false;
    const uint8_t mods[2]  = { 0 /* DTC_ENGINE */, 1 /* DTC_TRANSMISSION */ };
    const uint32_t rxIds[2] = { 0x7E8, 0x7E9 };
    const bool wants[2]    = { wantEcm, wantTcm };

    for (int m = 0; m < 2; m++) {
        if (!wants[m] || cs.list[m][kind] != LIST_ANSWERED) continue;
        uint8_t rsp[68];
        uint8_t cnt = 0;
        size_t  len = 2;
        rsp[0] = (uint8_t)(sid + 0x40);
        for (uint8_t i = 0; i < cs.n && len + 2 <= sizeof(rsp); i++) {
            if (cs.codes[i].kind != kind || cs.codes[i].module != mods[m]) continue;
            rsp[len++] = (uint8_t)((cs.codes[i].raw >> 8) & 0xFF);
            rsp[len++] = (uint8_t)(cs.codes[i].raw & 0xFF);
            cnt++;
        }
        rsp[1] = cnt;
        // On functional 0x7DF, emit 0x7E9 TCM too if it holds codes or was targeted directly.
        if (m == 0 || cnt > 0 || effTxId == 0x7E1) {
            formatIsoReply(out, rxIds[m], rsp, len);
            emitted = true;
        }
    }
    if (emitted) bumpStat(&ElmStatus::cacheHits);
    return emitted;
}

static bool decodeHexBytes(const char *hex, size_t nChars, uint8_t *out, size_t cap, size_t &written) {
    written = 0;
    if (nChars == 0 || (nChars & 1) != 0) return false;
    for (size_t i = 0; i < nChars; i += 2) {
        if (written >= cap) return false;
        if (!isxdigit((unsigned char)hex[i]) || !isxdigit((unsigned char)hex[i + 1])) return false;
        char pair[3] = { hex[i], hex[i + 1], '\0' };
        out[written++] = (uint8_t)strtoul(pair, nullptr, 16);
    }
    return true;
}

/** Synthesize Subaru SSM2 `0xAA` (ECU Init) and `0xA8` (Memory/Switch Read) from RAM with 0 CAN TX. */
static bool handleSsmCached(OutBuf &out, const uint8_t *req, size_t reqLen) {
    if (!reqLen) return false;

    // 1. SSM2 0xAA Init: reconstruct EA <sysId[3]> <romId[5]> <flags[N]> from Cfg
    if (req[0] == 0xAA && reqLen == 1) {
        uint8_t rsp[160];
        size_t rspLen = 0;
        Cfg.lock();
        uint8_t sys[3], rom[5], flg[148];
        size_t nSys = 0, nRom = 0, nFlg = 0;
        const bool have = strlen(Cfg.ecuSysId) == 6 && strlen(Cfg.ecuId) == 10 &&
                          strlen(Cfg.ecuFlags) >= 64 &&
                          decodeHexBytes(Cfg.ecuSysId, 6, sys, sizeof sys, nSys) &&
                          decodeHexBytes(Cfg.ecuId, 10, rom, sizeof rom, nRom) &&
                          decodeHexBytes(Cfg.ecuFlags, strlen(Cfg.ecuFlags), flg, sizeof flg, nFlg);
        if (have && 1 + nSys + nRom + nFlg <= sizeof(rsp)) {
            rsp[0] = 0xEA;
            memcpy(rsp + 1, sys, 3);
            memcpy(rsp + 4, rom, 5);
            memcpy(rsp + 9, flg, nFlg);
            rspLen = 9 + nFlg;
        }
        Cfg.unlock();
        if (rspLen >= 41) {
            bumpStat(&ElmStatus::cacheHits);
            formatIsoReply(out, 0x7E8, rsp, rspLen);
            return true;
        }
        return false;
    }

    // 2. SSM2 0xA8 Read: `A8 00 <addr_hi> <addr_mid> <addr_lo> ...`
    if (req[0] == 0xA8 && reqLen >= 5 && req[1] == 0x00 && ((reqLen - 2) % 3) == 0) {
        const size_t nAddr = (reqLen - 2) / 3;
        if (nAddr == 0 || 1 + nAddr > 128) return false;

        struct SsmSwBit { uint32_t addr; uint8_t bit; uint16_t metric; };
        static const SsmSwBit SSM_SW[] = {
            { 0x000062, 2, METRIC_ID_SW_AC         }, { 0x000062, 3, METRIC_ID_SW_PWR_STEER },
            { 0x000062, 4, METRIC_ID_SW_IGNITION   }, { 0x000062, 7, METRIC_ID_SW_IDLE      },
            { 0x000062, 8, METRIC_ID_SW_NEUTRAL    }, { 0x000063, 1, METRIC_ID_SW_ELEC_LOAD },
            { 0x000063, 2, METRIC_ID_SW_KNOCK2     }, { 0x000063, 3, METRIC_ID_SW_KNOCK     },
            { 0x000063, 7, METRIC_ID_SW_STARTER    }, { 0x000064, 3, METRIC_ID_SW_WIPER     },
            { 0x000064, 4, METRIC_ID_SW_LIGHTS     }, { 0x000064, 5, METRIC_ID_SW_BLOWER    },
            { 0x000064, 6, METRIC_ID_SW_DEFOGGER   }, { 0x000065, 4, METRIC_ID_SW_FUEL_PUMP },
            { 0x000065, 5, METRIC_ID_SW_RAD_FAN2   }, { 0x000065, 6, METRIC_ID_SW_RAD_FAN1  },
            { 0x000065, 8, METRIC_ID_SW_AC_COMP    }, { 0x000068, 7, METRIC_ID_SW_OIL_PRESS },
            { 0x000121, 4, METRIC_ID_SW_BRAKE      }, { 0x000121, 7, METRIC_ID_SW_STOP_LIGHT},
            { 0x000121, 8, METRIC_ID_SW_CLUTCH     },
        };

        uint8_t rsp[129];
        rsp[0] = 0xE8;
        bool allResolved = true;

        Cfg.lock();
        const uint32_t fastMs = Cfg.elmFastMs;
        const uint32_t slowMs = Cfg.elmSlowMs;
        for (size_t k = 0; k < nAddr; k++) {
            const uint32_t addr = ((uint32_t)req[2 + k * 3] << 16) |
                                  ((uint32_t)req[3 + k * 3] << 8) |
                                  (uint32_t)req[4 + k * 3];
            bool gotByte = false;
            uint8_t byteVal = 0;

            for (size_t i = 0; i < Cfg.ssm.size(); i++) {
                const RtSsm &e = Cfg.ssm[i];
                const uint8_t w = (e.bytes == 2) ? 2 : 1;
                if (addr != e.address && !(w == 2 && addr == e.address + 1)) continue;
                float val = 0; uint32_t age = 0; uint8_t src = 0;
                const uint32_t lim = (e.periodMs == 0 || e.periodMs <= 250) ? fastMs : slowMs;
                if (!lookupMetricSmart(e.metricId, val, age, src) || !metricFreshEnough(age, src, lim))
                    continue;
                const double scaled = ((double)val - (double)e.offset) / (double)e.scale;
                int64_t iv = (int64_t)llround(scaled);
                uint32_t raw = 0;
                if (e.isSigned) {
                    const int64_t lo = (w == 2) ? -32768LL : -128LL;
                    const int64_t hi = (w == 2) ?  32767LL :  127LL;
                    if (iv < lo) iv = lo;
                    if (iv > hi) iv = hi;
                    raw = (uint32_t)iv & (w == 2 ? 0xFFFFu : 0xFFu);
                } else {
                    const int64_t hi = (w == 2) ? 65535LL : 255LL;
                    if (iv < 0) iv = 0;
                    if (iv > hi) iv = hi;
                    raw = (uint32_t)iv;
                }
                byteVal = (w == 2 && addr == e.address) ? (uint8_t)((raw >> 8) & 0xFF)
                                                        : (uint8_t)(raw & 0xFF);
                gotByte = true;
                break;
            }

            if (!gotByte) {
                bool anySwOnAddr = false;
                uint8_t swByte = 0;
                for (size_t s = 0; s < sizeof(SSM_SW) / sizeof(SSM_SW[0]); s++) {
                    if (SSM_SW[s].addr != addr) continue;
                    float sv = 0; uint32_t age = 0; uint8_t src = 0;
                    if (metricLookup(SSM_SW[s].metric, sv, age, src) && metricFreshEnough(age, src, slowMs)) {
                        anySwOnAddr = true;
                        if (sv >= 0.5f) swByte |= (uint8_t)(1u << (SSM_SW[s].bit - 1));
                    }
                }
                if (anySwOnAddr) {
                    byteVal = swByte;
                    gotByte = true;
                }
            }

            if (!gotByte) { allResolved = false; break; }
            rsp[1 + k] = byteVal;
        }
        Cfg.unlock();

        if (allResolved) {
            bumpStat(&ElmStatus::cacheHits);
            formatIsoReply(out, 0x7E8, rsp, 1 + nAddr);
            return true;
        }
    }
    return false;
}

static IsoResult runCachedIso(uint32_t txId, uint32_t rxId, uint32_t fcId,
                              const uint8_t *req, size_t reqLen,
                              uint8_t *rsp, size_t rspCap, size_t &got,
                              bool &wasCached, bool &wasCoalesced) {
    wasCached = false;
    wasCoalesced = false;
    const uint8_t sid = req[0];
    const bool cacheable = sidIsCacheableRead(sid);
    if (cacheable) {
        if (RawCacheSlot *hit = findRawCache(txId, rxId, req, reqLen, sidCacheTtlMs(sid))) {
            got = hit->rspLen < rspCap ? hit->rspLen : rspCap;
            if (got) memcpy(rsp, hit->rsp, got);
            if (hit->res == ISO_OK) wasCached = true;
            else                    wasCoalesced = true;
            return hit->res;
        }
    }
    if (!diagGuardOk() || !masterHeardWithin(250)) return ISO_BUSY;
    char why[64] = "";
    const IsoResult r = isoExchange(txId, rxId, fcId, req, reqLen, rsp, rspCap, got,
                                    elmWaitMs(), why, sizeof why);
    if (cacheable) putRawCache(txId, rxId, req, reqLen, r, rsp, got);
    return r;
}

/**
 * What an app may ask the car's computers through the bridge.
 *
 * The bridge answers anyone within Bluetooth range - an ELM327 has no pairing
 * - and an app's raw commands go to the computer it names. Reading is always
 * allowed. What changes a computer's state waits for the car standing still,
 * as the master's own Clear and firmware update do: the speed heard within 3 s
 * and at most 2 km/h (unknown is not standing). What reprograms a computer is
 * never passed on: an ELM327 is far too slow to flash one, and a cut transfer
 * leaves it unable to start.
 *
 * Changing, standing only: 04 and 14 (clear codes), 08 (on-board tests), 11
 * (reset), 27 (security access), 28 (communication control: a computer told
 * to stop sending), 2C, 2E and 3B (writes), 2F and 30 other than 01 (outputs;
 * 30 xx 01 only reads an output's state), 31 and 32 (routines), 83, 84, 85
 * (DTC setting), 86, 87, and SSM2 B0 / B8 (memory writes).
 * Never: 34-38 (download, upload, transfer), 3D (write memory by address),
 * and the programming sessions 10 02 and 10 85.
 */
enum class ElmGate : uint8_t { OK, STANDING, NEVER };

static ElmGate elmGate(const uint8_t *req, size_t len) {
    const uint8_t sid = req[0];
    const uint8_t sub = len > 1 ? (uint8_t)(req[1] & 0x7F) : 0;   // without suppressPosRsp
    switch (sid) {
        case 0x34: case 0x35: case 0x36: case 0x37: case 0x38: case 0x3D:
            return ElmGate::NEVER;
        case 0x10:
            return (sub == 0x02 || sub == 0x05) ? ElmGate::NEVER : ElmGate::OK;   // 0x85 = 0x05 | 0x80
        case 0x30:
            return (len >= 3 && req[2] == 0x01) ? ElmGate::OK : ElmGate::STANDING;
        case 0x04: case 0x14: case 0x08: case 0x11: case 0x27: case 0x28: case 0x2C:
        case 0x2E: case 0x2F: case 0x31: case 0x32: case 0x3B: case 0x83: case 0x84:
        case 0x85: case 0x86: case 0x87: case 0xB0: case 0xB8:
            return ElmGate::STANDING;
        default:
            return ElmGate::OK;
    }
}

/** @return true when the road speed was heard within 3 s and is 2 km/h or less. */
static bool elmStanding() {
    float spd = 0; uint32_t age = 0; uint8_t src = 0;
    return metricLookup(METRIC_ID_SPEED, spd, age, src) && age < 3000 && spd <= 2.0f;
}

static void handleHexCommand(OutBuf &out, const char *cmd) {
    size_t nChars = strlen(cmd);
    if (nChars < 2) {
        out.puts("?");
        out.eol(s_m->sess.linefeeds);
        return;
    }
    for (size_t i = 0; i < nChars; i++) {
        if (!isxdigit((unsigned char)cmd[i])) {
            out.puts("?");
            out.eol(s_m->sess.linefeeds);
            return;
        }
    }
    // ELM327 v1.3+ allows a single trailing hex digit specifying the expected
    // CAN response frame count (e.g. `010C1`, `01 0C 0D 05 11 2`, `09025`).
    if ((nChars & 1) == 1) {
        if (nChars < 3) {
            out.puts("?");
            out.eol(s_m->sess.linefeeds);
            return;
        }
        nChars--;
    }

    uint8_t raw[128];
    size_t rawLen = 0;
    if (!decodeHexBytes(cmd, nChars, raw, sizeof(raw), rawLen) || !rawLen) {
        out.puts("?");
        out.eol(s_m->sess.linefeeds);
        return;
    }

    const uint8_t *req = raw;
    size_t reqLen = rawLen;
    if (!s_m->sess.autoFmt && rawLen >= 2 && (raw[0] & 0xF0) == 0 && (size_t)(raw[0] & 0x0F) + 1 <= rawLen) {
        reqLen = raw[0] & 0x0F;
        req = raw + 1;
    }
    if (!reqLen) {
        out.puts("?");
        out.eol(s_m->sess.linefeeds);
        return;
    }

    const uint32_t customTx = s_m->sess.txId;
    if (customTx && customTx != 0x7DF && idHeardOnBus(customTx)) {
        // Never transmit onto a periodic broadcast ID owned by another ECU on the car.
        out.puts("CAN ERROR");
        out.eol(s_m->sess.linefeeds);
        return;
    }

    const uint8_t sid = req[0];
    const ElmGate gate = elmGate(req, reqLen);
    if (gate == ElmGate::NEVER || (gate == ElmGate::STANDING && !elmStanding())) {
        // Refused as a computer would: 11 serviceNotSupported for what is never
        // passed on, 22 conditionsNotCorrect for what waits for the car to stand.
        const uint8_t nrc[3] = { 0x7F, sid, (uint8_t)(gate == ElmGate::NEVER ? 0x11 : 0x22) };
        formatIsoReply(out, resolveRxId(customTx && customTx != 0x7DF ? customTx : 0x7E0), nrc, sizeof nrc);
        bumpStat(&ElmStatus::refused);
        return;
    }
    const bool toEcm = (customTx == 0 || customTx == 0x7DF || customTx == 0x7E0) &&
                       (s_m->sess.rxFilter == 0 || s_m->sess.rxFilter == 0x7E8);

    // Standard Mode 01 to default / functional / ECM
    if (sid == 0x01 && toEcm) {
        handleMode01(out, req, reqLen);
        return;
    }

    // Subaru SSM2 0xAA (ECU Init) & 0xA8 (Memory/Switch Read) synthesized from RAM
    if ((sid == 0xAA || sid == 0xA8) && toEcm) {
        if (handleSsmCached(out, req, reqLen)) return;
    }

    // Mode 04 (OBD Clear DTCs) & Service 14 (UDS/KWP Clear DTCs): standing only (elmGate)
    if (sid == 0x04 || sid == 0x14) {
        if (!diagGuardOk() || !masterHeardWithin(250)) {
            out.puts("NO DATA");
            out.eol(s_m->sess.linefeeds);
            return;
        }
        bool anyOk = false;
        uint8_t rsp[32]; size_t got = 0; char why[64] = "";
        if (sid == 0x04 && (customTx == 0 || customTx == 0x7DF)) {
            // Clear physically on ECM (0x7E0) and CVT TCM (0x7E1) under diagBusLock.
            if (isoExchange(0x7E0, 0x7E8, 0x7E0, req, reqLen, rsp, sizeof rsp, got,
                            elmWaitMs(), why, sizeof why) == ISO_OK) {
                formatIsoReply(out, 0x7E8, rsp, got);
                anyOk = true;
            }
            size_t gotTcm = 0;
            uint8_t rspTcm[32];
            // Each computer's answer on its own line, as an ELM327 prints them: the
            // transmission computer's "44" was printed only with headers on, and
            // one that cleared while the engine computer refused said NO DATA.
            if (isoExchange(0x7E1, 0x7E9, 0x7E1, req, reqLen, rspTcm, sizeof rspTcm, gotTcm,
                            elmWaitMs(), why, sizeof why) == ISO_OK) {
                formatIsoReply(out, 0x7E9, rspTcm, gotTcm);
                anyOk = true;
            }
            bumpStat(&ElmStatus::busQueries);
        } else {
            const uint32_t txId = customTx ? customTx : 0x7E0;
            const uint32_t rxId = resolveRxId(txId);
            const uint32_t fcId = s_m->sess.fcTxId ? s_m->sess.fcTxId : txId;
            const IsoResult r = isoExchange(txId, rxId, fcId, req, reqLen, rsp, sizeof rsp, got,
                                            elmWaitMs(), why, sizeof why);
            bumpStat(&ElmStatus::busQueries);
            if (r == ISO_OK || r == ISO_NRC) {
                formatIsoReply(out, rxId, rsp, got);
                anyOk = true;
            }
        }
        invalidateDtcRawCache();
        codesRequestRead(false);
        if (!anyOk) { out.puts("NO DATA"); out.eol(s_m->sess.linefeeds); }
        return;
    }

    // Mode 09 (VIN / Cal ID / CVN) cached from DiagCodes / MasterConfig
    if (sid == 0x09 && toEcm) {
        if (handleMode09Cached(out, req, reqLen)) return;
    }

    // Mode 03 / 07 / 0A trouble codes: serve from recent DiagCodes snapshot or query ECM + TCM
    if ((sid == 0x03 || sid == 0x07 || sid == 0x0A) && reqLen == 1) {
        if (handleModeDtcCached(out, sid, customTx)) return;
        if (customTx == 0 || customTx == 0x7DF) {
            uint8_t rspE[128], rspT[128];
            size_t gotE = 0, gotT = 0;
            bool cE = false, mE = false, cT = false, mT = false;
            const IsoResult rE = runCachedIso(0x7E0, 0x7E8, 0x7E0, req, 1, rspE, sizeof rspE, gotE, cE, mE);
            const IsoResult rT = runCachedIso(0x7E1, 0x7E9, 0x7E1, req, 1, rspT, sizeof rspT, gotT, cT, mT);
            if ((!cE && !mE && rE != ISO_BUSY) || (!cT && !mT && rT != ISO_BUSY)) bumpStat(&ElmStatus::busQueries);
            else if (cE || cT) bumpStat(&ElmStatus::cacheHits);
            else if (mE || mT) bumpStat(&ElmStatus::coalesced);

            bool any = false;
            if (rE == ISO_OK && gotE) { formatIsoReply(out, 0x7E8, rspE, gotE); any = true; }
            if (rT == ISO_OK && gotT && (gotT > 2 || rspT[1] > 0 || s_m->sess.headers)) {
                formatIsoReply(out, 0x7E9, rspT, gotT);
                any = true;
            }
            if (!any) { out.puts("NO DATA"); out.eol(s_m->sess.linefeeds); }
            return;
        }
    }

    // General physical / custom-header ISO-TP exchange (7E0, 7E1 CVT, 750 BIU, 7B0 ABS, etc.)
    const uint32_t txId = (customTx == 0 || customTx == 0x7DF) ? 0x7E0 : customTx;
    const uint32_t rxId = resolveRxId(txId);
    const uint32_t fcId = s_m->sess.fcTxId ? s_m->sess.fcTxId : txId;

    uint8_t rsp[160];
    size_t got = 0;
    bool wasCached = false, wasCoalesced = false;
    const IsoResult r = runCachedIso(txId, rxId, fcId, req, reqLen, rsp, sizeof rsp, got, wasCached, wasCoalesced);
    if (wasCached)         bumpStat(&ElmStatus::cacheHits);
    else if (wasCoalesced) bumpStat(&ElmStatus::coalesced);
    else if (r != ISO_BUSY) bumpStat(&ElmStatus::busQueries);

    if ((r == ISO_OK || r == ISO_NRC) && got > 0) {
        formatIsoReply(out, rxId, rsp, got);
    } else {
        out.puts("NO DATA");
        out.eol(s_m->sess.linefeeds);
    }
}

/* ═══════════════════════════ AT command parser ════════════════════════════ */

static void handlePassiveMonitor(OutBuf &out) {
    uint8_t order[128];
    const size_t n = masterCensusOrder(order, sizeof order);
    size_t printed = 0;
    for (size_t i = 0; i < n && printed < 16; i++) {
        CensusView c;
        if (!masterCensusRow(order[i], c)) continue;
        if (c.ageMs > 5000) continue;
        if (s_m->sess.rxFilter && c.id != s_m->sess.rxFilter) continue;
        if (s_m->sess.headers) out.hexId(c.id, s_m->sess.spaces);
        if (s_m->sess.showDlc) {
            out.putc((char)('0' + (c.dlc & 0xF)));
            if (s_m->sess.spaces) out.putc(' ');
        }
        for (uint8_t b = 0; b < c.dlc; b++)
            out.hexByte(c.data[b], s_m->sess.spaces && (b + 1 < c.dlc));
        out.eol(s_m->sess.linefeeds);
        printed++;
    }
    bumpStat(&ElmStatus::cacheHits);
    if (!printed) {
        out.puts("NO DATA");
        out.eol(s_m->sess.linefeeds);
    }
}

static bool parseHexArg(const char *s, uint32_t &outVal, size_t minDigits = 1, size_t maxDigits = 8) {
    const size_t n = strlen(s);
    if (n < minDigits || n > maxDigits) return false;
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)s[i])) return false;
    outVal = (uint32_t)strtoul(s, nullptr, 16);
    return true;
}

static void handleAtCommand(OutBuf &out, const char *arg) {
    const bool lf = s_m->sess.linefeeds;
    auto ok = [&]() { out.puts("OK"); out.eol(lf); };

    if (!strcmp(arg, "Z") || !strcmp(arg, "WS")) {
        s_m->sess.resetDefaults();
        out.puts("ELM327 v1.5");
        out.eol(s_m->sess.linefeeds);
        return;
    }
    if (!strcmp(arg, "D"))   { s_m->sess.resetDefaults(); ok(); return; }
    if (!strcmp(arg, "I"))   { out.puts("ELM327 v1.5"); out.eol(lf); return; }
    if (!strcmp(arg, "@1"))  { out.puts("SUBARU TELEMETRY SMART BRIDGE"); out.eol(lf); return; }
    if (!strcmp(arg, "@2"))  { out.puts("ELM327"); out.eol(lf); return; }
    if (!strcmp(arg, "IGN")) { out.puts(diagBusAlive() ? "ON" : "OFF"); out.eol(lf); return; }
    if (!strcmp(arg, "CS"))  { out.puts("T:00 R:00"); out.eol(lf); return; }
    if (!strcmp(arg, "DP"))  {
        if (s_m->sess.extProto)
            out.puts(s_m->sess.autoProto ? "AUTO, ISO 15765-4 (CAN 29/500)" : "ISO 15765-4 (CAN 29/500)");
        else
            out.puts(s_m->sess.autoProto ? "AUTO, ISO 15765-4 (CAN 11/500)" : "ISO 15765-4 (CAN 11/500)");
        out.eol(lf);
        return;
    }
    if (!strcmp(arg, "DPN")) {
        if (s_m->sess.extProto) out.puts(s_m->sess.autoProto ? "A7" : "7");
        else                 out.puts(s_m->sess.autoProto ? "A6" : "6");
        out.eol(lf);
        return;
    }
    if (!strcmp(arg, "RV"))  {
        // The battery as the master last heard it, within a minute. A made-up
        // 12.6 V (as before) reads as a healthy battery on a flat one, or with
        // nothing known at all; "?" is what an ELM327 says to what it cannot
        // answer.
        float v = 0; uint32_t age = 0; uint8_t src = 0;
        if (!lookupMetricSmart(METRIC_ID_BATT_VOLTAGE, v, age, src) || age > 60000 ||
            !(v > 0.0f && v < 40.0f)) {
            out.puts("?");
            out.eol(lf);
            return;
        }
        char vb[16];
        snprintf(vb, sizeof vb, "%.1fV", (double)v);
        bumpStat(&ElmStatus::cacheHits);
        out.puts(vb);
        out.eol(lf);
        return;
    }
    if (!strcmp(arg, "PPS")) {
        for (int row = 0; row < 4; row++) {
            for (int col = 0; col < 4; col++) {
                char cell[16];
                snprintf(cell, sizeof cell, "%02X:FF N%s", row * 4 + col, col < 3 ? "  " : "");
                out.puts(cell);
            }
            out.eol(lf);
        }
        return;
    }
    if (!strcmp(arg, "MA") || !strncmp(arg, "MR", 2) || !strncmp(arg, "MT", 2)) {
        handlePassiveMonitor(out);
        return;
    }
    if (!strcmp(arg, "E0"))   { s_m->sess.echo = false; ok(); return; }
    if (!strcmp(arg, "E1"))   { s_m->sess.echo = true;  ok(); return; }
    if (!strcmp(arg, "L0"))   { s_m->sess.linefeeds = false; out.puts("OK\r"); return; }
    if (!strcmp(arg, "L1"))   { s_m->sess.linefeeds = true;  out.puts("OK\r\n"); return; }
    if (!strcmp(arg, "S0"))   { s_m->sess.spaces = false; ok(); return; }
    if (!strcmp(arg, "S1"))   { s_m->sess.spaces = true;  ok(); return; }
    if (!strcmp(arg, "H0"))   { s_m->sess.headers = false; ok(); return; }
    if (!strcmp(arg, "H1"))   { s_m->sess.headers = true;  ok(); return; }
    if (!strcmp(arg, "D0"))   { s_m->sess.showDlc = false; ok(); return; }
    if (!strcmp(arg, "D1"))   { s_m->sess.showDlc = true;  ok(); return; }
    if (!strcmp(arg, "CAF0")) { s_m->sess.autoFmt = false; ok(); return; }
    if (!strcmp(arg, "CAF1")) { s_m->sess.autoFmt = true;  ok(); return; }
    if (!strncmp(arg, "CP", 2)) {
        uint32_t v = 0;
        if (parseHexArg(arg + 2, v, 2, 2)) {
            s_m->sess.canPrio = (uint8_t)(v & 0x1F);
            ok();
            return;
        }
    }
    if (!strcmp(arg, "CFC0") || !strcmp(arg, "CFC1") ||
        !strcmp(arg, "AT0")  || !strcmp(arg, "AT1")  || !strcmp(arg, "AT2") ||
        !strcmp(arg, "AL")   || !strcmp(arg, "NL")   || !strcmp(arg, "KW0") ||
        !strcmp(arg, "PC")   || !strcmp(arg, "BI")   || !strcmp(arg, "SI")  ||
        !strcmp(arg, "FI")   || !strcmp(arg, "LP")   || !strcmp(arg, "BD")  ||
        !strncmp(arg, "BRD", 3)  || !strncmp(arg, "BRT", 3) || !strncmp(arg, "CF", 2)   ||
        !strncmp(arg, "CM", 2)   || !strncmp(arg, "FCSD", 4)|| !strncmp(arg, "FCSM", 4) ||
        !strncmp(arg, "PP", 2)   || !strncmp(arg, "SW", 2)  || !strncmp(arg, "IIA", 3)  ||
        !strncmp(arg, "WM", 2)   || !strncmp(arg, "IB", 2)  || !strncmp(arg, "CV", 2)) {
        ok();
        return;
    }
    if (!strncmp(arg, "SP", 2) || !strncmp(arg, "TP", 2)) {
        const char *p = arg + 2;
        if (*p == 'A' && strlen(p) == 2 && isxdigit((unsigned char)p[1])) {
            s_m->sess.autoProto = true;
            s_m->sess.extProto  = (p[1] == '7' || p[1] == '9');
            ok();
            return;
        }
        if (strlen(p) == 1 && isxdigit((unsigned char)*p)) {
            s_m->sess.autoProto = (*p == '0');
            s_m->sess.extProto  = (*p == '7' || *p == '9');
            ok();
            return;
        }
    }
    if (!strncmp(arg, "ST", 2)) {
        uint32_t v = 0;
        if (parseHexArg(arg + 2, v, 1, 2)) {
            uint32_t ms = v * 4u;
            if (ms < 40) ms = 40;
            if (ms > 1000) ms = 1000;
            s_m->sess.timeoutMs = ms;
            ok();
            return;
        }
    }
    if (!strncmp(arg, "SH", 2)) {
        uint32_t v = 0;
        const size_t digits = strlen(arg + 2);
        if (parseHexArg(arg + 2, v, 3, 8)) {
            if (digits == 6 && s_m->sess.extProto && v > 0x7FF)
                v |= ((uint32_t)s_m->sess.canPrio << 24);
            s_m->sess.txId = v;
            ok();
            return;
        }
    }
    if (!strncmp(arg, "FCSH", 4)) {
        uint32_t v = 0;
        if (parseHexArg(arg + 4, v, 3, 8)) {
            s_m->sess.fcTxId = v;
            ok();
            return;
        }
    }
    if (!strcmp(arg, "AR") || !strcmp(arg, "CRA")) {
        s_m->sess.rxFilter = 0;
        ok();
        return;
    }
    if (!strncmp(arg, "CRA", 3)) {
        uint32_t v = 0;
        if (parseHexArg(arg + 3, v, 3, 8)) {
            s_m->sess.rxFilter = v;
            ok();
            return;
        }
    }

    out.puts("?");
    out.eol(lf);
}

static void processCommandLine(const char *rawLine) {
    OutBuf &out = s_m->outBuf;
    out.clear();
    if (s_m->sess.echo) {
        out.puts(rawLine);
        out.eol(s_m->sess.linefeeds);
    }

    // Strip spaces and uppercase for canonical ELM327 parsing.
    char clean[CMD_LINE_MAX];
    size_t n = 0;
    for (const char *p = rawLine; *p && n + 1 < sizeof(clean); p++) {
        if (*p == ' ' || *p == '\t') continue;
        clean[n++] = (char)toupper((unsigned char)*p);
    }
    clean[n] = '\0';

    // Empty carriage return repeats the previous command per ELM327 spec.
    if (n == 0 && s_m->sess.lastCmd[0]) {
        strlcpy(clean, s_m->sess.lastCmd, sizeof clean);
        n = strlen(clean);
    } else if (n > 0) {
        strlcpy(s_m->sess.lastCmd, clean, sizeof s_m->sess.lastCmd);
    }

    if (n > 0) {
        bumpStat(&ElmStatus::cmds);
        if (n >= 2 && clean[0] == 'A' && clean[1] == 'T') {
            handleAtCommand(out, clean + 2);
        } else {
            handleHexCommand(out, clean);
        }
    }

    out.putc('>');
    elmBleSend((const uint8_t *)out.buf, out.len);
}

/* ═══════════════════════════ task & public API ════════════════════════════ */

void elmFeedBytes(const char *data, size_t len) {
    if (!s_m || !data || !len) return;
    portENTER_CRITICAL(&s_rxMux);
    for (size_t i = 0; i < len; i++) {
        const size_t next = (s_rxHead + 1) % RX_RING_CAP;
        if (next == s_rxTail) break;   // drop overflow rather than corrupting an active line
        s_m->rxRing[s_rxHead] = data[i];
        s_rxHead = next;
    }
    portEXIT_CRITICAL(&s_rxMux);
    if (s_rxSem) xSemaphoreGive(s_rxSem);
}

static bool popRxChar(char &c) {
    bool got = false;
    portENTER_CRITICAL(&s_rxMux);
    if (s_rxTail != s_rxHead) {
        c = s_m->rxRing[s_rxTail];
        s_rxTail = (s_rxTail + 1) % RX_RING_CAP;
        got = true;
    }
    portEXIT_CRITICAL(&s_rxMux);
    return got;
}

static void elmTask(void *) {
    masterWatchStack("elm327", 6144);
    char line[CMD_LINE_MAX];
    size_t len = 0;
    bool lastWasCr = false;

    for (;;) {
        char c = 0;
        if (!popRxChar(c)) {
            xSemaphoreTake(s_rxSem, pdMS_TO_TICKS(200));
            continue;
        }
        // Ignore the `\n` half of a `\r\n` pair so Windows/Android CRLF does
        // not trigger ELM327's empty-line command repeat!
        if (c == '\n' && lastWasCr) {
            lastWasCr = false;
            continue;
        }
        lastWasCr = (c == '\r');

        if (c == '\r' || c == '\n') {
            line[len] = '\0';
            len = 0;
            processCommandLine(line);
        } else if (c == '\b' || c == 0x7F) {
            if (len > 0) len--;
        } else if ((unsigned char)c >= 0x20 && len + 1 < sizeof(line)) {
            line[len++] = c;
        }
    }
}

void elmBegin() {
    if (!s_statMux) s_statMux = xSemaphoreCreateMutex();

    Cfg.lock();
    const bool on = Cfg.elmOn;
    char name[16];
    strlcpy(name, Cfg.elmName[0] ? Cfg.elmName : "OBDII", sizeof name);
    Cfg.unlock();

    xSemaphoreTake(s_statMux, portMAX_DELAY);
    s_status = ElmStatus{};
    s_status.enabled = on;
    strlcpy(s_status.name, name, sizeof s_status.name);
    xSemaphoreGive(s_statMux);

    if (!on) {
#ifdef ESP_PLATFORM
        /*
         * Linking the BLE library makes Arduino's btInUse() say yes, and the
         * core then keeps the Bluetooth controller's memory and the host
         * stack's .bss/.data reserved on every master, bridge on or off - it
         * gives them back only to a sketch that never links Bluetooth. Off for
         * this boot (elm_on takes a restart), they go to the heap here, before
         * the learner sizes its tables to it. Bluetooth cannot start again
         * until the next boot (ESP-IDF's esp_bt_mem_release()).
         */
        const uint32_t before = ESP.getFreeHeap();
        const esp_err_t e = esp_bt_mem_release(ESP_BT_MODE_BTDM);
        log_i("ELM327 bridge off: Bluetooth's memory given back (%s, +%u bytes of heap)",
              e == ESP_OK ? "ok" : esp_err_to_name(e), (unsigned)(ESP.getFreeHeap() - before));
#endif
        return;                      // no task, no tables, no radio time
    }

    // Bluetooth first: its tables are taken only for a bridge that runs, and
    // never handed back while the receive task's sniffer may be reading them.
    const bool running = elmBleStart(name);
    if (!running) {
        xSemaphoreTake(s_statMux, portMAX_DELAY);
        strlcpy(s_status.why, s_bleWhy[0] ? s_bleWhy : "Bluetooth did not start", sizeof s_status.why);
        xSemaphoreGive(s_statMux);
        return;                      // no task, no tables
    }
    if (!s_m) {
        // PSRAM first, the internal heap without it (before learnerBegin(),
        // which sizes its tables to what is left).
        void *p = memPsCalloc(1, sizeof(ElmMem));
        if (!p) p = calloc(1, sizeof(ElmMem));
        if (!p) {
            log_e("ELM327 bridge: no memory for its %u bytes - not started", (unsigned)sizeof(ElmMem));
            elmBleStop();
            xSemaphoreTake(s_statMux, portMAX_DELAY);
            snprintf(s_status.why, sizeof s_status.why, "no memory for its %u bytes", (unsigned)sizeof(ElmMem));
            xSemaphoreGive(s_statMux);
            return;
        }
        if (!s_rxSem) s_rxSem = xSemaphoreCreateBinary();
        portENTER_CRITICAL(&s_rxMux);
        s_rxHead = s_rxTail = 0;
        portEXIT_CRITICAL(&s_rxMux);
        ElmMem *m = new (p) ElmMem();   // the members' own defaults
        __sync_synchronize();            // whole before the receive task can see it
        s_m = m;
    }
    xSemaphoreTake(s_statMux, portMAX_DELAY);
    s_status.running = true;
    xSemaphoreGive(s_statMux);

    xTaskCreatePinnedToCore(elmTask, "elm327", 6144, nullptr, 4, nullptr, 0);
}

void elmStop() {
    elmBleStop();
    if (s_statMux) {
        xSemaphoreTake(s_statMux, portMAX_DELAY);
        s_status.running   = false;
        s_status.connected = false;
        xSemaphoreGive(s_statMux);
    }
}

bool elmClientConnected() {
    return elmBleIsConnected();
}

void elmGetStatus(ElmStatus &out) {
    if (!s_statMux) { out = ElmStatus{}; return; }
    xSemaphoreTake(s_statMux, portMAX_DELAY);
    out = s_status;
    out.connected = elmBleIsConnected();
    xSemaphoreGive(s_statMux);
}
