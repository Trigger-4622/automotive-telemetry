/**
 * @file sim.h
 * @brief The simulated world around the master: CAN bus, car, ECUs, radio,
 *        and what the tests can observe and inject.
 */
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "driver/twai.h"
#include "esp_now.h"

namespace sim {

/* ── what the car does and what its ECUs support ───────────────────────── */
struct EcuConfig {
    bool     obdEnabled      = true;   ///< Engine ECU answers Service 01.
    bool     obdPhysical     = true;   ///< ...on 0x7E0 (else only 0x7DF).
    bool     obdMultiPid     = false;  ///< Engine ECU answers packed multi-PID Mode 01 on 0x7E0 (else NRC 0x12).
    int      obdMultiMax     = 6;      ///< ...the first so many PIDs of a request.
    int      obdMultiLose    = 0;      ///< Its first so many packed answers never come.
    bool     obdNrcUnsupported = true; ///< Physical request for an unsupported PID: NRC 0x31.
    bool     tcmEnabled      = true;   ///< Transmission ECU answers functional requests.
    bool     ssmEnabled      = true;   ///< Engine ECU speaks SSM2.
    uint32_t ssmBadAddress   = 0;      ///< Read containing it: NRC 0x31 (0 = none).
    int      ssmMaxAddrs     = 0;      ///< More addresses than this: NRC 0x31/ssmSizeNrc (0 = no limit).
    uint8_t  ssmSizeNrc      = 0x31;   ///< NRC returned when n > ssmMaxAddrs (0x12 on 2009 Legacy).
    bool     ssmPartialCaps  = false;  ///< Use 2009 Legacy partial capability bitmap (0x113 unsupported).
    bool     psSwitch        = false;  ///< Power steering pressure switch (SSM2 0x62 bit 3): on at full lock.
    bool     skipTesterPresent = false;///< ECM/TCM ignore 3E 00 (must be found via 01 00).
    bool     dfco705         = false;  ///< 0x705 B3-B4 drops to raw 0 during high-RPM DFCO coast.
    uint8_t  ssmStmin        = 0;      ///< STmin in the ECU's flow control.
    uint32_t replyLatencyUs  = 4000;   ///< ECU reply delay.
    uint32_t ssmLatencyUs    = 0;      ///< ...for SSM2 (0 = replyLatencyUs; the car's takes 19 ms, 9.5 for OBD-II).
    /** SSM2 bytes a scenario gives a value of its own (a burst of misfires, a
     *  knock correction): 0-255, or -1 for the simulator's. */
    std::function<int(uint32_t addr)> ssmOverride;
    int      dropReplyEveryN = 0;      ///< Drop every Nth OBD reply (0 = never).
    int      ssmCutEveryN    = 0;      ///< Stop every Nth multi-frame SSM reply half-way.
    int      ssmLoseEveryN   = 0;      ///< Every Nth answer to an SSM2 read never comes (a bus error).
    int      ssmShortInit    = 0;      ///< The init answer with so many capability bytes only (0: all).
    bool     ssmDamagedInit  = false;  ///< ...with every other of its capability bytes empty.
    uint32_t ssmIgnore       = 0;      ///< A read with this address in it is passed over in silence (0: none).
    /** SSM2's block read (A0 00 <address> <n - 1>): not there (7F A0 11), there,
     *  not answered at all, or answered with other bytes than were asked for. */
    enum : uint8_t { BLOCK_NONE, BLOCK_YES, BLOCK_SILENT, BLOCK_WRONG } ssmBlock = BLOCK_NONE;
    uint32_t ssmBlockHole    = 0;      ///< A block with this address in it is refused, 7F A0 31 (0: none).
    /** A long answer's frames after our flow control: the first, and between
     *  them [us]. The car's engine computer: 10 to 20 ms, and 10. */
    uint32_t cfFirstUs = 500, cfGapUs = 600;
    /** An answer to an SSM2 read that takes this long [us] instead (0: as ever),
     *  by the first address read - and the ECU, which answers one question at a
     *  time, keeps the ones after it waiting as long. */
    std::function<uint32_t(uint32_t addr)> ssmSlow;
    /** Trouble codes each computer holds (raw, 0x1718 = P1718), on top of
     *  what the TCM model latches: P1718 in the TCM, P0700 in the ECM. */
    std::vector<uint16_t> ecmStored, ecmPending, tcmStored, tcmPending;
    bool     tcmPhysical     = true;   ///< TCM answers 0x7E1 (else only 0x7DF).
    bool     tcmUdsOnly      = false;  ///< JDM CVT TCM: refuses OBD 03/04, speaks UDS 19 02 / 14 FF FF FF & 22 10 17.
    int      cvtfTempC       = 68;     ///< Lineartronic CVTF temperature reported on 0x7E1 22 10 17 [C].
    bool     permanentCodes  = false;  ///< Service 0A supported (a 2009 car: no).
    bool     clearNeedsEngineOff = false;  ///< Service 04 refused (0x22) while it runs.
    bool     vehicleInfo     = true;   ///< Service 09 answered (false: NRC 0x11, as some ECUs).
    uint32_t tcmLatencyUs    = 1500;   ///< TCM reply delay (it is the quicker one by default).
    /** The engine ECU supports every Service-01 PID up to 0xA6 (the real car's
     *  list is longer than the simulator's 36), answering unknown ones with
     *  four bytes of 0x40. */
    bool     supportAllPids  = false;
    /** The engine ECU answers only coolant, engine speed, road speed and
     *  throttle (PIDs 0x05 0x0C 0x0D 0x11), as the QEMU test's does for a
     *  recorded drive: few values, so a learned one keeps its learner slot. */
    bool     fewPids         = false;
    /** The engine ECU's PID 01 says "lamp on, one code"; the TCM's own PID 01
     *  always says "no lamp, no codes". */
    bool     ecmMilOn        = false;
    /** The other three bytes of the engine ECU's PID 01: its self-tests, there and still open. */
    uint32_t selfTests       = 0x076504;
    /** The engine ECU answers this PID with "still working" (7F 01 78) first
     *  and the value this long after it (0 = answers normally). */
    uint8_t  pendingPid      = 0;
    uint32_t pendingUs       = 0;
    /** Ignition timing has a life of its own (not, as otherwise here, a
     *  function of engine speed): 10 to 36 degrees in steps held 3.1 s. The
     *  gearbox frame (Gearbox) then carries what the car's does in byte 2 - a
     *  value that follows the timing in steps of 1.66 degrees. */
    bool     ownTiming       = false;
    /** Intake air temperature as on a cold start: it rises with the coolant
     *  (0.4 x coolant + 7) until this many seconds after boot, then falls to
     *  25 C over half a minute as the car gets moving (0 = a steady 25 C). */
    double   iatWithCoolantS = 0;
    /** The A/F learning value (SSM2 0x0A, 0.78 % a step) dithers a step either
     *  side of zero, as a trim that is doing nothing does. */
    bool     trimDither      = false;
    /** Once warm (85 C, 130 s after boot), the coolant cycles with the
     *  thermostat: 85 +- 4 C over 50 s, instead of sitting at 90 C. */
    bool     coolantCycle    = false;
    /** 0x705 (once a second) carries the MAF as the car's does: bytes 3-4,
     *  0.005 g/s a count - the value the ECU answers for PID 0x10. */
    bool     maf705          = false;
    /** A request the computer lets go unanswered (a reply lost, a busy ECU):
     *  return true to send nothing. */
    std::function<bool(bool tcm, uint8_t svc)> ignoreIso;
    double   odometerKm      = 123456; ///< What SSM2 address 0x10E reads.
    /** Another make: OBD-II is answered on 29-bit identifiers only (0x18DB33F1
     *  to all, 0x18DA10F1 / 0x18DA18F1 to the engine / gearbox, answers on
     *  0x18DAF110 / 0x18DAF118); 11-bit requests go unanswered. */
    bool     obd29           = false;
    /** With ssmEnabled false: refuse SSM2's AA / A8 (7F xx 11) instead of
     *  leaving them unanswered. */
    bool     ssmRefuse       = false;
    /** A gateway between the OBD port and the car's buses: the master hears
     *  the answers to its requests and nothing of the car's own traffic. */
    bool     gateway         = false;
    std::string vin          = "JF1BL5KS59G000123";   ///< Service 09 02.
};

/** The car's bus bitrate [kbit/s]. A controller installed at another one
 *  hears every frame as a bus error and nobody acknowledges what it sends. */
extern int busKbps;
/** The car's supply (V) and the divider a scenario wires to the master's
 *  vbat_pin: analogReadMilliVolts(vbatPin) reads supplyV / vbatDivider. */
extern float supplyV;
extern int   vbatPin;
extern float vbatDivider;
/** An ELM327-compatible chip on the master's UART2 with a car behind it that
 *  has no CAN on its OBD port (sim_chip.cpp; master/src/ObdChip.cpp). */
struct Chip {
    bool     present   = false;   ///< A chip wired to the master's UART2.
    uint32_t baud      = 38400;   ///< The chip's own rate (garbage at another).
    bool     carOn     = true;    ///< The car's ignition.
    uint8_t  carProto  = 3;       ///< The protocol the car answers (ELM number).
    uint32_t answerMs  = 60;      ///< An answer's time on the K-line.
    // What happened:
    bool     wired = false;       ///< The master opened its serial line.
    uint32_t masterBaud = 0;
    bool     echo = true, inited = false;
    uint8_t  proto = 0;           ///< Set by ATSP.
    uint32_t protosTried = 0;     ///< Bit n: ATSPn was sent.
    int      commands = 0, canRequests = 0;
    /** A K-line transceiver instead of the chip (chip_kind 1): the line itself,
     *  the master's bytes echoed back, the car's engine computer answering
     *  ISO 9141-2 (carProto 3), KWP2000 after 5 baud (4) or fast init (5). */
    bool     kline = false;
    int      klFastInits = 0;     ///< Fast-init wake-ups seen (25 ms low after 300 ms idle).
    int      klSlowInits = 0;     ///< Addresses sent at 5 baud...
    int      kl5BaudAddr = -1;    ///< ...the last one read off the line.
    int      klRequests = 0;      ///< Requests the computer took.
    int      klSessionDrops = 0;  ///< Sessions it ended for want of a request (P3, 5 s).
    int      klBadTiming = 0;     ///< Requests sent within P3 (55 ms) of its last answer.
    uint8_t  klSession = 0;       ///< 3, 4 or 5 while it talks; 0 when not.
};
extern Chip chip;
/** The engine computer's answer to Mode 01 @p pid (the CAN car's PIDs and
 *  values): bytes in @p d, or -1 when it does not have the PID. */
int ecmPidAnswer(uint8_t pid, uint8_t *d);
/** esp_sleep_get_wakeup_cause() at boot (esp_sleep_wakeup_cause_t), and the
 *  timer a deep sleep armed (0: none). */
extern int      wakeCause;
extern uint64_t sleepTimerUs;
/** At the wrong bitrate: active error flags the master drove onto the car's
 *  frames (each one destroyed for every module), and frames it sent. */
extern int wrongRateFlags, wrongRateTx;

/* ── bus faults ─────────────────────────────────────────────────────────── */
struct BusFaults {
    double   errorPerOwnFrame = 0;     ///< Probability a frame we send hits a bus error.
    double   idleErrorsPerSec = 0;     ///< Errors not related to us.
    bool     busOffNow = false;        ///< Force the controller bus-off.
    bool     silenceBus = false;       ///< Car asleep: nothing is broadcast.
    int      extraIds = 0;             ///< More distinct IDs, 20 Hz each.
    /** The extra IDs carry, in bytes 2-3, a figure that follows the engine
     *  loosely (engine speed with a slow wobble of its own): related enough
     *  that the learner never drops them as useless, never close enough to be
     *  a match - a bus full of such frames fills the learner's field table. */
    bool     extraEngine = false;
    /** More identifiers (0x600 + k, 20 Hz each), each carrying a value of its
     *  own in bytes 2-3, little-endian: 110 to 490 in steps of 10, up and down,
     *  a level every 1.3 to 4 s at its own pace and phase - unrelated to the
     *  others and to the car. sim::valueOf(k) is what an ECU would answer for
     *  it (learn_all_*). */
    int      valueIds = 0;
    int      burstFramesPerMs = 0;     ///< Flood: this many extra frames every ms.
    /**
     * A marginal link: the master's controller misreads this fraction of the
     * ECM's broadcast frames to the TCM - and, the fault being in how it samples
     * those bits, every retransmission of the same frame too. What that does to
     * the car follows the CAN fault-confinement rules (tcmSee in sim_bus.cpp):
     * an error-active controller whose TX pad is on the wire destroys each
     * attempt with an active error flag, gaining 9 on its REC while the ECM
     * gains 8 on its TEC, so a normal-mode master goes error-passive - and
     * harmless - before the ECM reaches bus-off. In LISTEN-ONLY mode the ESP32-S3
     * still sends active error flags (Espressif erratum; ESP-IDF's fix,
     * CONFIG_TWAI_ERRATA_FIX_LISTEN_ONLY_DOM, is off in the Arduino core) while
     * its error counters stay frozen: a listen-only master started with REC 0
     * never backs off, and the ECM is driven bus-off instead.
     */
    double   rxCorruptRate = 0;
    /**
     * What the portal showed after the listen-only fix: REC back at 0 in
     * listen-only with errors streaming. (That reading came through
     * twai_get_status_info(), which in ESP-IDF v4.4.7 reports 0 for any driver
     * installed listen-only - so it is a worst case kept, not something the
     * chip is known to do; Espressif documents the counters as frozen in
     * listen-only.) With this set, REC is not frozen in
     * listen-only (a good frame winds it down, an error winds it up), and an
     * error-active controller whose TX pad is detached reads its own active
     * error flag back recessive, calls it a bit error and flags again - each
     * round counted as a bus error (+8 on REC per round, or 32 rounds if the
     * counters do not move) - the inflated counts the portal showed.
     */
    bool     lomRecCounts = false;
    /**
     * What the S3 on the car did with a TEC written in reset mode: read back
     * one lower straight after leaving it (128 -> 127). On by default, as
     * that is the chip in the car.
     */
    uint32_t tecExitDrop = 1;
    /** A worse chip than seen: TEC winds down by one per frame received in
     *  listen-only, the way REC does. */
    bool     lomTecDrain = false;
    /** The next this-many TEC writes do not take: the register keeps the
     *  value it had (twai_start() left it at 0). */
    int      tecWriteIgnored = 0;
    /**
     * The master's radio disturbs its own CAN side - a 3.3 V rail sagging under
     * the transmit current: while a display broadcast is on air, the master
     * misreads this fraction of the frames on the bus (whoever sent them).
     */
    double   radioCorruptRate = 0;
    /** This fraction of the computers' answers arrives as something else: a bit
     *  or all of it changed, another length, another transport byte, a remote
     *  frame - what no bus does, and a master must live through (`fuzz_bus`). */
    double   answerGarble = 0;
    /** The next this many twai_driver_install() calls fail (ESP_ERR_NO_MEM). */
    int      installFailures = 0;
    /**
     * Nobody acknowledges the master's frames: every other module is asleep or
     * unpowered, as when the car is switched off under a request. A frame it
     * sends then stays in its transmit buffer and is retransmitted back to
     * back, each attempt an acknowledgement error (TEC +8 while error-active;
     * an error-passive sender's acknowledgement errors do not count, ISO
     * 11898-1, so it never goes bus-off) - until it is aborted, the controller
     * is stopped, or someone wakes up and acknowledges it.
     */
    bool     nobodyAcks = false;
    /**
     * A flash write holding the CAN interrupt off: every rxStallEveryMs the
     * received frames stay in the controller for rxStallMs, then come out in
     * one burst. The stall is announced to the master the way its own flash
     * writes do it (masterBusBlind).
     */
    uint32_t rxStallEveryMs = 0, rxStallMs = 0;
    /** The displays miss this share of the master's ESP-NOW packets (a car
     *  full of 2.4 GHz, a phone on the portal). Broadcasts are not
     *  acknowledged: the master cannot tell. */
    double   radioLoss = 0;
    /** Model ESP-IDF's TWAI ISR clearing ECC to 0x00 on every running bus error
     *  right after __wrap_twai_hal_get_events() captures it (bus-off freezes it). */
    bool     idfClearsEcc = true;
};

extern EcuConfig ecu;
extern BusFaults faults;
extern uint32_t  heapFree;             ///< What ESP.getFreeHeap() reports.
/** PSRAM on the module, bytes (0 = none, the default; SIM_PSRAM_KB in the
 *  environment sets it for a whole run - run.py --psram). */
extern uint32_t  psramBytes;
/** PSRAM in use now, at most since boot, and the blocks in it. */
extern uint32_t  psramUsed, psramPeak;
extern size_t    psramBlocks;
/** Every task the firmware created, in order (xTaskCreatePinnedToCore). */
extern std::vector<std::string> tasksCreated;

/* ── observations ───────────────────────────────────────────────────────── */
struct TxRecord { uint64_t tUs; twai_message_t msg; };
extern std::vector<TxRecord> transmitted;      ///< Every frame the master sent.
/** Every frame put into the master's receive queue, when keepDelivered is
 *  set (a test that compares a raw recording with the bus). */
extern bool keepDelivered;
extern std::vector<TxRecord> delivered;
extern uint64_t obdRequests, ssmRequests;      ///< Requests the ECU received.
extern std::map<uint32_t, uint64_t> ssmAddrReads;  ///< SSM2 A8 reads of each address.
extern uint64_t ssmReadsWithBad;               ///< SSM reads refused for the bad address.

struct Shown { float value; uint8_t flags; uint64_t tUs; };
extern std::map<uint16_t, Shown> displayed;    ///< Latest value per metric at the displays.
extern uint64_t espPackets, espBadPackets, espSeqGaps;
extern uint64_t espLost;                       ///< Packets the displays missed (faults.radioLoss).
/** Every change of one metric as the displays received it - @ref watchMetric,
 *  0 for none - with when it arrived: how late a lamp follows the car. */
struct Seen { uint64_t tUs; float value; };
extern uint16_t watchMetric;
extern std::vector<Seen> watchLog;

extern bool sleepEntered;
extern int  logErrors, logWarnings;
extern std::vector<std::string> logLines;
extern bool verbose;

/* ── the transmission ECU (TCM) watching the engine ECU's broadcasts ──────────
 *
 * P1718 on this car means the TCM stopped receiving the ECM's periodic CAN
 * messages. The model watches the ECM's engine broadcast frames (0x231, 0x232)
 * and latches P1718 when, on a bus that is otherwise alive, too few of them
 * arrive in a one-and-a-half-second window - which is what the master's error
 * flags do to those frames while it is a normal-mode node on a marginal link.
 * P0700 is the TCM asking for the lamp because P1718 is set. */
struct TcmView {
    bool     p1718;        ///< Latched: the TCM lost the ECM's broadcasts.
    bool     p0700;        ///< Latched: the TCM asked for the MIL (follows P1718).
    uint32_t ecmRx;        ///< ECM broadcast frames the TCM received.
    uint32_t ecmLost;      ///< ECM broadcast frames destroyed before it got them.
    uint32_t windowRx;     ///< Received in the last window (what P1718 watches).
    bool     armed;        ///< Has seen the ECM healthy at least once.
    uint32_t destroyed;    ///< ECM transmission attempts destroyed on the wire.
    uint32_t ecmBusOffs;   ///< Times the ECM was driven bus-off.
    uint32_t misreads;     ///< ECM frames the master misread (each counts once).
};
TcmView tcm();

/** Reset reason esp_reset_reason() returns (default power-on). A scenario sets
 *  it to ESP_RST_BROWNOUT to replay a reboot during cranking. */
extern int resetReason;
/** The BOOT button (GPIO0) held down. */
extern bool bootButtonDown;
/** ESP.restart(): false (the default) ends the run as a failure (exit 5); true
 *  counts it in @ref restarts and carries on, for a scenario that expects it. */
extern bool restartReturns;
extern int  restarts;
/** @name Firmware update (Update.h / esp_ota_ops.h mocks)
 *  @{ */
extern std::string otaImage;     ///< What Update.write() was given.
extern int  otaBegins;           ///< Update.begin() calls.
extern bool otaSwitched;         ///< Update.end() accepted it: the next boot is into it.
extern bool otaAborted;          ///< Update.abort() since the last begin.
extern int  otaState;            ///< The running image's esp_ota_img_states_t.
extern bool otaMarkedValid;      ///< esp_ota_mark_app_valid_cancel_rollback() called.
extern bool otaLastInvalid;      ///< A previous update was rolled back.
/** @} */

/** @name The core dump a crash left in flash (esp_core_dump.h mock)
 *  @{ */
struct CoreDump {
    bool kept = false;               ///< A dump is in the partition.
    bool unreadable = false;         ///< ...but its summary will not read (a bad checksum).
    std::string task;                ///< The task that was running.
    uint32_t pc = 0;
    std::vector<uint32_t> bt;
    bool corrupted = false;
    std::string build;               ///< The crashed firmware's ELF SHA-256, 16 digits.
};
extern CoreDump coreDump;
extern int  coreDumpReads;           ///< esp_core_dump_get_summary() calls.
extern bool coreDumpReadBusUp;       ///< One came with the CAN controller installed.
extern int  coreDumpErases;          ///< esp_core_dump_image_erase() calls.
/** @} */

/** CAN-TX recessive hold observation. gpioHoldPin/Enabled track gpio_hold_en on
 *  the TX pin (latched high across sleep); txDrivenHigh is its driven level. */
extern int  gpioHoldEnabled;   ///< The TX pin's pad hold: 1 latched, 0 not.
extern bool txHeld;            ///< The same, as the pad sees it: latched, nothing reaches it.
/** gpio_hold_en / gpio_hold_dis on the TX pin. */
void txHoldChanged(bool held);
extern bool txDrivenHigh;      ///< Last level driven onto the TX pin.
extern bool txConfiguredOut;   ///< TX was configured as a recessive output.
extern int  txGlitches;        ///< Times a GPIO (not the controller) drove TX dominant.
/** The master's radio: each ESP-NOW packet is on air for its length at
 *  1 Mbit/s plus preamble; the send callback fires when it is done. */
void radioQueue(size_t len, esp_now_send_cb_t cb);
/** A station beside the displays - the node at home, asking the master's API
 *  over ESP-NOW. toStation is handed every message of the master's: what it
 *  broadcasts, and what it sends to one station alone (unicast) when that has
 *  been on the air. toMaster() is the other way. */
extern std::function<void(const uint8_t *mac, const uint8_t *data, size_t len)> toStation;
void toMaster(const uint8_t *mac, const uint8_t *data, size_t len);
extern double   stationLoss;             ///< This share of both is lost (0-1).
extern uint64_t unicasts, unicastsLost;  ///< Sent by the master to a station; lost, either way.
bool unicastQueue(const uint8_t *mac, const uint8_t *data, size_t len, esp_now_send_cb_t cb);
extern uint64_t radioMisreads; ///< Frames misread because the radio was on air.
/** Times the master's controller came onto the bus able to send an ACTIVE
 *  (dominant) error flag: running, error-active, its TX pad routed to it. With
 *  errors let pass (tx_passive) this never happens - not at a start, not after
 *  the settle wait, not after a bus-off restart. */
extern int  activeFlagStarts;
/** Reset-mode entries of the master's own (TEC/REC writes) on a running
 *  controller: each is a moment it is deaf to the bus. */
extern uint64_t resetModeEntries;
/** Frames the TWAI interrupt took from the receive window while the controller
 *  was in reset mode - the acceptance filter read as a frame, ID 0x000 - as the
 *  chip does when a register write opens reset mode with interrupts on. */
extern uint64_t junkFrames;
/** twai_driver_install() calls made with the TX pad not latched: the driver
 *  routes the pad to the controller before it resets the peripheral. */
extern int installsUnheld;
/** Long answers a computer started (first frame) and never got our flow
 *  control for: it waits for it (N_Bs, a second), deaf to the next request
 *  or dropping its answer - what a tester must not leave behind. */
extern int isoAbandoned;
extern int  radioQdbm;         ///< Last esp_wifi_set_max_tx_power() value (quarter dBm).
extern int  espnowPhyRate;     ///< Last esp_wifi_config_espnow_rate() value (-1 if unset).
extern std::string serialOut;  ///< Everything written with Serial.printf.
/** The bit timing the last twai_driver_install() was given. */
struct TimingView { double samplePct; int sjw; bool triple; };
extern TimingView timing;
/** Put a frame of the test's own on the bus now (another module sent it). */
void injectFrame(const twai_message_t &m);
/** The TX pad was switched to a plain GPIO output, away from the controller
 *  (gpio_set_direction / pinMode): the pad now shows the GPIO latch's level. */
void txPadFromGpio();
/** Is the controller's TX signal routed to the pad (what twai_driver_install does)? */
bool txPadOnController();
/** @name The CAN Pal (TJA1051T/3) and its silent pin
 *  @{ */
extern int canTxPin;            ///< The GPIO the transceiver's TX is wired to (CAN_TX_GPIO).
extern int canRxPin;            ///< The GPIO the transceiver's RX is wired to (CAN_RX_GPIO).
extern std::map<std::string, int> nvs;   ///< NVS entries, "namespace/key".
extern uint64_t nvsWrites;      ///< nvs_set_* calls (each a flash write on the chip).
extern int xcvrSlntPin;          ///< The GPIO its SLNT is wired to (-1: not this transceiver).
/** A pin's level as last driven (-1: never driven; a held pin keeps its level). */
int pinLevel(int pin);
/** What is wired to a pin sets it: a button, a sensor. */
void setPinLevel(int pin, int level);
extern std::map<int, bool> gpioHeld;   ///< Pins other than CAN TX latched by the pad hold.
extern uint64_t otherPinWrites;  ///< Levels driven onto pins other than CAN TX.
/** The transceiver is silent: SLNT driven high - its transmitter off. */
bool xcvrSilentNow();
extern uint64_t txIntoSilentXcvr;  ///< Frames handed over while it was silent (a bug).
extern uint64_t slntLowOffBus;     ///< Bus ticks with SLNT low and the TX pad off the controller.
/** @} */

struct CtrlView { bool installed; twai_mode_t mode; twai_state_t state; uint32_t tec, rec; size_t rxLen; };
CtrlView controller();
/** Time a frame of the master's spent being retransmitted onto a bus nobody
 *  acknowledges (faults.nobodyAcks), in microseconds. */
extern uint64_t deadBusTxUs;
/** Transmissions handed to a controller in reset mode: on the chip the frame
 *  lands in the acceptance-filter registers and is never sent, and the driver
 *  waits for its completion for ever. */
extern int  txInReset;
extern int  reinstalls;                        ///< Driver installs since boot.
extern int  bugUninstallWhileWaiting;          ///< Uninstall with a task blocked inside.

/** Requests to the ISO-TP nodes: key (request ID << 8) | service. */
extern std::map<uint32_t, int> isoRequests;
extern int codesCleared;                       ///< Service 04 accepted.
extern int ssmInits;                           ///< SSM2 init requests (AA) the engine ECU got.
extern int obd29Requests;                      ///< OBD-II requests heard in 29-bit form (ecu.obd29).

/** The car's other computers, as different as they come (Computers.h finds
 *  them; off unless a scenario switches them on):
 *  - a body computer at 0x750 -> 0x758, KWP2000: "3E", "1A 80" (its
 *    identification), "21 50" (switches, 16 bytes: byte 0 bit 4 the light
 *    switch, byte 1 the doors and boot, byte 4 bit 0 the handbrake) and
 *    "21 51" (lighting, 3 bytes); any other block is refused (31);
 *  - a meter at 0x7C0 that answers on 0x7D0 (not the request + 8): "3E",
 *    "1A 80", "21 01" (6 bytes);
 *  - a UDS computer on 29-bit addresses, 0x18DA30F1 -> 0x18DAF130, which also
 *    answers "3E 00" sent to every 29-bit computer (0x18DB33F1): "22 F1 97"
 *    is "EPS"; it has no service 21.
 *  Anything else they are asked, they refuse (11). */
struct OthersSim {
    bool     enabled = false;
    bool     bmLegacy = false;           ///< Full 5th-gen BM Legacy BIU (21 30/40/41/50..54, 3B 8A/8C, 30, KWP 18/14) + 0x7B0 VDC + 0x780 SRS.
    bool     biuNeedsSession = true;     ///< BIU requires extended session (10 03 / 10 C0) before 3B / 30 07 writes.
    bool     func700 = false;            ///< 0x700 functional broadcast answered by BIU (0x758) & VDC (0x764, phys 0x7DE).
    bool     injectStrayOn720 = false;   ///< Inject a one-shot stray 0x76E reply when 0x720 is probed.
    bool     doorDriver = false, doorPass = false, doorRL = false, doorRR = false;
    bool     boot = false, lightsSw = false, handbrake = false;
    bool     cvtPaddleUp = false, cvtPaddleDown = false, cvtfLamp = false;
    double   ambientC = 21.5;
    uint8_t  cvtStage = 2;
    uint8_t  biu30[8] = {0xA5, 0x10, 0x04, 0x00, 0x80, 0x01, 0x00, 0x55};
    uint8_t  biu52[3] = {0x00, 0x03, 0x00};              ///< Room normal (0), auto-lock 30s (3), temp offset 0.0C (0).
    uint8_t  biu53[5] = {0x24, 0x83, 0x03, 0x10, 0x00};  ///< Alarm+lockout, chirp+hazard+chime, AT/CVT + B4 Sedan.
    bool     factoryMode = false;
    bool     biuExtSession = false;
    int      biuWrites = 0;
    int      outReleased = 0;
    uint8_t  lastOutId = 0, lastOutVal = 0;
    bool     outHolding = false;
    /** Multi-ECU trouble codes: (raw 16-bit code, status byte). */
    std::vector<std::pair<uint16_t, uint8_t>> biuDtcs, vdcDtcs, srsDtcs, meterDtcs;
    int      biuCleared = 0, vdcCleared = 0, srsCleared = 0, meterCleared = 0;
    int      reads = 0;                  ///< Data blocks answered.
    bool     battRamp = false;
    int      actuated = 0;
    bool     defogOn = false;
    /** 0x750 answers identifiers as the car's A/C unit answered a scan tool
     *  (2026-11-28 21:07): "22 0000" 00 01 00 00, the lists 22 4100-41A0 (30
     *  identifiers), each listed one read; 4101 is @ref acBlower. */
    bool     acDids = false;
    uint8_t  acBlower = 0;
    /** A computer at 0x7DE -> 0x764 that never answers "3E" (the scan cannot
     *  find it): SSM "AA" as the car's did, block 21 10 with the doors
     *  (driver bit 0), every other request refused with 0x12. */
    bool     hidden7DE = false;
    bool     quiet7DE = false;   ///< ...and silent to 22 as well (only a hand-added one is asked).
    std::vector<std::pair<uint8_t, uint8_t>> ioAsked;   ///< (id, control parameter) of each 0x30
    /** Every single-frame request they were sent: request ID << 8 | service. */
    std::vector<uint64_t> asked;
};
extern OthersSim others;
extern uint32_t ssmLost, ssmSlowed; ///< Answers ecu.ssmLoseEveryN and ecu.ssmSlow took.
extern uint32_t ssmBlocks;          ///< Block reads asked for (A0).
/**
 * A flash erase (simfs::timed): the CAN interrupt cannot run until @p us from
 * now. The controller's own FIFO takes five frames; what comes after them is
 * lost (rx_overrun_count), an answer to the master's question as well.
 */
void flashStall(uint64_t us);
extern uint32_t flashStalls;      ///< Such moments so far...
extern uint32_t flashLost;        ///< ...and the frames they cost.
extern uint32_t flashLostAnswers; ///< Of those, computers' answers to the master.

/** Speed of the car in km/h at time t (seconds since start), replacing the
 *  built-in drive; nullptr = the built-in drive. */
extern double (*speedOverride)(double t);
/** Engine speed in rpm at time t (nullptr = the built-in drive). */
extern double (*rpmOverride)(double t);

/** Seconds since the simulation began (the clock may not start at 0). */
double elapsedS();
/** The value faults.valueIds frame @p k carries now (see BusFaults). */
double valueOf(int k);

/** The car's true values right now (what the gauges should show). */
struct Truth { double rpm, speed, throttle, coolant, gear; bool brake, lights; };
Truth truth();
/** Ignition timing [deg] and intake air temperature [C] as the ECU reports
 *  them (see EcuConfig::ownTiming, iatWithCoolantS). */
double timingNow();
double iatNow();
/** The battery's voltage when OthersSim::battRamp is on. */
double battVolts();

/**
 * A body/transmission frame, 0x3D1 at 20 Hz, sent only while @ref enabled
 * (the scenarios that need it switch it on; every other one sees the bus it
 * always had). Byte 0 bits 4-6: the lever as P 0, R 1, N 2, D 4 (any other
 * letter 7). Byte 1: doors FL FR RL RR in bits 0-3, trunk bit 4, hood bit 5.
 * Byte 2 bit 0: the left turn lamp, the flasher's own output - lit 350 ms,
 * dark 350 ms while @ref turnLeft is on; bit 1 the same flasher for either
 * side (left or @ref turnRight), and bit 2 set while the right one is on - a
 * car that sends the side apart from the flashing. The lever again, as scattered bits:
 * P bit 24, D bit 30, N bit 39 (held LOW only in N), R bit 42; bit 27 beside
 * them flips every 1.5 s on its own. Byte 7: a rolling counter.
 */
struct Body { bool enabled = false; char lever = 'P'; bool turnLeft = false; uint8_t doors = 0; bool turnRight = false; };
extern Body body;
/**
 * The car's own gearbox frame, 0x253 at 50 Hz, as its saved lever table shows
 * it (the settings file read off the car 2026-11-14), sent only while
 * @ref enabled. Byte 3 bits 4-5 (bits 28-29): the lever itself - P 3, R 2,
 * N 1, D 0. Byte 1 bit 1 (bit 9): the park/neutral switch, on in P and N.
 * Byte 6: what the gearbox is doing, not where the lever is - 0x1B standing
 * in P, N or D, 0x40 in reverse, and 0x40 again in D above @ref lockKmh (the
 * converter locked). While enabled, the engine-side frame 0x252 carries the
 * same state bit (bit 54), which the car's file has mapped as "Reverse".
 * Byte 2: the engine torque the gearbox works with.
 */
struct Gearbox { bool enabled = false; char lever = 'P'; double lockKmh = 30; };
extern Gearbox gearbox;
/**
 * The stability control unit's frame, 0x0D4 at 50 Hz, sent only while
 * @ref enabled: yaw rate (bytes 0-1, int16 LE, 0.01 deg/s), lateral G (2-3,
 * int16 LE, 0.001 g) and longitudinal G (4-5, int16 LE, 0.001 g) - the car's
 * own, consistent with its speed: longitudinal from the speed's rate of
 * change, lateral = speed x yaw. ISO 8855 signs: left and speeding up positive.
 */
struct Vdc {
    bool   enabled = false;
    double yawDegS = 0;
    /** The road under the car [deg]: nose up +, right side low +. Its
     *  accelerometers feel gravity's share of it, as the car's do. */
    double pitchDeg = 0, rollDeg = 0;
};
extern Vdc vdc;

/**
 * A car laid out as the newer Subarus are (the 2017 Forester's and the 2012
 * Imprezas' recorded drives, master/test_qemu/README.md), for the learner's
 * refinements (learn_full_width, learn_car_speed). While @ref enabled the
 * owner's car's engine speed and speed bytes (0x231 bytes 2-3, 0x252 bytes
 * 2-3) read 0, and
 *  - 0x140 bytes 2-3: engine speed, 1 rpm a bit, @ref rpmBits wide from bit 16
 *    (Intel), with a flag right above it that flips every 0.7 s (the
 *    Forester's field is 16|14@1+);
 *  - 0x0D1 bytes 0-1: the car's speed, 0.05625 km/h a bit (Intel);
 *  - 0x0D4 bytes 0-7: four wheel speeds likewise, FL FR RL RR, the outer side
 *    up to 0.5 % faster in the steering's turns - so a wheel fits the ECU's
 *    whole km/h about as well as the car's figure, as on the recorded drives
 *    (this simulator's stability
 *    frame is 0x0D4 too: leave @ref vdc off);
 * and the ECU answers PID 0x0D in whole km/h cut down, not rounded.
 */
struct OtherCar { bool enabled = false; int rpmBits = 13; };
extern OtherCar otherCar;

/**
 * A phone's connection to the portal (sim_http.cpp). What it sends arrives in
 * TCP segments, each at its time; what it was sent is in @ref out. The ways it
 * goes wrong are the ones that matter in a car: it closes, or it is out of
 * range from one moment to the next - then nothing arrives, nothing is
 * acknowledged, and to the master it looks connected until TCP gives up.
 */
struct HttpConn {
    struct Seg { uint64_t atUs; std::string bytes; };
    std::vector<Seg> segs;
    std::string out;                      ///< What the phone has received.
    uint64_t goneUs       = UINT64_MAX;   ///< Out of range from then on...
    size_t   goneAfterOut = SIZE_MAX;     ///< ...or once it has received so much.
    uint64_t closeUs      = UINT64_MAX;   ///< The phone closes the connection.
    double   outBytesPerS = 0;            ///< How fast it takes an answer (0 = at once).
    // The master's end:
    bool     accepted = false, closed = false;
    uint64_t closedUs = 0;
    int      keepIdleS = 7200, keepIntvlS = 75, keepCnt = 9;   ///< lwIP's defaults.
    size_t   seg = 0, pos = 0;            ///< Read up to here.
    size_t   sendBuf = 0;                 ///< Handed over, not acknowledged.
    uint64_t drainUs = 0;
    int      fd = 0;
};
/** Put a connection in the portal's queue. */
void httpOpen(std::shared_ptr<HttpConn> c);
/** What keeps core 0's idle task from running: a read that spins for the next
 *  byte (Stream::timedRead) and never blocks. The longest run of it [us]; 5 s
 *  and the task watchdog restarts the master (counted in httpWdtBites). */
extern uint64_t httpSpinMaxUs;
extern int httpWdtBites;

/* ── the phone in the car (sim_net.cpp): lwIP's sockets for PhoneLink.cpp ── */

/** A phone's connection to the phone link. */
struct Phone {
    struct Seg { uint64_t atUs; std::string bytes; };
    uint32_t ip = 0x0204A8C0;             ///< 192.168.4.2
    std::deque<Seg> in;
    std::string out;                      ///< What it has received.
    uint64_t goneUs  = UINT64_MAX;        ///< Out of range from then on.
    uint64_t closeUs = UINT64_MAX;
    double   outBytesPerS = 0;            ///< How fast it takes what is sent (0 = at once).
    bool     accepted = false, closed = false;   ///< The master's end.
    uint64_t closedUs = 0;
    size_t   sendBuf = 0;
    uint64_t drainUs = 0;
    void send(const std::string &bytes, uint64_t inUs = 0);
    void close();
};
struct Datagram { uint64_t atUs; uint32_t ip; uint16_t port; std::string bytes; };
void phoneConnect(std::shared_ptr<Phone> p);
void phoneAsksTime(uint32_t ip, const std::string &bytes, uint64_t inUs = 0);
extern std::deque<Datagram> udpSent;      ///< The master's answers.
extern int  netSockets;                   ///< Open now.
extern bool netReal;                      ///< This computer's sockets instead (phone_live.py).
std::string hmacSha256(const std::string &key, const std::string &text);
namespace netreal {
int  open(bool udp);
int  bind(int fd, uint16_t port);
int  listen(int fd);
int  accept(int fd, uint32_t &ip);
bool readable(int fd);
int  send(int fd, const void *p, size_t n);
int  recv(int fd, void *p, size_t n);
int  recvFrom(int fd, void *p, size_t n, uint32_t &ip, uint16_t &port);
int  sendTo(int fd, const void *p, size_t n, uint32_t ip, uint16_t port);
void close(int fd);
}

/** The left turn lamp as the car sends it now (for counting its flashes). */
bool turnLampLit();

/** Start the bus/car task. Call from the main task before setup(). */
void start();

/** Firmware entry points from main.cpp. */
}  // namespace sim

void setup();
void loop();
