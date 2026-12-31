/**
 * @file MasterConfig.h
 * @brief Runtime configuration for the master, persisted on LittleFS.
 *
 * ## Where it is stored
 *
 * A JSON file on LittleFS, written by this firmware and never uploaded.
 *
 * It lived in NVS first, to avoid the second upload step that the slaves need
 * for their layouts. That worked until the parameter tables grew to 58 SSM
 * entries and 36 PIDs and the document passed NVS's ~4000-byte limit for a
 * string entry — whereupon Preferences crashed inside its own error logging
 * and boot-looped the master, which is a considerably worse outcome than a
 * refused write.
 *
 * LittleFS has no such ceiling, and costs nothing here: the page is still
 * compiled into flash and the config file is created by the firmware itself,
 * so `pio run -t upload` is still the whole story. There is no `uploadfs`
 * step to forget.
 *
 * ## What is and is not live
 *
 * Anything the running tasks read every pass — the diagnostic mode (listen-
 * only included: the controller is switched live), PID periods, broadcast
 * rate, TTL, the signal and SSM tables — takes effect the moment it is saved.
 * Anything that configures a peripheral at start-up — CAN bitrate, sample
 * point, ESP-NOW channel, AP credentials — needs a reboot, and the UI says so
 * rather than silently doing nothing.
 *
 * ## Concurrency
 *
 * Three tasks read the tables continuously and the portal rewrites them from
 * a fourth. A reader holding an iterator across a rewrite would walk freed
 * memory, so writers take @ref lock() around the swap and readers either take
 * it for a short copy or watch @ref generation and re-copy when it moves.
 * Saving is done by loop() only — other tasks call requestSave().
 */
#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <vector>

#include "CanDecoderConfig.h"

/** @name Diagnostic mode — see DIAG_MODE_DEFAULT in CanDecoderConfig.h
 *  @{ */
#define DIAG_MODE_AUTO    0
#define DIAG_MODE_SSM     1
#define DIAG_MODE_OBD     2
#define DIAG_MODE_BOTH    3
#define DIAG_MODE_SILENT  4
/** @} */

/** @name How phones reach the ELM327 bridge (MasterConfig::elmLink)
 *  @{ */
#define ELM_LINK_BLE      0   /**< The ESP32-S3's own Bluetooth LE.            */
#define ELM_LINK_HC05     1   /**< An HC-05 module on a UART: Bluetooth Classic. */
/** @} */

/** @name The CAN transceiver board (MasterConfig::canXcvr)
 *  @{ */
#define XCVR_SN65HVD230   0   /**< SN65HVD230 (or another with no control pin). */
#define XCVR_TJA1051      1   /**< TJA1051T/3, the Adafruit CAN Pal: a silent pin. */
/** @} */

/** @brief Most raw signals the master decodes. Hand-mapped and learned ones
 *  share it; the learner stops proposing when it is reached. */
static constexpr size_t MAX_RT_SIGNALS = 96;

/** @brief Most entries in one signal's value table: enough for a gear lever
 *  with a manual gate and 3-2-1 positions (P R N D M 3 2 1). */
static constexpr uint8_t MAX_SIG_MAP = 8;

/** @brief Most bits in one bit combination (see RtSignal::bitList). */
static constexpr uint8_t MAX_SIG_BITS = 16;
/** @brief Raw readings at most a signal treats as "not available" (RtSignal::naRaw). */
static constexpr uint8_t MAX_SIG_NA = 2;

/**
 * @brief One runtime-editable CAN signal definition.
 *
 * The mutable twin of @ref CanSignalDef. The compiled table is the factory
 * default; this is what the web UI edits and what the RX task actually uses,
 * so a signal can be found and mapped in the car without a rebuild.
 */
struct RtSignal {
    uint32_t canId     = 0;      /**< 11- or 29-bit identifier.             */
    bool     extended  = false;  /**< true for 29-bit.                      */
    uint8_t  startBit  = 0;      /**< See CanSignalDef for bit numbering.   */
    uint8_t  bitLength = 8;      /**< 1-32.                                 */
    bool     bigEndian = false;  /**< Motorola byte order.                  */
    bool     isSigned  = false;  /**< Two's-complement.                     */
    float    scale     = 1.0f;   /**< value = raw * scale + offset.         */
    float    offset    = 0.0f;
    uint16_t metricId  = 0;      /**< Channel to publish on.                */
    uint8_t  mode      = SIG_OFF;/**< @ref SignalMode.                      */
    uint16_t refMetric = 0;      /**< Verified against this (0 = none).     */
    bool     learned   = false;  /**< Created by the learner, not by hand.  */
    float    vtol      = 0;      /**< Verifier tolerance (0 = built-in).    */
    float    vspread   = 0;      /**< Verifier range needed (0 = built-in). */
    char     name[16]  = {0};    /**< Label, for the UI only.               */
    /**
     * @name Value table
     * For a field that holds positions rather than a quantity - a gear lever,
     * a mode switch: raw value mapRaw[i] publishes mapVal[i], and a raw value
     * not in the table publishes nothing (between two positions, or one never
     * taught). nMap 0 = scale and offset as usual. Saved as "map":[[raw,val]].
     * @{ */
    uint8_t  nMap      = 0;
    uint16_t mapRaw[MAX_SIG_MAP] = {};
    int16_t  mapVal[MAX_SIG_MAP] = {};
    /** @} */
    /**
     * @name Bit combination
     * For a value spread over bits that need not sit side by side - a gear
     * lever whose positions set bits here and there, in one byte or several:
     * payload bit bitList[i] (numbered as startBit) is bit i of the raw value,
     * and bits in between are ignored, so they can do something else. nBits
     * 0 = the start/length field as usual. Saved as "bits":[..]; startBit and
     * bitLength then only describe it (first bit, how many).
     * @{ */
    uint8_t  nBits     = 0;
    uint8_t  bitList[MAX_SIG_BITS] = {};
    /** @} */
    /** Not saved: the combination's own field as a mask over its code bits,
     *  worked out by the receive task when it copies the table (leverOwnMask()
     *  in main.cpp; 0 = read the whole combination). */
    uint16_t ownMask   = 0;
    /**
     * @name Not available
     * Raw readings that mean "no value" rather than a value - the outside
     * temperature's 254 before its sensor has been read, the damped fuel
     * gauge's 0 at key-on: a frame carrying one publishes nothing, so the
     * displays keep the last real value. Saved as "na": [raw, ...].
     * @{ */
    uint8_t  nNa       = 0;
    uint16_t naRaw[MAX_SIG_NA] = {};
    /** @} */

    /** @return true when the signal publishes. */
    bool publishes() const { return mode == SIG_ON || mode == SIG_VERIFIED; }
};

/**
 * @brief One SSM2 parameter: an ECU memory address and how to scale it.
 *
 * Subaru's own protocol reads arbitrary ECU memory by 3-byte address, which is
 * where everything OBD-II never exposes lives — knock correction, A/F
 * learning, injector pulse width. The seeded table is the standard SSM2
 * parameter set documented by RomRaider and FreeSSM; which of them THIS ECU
 * actually implements is read from the ECU itself at start-up (the init
 * response carries one support bit per parameter, @ref capByte/@ref capBit),
 * so nothing unsupported is ever asked for.
 */
struct RtSsm {
    uint32_t address  = 0;       /**< 3-byte ECU address (high byte first
                                      for two-byte values).                 */
    uint8_t  bytes    = 1;       /**< 1 or 2 consecutive bytes.             */
    bool     isSigned = false;   /**< Two's-complement before scaling.      */
    float    scale    = 1.0f;    /**< value = raw * scale + offset.         */
    float    offset   = 0.0f;
    uint16_t metricId = 0;       /**< Channel to publish on.                */
    bool     enabled  = true;    /**< User intent; support is separate.     */
    uint16_t periodMs = 0;       /**< Refresh interval; 0 = every exchange. */
    uint8_t  capByte  = 0;       /**< 1-based init-response byte (0 = no
                                      support bit known: always asked).     */
    uint8_t  capBit   = 0;       /**< 1-based bit within that byte.         */
    char     name[20] = {0};     /**< Label, for the UI only.               */
    bool     learn    = true;    /**< The learner may look for it on the bus
                                      (RtPid::learn).                       */
};

/** @brief Per-PID enable/period override for the compiled poll table. */
struct RtPid {
    uint8_t  pid     = 0;        /**< Service-01 PID this overrides.        */
    bool     enabled = true;     /**< Skipped entirely when false.          */
    uint16_t periodMs = 100;     /**< Poll interval.                        */
    /** The learner may look for its value on the bus ("learn": false keeps
     *  it out - a value no frame carries, the MAF on this car, only ever
     *  finds look-alikes). */
    bool     learn   = true;
};

/**
 * @brief The master's persisted settings. Singleton — see @ref Cfg.
 */
class MasterConfig {
public:
    /** Bumped whenever a compiled default CHANGES meaning (not just grows).
     *  Each bump needs its own `_storedVersion < N` migration in begin() that
     *  touches only what changed - never a blanket re-seed, which would
     *  delete learned signals. */
    static constexpr uint8_t CFG_VERSION = 5;

    /** The portal's Wi-Fi name out of the box, and its fallback when the AP
     *  will not start under the configured one. */
    static constexpr const char *AP_SSID_DEFAULT = "Telemetry-Master-Config";

    /** @brief Load from LittleFS, falling back to the compiled defaults. */
    void begin();

    /**
     * @brief Persist the current values. From loop() (and the sleep path);
     *        other tasks call requestSave(). Serialised internally.
     * @return false if the filesystem refused the write.
     */
    bool save();

    /** @brief Ask loop() to save soon - on the move, at the next standstill
     *         (autoSaveDue() in main.cpp). Safe from any task. */
    void requestSave() {
        if (!_saveWanted) _saveAskedMs = millis();
        _saveWanted = true;
    }
    /** @brief How long that has been waiting [ms]; 0 = nothing to save. */
    uint32_t saveWaitsMs() const {
        if (!_saveWanted) return 0;
        const uint32_t since = _saveAskedMs, ms = millis() - since;
        return ms ? ms : 1;
    }

    /** Where the portal stores a settings upload while it arrives. */
    static constexpr const char *UPLOAD_PATH = "/cfg_upload.json";

    /**
     * @brief Apply a settings file the portal received, from the flash, and
     *        save: the portal's "Save" and "Upload" (POST /api/config).
     *
     * The upload is streamed to @p path as it arrives and parsed from there,
     * and the parsed document is freed before save() builds its own: never
     * the request's text, its parsed document and the saved one in memory at
     * once. Held in memory, the owner's 36 KB file of 2026-11-17 did not
     * save on the car ("Save failed"). The file is removed either way.
     * @param why Filled with the reason when it returns false.
     * @return true when applied and saved; false and the stored settings
     *         untouched when it does not parse, is not a settings object, or
     *         the save does not fit (the values may then be applied but not
     *         kept).
     */
    bool applyFile(const char *path, char *why, size_t whyLen);

    /** @brief Perform a pending requestSave(). Called from loop(). */
    void serviceSave();

    /** The allocator save() builds its document with; null = ArduinoJson's
     *  own (always, on the device). The harness sets one that runs out, to
     *  prove a save that does not fit in memory writes nothing. */
    ArduinoJson::Allocator *jsonAlloc = nullptr;

    /**
     * @brief Add parameters this firmware knows about that the stored config
     *        does not, preserving every user choice on the ones it already had.
     * @return true if anything was added.
     */
    bool mergeNewDefaults();

    /** @brief Reset every field to the compiled defaults (does not save).
     *  Clears what was learned as well (the tables are re-seeded). */
    void loadDefaults();

    /**
     * @brief Only the settings that decide how the master behaves on the car's
     *        bus, back to their defaults (does not save).
     *
     * The combination that transmits and receives and cannot break the bus:
     * requests on (AUTO), errors let pass (no error frames), 87.5 % with triple
     * sampling, both guards on, the P2CAN wait, the settle wait after power-on,
     * and the TX line held recessive across sleep. Not the bitrate (it is the
     * car's), not the request pacing, and nothing learned. The portal's "Safe
     * bus settings"; loadDefaults() starts from it.
     */
    void loadBusDefaults();

    /** @brief Re-seed only the SSM and raw-signal tables from the compiled
     *         tables, keeping everything else. */
    void reseedTables();

    /** @brief Re-seed only the OBD-II PID list (enable flags and periods). */
    void reseedPids();

    /** @brief Serialise into @p doc for the REST API. */
    void toJson(JsonDocument &doc) const;

    /**
     * @brief Merge a settings document (the stored file, or the REST API).
     * @param v        Object with any subset of the known keys.
     * @param fromUser An edit from the portal: seeded SSM2 parameters missing
     *                 from its table were deleted on purpose and are
     *                 remembered as such.
     * @return false if @p v is not an object.
     */
    bool fromJson(JsonVariantConst v, bool fromUser = false);

    /**
     * @brief Look up the override for a PID.
     * @param pid Service-01 PID.
     * @return Pointer into @ref pids, or nullptr when the PID has no entry.
     */
    const RtPid *pidFor(uint8_t pid) const;
    /** @brief Rebuild @ref noLearn from the PID and SSM2 tables (lock held). */
    void rebuildNoLearn();

    /** @name Table guard
     *  Recursive, so save() may be called with the lock already held.
     *  @{ */
    void lock()   { xSemaphoreTakeRecursive(_mutex, portMAX_DELAY); }
    /** @return true with the lock taken (then unlock()), false at once if another task holds it. */
    bool tryLock() { return xSemaphoreTakeRecursive(_mutex, 0) == pdTRUE; }
    void unlock() { xSemaphoreGiveRecursive(_mutex); }
    /** Incremented on every table rewrite; readers re-copy when it moves. */
    volatile uint32_t generation = 0;
    /** @} */

    /** @name Live — read every pass, so saving is enough
     *  @{ */
    uint8_t  diagMode    = DIAG_MODE_DEFAULT;   /**< DIAG_MODE_*.          */
    uint16_t broadcastMs = BROADCAST_PERIOD_MS; /**< ESP-NOW burst period. */
    uint16_t metricTtlMs = METRIC_TTL_MS;       /**< Staleness cutoff.     */
    uint8_t  nightSource = NIGHT_SOURCE;        /**< 0 none, 1 LDR, 2 car. */
    std::vector<RtSignal> signals;              /**< Raw decode table.     */
    std::vector<RtPid>    pids;                 /**< PID overrides.        */
    std::vector<RtSsm>    ssm;                  /**< Subaru SSM2 table.    */
    /**
     * Fields the learner must not propose for a value again, kept across
     * restarts ("learn_excl"): rejected by the verifier or a re-check, or put
     * back to requests by the user. @c k is the scale the field had then;
     * one strike and it may be proposed once more with a different scale,
     * two and never (Learner.cpp, Excl). Written by the learner only.
     */
    struct LearnExcl { uint32_t canId; uint8_t start, len; bool be; uint16_t metric; float k; uint8_t strikes; };
    static constexpr size_t MAX_LEARN_EXCL = 32;
    std::vector<LearnExcl> learnExcl;
    std::vector<uint32_t> ssmRemoved;           /**< Seeded SSM2 addresses
                                                     the user deleted - and
                                                     switch bytes (0x61-0x69,
                                                     0x120-0x121) not to read. */
    /** @name Values the learner leaves alone
     *  The metrics of every PID and SSM2 row with "learn": false, rebuilt with
     *  the tables (rebuildNoLearn) and read without the lock by every task
     *  that publishes a requested value.
     *  @{ */
    static constexpr size_t MAX_NO_LEARN = 16;
    volatile uint16_t noLearn[MAX_NO_LEARN] = {};
    volatile uint8_t  nNoLearn = 0;
    /** @return true when requests of @p metric are not references for the learner. */
    bool noLearnHas(uint16_t metric) const {
        const uint8_t n = nNoLearn;
        for (uint8_t i = 0; i < n && i < MAX_NO_LEARN; i++) if (noLearn[i] == metric) return true;
        return false;
    }
    /** @} */
    /** @name The road's slope and bank (the attitude indicator)
     *  What the master reads on level ground, subtracted from what it reads
     *  everywhere else, so a stability unit mounted a little out of level
     *  still shows 0 on the flat ("att_pitch0", "att_roll0"; the portal's
     *  "Level here" sets both from where the car stands). Degrees.
     *  @{ */
    float    attPitch0 = 0.0f;
    float    attRoll0  = 0.0f;
    /** @} */
    uint16_t ssmGapMs    = 100;    /**< Minimum gap between SSM2 requests. */
    uint8_t  ssmBatchMax = 33;     /**< Addresses per request (FreeSSM: 33).*/
    bool     ssmSwitches = true;   /**< Also read the switch bytes.        */
    bool     learnEnabled = true;  /**< Learn broadcast signals by itself. */
    bool     canSample875 = false; /**< 87.5 % sample point (reboot). Only
                                        with canTiming 0, the ESP-IDF preset. */
    /**
     * CAN bit timing (reboot). 2, the default, is the timing the Arduino-CAN
     * library uses on the ESP32 and the one vehicle buses are specified for:
     * sample point 87.5 %, SJW 2, and triple sampling - every bit sampled three
     * times and decided by majority, which rides out the spikes and ringing an
     * 80 % single sample reads as an error. 1 is 87.5 % single-sampled; 0 is
     * the ESP-IDF preset (80 %, SJW 3), or 87.5 % with canSample875.
     */
    uint8_t  canTiming   = 2;
    /**
     * Let errors pass: never send an error frame (the portal's name for it;
     * "passive transmit mode" in the code). A CAN controller cannot be told to
     * stop signalling the errors it detects, but kept error-passive its error
     * flags are recessive - invisible on the bus - so a frame it reads as bad
     * is dropped by the master alone and reaches every other module untouched.
     * It still transmits, receives and acknowledges good frames. The firmware
     * holds its TEC at 128 or above (see txPassiveTopUp) - the one counter
     * that only moves when this node transmits - and keeps the TX pad off the
     * controller at every start until it is (twaiGoLive).
     */
    bool     txPassive   = true;
    /** Radio transmit power, dBm (2-20). The displays sit a metre or two away;
     *  every dB less is less current drawn in bursts from the supply the CAN
     *  transceiver shares (the master has browned out in the car). */
    uint8_t  radioDbm    = 13;
    /** ESP-NOW PHY data rate: 6 = 6 Mbps OFDM (~0.42 ms airtime, 4x shorter RF
     *  & 3.3 V rail load for cabin displays + BLE coexistence), 1 = 1 Mbps
     *  long-range (~100 m). */
    uint8_t  espnowRate  = 6;

    /** @name Tunables - every one editable from the portal's Advanced tab
     *  @{ */
    bool     guardEnabled = true;  /**< Bus guard on.                          */
    uint8_t  guardErrs    = 3;     /**< Errors after our frames that trip it.  */
    uint8_t  guardWindowS = 10;    /**< ...within this many seconds.           */
    uint16_t guardPauseS  = 30;    /**< Requests paused this long per trip.    */
    uint8_t  guardTrips   = 3;     /**< Trips before forced listen-only.       */
    bool     rxGuardEnabled = true;/**< Receive-error guard: go listen-only when
                                        our controller's REC climbs into the
                                        error-warning region, i.e. we are
                                        error-flagging (destroying) other nodes'
                                        frames on a marginal link.             */
    uint8_t  rxGuardRec   = 96;    /**< REC that trips it (error-warning level).*/
    uint8_t  rxGuardErrs  = 60;    /**< ...or this many receive-side errors in
                                        guardWindowS: a moderate marginal link
                                        never raises REC, but it does this.    */
    bool     txRecessiveHold = true;/**< Latch CAN TX recessive across sleep.  */
    uint16_t startDelayS  = BUS_SETTLE_S; /**< Listen only this long after the
                                               bus comes up (0 = off).     */
    float    learnR2      = 0.985f;/**< Fit that counts as a match.            */
    uint16_t learnMinN    = 40;    /**< Samples behind a match.                */
    float    learnSteady  = 0.10f; /**< Steady = moved < this x the need.      */
    float    learnPhi     = 0.95f; /**< Bit correlation that counts as a match.*/
    uint8_t  verifyN      = 30;    /**< Agreeing samples before trusting one.  */
    uint16_t learnRecheckS = 30;   /**< A learned signal in use is checked
                                        against the ECU this often (one request
                                        for its value; 0 = never).              */
    uint8_t  obdGapMs     = 8;     /**< Pause between OBD-II requests.         */
    uint16_t obdTimeoutMs = 80;    /**< OBD-II reply wait.                     */
    uint16_t obdP2CanMs   = 50;    /**< ISO 15765-4 P2CAN: after a request that
                                        was not answered in obdTimeoutMs, wait
                                        at least this long from the send before
                                        the next request (0 = off).            */
    uint16_t reqMaxHz     = 0;     /**< Overall OBD request budget, requests per
                                        second (0 = no cap; 40 suits the car).
                                        Spreads requests over time; never drops
                                        a value. Off by default: a cap below the
                                        natural rate slows learning under a
                                        flood of unknown frames.                */
    uint8_t  obdAddressing = 0;    /**< 0 auto, 1 engine ECU, 2 all ECUs.      */
    /** OBD-II identifiers (ISO 15765-4): 11 (0x7DF/0x7E0/0x7E8), 29
     *  (0x18DB33F1/0x18DAxxF1/0x18DAF1xx), or 0: 11-bit until a probe shows
     *  the car answers only 29-bit (main.cpp, obdTry29). */
    uint8_t  obdIdBits    = 0;
    uint8_t  obdOrder     = 0;     /**< Which due PID is asked first: 0 the one
                                        most overdue for its own period (so a
                                        50 ms PID keeps its share when there is
                                        more to ask than time), 1 each in turn
                                        (the order before this setting).       */
    bool     obdMulti     = true;  /**< Pack up to 6 due Mode 01 PIDs into one
                                        physical 0x7E0 query (auto-falls back to
                                        single-PID if an ECU refuses).         */
    uint16_t ssmTimeoutMs = 1000;  /**< SSM2 reply wait.                       */
    uint16_t coverMs      = 2500;  /**< A value this fresh from a better
                                        source is not requested again.         */
    uint16_t keepaliveMs  = 300;   /**< Unchanged values re-sent this often.   */
    uint16_t sourceHoldMs = 500;   /**< A better source holds a value this long.*/
    uint16_t ldrDark      = NIGHT_LDR_DARK_ADC;   /**< LDR: below = night.    */
    uint16_t ldrLight     = NIGHT_LDR_LIGHT_ADC;  /**< LDR: above = day.      */
    /** @} */

    /** @name Sleep — the battery protection
     *  A permanently-live OBD port means an idle master will flatten the car
     *  over a few weeks. Sleeping on bus silence and waking on bus activity
     *  costs nothing and removes the whole problem.
     *  @{ */
    bool     sleepEnabled = true;   /**< Deep sleep when the bus goes quiet.*/
    uint16_t sleepIdleS   = 90;     /**< Seconds of CAN silence before it.  */
    /** @} */
    /** @} */

    /** @name Boot-time — a reboot is required, and the UI says so
     *  @{ */
    uint16_t bitrateKbps = CAN_BITRATE_KBPS;     /**< 125, 250, 500, 1000; 0 = find it. */
    uint8_t  wifiChannel = TELEMETRY_WIFI_CHANNEL; /**< Must match slaves.  */
    char     apSsid[33]  = "Telemetry-Master-Config";   /**< 1-32 bytes.  */
    char     apPass[64]  = "";   /**< 8-63 bytes; fewer = open AP.          */
    bool     portalOn    = true;                 /**< Raise the AP at boot. */
    char     airNode[18] = "";   /**< The node at home that may read the portal's API over
                                      ESP-NOW ("AA:BB:CC:DD:EE:FF", AirApi.h); "" = none.
                                      Not a boot-time one: allowed at once.                */
    /** The phone in the car (PhoneLink.h): the black box's stream over the
     *  master's Wi-Fi, to a phone that knows the key. Off: nothing is started. */
    bool     phoneLink   = false;
    char     phoneKey[33] = "";  /**< 8-32 letters and digits; made up when it is
                                      switched on without one.                             */
    int8_t   markerPin   = -1;   /**< A button to ground: a marker in the recording, -1 = none. */
    /** @} */

    /** @name Remembered from the last ECU contact, for the portal
     *  @{ */
    char     ecuId[12]     = "";   /**< ROM ID as hex, e.g. "4B12785206". */
    char     ecuSysId[8]   = "";   /**< SYS ID as hex.                    */
    char     ecuFlags[200] = "";   /**< Capability bytes as hex.          */
    char     ecuCalId[17]  = "";   /**< OBD-II calibration ID (09 04).    */
    char     vin[18]       = "";   /**< VIN (09 02).                      */
    /** @} */

    /** @name Trouble codes, service reminder, drive log
     *  New keys: a stored file without them gets these defaults.
     *  @{ */
    /** Read the trouble codes this often while the car is on, seconds
     *  (0 = only when the portal asks). */
    uint16_t dtcPollS    = 60;
    /** Also poll non-emissions computers (BIU, ABS/VDC, EPS, SRS, Meter, A/C)
     *  for trouble codes alongside ECM and TCM (false = only on "Scan all ECUs"). */
    bool     dtcAllEcus  = false;
    /** Data blocks of the car's computers read into the frame table
     *  (Computers.h): "21 <lid>" (or "22 <did>") to tx, answered on rx, every ms. Empty =
     *  none read. IDs above 0x7FF are 29-bit. At most MAX_READS. */
    struct RtRead {
        uint32_t tx = 0, rx = 0;
        uint8_t  lid = 0;
        uint16_t did = 0;    /**< Not 0: "22 did" (an identifier, 11-bit computers only), not "21 lid". */
        uint16_t ms = 500;
    };
    static constexpr size_t MAX_READS = 48;
    std::vector<RtRead> reads;
    uint32_t oilEveryKm  = 7500;   /**< Oil change interval [km].           */
    /** Odometer at the last oil change [km]; -1 = not set: no reminder. */
    int32_t  oilAtKm     = -1;
    bool     logOn       = false;  /**< Record drives to flash.             */
    uint8_t  logHz       = 10;     /**< Rows per second (1-20).             */
    uint16_t logMaxKb    = 8000;   /**< Flash the logs may use [KB]: 64-8000 on
                                        their own partition, 1200 at most on the
                                        settings partition (older table).      */
    std::vector<uint16_t> logIds;  /**< Recorded metrics, in column order.  */
    /** The black box (RawRec.h): the bus's last minutes in PSRAM. Read at
     *  boot (the ring is taken then). */
    bool     bbOn        = true;
    /** What holds it by itself (RawRecBbWhy, each once a drive): 1 the
     *  check-engine light coming on, 2 a new trouble code, 4 a bus-off. */
    uint8_t  bbEvents    = 3;
    /** Smart Bluetooth LE ELM327 server (Elm327.h): read at boot. Off by
     *  default: it answers anyone within Bluetooth range (no pairing, as an
     *  ELM327 has none), shares the radio with Wi-Fi and ESP-NOW, and takes
     *  heap - the owner switches it on (portal Settings). */
    bool     elmOn       = false;
    /** Advertised BLE device name (1-15 ASCII chars, default "OBDII"). */
    char     elmName[16] = "OBDII";
    /** Freshness window [ms] for fast channels (RPM, speed, throttle, Mode 21/22). */
    uint16_t elmFastMs   = 100;
    /** Freshness window [ms] for slow channels (temperatures, trims, voltage, DTCs). */
    uint16_t elmSlowMs   = 1000;
    /** How phones reach the bridge (read at boot): ELM_LINK_BLE, the ESP32's own
     *  Bluetooth LE (found from inside an OBD app only), or ELM_LINK_HC05, an
     *  HC-05 module on a UART - Bluetooth Classic, paired in the phone's own
     *  Bluetooth settings like a shop-bought adapter (Android). */
    uint8_t  elmLink     = 0;
    /** The HC-05's UART: the master's RX pin (the module's TXD), its TX pin
     *  (the module's RXD), and the data rate the module is set to (9600 out of
     *  the box; "Set up the HC-05" moves both to 38400). */
    int8_t   elmRxPin    = 18;
    int8_t   elmTxPin    = 17;
    uint32_t elmBaud     = 9600;
    /** The HC-05's KEY/EN pin on a master GPIO, -1 = not wired: with it the
     *  master puts the module into AT mode itself to set its name and PIN. */
    int8_t   elmKeyPin   = -1;
    /** The HC-05's STATE pin on a master GPIO, -1 = not wired: high while a
     *  phone is connected to the module (its PIO9). Without it the master can
     *  tell a connection only from an app's bytes. */
    int8_t   elmStatePin = -1;
    /** @return true for a GPIO the HC-05 may be wired to (MasterConfig.cpp). */
    static bool elmPinFree(int pin);
    /** The CAN transceiver board (XCVR_*, read at boot). The SN65HVD230 has
     *  nothing for the master to drive; the TJA1051T/3 (Adafruit CAN Pal) has
     *  a silent pin, SLNT: high, its transmitter is off and the bus pins are
     *  left recessive whatever its TX input does, while it still receives. */
    uint8_t  canXcvr     = XCVR_SN65HVD230;
    /** The CAN Pal's SLNT on a master GPIO, -1 = not wired. Only an RTC GPIO
     *  (0-21): the restart and sleep latches hold it with the RTC pad hold. */
    int8_t   canSlntPin  = -1;
    /** @return true for a GPIO SLNT may be wired to (MasterConfig.cpp). */
    static bool slntPinFree(int pin);
    /** The master's CAN transmit and receive pins (can_tx, can_rx), to the
     *  transceiver's TX/CTX/TXD and RX/CRX/RXD: GPIO 5 and 4 unless moved
     *  (CanDecoderConfig.h has the defaults). Read at boot. Only RTC GPIOs
     *  (0-21): the restart and sleep latches hold TX with the RTC pad hold,
     *  and deep sleep wakes on RX through ext0. */
    int8_t   canTxPin    = CAN_TX_GPIO;
    int8_t   canRxPin    = CAN_RX_GPIO;
    /** @return true for a GPIO the CAN pair may be on: 1, 2, 4, 5, 7-18, 21. */
    static bool canPinOk(int pin);
    /** Asking an OBD port that says nothing until asked (obd_wake: a gateway
     *  car, where the port carries no traffic until a tester asks, so to the
     *  master the car always looks off): 0 never - nothing is sent on a quiet
     *  bus ("Off means off", the default and the owner's); 1 while the supply
     *  on vbat_pin says the engine runs (vbat_run_v); 2 whenever the master
     *  is on - only for a master on a switched (ignition) supply, never OBD
     *  pin 16, which is live with the car off. Read as it changes. */
    uint8_t  obdWake     = 0;
    /** The car's supply, through a divider, on an ADC1 GPIO (vbatPinFree),
     *  -1 = not wired. vbat_div is the divider's ratio (47k over 10k: 5.7). */
    int8_t   vbatPin     = -1;
    float    vbatDiv     = 5.7f;
    /** At or above it the engine runs: the alternator charging (13.2 V). */
    float    vbatRunV    = 13.2f;
    /** @return true for a GPIO the supply may be read on: ADC1 (1-10) but the
     *  strapping pin 3 and the light sensor (6). */
    static bool vbatPinFree(int pin);
    /** An ELM327-compatible chip on UART2 for a car without CAN on its OBD
     *  port (ObdChip.h): chip_on (read at boot), its pins (free GPIOs, as the
     *  HC-05's; they count as taken only with chip_on), its baud rate (an
     *  ELM327's 38400, an STN1110's 9600) and the protocol (0: search the
     *  K-line and J1850 ones; 1-9 the ELM numbers, one alone). chip_kind:
     *  0 that chip, 1 a K-line transceiver (L9637D) the master drives itself -
     *  ISO 9141-2 and KWP2000 at 10400 baud, chip_baud unused, J1850 not. */
    bool     chipOn      = false;
    uint8_t  chipKind    = 0;
    int8_t   chipRxPin   = 16;
    int8_t   chipTxPin   = 15;
    uint32_t chipBaud    = 38400;
    uint8_t  chipProto   = 0;
    /** @brief What a drive log records out of the box: enough to compare
     *         SI-Drive modes (boost against its target, load, timing). */
    static void defaultLogIds(std::vector<uint16_t> &ids);
    /** @} */

    MasterConfig() {
        _mutex     = xSemaphoreCreateRecursiveMutex();
        _saveMutex = xSemaphoreCreateMutex();
    }

private:
    SemaphoreHandle_t _mutex;
    /** One writer of the file at a time (loop(), and the sleep path). Not
     *  the table lock: that would stall the CAN receive task for as long as
     *  the flash write takes. */
    SemaphoreHandle_t _saveMutex;
    bool saveLocked();
    volatile bool     _saveWanted = false;
    volatile uint32_t _saveAskedMs = 0;
    bool              _keepStored = false;   /**< The stored file was not read for want of memory. */
    uint8_t           _storedVersion = 0;
};

/** @brief Global configuration singleton. */
extern MasterConfig Cfg;
