/**
 * @file MasterConfig.cpp
 * @brief LittleFS-backed runtime configuration.
 */
#include "MasterConfig.h"
#include "Vehicle.h"
#include "JsonFile.h"
#include "Mem.h"
#include "MasterTelemetry.h"

#include <LittleFS.h>
#include <esp_system.h>
#include <algorithm>

MasterConfig Cfg;

/*
 * A file, not NVS.
 *
 * This started in NVS because the configuration was small and a filesystem
 * meant a second upload step. Then the parameter tables grew past NVS's
 * ~4000-byte ceiling for a string entry, and Preferences did not merely
 * refuse the write — it crashed inside its own error-logging path, taking the
 * master into a boot loop, so the failure was not even legible as "too big".
 *
 * LittleFS has no such ceiling, and the "extra upload step" concern does not
 * apply: nothing is ever uploaded here. The filesystem is formatted on first
 * mount and this firmware writes the only file in it, so `pio run -t upload`
 * remains the whole story.
 */
static constexpr const char *CFG_PATH = "/config.json";
static constexpr const char *CFG_TMP  = "/config.tmp";
static constexpr const char *CFG_BAK  = "/config.bak";   /**< The one before the last save.   */
static constexpr const char *CFG_BAD  = "/config.bad";   /**< One that would not read, kept.  */

/**
 * @brief One entry of the compiled SSM2 seed table.
 *
 * At file scope because two callers need it: the first-boot seed in
 * loadDefaults(), and mergeNewDefaults() when stored settings were written by
 * an older firmware that did not know about some of these parameters.
 */
struct SsmSeed {
    uint32_t a;      /**< Address (high byte first for 2-byte values). */
    uint8_t  n;      /**< Bytes.                                       */
    bool     sg;     /**< Signed.                                      */
    float    sc;     /**< Scale.                                       */
    float    of;     /**< Offset.                                      */
    uint16_t m;      /**< Metric.                                      */
    uint16_t per;    /**< Refresh period, 0 = every exchange.          */
    uint8_t  cb;     /**< Capability byte (1-based).                   */
    uint8_t  cbit;   /**< Capability bit (1-based).                    */
    const char *nm;
};

/*
 * The standard SSM2 parameter set, as documented by RomRaider (log_defs.xml)
 * and FreeSSM (SSMFlagbyteDefinitions), cross-checked between the two. The
 * capability byte/bit is the position of this parameter's support flag in
 * the ECU's init response, using the 1-based numbering both tools use:
 * supported = flags[byte-1] & (1 << (bit-1)).
 *
 * Periods are the refresh interval each parameter is asked for. 0 means
 * "in every request": the values a needle follows. Slow-moving ones rotate
 * through whatever request space is left, so they cost the fast ones nothing.
 *
 * Two-byte values list the HIGH byte's address; the low byte follows it.
 *
 * Units are converted to what the metric registry mandates (kPa, °C, bar via
 * the derived channels) so a display reads correctly whichever protocol
 * supplied the number.
 */
static const SsmSeed SSM_SEEDS[] = {
    /* addr,    n, sgn,  scale,      offset,  metric,                     per,  cb, bit, name */
    {0x00000E, 2, false, 0.25f,      0.0f,   METRIC_ID_RPM,               0,   1, 1, "Engine speed"},
    {0x00000D, 1, false, 1.0f,       0.0f,   METRIC_ID_MAP,               0,   1, 2, "Manifold abs press"},
    {0x00000C, 1, false, 0.78125f, -100.0f,  METRIC_ID_SSM_AF_LEARN2,   250,   1, 3, "A/F learning 2"},
    {0x00000B, 1, false, 0.78125f, -100.0f,  METRIC_ID_SSM_AF_CORR2,    250,   1, 4, "A/F correction 2"},
    {0x00000A, 1, false, 0.78125f, -100.0f,  METRIC_ID_SSM_AF_LEARN,    250,   1, 5, "A/F learning 1"},
    {0x000009, 1, false, 0.78125f, -100.0f,  METRIC_ID_SSM_AF_CORR,       0,   1, 6, "A/F correction 1"},
    {0x000008, 1, false, 1.0f,     -40.0f,   METRIC_ID_COOLANT_TEMP,   1000,   1, 7, "Coolant temp"},
    {0x000007, 1, false, 0.392157f,  0.0f,   METRIC_ID_ENGINE_LOAD,       0,   1, 8, "Engine load"},
    {0x00001A, 2, false, 0.005f,     0.0f,   METRIC_ID_SSM_O2_F2,       250,   2, 1, "Front O2 #2"},
    {0x000018, 2, false, 0.005f,     0.0f,   METRIC_ID_SSM_O2_R,        250,   2, 2, "Rear O2"},
    {0x000016, 2, false, 0.005f,     0.0f,   METRIC_ID_SSM_O2_F1,       250,   2, 3, "Front O2 #1"},
    {0x000015, 1, false, 0.392157f,  0.0f,   METRIC_ID_THROTTLE,          0,   2, 4, "Throttle angle"},
    {0x000013, 2, false, 0.01f,      0.0f,   METRIC_ID_MAF,               0,   2, 5, "Mass air flow"},
    {0x000012, 1, false, 1.0f,     -40.0f,   METRIC_ID_IAT,            1000,   2, 6, "Intake air temp"},
    {0x000011, 1, false, 0.5f,     -64.0f,   METRIC_ID_TIMING_ADV,        0,   2, 7, "Ignition timing"},
    {0x000010, 1, false, 1.0f,       0.0f,   METRIC_ID_SPEED,           100,   2, 8, "Vehicle speed"},
    {0x000023, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ATMOS,      1000,   3, 1, "Atmospheric press"},
    {0x000022, 1, false, 0.5f,     -64.0f,   METRIC_ID_SSM_KNOCK_CORR,    0,   3, 2, "Knock correction"},
    {0x000021, 1, false, 0.256f,     0.0f,   METRIC_ID_SSM_INJ_PW2,     250,   3, 3, "Inj 2 pulse"},
    {0x000020, 1, false, 0.256f,     0.0f,   METRIC_ID_SSM_INJ_PW1,       0,   3, 4, "Inj 1 pulse"},
    {0x00001E, 1, false, 0.02f,      0.0f,   METRIC_ID_SSM_TPS_VOLT,    250,   3, 6, "TPS voltage"},
    {0x00001D, 1, false, 0.02f,      0.0f,   METRIC_ID_SSM_MAF_VOLT,    250,   3, 7, "MAF voltage"},
    {0x00001C, 1, false, 0.08f,      0.0f,   METRIC_ID_BATT_VOLTAGE,    500,   3, 8, "Battery"},
    {0x00002A, 1, false, 1.0f,     -40.0f,   METRIC_ID_SSM_FUEL_TEMP,  1000,   4, 2, "Fuel temp"},
    {0x000029, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_ACCEL_ANGLE,   0,   4, 3, "Accel pedal"},
    {0x000028, 1, false, 0.5f,     -64.0f,   METRIC_ID_SSM_LEARNED_IGN, 250,   4, 4, "Learned timing"},
    {0x000026, 1, false, 0.025f,    -3.2f,   METRIC_ID_SSM_TANK_PRESS, 1000,   4, 6, "Fuel tank press"},
    {0x000024, 1, false, 1.0f,    -128.0f,   METRIC_ID_SSM_MAP_REL,       0,   4, 8, "Manifold rel"},
    {0x000032, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_CPC_DUTY,    250,   5, 2, "CPC valve duty"},
    {0x000031, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_WGDC2,       250,   5, 3, "Wastegate duty 2"},
    {0x000030, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_WGDC,          0,   5, 4, "Wastegate duty"},
    {0x00002F, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_RAD_FAN,    1000,   5, 5, "Radiator fan"},
    {0x00002E, 1, false, 0.02f,      0.0f,   METRIC_ID_SSM_FUEL_LVL_V, 2000,   5, 6, "Fuel level sender"},
    {0x00003B, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_FUELPUMP,    250,   6, 1, "Fuel pump duty"},
    {0x00003A, 1, false, 1.0f,       0.0f,   METRIC_ID_ALT_LOAD,        250,   6, 2, "Alternator duty"},
    {0x000039, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_EGR_STEP,    500,   6, 3, "EGR steps"},
    {0x000038, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ISC_STEP,    250,   6, 4, "ISC step"},
    {0x000037, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_AF_HEATER,   500,   6, 5, "A/F heater duty"},
    {0x000036, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_AF_LEAN,     500,   6, 6, "A/F lean corr"},
    {0x000035, 1, false, 0.5f,       0.0f,   METRIC_ID_SSM_ISC_DUTY,    250,   6, 7, "ISC valve duty"},
    {0x000042, 1, false, 0.125f,   -16.0f,   METRIC_ID_SSM_AF_CURRENT,    0,   7, 2, "A/F 1 current"},
    {0x00003F, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_IOCV_L,      250,   7, 5, "Intake OCV L"},
    {0x00003E, 1, false, 0.392157f,  0.0f,   METRIC_ID_SSM_IOCV_R,      250,   7, 6, "Intake OCV R"},
    {0x00003D, 1, false, 1.0f,     -50.0f,   METRIC_ID_SSM_IVVT_L,      250,   7, 7, "Intake VVT L"},
    {0x00003C, 1, false, 1.0f,     -50.0f,   METRIC_ID_SSM_IVVT_R,      250,   7, 8, "Intake VVT R"},
    {0x000047, 1, false, 0.0078125f, 0.0f,   METRIC_ID_SSM_LAMBDA2,     250,   8, 5, "A/F 2 lambda"},
    {0x000046, 1, false, 0.0078125f, 0.0f,   METRIC_ID_SSM_LAMBDA,        0,   8, 6, "A/F 1 lambda"},
    {0x00004A, 1, false, 1.0f,       1.0f,   METRIC_ID_GEAR,            200,   9, 6, "Gear position"},
    {0x0000FA, 1, false, 0.78125f, -100.0f,  METRIC_ID_SSM_TMOTOR_DUTY, 250,  31, 6, "Throttle motor"},
    {0x00016A, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_SI_DRIVE,   1000,  31, 8, "SI-Drive mode"},
    {0x000106, 1, false, 5.0f,     200.0f,   METRIC_ID_EGT,             500,  33, 2, "Exhaust gas temp"},
    {0x000105, 1, false, 2.0f,       0.0f,   METRIC_ID_FUEL_PRESSURE,   250,  33, 3, "Fuel pressure"},
    {0x000104, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_BRAKE_BOOST, 250,  33, 4, "Brake booster"},
    {0x000103, 1, false, 0.02f,      0.0f,   METRIC_ID_SSM_APS_MAIN,    250,  33, 5, "Main APS"},
    {0x000101, 1, false, 0.02f,      0.0f,   METRIC_ID_SSM_TPS_MAIN,    250,  33, 7, "Main TPS"},
    {0x00010E, 2, false, 2.0f,       0.0f,   METRIC_ID_SSM_ODOMETER,   5000,  34, 2, "Odometer"},
    {0x000113, 1, false, 1.0f,     -40.0f,   METRIC_ID_OIL_TEMP,       1000,  35, 5, "Oil temp"},
    {0x000119, 1, false, 1.0f,     -50.0f,   METRIC_ID_SSM_EVVT_L,      250,  36, 7, "Exhaust VVT L"},
    {0x000118, 1, false, 1.0f,     -50.0f,   METRIC_ID_SSM_EVVT_R,      250,  36, 8, "Exhaust VVT R"},
    {0x000199, 1, false, 0.25f,    -32.0f,   METRIC_ID_SSM_FINE_KNOCK,  250,  48, 1, "Knock corr fine"},
    {0x0000F9, 1, false, 0.0625f,    0.0f,   METRIC_ID_SSM_LEARNED_COR, 500,  48, 2, "Learned ign corr"},
    {0x0000D9, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ROUGH_C4,    250,  48, 5, "Roughness cyl 4"},
    {0x0000D8, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ROUGH_C3,    250,  48, 6, "Roughness cyl 3"},
    {0x0000CF, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ROUGH_C2,    250,  48, 7, "Roughness cyl 2"},
    {0x0000CE, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ROUGH_C1,    250,  48, 8, "Roughness cyl 1"},
    {0x0001F5, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_EPS_CURRENT, 500,  54, 2, "EPS current"},
    {0x0001F0, 1, false, 1.0f,    -128.0f,   METRIC_ID_SSM_BOOST_FB,      0,  54, 3, "Boost feedback"},
    {0x0001EE, 2, false, 0.25f,      0.0f,   METRIC_ID_SSM_TARGET_RPM,  250,  54, 4, "Target RPM"},
    {0x0001F8, 2, false, 0.001f,     0.0f,   METRIC_ID_SSM_FUELPUMP_A,  500,  56, 8, "Fuel pump current"},
    {0x000272, 1, false, 1.0f,       0.0f,   METRIC_ID_SSM_ALT_MODE,   1000,  57, 6, "Alternator mode"},
    {0x000273, 1, false, 1.0f,     -40.0f,   METRIC_ID_BATT_TEMP,      2000,  57, 7, "Battery temp"},
    {0x000271, 1, false, 1.0f,    -128.0f,   METRIC_ID_BATT_CURRENT,    500,  57, 8, "Battery current"},
};
static constexpr size_t SSM_SEED_COUNT = sizeof(SSM_SEEDS) / sizeof(SSM_SEEDS[0]);

static RtSsm seedToRt(const SsmSeed &d) {
    RtSsm e;
    e.address  = d.a;
    e.bytes    = d.n;
    e.isSigned = d.sg;
    e.scale    = d.sc;
    e.offset   = d.of;
    e.metricId = d.m;
    e.enabled  = true;
    e.periodMs = d.per;
    e.capByte  = d.cb;
    e.capBit   = d.cbit;
    strlcpy(e.name, d.nm, sizeof(e.name));
    return e;
}

static RtSignal sigToRt(const CanSignalDef &s) {
    RtSignal r;
    r.canId     = s.can_id;
    r.extended  = s.extended;
    r.startBit  = s.start_bit;
    r.bitLength = s.bit_length;
    r.bigEndian = (s.order == ByteOrder::BigEndian);
    r.isSigned  = s.is_signed;
    r.scale     = s.scale;
    r.offset    = s.offset;
    r.metricId  = s.metric_id;
    r.mode      = s.mode;
    r.refMetric = s.ref_metric;
    strlcpy(r.name, s.name ? s.name : "", sizeof(r.name));
    return r;
}

void MasterConfig::reseedTables() {
    lock();
    ssm.clear();
    for (auto &d : SSM_SEEDS) ssm.push_back(seedToRt(d));
    signals.clear();
    for (size_t i = 0; i < RAW_SIGNAL_COUNT; i++) signals.push_back(sigToRt(RAW_SIGNAL_TABLE[i]));
    generation++;
    unlock();
}

void MasterConfig::loadBusDefaults() {
    lock();
    diagMode        = DIAG_MODE_DEFAULT;
    txPassive       = true;
    canTiming       = 2;
    canSample875    = false;
    guardEnabled    = true; guardErrs = 3; guardWindowS = 10; guardPauseS = 30; guardTrips = 3;
    rxGuardEnabled  = true; rxGuardRec = 96; rxGuardErrs = 60;
    obdP2CanMs      = 50;
    startDelayS     = BUS_SETTLE_S;
    txRecessiveHold = true;
    unlock();
}

void MasterConfig::loadDefaults() {
    lock();
    loadBusDefaults();
    broadcastMs = BROADCAST_PERIOD_MS;
    metricTtlMs = METRIC_TTL_MS;
    nightSource = NIGHT_SOURCE;
    // A new master's bitrate is its fork's: the owner's and every Subaru's
    // 500, a generic master's 0 - found by listening. A stored file from
    // before there was a choice says nothing, and meant 500 (fromJson).
    bitrateKbps = vehicle().bitrateKbps;
    wifiChannel = TELEMETRY_WIFI_CHANNEL;
    strlcpy(apSsid, AP_SSID_DEFAULT, sizeof(apSsid));
    apPass[0] = '\0';
    portalOn  = true;
    ssmGapMs    = 100;
    ssmBatchMax = 33;
    radioDbm     = 13;
    espnowRate   = 6;
    ssmSwitches = true;
    learnEnabled = true;
    learnR2 = 0.985f; learnMinN = 40; learnSteady = 0.10f; learnPhi = 0.95f; verifyN = 30;
    learnRecheckS = 30;
    learnExcl.clear();
    attPitch0 = 0.0f; attRoll0 = 0.0f;
    obdGapMs = 8; obdTimeoutMs = 80; reqMaxHz = 0; obdAddressing = 0; obdOrder = 0; obdMulti = true;
    obdIdBits = vehicle().obdIdBits;   // a Subaru fork: 11; generic: 0 (11, then 29)
    ssmTimeoutMs = 1000; coverMs = 2500;
    keepaliveMs = 300; sourceHoldMs = 500; ldrDark = NIGHT_LDR_DARK_ADC; ldrLight = NIGHT_LDR_LIGHT_ADC;
    sleepEnabled = true;
    sleepIdleS   = 90;
    ecuId[0] = ecuSysId[0] = ecuFlags[0] = ecuCalId[0] = vin[0] = '\0';
    ssmRemoved.clear();
    airNode[0] = '\0';
    phoneLink = false; phoneKey[0] = '\0'; markerPin = -1;
    dtcPollS = 60;
    dtcAllEcus = false;
    oilEveryKm = 7500; oilAtKm = -1;
    logOn = false; logHz = 10; logMaxKb = 8000;
    defaultLogIds(logIds);
    bbOn = true; bbEvents = 3;
    elmOn = false;
    strlcpy(elmName, "OBDII", sizeof(elmName));
    elmFastMs = 100; elmSlowMs = 1000;
    elmLink = 0; elmRxPin = 18; elmTxPin = 17; elmBaud = 9600; elmKeyPin = -1; elmStatePin = -1;
    canXcvr = XCVR_SN65HVD230; canSlntPin = -1; canTxPin = CAN_TX_GPIO; canRxPin = CAN_RX_GPIO;
    obdWake = 0; vbatPin = -1; vbatDiv = 5.7f; vbatRunV = 13.2f;
    chipOn = false; chipKind = 0; chipRxPin = 16; chipTxPin = 15; chipBaud = 38400; chipProto = 0;

    unlock();
    reseedPids();
    reseedTables();
}

void MasterConfig::defaultLogIds(std::vector<uint16_t> &ids) {
    ids = { METRIC_ID_RPM, METRIC_ID_SPEED, METRIC_ID_THROTTLE, METRIC_ID_SSM_ACCEL_ANGLE,
            METRIC_ID_BOOST, METRIC_ID_SSM_TGT_BOOST, METRIC_ID_SSM_WGDC, METRIC_ID_MAF,
            METRIC_ID_ENGINE_LOAD, METRIC_ID_TIMING_ADV, METRIC_ID_SSM_KNOCK_CORR,
            METRIC_ID_SSM_SI_DRIVE, METRIC_ID_GEAR, METRIC_ID_COOLANT_TEMP };
}

void MasterConfig::reseedPids() {
    // One entry per PID: the table lists a PID once per value it returns,
    // and the first of those rows carries its period and default.
    lock();
    pids.clear();
    for (auto &d : OBD_POLL_TABLE) {
        if (pidFor(d.pid)) continue;
        RtPid p;
        p.pid      = d.pid;
        p.enabled  = d.default_on;
        p.periodMs = d.period_ms;
        pids.push_back(p);
    }
    rebuildNoLearn();
    generation++;
    unlock();
}

void MasterConfig::begin() {
    loadDefaults();

    // Formatting is the last resort, never the first move: it erases the
    // settings, every learned signal and the logs. A mount can fail once at
    // power-up (the supply sags while the car cranks); only a partition that
    // still will not mount after a pause - a blank one on the first flash -
    // is formatted.
    bool mounted = false;
    for (int i = 0; i < 3 && !mounted; i++) {
        if (i) delay(50);
        mounted = LittleFS.begin(false);
    }
    if (!mounted) {
        log_w("config: LittleFS will not mount - formatting (expected on the first flash)");
        mounted = LittleFS.begin(true);
    }
    if (!mounted) {
        log_e("config: LittleFS mount failed, running on compiled defaults");
        return;
    }
    // An upload the power cut off (applyFile): never applied, only in the way.
    if (LittleFS.exists(UPLOAD_PATH)) LittleFS.remove(UPLOAD_PATH);

    /*
     * The settings, or what stands in for them: the temporary file a power cut
     * left between writing it and renaming it (it is complete), then the one
     * before the last save. A file that will not read is set aside, not left
     * for the next save to write over - with it went every signal learned or
     * mapped by hand (`config_unreadable`).
     */
    JsonDocument doc(jsonAlloc ? jsonAlloc : memJson());   // PSRAM when there is some (Mem.h)
    const char *from = nullptr;
    bool stored = false;
    _keepStored = false;
    for (const char *path : {CFG_PATH, CFG_TMP, CFG_BAK}) {
        if (!LittleFS.exists(path)) continue;
        File f = LittleFS.open(path, "r");
        if (!f) continue;
        stored = true;
        JsonFileReader rd(f);
        const DeserializationError err = deserializeJson(doc, rd);
        f.close();
        if (!err && doc.is<JsonObjectConst>() && doc.size()) { from = path; break; }
        log_e("config: %s does not read (%s)", path, err ? err.c_str() : "no settings in it");
        doc.clear();
        // Short of memory it may be whole: it stays where it is, and nothing is
        // saved over it by itself (serviceSave).
        if (err == DeserializationError::NoMemory) _keepStored = true;
        else if (path == CFG_PATH) {
            const FlashWrite writing;
            LittleFS.remove(CFG_BAD);
            LittleFS.rename(CFG_PATH, CFG_BAD);
        }
    }
    if (!from) {
        // A master that starts with factory settings is far better than one
        // that does not start.
        if (stored) log_e("config: no stored settings read, using compiled defaults");
        else        log_i("config: nothing stored yet, using compiled defaults");
        return;
    }
    if (from != CFG_PATH) log_w("config: using %s, %s", from, from == CFG_TMP ? "left by an interrupted save"
                                                                              : "the settings before the last save");
    fromJson(doc.as<JsonVariantConst>());
    doc.clear();

    // One that stood in is written back in place.
    bool dirty = from != CFG_PATH;
    if (_storedVersion < 2) {
        /*
         * Version 2 replaced the SSM table (new capability flags, periods and
         * a few corrected metric mappings), gave raw signals a verification
         * mode, and made the diagnostic mode automatic. Anything the user
         * could not have edited yet is re-seeded; PID choices and network
         * settings are kept.
         *
         * Only for files older than version 2. This used to run for ANY older
         * version, so every later version bump wiped the signal table -
         * learned signals included - and the SSM edits. Each version after 2
         * has its own migration below that touches only what it changed.
         */
        log_i("config: stored version %u < 2, re-seeding tables and "
              "mode defaults", _storedVersion);
        reseedTables();
        diagMode    = DIAG_MODE_DEFAULT;
        nightSource = NIGHT_SOURCE;
        broadcastMs = BROADCAST_PERIOD_MS;
        dirty = true;
    }
    if (_storedVersion < 5) {
        /*
         * Version 5: the SSM2 engine was rewritten after FreeSSM. It paces
         * itself (at least 100 ms between requests) and never asks for more
         * than 33 addresses at once; old settings allowed back-to-back
         * requests of up to 80, which is what upset the bus.
         */
        if (ssmGapMs < 100) ssmGapMs = 100;
        if (ssmBatchMax > 33) ssmBatchMax = 33;
        dirty = true;
    }
    if (_storedVersion < 4) {
        /*
         * Version 4: listen first, then OBD-II, then SSM2, with the learner
         * moving values onto the listening side. AUTO now means exactly that,
         * so the mode is reset to it. The frames seeded from other Subaru
         * generations never appeared on this car and are removed; anything
         * mapped by hand or verified is kept.
         */
        log_i("config: stored version %u < 4, switching to listen-first AUTO",
              _storedVersion);
        static const uint32_t OLD_SEEDS[] = { 0x0D1, 0x140, 0x141, 0x148, 0x360,
                                              0x002, 0x0D4, 0x152 };
        lock();
        diagMode = DIAG_MODE_AUTO;
        for (size_t i = 0; i < signals.size();) {
            const RtSignal &sg = signals[i];
            bool seed = false;
            for (uint32_t id : OLD_SEEDS) if (sg.canId == id) seed = true;
            if (seed && !sg.learned && sg.mode != SIG_ON && sg.mode != SIG_VERIFIED)
                signals.erase(signals.begin() + i);
            else i++;
        }
        generation++;
        unlock();
        dirty = true;
    }
    if (_storedVersion < 3) {
        /*
         * Version 3 replaced the OBD-II table with the full J1979 set and
         * turned most of it on (support and coverage checks make that free).
         * The old enable flags were the old defaults, not choices, so the PID
         * list is re-seeded. Mapped signals and SSM edits are left alone.
         */
        log_i("config: stored version %u < 3, re-seeding the OBD-II PID list",
              _storedVersion);
        reseedPids();
        dirty = true;
    }
    if (mergeNewDefaults()) dirty = true;
    if (dirty && !_keepStored) save();       // one there was no memory to read stays: the next boot may have it

    log_i("config: loaded (%u signals, %u PIDs, %u SSM, mode %u)",
          (unsigned)signals.size(), (unsigned)pids.size(),
          (unsigned)ssm.size(), diagMode);
}

/**
 * @brief Add table entries this firmware knows about that the stored settings
 *        have never heard of.
 *
 * Compiled tables grow between firmware versions. Without this, any device
 * that has ever saved its configuration would keep the older, shorter tables
 * for good and none of the newly added parameters would appear — which looks
 * exactly like the update not having been flashed at all.
 *
 * Entries are matched by identity (PID number, SSM address) and only ever
 * ADDED, never rewritten, so enable flags, periods and scaling the user has
 * corrected are all preserved. The one exception is metadata the user cannot
 * edit: an SSM entry without a capability flag gets the seed's.
 *
 * @return true if anything was added, meaning the config is worth re-saving.
 */
bool MasterConfig::mergeNewDefaults() {
    size_t added = 0;
    lock();

    for (auto &d : OBD_POLL_TABLE) {
        if (pidFor(d.pid)) continue;
        RtPid p;
        p.pid      = d.pid;
        p.enabled  = d.default_on;
        p.periodMs = d.period_ms;
        pids.push_back(p);
        added++;
    }

    for (auto &d : SSM_SEEDS) {
        // Deleted by the user: stays deleted.
        if (std::find(ssmRemoved.begin(), ssmRemoved.end(), d.a) != ssmRemoved.end()) continue;
        bool found = false;
        for (auto &e : ssm) {
            if (e.address != d.a) continue;
            found = true;
            if (e.capByte == 0 && d.cb) { e.capByte = d.cb; e.capBit = d.cbit; added++; }
            break;
        }
        if (found) continue;
        ssm.push_back(seedToRt(d));
        added++;
    }

    for (size_t si = 0; si < RAW_SIGNAL_COUNT; si++) {
        const CanSignalDef &s = RAW_SIGNAL_TABLE[si];
        bool found = false;
        for (auto &r : signals)
            if (r.canId == s.can_id && r.startBit == s.start_bit &&
                r.bitLength == s.bit_length) { found = true; break; }
        if (found) continue;
        signals.push_back(sigToRt(s));
        added++;
    }

    if (added) generation++;
    unlock();
    if (added) log_i("config: merged %u entries added by this firmware",
                     (unsigned)added);
    return added > 0;
}

void MasterConfig::serviceSave() {
    if (!_saveWanted) return;
    _saveWanted = false;
    if (_keepStored) return;         // factory settings, for want of memory to read the stored ones
    save();
}

bool MasterConfig::applyFile(const char *path, char *why, size_t whyLen) {
    {
        File f = LittleFS.open(path, "r");
        if (!f) {
            snprintf(why, whyLen, "the upload was not stored on the master");
            return false;
        }
        JsonDocument doc(jsonAlloc ? jsonAlloc : memJson());
        JsonFileReader rd(f);
        const DeserializationError e = deserializeJson(doc, rd);
        f.close();
        if (e || !fromJson(doc.as<JsonVariantConst>(), true)) {
            if (e == DeserializationError::NoMemory)
                snprintf(why, whyLen, "out of memory reading it (%u bytes free) - nothing changed",
                         (unsigned)ESP.getFreeHeap());
            else if (e)
                snprintf(why, whyLen, "not valid JSON (%s) - nothing changed", e.c_str());
            else
                snprintf(why, whyLen, "not a settings file - nothing changed");
            masterBusStall();
            LittleFS.remove(path);
            return false;
        }
    }                                        // freed: save() builds a document of its own
    masterBusStall();
    LittleFS.remove(path);
    if (!save()) {
        snprintf(why, whyLen, "applied, but not saved (out of memory or flash, %u bytes free) - "
                 "the stored settings are kept", (unsigned)ESP.getFreeHeap());
        return false;
    }
    return true;
}

bool MasterConfig::save() {
    xSemaphoreTake(_saveMutex, portMAX_DELAY);
    const bool ok = saveLocked();
    xSemaphoreGive(_saveMutex);
    return ok;
}

bool MasterConfig::saveLocked() {
    JsonDocument doc(jsonAlloc ? jsonAlloc : memJson());
    toJson(doc);
    // Out of memory part way through, ArduinoJson drops what does not fit
    // without a word: written, that would be a valid-looking file without
    // the learned signals or the SSM table. Nothing is written instead.
    if (doc.overflowed()) {
        log_e("config: out of memory building the settings (%u bytes free, largest block %u) - "
              "nothing written, the stored settings are kept",
              (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
        return false;
    }

    /*
     * Written to a temporary file and then renamed, so a power cut midway
     * leaves the previous configuration intact rather than a truncated one.
     * A half-written table would be parsed as a valid but wrong config, which
     * is a far nastier failure than simply keeping the old settings.
     */
    const FlashWrite writing;        // it holds the CAN interrupt off
    File f = LittleFS.open(CFG_TMP, "w");
    if (!f) {
        log_e("config: cannot open %s for writing", CFG_TMP);
        return false;
    }
    const size_t expected = measureJson(doc);
    size_t written;
    {
        JsonFileWriter w(f);         // a block at a time, not a call a byte
        serializeJson(doc, w);
        w.flush();
        written = w.written();
    }
    f.close();
    if (!written || written != expected) {
        // A short write (flash full) must never replace a good file: the
        // next boot would find it corrupt and fall back to factory settings.
        log_e("config: wrote %u of %u bytes - keeping the previous settings",
              (unsigned)written, (unsigned)expected);
        LittleFS.remove(CFG_TMP);
        return false;
    }

    // The one it replaces stays, as the backup begin() falls back to. (One that
    // could not be read for want of memory: a save asked for, so it is set
    // aside instead.) A power cut in between leaves the new one, complete, as
    // the temporary file.
    if (LittleFS.exists(CFG_PATH)) {
        const char *keep = _keepStored ? CFG_BAD : CFG_BAK;
        if (!LittleFS.rename(CFG_PATH, keep)) { LittleFS.remove(keep); LittleFS.rename(CFG_PATH, keep); }
        _keepStored = false;
    }
    // LittleFS renames over an existing file atomically; removing the old
    // one first would open a window with no configuration at all. The
    // remove is only the fallback for a layer that refuses to overwrite.
    if (!LittleFS.rename(CFG_TMP, CFG_PATH)) {
        LittleFS.remove(CFG_PATH);
        if (!LittleFS.rename(CFG_TMP, CFG_PATH)) {
            log_e("config: rename failed, settings not persisted");
            return false;
        }
    }
    log_i("config: saved %u bytes", (unsigned)written);
    return true;
}

/*
 * Every string of the settings goes in as (const char *), which ArduinoJson
 * copies (the PID table's names are constants and stay by address). A
 * const char array - which every member is in here - it takes for a string
 * literal and keeps only the address of: the document would go on reading the
 * table after the lock below is let go, while the learner renames, adds and
 * drops signals (`config_doc_snapshot`: a save measured one thing and wrote
 * another, and a name could have been written from the wrong signal).
 */
static inline const char *copied(const char *s) { return s; }

void MasterConfig::toJson(JsonDocument &doc) const {
    const_cast<MasterConfig *>(this)->lock();
    doc["cfg_ver"]      = CFG_VERSION;
    doc["diag_mode"]    = diagMode;
    doc["broadcast_ms"] = broadcastMs;
    doc["metric_ttl_ms"] = metricTtlMs;
    doc["night_source"] = nightSource;
    doc["bitrate_kbps"] = bitrateKbps;
    doc["wifi_channel"] = wifiChannel;
    doc["ap_ssid"]      = copied(apSsid);
    doc["ap_pass"]      = copied(apPass);
    doc["portal_on"]    = portalOn;
    doc["air_node"]     = copied(airNode);
    doc["phone_link"]   = phoneLink;
    doc["phone_key"]    = copied(phoneKey);
    doc["marker_pin"]   = markerPin;
    doc["ssm_gap"]      = ssmGapMs;
    doc["ssm_batch"]    = ssmBatchMax;
    doc["ssm_switches"] = ssmSwitches;
    doc["learn"]        = learnEnabled;
    doc["can_sp875"]    = canSample875;
    doc["can_timing"]   = canTiming;
    doc["tx_passive"]   = txPassive;
    doc["radio_dbm"]    = radioDbm;
    doc["espnow_rate"]  = espnowRate;
    doc["guard"]        = guardEnabled;
    doc["guard_errs"]   = guardErrs;
    doc["guard_win"]    = guardWindowS;
    doc["guard_pause"]  = guardPauseS;
    doc["guard_trips"]  = guardTrips;
    doc["rx_guard"]     = rxGuardEnabled;
    doc["rx_guard_rec"] = rxGuardRec;
    doc["rx_guard_errs"] = rxGuardErrs;
    doc["tx_hold"]      = txRecessiveHold;
    doc["start_delay_s"] = startDelayS;
    doc["learn_r2"]     = learnR2;
    doc["learn_min_n"]  = learnMinN;
    doc["learn_steady"] = learnSteady;
    doc["learn_phi"]    = learnPhi;
    doc["verify_n"]     = verifyN;
    doc["learn_recheck_s"] = learnRecheckS;
    doc["att_pitch0"] = attPitch0;
    doc["att_roll0"]  = attRoll0;
    doc["obd_gap"]      = obdGapMs;
    doc["obd_to"]       = obdTimeoutMs;
    doc["obd_p2can"]    = obdP2CanMs;
    doc["req_max_hz"]   = reqMaxHz;
    doc["obd_addr"]     = obdAddressing;
    doc["obd_id_bits"]  = obdIdBits;
    doc["obd_order"]    = obdOrder;
    doc["obd_multi"]    = obdMulti;
    doc["ssm_to"]       = ssmTimeoutMs;
    doc["cover_ms"]     = coverMs;
    doc["keepalive_ms"] = keepaliveMs;
    doc["hold_ms"]      = sourceHoldMs;
    doc["ldr_dark"]     = ldrDark;
    doc["ldr_light"]    = ldrLight;
    doc["sleep_enabled"] = sleepEnabled;
    doc["sleep_idle_s"]  = sleepIdleS;
    doc["ecu_id"]       = copied(ecuId);
    doc["ecu_sys_id"]   = copied(ecuSysId);
    doc["ecu_flags"]    = copied(ecuFlags);
    doc["ecu_cal_id"]   = copied(ecuCalId);
    doc["vin"]          = copied(vin);
    doc["dtc_poll_s"]   = dtcPollS;
    doc["dtc_all_ecus"] = dtcAllEcus;
    doc["oil_every_km"] = oilEveryKm;
    doc["oil_at_km"]    = oilAtKm;
    doc["log_on"]       = logOn;
    doc["log_hz"]       = logHz;
    doc["log_max_kb"]   = logMaxKb;
    doc["bb_on"]        = bbOn;
    doc["bb_events"]    = bbEvents;
    doc["elm_on"]       = elmOn;
    doc["elm_name"]     = copied(elmName);
    doc["elm_fast_ms"]  = elmFastMs;
    doc["elm_slow_ms"]  = elmSlowMs;
    doc["elm_link"]     = elmLink;
    doc["elm_rx"]       = elmRxPin;
    doc["elm_tx"]       = elmTxPin;
    doc["elm_baud"]     = elmBaud;
    doc["elm_key"]      = elmKeyPin;
    doc["elm_state"]    = elmStatePin;
    doc["can_xcvr"]     = canXcvr;
    doc["can_slnt"]     = canSlntPin;
    doc["can_tx"]       = canTxPin;
    doc["can_rx"]       = canRxPin;
    doc["obd_wake"]     = obdWake;
    doc["vbat_pin"]     = vbatPin;
    doc["vbat_div"]     = vbatDiv;
    doc["vbat_run_v"]   = vbatRunV;
    doc["chip_on"]      = chipOn;
    doc["chip_rx"]      = chipRxPin;
    doc["chip_tx"]      = chipTxPin;
    doc["chip_baud"]    = chipBaud;
    doc["chip_proto"]   = chipProto;
    doc["chip_kind"]    = chipKind;
    JsonArray li = doc["log_ids"].to<JsonArray>();
    for (uint16_t id : logIds) li.add(id);
    JsonArray ra = doc["reads"].to<JsonArray>();
    for (const RtRead &r : reads) {
        JsonObject o = ra.add<JsonObject>();
        o["tx"] = r.tx; o["rx"] = r.rx; o["lid"] = r.lid; o["ms"] = r.ms;
        if (r.did) o["did"] = r.did;
    }
    JsonArray rm = doc["ssm_removed"].to<JsonArray>();
    for (uint32_t a : ssmRemoved) rm.add(a);
    JsonArray lx = doc["learn_excl"].to<JsonArray>();
    for (const auto &e : learnExcl) {
        JsonArray r = lx.add<JsonArray>();
        r.add(e.canId); r.add(e.start); r.add(e.len); r.add(e.be ? 1 : 0);
        r.add(e.metric); r.add(e.k); r.add(e.strikes);
    }

    JsonArray ma = doc["ssm"].to<JsonArray>();
    for (const auto &e : ssm) {
        JsonObject o = ma.add<JsonObject>();
        o["addr"]    = e.address;
        o["bytes"]   = e.bytes;
        o["signed"]  = e.isSigned;
        o["scale"]   = e.scale;
        o["offset"]  = e.offset;
        o["metric"]  = e.metricId;
        o["enabled"] = e.enabled;
        o["period"]  = e.periodMs;
        o["cap_byte"] = e.capByte;
        o["cap_bit"]  = e.capBit;
        o["name"]    = copied(e.name);
        if (!e.learn) o["learn"] = false;    // only rows kept from the learner
    }

    JsonArray pa = doc["pids"].to<JsonArray>();
    for (const auto &p : pids) {
        JsonObject o = pa.add<JsonObject>();
        o["pid"]     = p.pid;
        o["enabled"] = p.enabled;
        o["period"]  = p.periodMs;
        if (!p.learn) o["learn"] = false;    // only rows kept from the learner
        // Read-only, for the portal: what this PID is and which channels it
        // feeds. Ignored on the way back in.
        JsonArray ms = o["metrics"].to<JsonArray>();
        for (auto &d : OBD_POLL_TABLE) {
            if (d.pid != p.pid) continue;
            if (!o["name"].is<const char *>()) o["name"] = d.name;
            ms.add(d.metric_id);
        }
    }

    JsonArray sa = doc["signals"].to<JsonArray>();
    for (const auto &s : signals) {
        JsonObject o = sa.add<JsonObject>();
        o["can_id"] = s.canId;
        o["ext"]    = s.extended;
        o["start"]  = s.startBit;
        o["len"]    = s.bitLength;
        o["be"]     = s.bigEndian;
        o["signed"] = s.isSigned;
        o["scale"]  = s.scale;
        o["offset"] = s.offset;
        o["metric"] = s.metricId;
        o["mode"]   = s.mode;
        o["ref"]    = s.refMetric;
        o["learned"] = s.learned;
        if (s.vtol > 0)    o["vtol"] = s.vtol;
        if (s.vspread > 0) o["vsp"]  = s.vspread;
        o["name"]   = copied(s.name);
        if (s.nBits) {                   // only bit combinations carry the key
            JsonArray bl = o["bits"].to<JsonArray>();
            for (uint8_t k = 0; k < s.nBits; k++) bl.add(s.bitList[k]);
        }
        if (s.nMap) {                    // only table signals carry the key
            JsonArray m = o["map"].to<JsonArray>();
            for (uint8_t k = 0; k < s.nMap; k++) {
                JsonArray pr = m.add<JsonArray>();
                pr.add(s.mapRaw[k]);
                pr.add(s.mapVal[k]);
            }
        }
        if (s.nNa) {                     // only signals with "not available" readings
            JsonArray na = o["na"].to<JsonArray>();
            for (uint8_t k = 0; k < s.nNa; k++) na.add(s.naRaw[k]);
        }
    }
    const_cast<MasterConfig *>(this)->unlock();
}

/** @brief A whole number from JSON, clamped into [lo, hi]. Read wide and
 *         clamped, so an out-of-range entry cannot wrap round into another
 *         value (a 70000 ms period would otherwise become 4464 ms). */
/** A GPIO SLNT may have: one the HC-05 may have (elmPinFree) that the RTC pad
 *  hold reaches - GPIO 0-21 - for the restart and sleep latches. */
bool MasterConfig::slntPinFree(int pin) { return pin <= 21 && elmPinFree(pin); }

/** A GPIO the CAN pair may have: an RTC GPIO (the TX latch, the RX wake-up)
 *  that is not BOOT (0), a strapping pin (3), the light sensor (6) or USB
 *  (19, 20). */
bool MasterConfig::canPinOk(int pin) {
    return pin == 1 || pin == 2 || pin == 4 || pin == 5 || (pin >= 7 && pin <= 18) || pin == 21;
}

/** A GPIO the supply may be read on: ADC1 (GPIO 1-10 - ADC2 cannot be read
 *  while Wi-Fi is on) but the strapping pin 3 and the light sensor (6). */
bool MasterConfig::vbatPinFree(int pin) {
    return pin == 1 || pin == 2 || pin == 4 || pin == 5 || (pin >= 7 && pin <= 10);
}

/** A GPIO the HC-05 may have: not the CAN pair, BOOT or the light sensor, not
 *  a strapping pin (3, 45, 46), the USB pair (19, 20), the flash (26-32) or
 *  octal PSRAM (33-37). */
bool MasterConfig::elmPinFree(int pin) {
    static const uint8_t OK[] = { 1, 2, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21,
                                  38, 39, 40, 41, 42, 47, 48 };
    for (uint8_t p : OK) if (p == pin) return pin != CAN_TX_GPIO && pin != CAN_RX_GPIO;
    return false;
}

static int jint(JsonVariantConst v, int def, int lo, int hi) {
    const long x = v | (long)def;
    return (int)(x < lo ? lo : x > hi ? hi : x);
}

/** @brief A table key (metric, PID) from JSON: out of range means no key at
 *         all (0, and the row is dropped) - PID 300 must not become PID 44. */
static int jkey(JsonVariantConst v, int hi) {
    const long x = v | 0L;
    return x < 0 || x > hi ? 0 : (int)x;
}

bool MasterConfig::fromJson(JsonVariantConst v, bool fromUser) {
    if (!v.is<JsonObjectConst>()) return false;
    lock();

    // Only the stored file carries a version; a partial update from the
    // portal must not make the next boot think the file is ancient.
    if (v["cfg_ver"].is<int>()) _storedVersion = v["cfg_ver"].as<uint8_t>();
    diagMode    = v["diag_mode"]     | diagMode;
    broadcastMs = v["broadcast_ms"]  | broadcastMs;
    metricTtlMs = v["metric_ttl_ms"] | metricTtlMs;
    nightSource = v["night_source"]  | nightSource;
    if (!fromUser && !v["bitrate_kbps"].is<int>()) bitrateKbps = CAN_BITRATE_KBPS;
    else bitrateKbps = v["bitrate_kbps"] | bitrateKbps;
    wifiChannel = v["wifi_channel"]  | wifiChannel;
    portalOn    = v["portal_on"]     | portalOn;
    ssmGapMs    = v["ssm_gap"]       | ssmGapMs;
    ssmBatchMax = v["ssm_batch"]     | ssmBatchMax;
    ssmSwitches = v["ssm_switches"]  | ssmSwitches;
    learnEnabled = v["learn"]        | learnEnabled;
    canSample875 = v["can_sp875"]    | canSample875;
    canTiming    = (uint8_t)jint(v["can_timing"], canTiming, 0, 2);
    txPassive    = v["tx_passive"]    | txPassive;
    radioDbm     = (uint8_t)jint(v["radio_dbm"], radioDbm, 2, 20);
    if (v["espnow_rate"].is<int>())
        espnowRate = (v["espnow_rate"].as<int>() == 1) ? 1 : 6;
    guardEnabled = v["guard"]        | guardEnabled;
    guardErrs    = v["guard_errs"]   | guardErrs;
    guardWindowS = v["guard_win"]    | guardWindowS;
    guardPauseS  = v["guard_pause"]  | guardPauseS;
    guardTrips   = v["guard_trips"]  | guardTrips;
    rxGuardEnabled = v["rx_guard"]   | rxGuardEnabled;
    rxGuardRec   = (uint8_t)jint(v["rx_guard_rec"], rxGuardRec, 16, 255);
    rxGuardErrs  = (uint8_t)jint(v["rx_guard_errs"], rxGuardErrs, 1, 250);
    txRecessiveHold = v["tx_hold"]   | txRecessiveHold;
    startDelayS  = jint(v["start_delay_s"], startDelayS, 0, 300);
    learnR2      = v["learn_r2"]     | learnR2;
    learnMinN    = v["learn_min_n"]  | learnMinN;
    learnSteady  = v["learn_steady"] | learnSteady;
    learnPhi     = v["learn_phi"]    | learnPhi;
    verifyN      = v["verify_n"]     | verifyN;
    learnRecheckS = (uint16_t)jint(v["learn_recheck_s"], learnRecheckS, 0, 3600);
    attPitch0 = constrain(v["att_pitch0"] | attPitch0, -20.0f, 20.0f);
    attRoll0  = constrain(v["att_roll0"]  | attRoll0,  -20.0f, 20.0f);
    obdGapMs     = v["obd_gap"]      | obdGapMs;
    obdTimeoutMs = v["obd_to"]       | obdTimeoutMs;
    obdP2CanMs   = (uint16_t)jint(v["obd_p2can"], obdP2CanMs, 0, 2000);
    reqMaxHz     = (uint16_t)jint(v["req_max_hz"], reqMaxHz, 0, 200);
    obdAddressing = v["obd_addr"]    | obdAddressing;
    obdIdBits     = v["obd_id_bits"] | obdIdBits;
    obdOrder     = (uint8_t)jint(v["obd_order"], obdOrder, 0, 1);
    obdMulti     = v["obd_multi"]    | obdMulti;
    ssmTimeoutMs = v["ssm_to"]       | ssmTimeoutMs;
    coverMs      = v["cover_ms"]     | coverMs;
    keepaliveMs  = v["keepalive_ms"] | keepaliveMs;
    sourceHoldMs = v["hold_ms"]      | sourceHoldMs;
    ldrDark      = v["ldr_dark"]     | ldrDark;
    ldrLight     = v["ldr_light"]    | ldrLight;
    // Keep every tunable inside a range that cannot wedge the master.
    guardErrs    = constrain(guardErrs, 1, 100);
    guardWindowS = constrain(guardWindowS, 1, 120);
    guardPauseS  = constrain(guardPauseS, 1, 3600);
    guardTrips   = constrain(guardTrips, 1, 50);
    learnR2      = constrain(learnR2, 0.5f, 0.99999f);
    learnMinN    = constrain(learnMinN, 10, 5000);
    learnSteady  = constrain(learnSteady, 0.01f, 10.0f);
    learnPhi     = constrain(learnPhi, 0.5f, 1.0f);
    verifyN      = constrain(verifyN, 5, 250);
    obdTimeoutMs = constrain(obdTimeoutMs, 20, 2000);
    if (obdAddressing > 2) obdAddressing = 0;
    if (obdIdBits != 11 && obdIdBits != 29) obdIdBits = 0;
    ssmTimeoutMs = constrain(ssmTimeoutMs, 100, 5000);
    coverMs      = constrain(coverMs, 100, 30000);
    keepaliveMs  = constrain(keepaliveMs, 50, 1400);
    sourceHoldMs = constrain(sourceHoldMs, 0, 5000);
    sleepEnabled = v["sleep_enabled"] | sleepEnabled;
    sleepIdleS   = v["sleep_idle_s"]  | sleepIdleS;

    if (diagMode > DIAG_MODE_SILENT) diagMode = DIAG_MODE_AUTO;
    // Slower than ~1 s and the displays' 1.5 s stale timeout starts to bite.
    broadcastMs  = constrain(broadcastMs, 20, 1000);
    if (metricTtlMs < 200) metricTtlMs = 200;
    // Down to 1 for ECUs that reject multi-address 0xA8 with NRC 0x12; FreeSSM ceiling is 33.
    ssmBatchMax  = constrain(ssmBatchMax, 1, 33);
    if (bitrateKbps != 0 && bitrateKbps != 125 && bitrateKbps != 250 && bitrateKbps != 500 &&
        bitrateKbps != 1000)
        bitrateKbps = CAN_BITRATE_KBPS;
    if (sleepIdleS < 10) sleepIdleS = 10;
    if (wifiChannel < 1 || wifiChannel > 13) wifiChannel = TELEMETRY_WIFI_CHANNEL;

    // A name or password the AP cannot take would lock the portal - the only
    // way into these settings - away: refused, and the old one kept. (Cut
    // short to fit, a password would no longer be the one typed.)
    if (v["ap_ssid"].is<const char *>()) {
        const char *s = v["ap_ssid"].as<const char *>();
        if (*s && strlen(s) < sizeof(apSsid)) strlcpy(apSsid, s, sizeof(apSsid));
        else log_w("config: Wi-Fi name refused - it takes 1-%u characters",
                   (unsigned)(sizeof(apSsid) - 1));
    }
    if (v["ap_pass"].is<const char *>()) {
        const char *s = v["ap_pass"].as<const char *>();
        if (strlen(s) < sizeof(apPass)) strlcpy(apPass, s, sizeof(apPass));
        else log_w("config: Wi-Fi password refused - it takes up to %u characters",
                   (unsigned)(sizeof(apPass) - 1));
    }
    // The node at home that may read the API by radio: an address, or nobody.
    if (v["air_node"].is<const char *>()) {
        const char *s = v["air_node"].as<const char *>();
        bool ok = strlen(s) == 17;
        for (int i = 0; ok && i < 17; i++) ok = i % 3 == 2 ? s[i] == ':' : isxdigit((unsigned char)s[i]);
        if (ok || !*s) strlcpy(airNode, s, sizeof(airNode));
        else log_w("config: \"%s\" is no address (AA:BB:CC:DD:EE:FF) - the node at home stays as it was", s);
    }
    // The phone in the car: its key is letters and digits, typed on a phone.
    phoneLink = v["phone_link"] | phoneLink;
    if (v["phone_key"].is<const char *>()) {
        const char *s = v["phone_key"].as<const char *>();
        const size_t n = strlen(s);
        bool ok = !n || (n >= 8 && n < sizeof phoneKey);
        for (const char *c = s; ok && *c; c++) ok = isalnum((unsigned char)*c);
        if (ok) strlcpy(phoneKey, s, sizeof phoneKey);
        else log_w("config: a pairing key is 8 to 32 letters and digits - it stays as it was");
    }
    if (phoneLink && !phoneKey[0]) {
        // None yet: ten of the letters and digits nobody mistakes for another.
        static const char AZ[] = "abcdefghjkmnpqrstuvwxyz23456789";
        for (int i = 0; i < 10; i++) phoneKey[i] = AZ[esp_random() % (sizeof AZ - 1)];
        phoneKey[10] = '\0';
    }
    if (v["ecu_id"].is<const char *>())
        strlcpy(ecuId, v["ecu_id"].as<const char *>(), sizeof(ecuId));
    if (v["ecu_sys_id"].is<const char *>())
        strlcpy(ecuSysId, v["ecu_sys_id"].as<const char *>(), sizeof(ecuSysId));
    if (v["ecu_flags"].is<const char *>())
        strlcpy(ecuFlags, v["ecu_flags"].as<const char *>(), sizeof(ecuFlags));
    if (v["ecu_cal_id"].is<const char *>())
        strlcpy(ecuCalId, v["ecu_cal_id"].as<const char *>(), sizeof(ecuCalId));
    if (v["vin"].is<const char *>())
        strlcpy(vin, v["vin"].as<const char *>(), sizeof(vin));
    dtcPollS   = (uint16_t)jint(v["dtc_poll_s"], dtcPollS, 0, 3600);
    dtcAllEcus = v["dtc_all_ecus"] | dtcAllEcus;
    oilEveryKm = (uint32_t)jint(v["oil_every_km"], (int)oilEveryKm, 500, 100000);
    oilAtKm    = jint(v["oil_at_km"], oilAtKm, -1, 9999999);
    logOn      = v["log_on"] | logOn;
    logHz      = (uint8_t)jint(v["log_hz"], logHz, 1, 20);
    // Up to the logs' own 8 MB partition; on the settings partition (the
    // older partition table) the logger itself keeps them to 1200 KB.
    logMaxKb   = (uint16_t)jint(v["log_max_kb"], logMaxKb, 64, 8000);
    bbOn       = v["bb_on"] | bbOn;
    bbEvents   = (uint8_t)jint(v["bb_events"], bbEvents, 0, 7);
    elmOn      = v["elm_on"] | elmOn;
    if (v["elm_name"].is<const char *>()) {
        // 1-15 printable ASCII characters, or the name stays as it was: a longer
        // one used to be cut to 15 - not the name typed - and a phone app
        // looks for the name it was given.
        const char *nm = v["elm_name"].as<const char *>();
        while (*nm == ' ') nm++;
        const size_t n = strlen(nm);
        bool printable = n > 0 && n < sizeof(elmName);
        for (size_t i = 0; printable && i < n; i++)
            printable = (unsigned char)nm[i] >= 0x20 && (unsigned char)nm[i] < 0x7F;
        if (printable) strlcpy(elmName, nm, sizeof(elmName));
        else if (n)    log_w("config: Bluetooth name not taken - it needs 1-%u plain characters",
                             (unsigned)(sizeof(elmName) - 1));
    }
    elmFastMs  = (uint16_t)jint(v["elm_fast_ms"], elmFastMs, 20, 5000);
    elmSlowMs  = (uint16_t)jint(v["elm_slow_ms"], elmSlowMs, 100, 30000);
    elmLink    = (uint8_t)jint(v["elm_link"], elmLink, 0, 1);
    {
        // The CAN pair: RTC GPIOs that may be (canPinOk), not the same pin,
        // none of the HC-05's or the CAN Pal's SLNT; else both as they were.
        const int tx = jint(v["can_tx"], canTxPin, 0, 48);
        const int rx = jint(v["can_rx"], canRxPin, 0, 48);
        bool ok = canPinOk(tx) && canPinOk(rx) && tx != rx;
        for (int p : { (int)elmRxPin, (int)elmTxPin, (int)elmKeyPin, (int)elmStatePin, (int)canSlntPin,
                       (int)vbatPin, chipOn ? (int)chipRxPin : -1, chipOn ? (int)chipTxPin : -1 })
            if (p >= 0 && (p == tx || p == rx)) ok = false;
        if (ok) { canTxPin = (int8_t)tx; canRxPin = (int8_t)rx; }
        else if (tx != canTxPin || rx != canRxPin)
            log_w("config: CAN TX on GPIO %d, RX on GPIO %d not taken - two different GPIOs of 1, 2, 4, 5, "
                  "7-18 or 21, not the HC-05's or SLNT's", tx, rx);
    }
    {
        // The HC-05's pins: free GPIOs only (not the CAN pair, BOOT, the light
        // sensor, flash, octal PSRAM, USB or a strapping pin), all different;
        // else the pins as they were. A wrong pin here would drive the CAN
        // transceiver or the flash.
        const int rx  = jint(v["elm_rx"],  elmRxPin, 0, 48);
        const int tx  = jint(v["elm_tx"],  elmTxPin, 0, 48);
        const int key = jint(v["elm_key"], elmKeyPin, -1, 48);
        const int st  = jint(v["elm_state"], elmStatePin, -1, 48);
        const int pins[4] = { rx, tx, key, st };
        bool ok = elmPinFree(rx) && elmPinFree(tx) && (key < 0 || elmPinFree(key)) &&
                  (st < 0 || elmPinFree(st));
        for (int i = 0; ok && i < 4; i++)
            if (pins[i] >= 0 && (pins[i] == canSlntPin || pins[i] == canTxPin || pins[i] == canRxPin ||
                                 pins[i] == vbatPin ||
                                 (chipOn && (pins[i] == chipRxPin || pins[i] == chipTxPin))))
                ok = false;                                   // SLNT, the CAN pair, the supply, the chip
        for (int i = 0; ok && i < 4; i++)
            for (int j = i + 1; ok && j < 4; j++)
                if (pins[i] >= 0 && pins[i] == pins[j]) ok = false;
        if (ok) {
            elmRxPin = (int8_t)rx; elmTxPin = (int8_t)tx; elmKeyPin = (int8_t)key; elmStatePin = (int8_t)st;
        } else if (rx != elmRxPin || tx != elmTxPin || key != elmKeyPin || st != elmStatePin) {
            log_w("config: HC-05 pins %d/%d/%d/%d not taken - free, different GPIOs only "
                  "(1, 2, 7-18, 21, 38-42, 47, 48)", rx, tx, key, st);
        }
    }
    canXcvr = (uint8_t)jint(v["can_xcvr"], canXcvr, 0, 1);
    {
        // SLNT: a free RTC GPIO (the restart latch holds it), none of the
        // HC-05's; else as it was. A wrong pin here would drive the CAN
        // transceiver's own TX or RX, or the flash.
        const int p = jint(v["can_slnt"], canSlntPin, -1, 48);
        const bool ok = p < 0 || (slntPinFree(p) && p != canTxPin && p != canRxPin && p != elmRxPin && p != elmTxPin &&
                                  p != elmKeyPin && p != elmStatePin && p != vbatPin &&
                                  !(chipOn && (p == chipRxPin || p == chipTxPin)));
        if (ok) canSlntPin = (int8_t)p;
        else if (p != canSlntPin)
            log_w("config: CAN Pal SLNT on GPIO %d not taken - a free GPIO 1, 2, 7-18 or 21, "
                  "not one of the HC-05's", p);
    }
    {
        // The supply's pin: ADC1, not the CAN pair's, SLNT's or the HC-05's;
        // else as it was. Asking a quiet port by it needs it wired.
        const int p = jint(v["vbat_pin"], vbatPin, -1, 48);
        const bool ok = p < 0 || (vbatPinFree(p) && p != canTxPin && p != canRxPin && p != canSlntPin &&
                                  p != elmRxPin && p != elmTxPin && p != elmKeyPin && p != elmStatePin &&
                                  !(chipOn && (p == chipRxPin || p == chipTxPin)));
        if (ok) vbatPin = (int8_t)p;
        else if (p != vbatPin)
            log_w("config: supply on GPIO %d not taken - a free ADC1 GPIO: 1, 2, 7-10 (4 or 5 when the CAN pair "
                  "is moved off them)", p);
        // Out of range is a mistake, not "ask whenever powered": left as it was.
        const int w = jint(v["obd_wake"], obdWake, -1, 99);
        if (w >= 0 && w <= 2) obdWake = (uint8_t)w;
        else log_w("config: obd_wake %d not taken - 0 (never), 1 (the supply says the engine runs) "
                   "or 2 (a switched supply)", w);
        vbatDiv  = constrain(v["vbat_div"] | vbatDiv, 1.0f, 20.0f);
        vbatRunV = constrain(v["vbat_run_v"] | vbatRunV, 11.5f, 15.0f);
    }
    {
        // The OBD chip (UART2): free GPIOs as the HC-05's, two different
        // ones, none of the CAN pair's, SLNT's, the supply's or the HC-05's;
        // else as they were. A protocol 0-9; a baud rate an ELM chip takes.
        chipOn = v["chip_on"] | chipOn;
        const int rx = jint(v["chip_rx"], chipRxPin, 0, 48);
        const int tx = jint(v["chip_tx"], chipTxPin, 0, 48);
        bool ok = elmPinFree(rx) && elmPinFree(tx) && rx != tx;
        for (int q : { (int)canTxPin, (int)canRxPin, (int)canSlntPin, (int)vbatPin, (int)elmRxPin, (int)elmTxPin,
                       (int)elmKeyPin, (int)elmStatePin })
            if (q >= 0 && (q == rx || q == tx)) ok = false;
        if (ok) { chipRxPin = (int8_t)rx; chipTxPin = (int8_t)tx; }
        else if (rx != chipRxPin || tx != chipTxPin)
            log_w("config: OBD chip on GPIO %d/%d not taken - two free, different GPIOs (1, 2, 7-18, 21, 38-42, "
                  "47, 48), not the CAN pair's, SLNT's, the supply's or the HC-05's", rx, tx);
        const int b = jint(v["chip_baud"], (int)chipBaud, 1200, 1000000);
        if (b == 9600 || b == 19200 || b == 38400 || b == 57600 || b == 115200 || b == 230400 || b == 500000)
            chipBaud = (uint32_t)b;
        const int p = jint(v["chip_proto"], chipProto, -1, 99);
        if (p >= 0 && p <= 9) chipProto = (uint8_t)p;
        const int k = jint(v["chip_kind"], chipKind, -1, 99);
        if (k == 0 || k == 1) chipKind = (uint8_t)k;
        else log_w("config: chip_kind %d is not one - 0 an ELM327-type chip, 1 a K-line transceiver", k);
    }
    {
        // The marker button's pin, after everything else has its own.
        const int p = jint(v["marker_pin"], markerPin, -1, 48);
        bool ok = p < 0 || elmPinFree(p);
        for (int q : { (int)canTxPin, (int)canRxPin, (int)canSlntPin, (int)vbatPin, (int)elmRxPin, (int)elmTxPin,
                       (int)elmKeyPin, (int)elmStatePin, chipOn ? (int)chipRxPin : -1, chipOn ? (int)chipTxPin : -1 })
            if (p >= 0 && p == q) ok = false;
        if (ok) markerPin = (int8_t)p;
        else if (p != markerPin)
            log_w("config: marker button on GPIO %d not taken - a free GPIO: 1, 2, 7-18, 21, 38-42, 47, 48", p);
        else markerPin = -1;                                 // something else was given its pin
    }
    {
        const int b = jint(v["elm_baud"], (int)elmBaud, 1200, 1382400);
        if (b == 9600 || b == 19200 || b == 38400 || b == 57600 || b == 115200) elmBaud = (uint32_t)b;
    }
    if (v["log_ids"].is<JsonArrayConst>()) {
        logIds.clear();
        for (JsonVariantConst a : v["log_ids"].as<JsonArrayConst>()) {
            const int id = jkey(a, 0xFFFF);
            if (id && logIds.size() < 24 &&
                std::find(logIds.begin(), logIds.end(), (uint16_t)id) == logIds.end())
                logIds.push_back((uint16_t)id);
        }
    }
    // A computer's data block read into the frame table: a request ID (11-bit,
    // or 29-bit above 0x7FF), its reply ID, the block, how often. Anything
    // malformed or colliding on the same reply ID is dropped/deduplicated.
    if (v["reads"].is<JsonArrayConst>()) {
        reads.clear();
        for (JsonVariantConst e : v["reads"].as<JsonArrayConst>()) {
            if (reads.size() >= MAX_READS || !e.is<JsonObjectConst>()) continue;
            RtRead r;
            r.tx  = e["tx"]  | 0u;
            r.rx  = e["rx"]  | 0u;
            r.lid = (uint8_t)jint(e["lid"], 0, 0, 0xFF);
            r.did = (uint16_t)jint(e["did"], 0, 0, 0xFFFF);
            r.ms  = (uint16_t)jint(e["ms"], 500, 100, 60000);
            if (r.did) r.lid = 0;
            if (!r.tx || !r.rx || r.tx == r.rx || r.tx > 0x1FFFFFFF || r.rx > 0x1FFFFFFF ||
                (r.tx > 0x7FF) != (r.rx > 0x7FF)) continue;
            if (r.did && (r.tx < 0x700 || r.tx > 0x7FF)) continue;   // its frame-table row needs 0x7xx
            bool dup = false;
            for (RtRead &o : reads) {
                const bool same = o.lid == r.lid && o.did == r.did;
                if ((o.tx == r.tx && same) || (o.rx == r.rx && (same || o.tx != r.tx))) {
                    // Prefer physical addressing (tx == rx - 8, e.g. 0x750 -> 0x758)
                    // over functional broadcast (e.g. 0x700 -> 0x758) on collision.
                    if (o.rx == r.rx && o.tx != o.rx - 8 && r.tx == r.rx - 8) o = r;
                    dup = true;
                    break;
                }
            }
            if (!dup) reads.push_back(r);
        }
    }

    if (v["learn_excl"].is<JsonArrayConst>()) {
        learnExcl.clear();
        for (JsonVariantConst r : v["learn_excl"].as<JsonArrayConst>()) {
            if (!r.is<JsonArrayConst>() || r.size() < 7 || learnExcl.size() >= MAX_LEARN_EXCL) continue;
            LearnExcl e;
            e.canId   = r[0] | 0u;
            e.start   = (uint8_t)jint(r[1], 0, 0, 63);
            e.len     = (uint8_t)jint(r[2], 1, 1, 64);
            e.be      = (r[3] | 0) != 0;
            e.metric  = (uint16_t)jint(r[4], 0, 0, 0xFFFF);
            e.k       = r[5] | 0.0f;
            e.strikes = (uint8_t)jint(r[6], 1, 1, 2);
            if (e.canId && e.metric) learnExcl.push_back(e);
        }
    }
    if (v["ssm_removed"].is<JsonArrayConst>()) {
        ssmRemoved.clear();
        for (JsonVariantConst a : v["ssm_removed"].as<JsonArrayConst>())
            if (a.is<uint32_t>()) ssmRemoved.push_back(a.as<uint32_t>());
    }

    // A present-but-empty array is a deliberate "no entries", so the tables
    // are only replaced when the key exists at all. Out-of-range fields are
    // clamped, not grounds to drop the row: a typo in the portal must not
    // make a parameter vanish on save.
    if (v["ssm"].is<JsonArrayConst>()) {
        ssm.clear();
        ssm.reserve(v["ssm"].size());
        for (JsonVariantConst e : v["ssm"].as<JsonArrayConst>()) {
            RtSsm t;
            t.address  = (e["addr"] | 0u) & 0xFFFFFFu;
            t.bytes    = (e["bytes"] | 1) == 2 ? 2 : 1;
            t.isSigned = e["signed"]  | false;
            t.scale    = e["scale"]   | 1.0f;
            t.offset   = e["offset"]  | 0.0f;
            t.metricId = (uint16_t)jkey(e["metric"], 0xFFFF);
            t.enabled  = e["enabled"] | true;
            t.periodMs = (uint16_t)jint(e["period"], 0, 0, 60000);
            t.capByte  = (uint8_t)jint(e["cap_byte"], 0, 0, 160);
            t.capBit   = (uint8_t)jint(e["cap_bit"], 0, 0, 8);
            strlcpy(t.name, e["name"] | "", sizeof(t.name));
            t.learn    = e["learn"] | true;
            if (t.metricId) ssm.push_back(t);
        }
        /*
         * A seeded parameter the user deleted is remembered, or the next boot
         * would put it straight back (mergeNewDefaults adds every seed the
         * table lacks). Only for edits from the portal: a stored file that
         * lacks a seed simply predates it.
         */
        if (fromUser)
            for (const auto &d : SSM_SEEDS) {
                bool present = false;
                for (const auto &e : ssm) if (e.address == d.a) { present = true; break; }
                auto it = std::find(ssmRemoved.begin(), ssmRemoved.end(), d.a);
                if (present && it != ssmRemoved.end()) ssmRemoved.erase(it);
                else if (!present && it == ssmRemoved.end()) ssmRemoved.push_back(d.a);
            }
    }
    if (v["pids"].is<JsonArrayConst>()) {
        pids.clear();
        pids.reserve(v["pids"].size());
        for (JsonVariantConst e : v["pids"].as<JsonArrayConst>()) {
            RtPid p;
            p.pid      = (uint8_t)jkey(e["pid"], 0xFF);
            p.enabled  = e["enabled"] | true;
            p.periodMs = (uint16_t)jint(e["period"], 100, 10, 60000);
            p.learn    = e["learn"] | true;
            // Once each: a duplicate would be polled twice as often.
            if (p.pid && !pidFor(p.pid)) pids.push_back(p);
        }
    }
    if (v["signals"].is<JsonArrayConst>()) {
        signals.clear();
        signals.reserve(min(v["signals"].size(), MAX_RT_SIGNALS));
        for (JsonVariantConst e : v["signals"].as<JsonArrayConst>()) {
            RtSignal s;
            s.canId     = e["can_id"] | 0u;
            s.extended  = e["ext"]    | false;
            s.bigEndian = e["be"]     | false;
            s.isSigned  = e["signed"] | false;
            s.scale     = e["scale"]  | 1.0f;
            s.offset    = e["offset"] | 0.0f;
            s.metricId  = (uint16_t)jkey(e["metric"], 0xFFFF);
            s.refMetric = (uint16_t)jkey(e["ref"], 0xFFFF);
            s.learned   = e["learned"] | false;
            s.vtol      = e["vtol"]    | 0.0f;
            s.vspread   = e["vsp"]     | 0.0f;
            // Older files carried a bare enable flag.
            if (e["mode"].is<int>())   s.mode = (uint8_t)jint(e["mode"], SIG_OFF, SIG_OFF, SIG_REJECTED);
            else                       s.mode = (e["enabled"] | false) ? SIG_ON : SIG_OFF;
            strlcpy(s.name, e["name"] | "", sizeof(s.name));
            // Keep the field inside the 8-byte payload, so the hot decode
            // loop needs no checks. (Read as int first: a value past 255
            // must clamp, not wrap.)
            s.startBit  = (uint8_t)constrain(e["start"] | 0, 0, 63);
            s.bitLength = (uint8_t)constrain(e["len"] | 8, 1, 32);
            if (!s.bigEndian && s.startBit + s.bitLength > 64)
                s.bitLength = (uint8_t)(64 - s.startBit);
            // A bit combination: payload bit numbers, bit i of the value first.
            // Its table's codes depend on the exact list, so a list that cannot
            // be decoded as saved - a bad or repeated bit, too many - drops the
            // whole signal rather than decoding the wrong bits.
            s.nBits = 0;
            if (e["bits"].is<JsonArrayConst>()) {
                bool bad = e["bits"].size() == 0 || e["bits"].size() > MAX_SIG_BITS;
                for (JsonVariantConst bv : e["bits"].as<JsonArrayConst>()) {
                    if (bad) break;
                    const long b = bv.is<long>() ? bv.as<long>() : -1;
                    bad = b < 0 || b > 63;
                    for (uint8_t k = 0; k < s.nBits && !bad; k++) bad = s.bitList[k] == b;
                    if (!bad) s.bitList[s.nBits++] = (uint8_t)b;
                }
                if (bad) continue;
            }
            // A value table: pairs of [raw, value], for fields of 16 bits at
            // most. Malformed or duplicate pairs are dropped, not guessed at.
            s.nMap = 0;
            const uint8_t rawBits = s.nBits ? s.nBits : s.bitLength;
            if (rawBits <= 16 && e["map"].is<JsonArrayConst>())
                for (JsonVariantConst pv : e["map"].as<JsonArrayConst>()) {
                    if (s.nMap >= MAX_SIG_MAP) break;
                    if (!pv.is<JsonArrayConst>()) continue;
                    JsonArrayConst pr = pv.as<JsonArrayConst>();
                    if (pr.size() < 2 || !pr[0].is<long>() || !pr[1].is<long>()) continue;
                    const long raw = pr[0].as<long>(), val = pr[1].as<long>();
                    if (raw < 0 || raw >= (1L << rawBits) || val < -32768 || val > 32767) continue;
                    bool dup = false;
                    for (uint8_t k = 0; k < s.nMap; k++) dup |= s.mapRaw[k] == raw;
                    if (dup) continue;
                    s.mapRaw[s.nMap] = (uint16_t)raw;
                    s.mapVal[s.nMap] = (int16_t)val;
                    s.nMap++;
                }
            // Raw readings that mean "not available": one or a list.
            s.nNa = 0;
            if (e["na"].is<long>()) {
                const long r = e["na"].as<long>();
                if (r >= 0 && r <= 0xFFFF) s.naRaw[s.nNa++] = (uint16_t)r;
            } else if (e["na"].is<JsonArrayConst>()) {
                for (JsonVariantConst nv : e["na"].as<JsonArrayConst>()) {
                    if (s.nNa >= MAX_SIG_NA || !nv.is<long>()) continue;
                    const long r = nv.as<long>();
                    if (r >= 0 && r <= 0xFFFF) s.naRaw[s.nNa++] = (uint16_t)r;
                }
            }
            // No destination: nothing it could do.
            if (s.metricId && signals.size() < MAX_RT_SIGNALS)
                signals.push_back(s);
        }
    }
    rebuildNoLearn();
    generation++;
    unlock();
    return true;
}

void MasterConfig::rebuildNoLearn() {
    uint16_t ids[MAX_NO_LEARN];
    uint8_t  n = 0;
    for (const auto &p : pids) {
        if (p.learn) continue;
        for (auto &d : OBD_POLL_TABLE)
            if (d.pid == p.pid && n < MAX_NO_LEARN) ids[n++] = d.metric_id;
    }
    for (const auto &e : ssm)
        if (!e.learn && n < MAX_NO_LEARN) ids[n++] = e.metricId;
    // Entries first, count last: a reader on another task sees either list.
    for (uint8_t i = 0; i < n; i++) noLearn[i] = ids[i];
    nNoLearn = n;
}

const RtPid *MasterConfig::pidFor(uint8_t pid) const {
    for (const auto &p : pids)
        if (p.pid == pid) return &p;
    return nullptr;
}
