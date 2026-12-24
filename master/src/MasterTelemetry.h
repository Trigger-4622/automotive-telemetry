/**
 * @file MasterTelemetry.h
 * @brief The master's shared state: metric store, counters, diagnostics
 *        arbitration, and the read-only window the portal looks through.
 *
 * main.cpp owns the counters, the ID census and the metric store, and keeps
 * them file-static so nothing can write to them from outside. The portal
 * needs to *show* them, which is a different thing from being allowed to
 * touch them — hence snapshot functions rather than exported globals.
 */
#pragma once

#include <Arduino.h>
#include "driver/twai.h"
#include "Vehicle.h"

/**
 * @brief Where a value came from, in ascending order of preference.
 *
 * Listening beats asking: a value the car broadcasts costs no bus time and
 * cannot disturb anything. When the master must ask, the standard OBD-II
 * protocol comes before Subaru's own SSM2, which is only used for what
 * OBD-II has no PID for. A fresher, higher-ranked source wins, and each
 * engine skips anything a higher-ranked one already delivers - so a value
 * is only ever requested when nothing better has it.
 */
enum MetricSource : uint8_t {
    SRC_NONE    = 0,
    SRC_SSM     = 1,  /**< Subaru SSM2 read - last resort.                  */
    SRC_OBD     = 2,  /**< OBD-II Service 01 poll.                          */
    SRC_DERIVED = 3,  /**< Computed from other metrics (boost, AFR, duty).  */
    SRC_RAW     = 4,  /**< Decoded from a broadcast CAN frame - preferred.  */
};

/**
 * @brief Store or refresh one parsed engineering value.
 * @param id     Metric ID — see MasterPacket.h.
 * @param value  Value already scaled to the unit that ID mandates.
 * @param source One of @ref MetricSource. A lower-ranked source does not
 *               overwrite a value a higher-ranked one refreshed recently.
 */
void publishMetric(uint16_t id, float value, uint8_t source);

/**
 * @brief Read one metric back.
 * @param[out] value  Latest value.
 * @param[out] ageMs  Milliseconds since it was last written.
 * @param[out] source Who wrote it.
 * @return false when the metric has never been published.
 */
bool metricLookup(uint16_t id, float &value, uint32_t &ageMs, uint8_t &source);

/**
 * @brief Read a batch of metrics under a single spinlock acquisition.
 *        Unpublished metrics leave @p values[i] = NAN and @p ages[i] = 0xFFFFFFFFu.
 */
void metricLookupBatch(const uint16_t *ids, float *values, uint32_t *ages, size_t n);

/**
 * @brief Is a metric being delivered right now by a source ranked above
 *        @p below?  Used by the engines to skip redundant polls.
 */
bool metricCoveredAbove(uint16_t id, uint8_t below, uint32_t maxAgeMs);

/** @name Diagnostics arbitration
 *  Which engine may talk to the ECU is decided here, from the configured
 *  mode plus what the ECU has actually answered.
 *  @{ */
bool diagSsmWanted();                 /**< The SSM2 task should run.       */
bool diagObdWanted();                 /**< The OBD-II poller should run.   */
void diagReportSsm(bool answered);    /**< SSM2 init result, from its task.*/
/** SSM2's init went unanswered or was refused (@p refused: a 7F AA reply).
 *  In Auto, on a car not known to be a Subaru, SSM2 stops for the power
 *  cycle after a refusal or three silences - see diagSsmWanted(). */
void diagSsmInitFailed(bool refused);
/** In Auto, SSM2 is left out on this car (another make; the portal says so). */
bool diagSsmGated();
/* Which car this is - the fork this build is, and the make from the VIN:
 * Vehicle.h (vehicle(), vehicleIs(), vehicleMake(), vehicleIsSubaru()). */
/** @name OBD-II addressing (ISO 15765-4), as found on this car - main.cpp
 *  @{ */
bool     obdIds29();                       /**< The car answers on 29-bit IDs.  */
uint32_t obdFunctionalId();                /**< 0x7DF, or 0x18DB33F1.           */
uint32_t obdRequestId(uint8_t ecu);        /**< 0x7E0+n, or 0x18DAxxF1 (0 the engine, 1 the gearbox). */
uint32_t obdResponseId(uint8_t ecu);       /**< 0x7E8+n, or 0x18DAF1xx.         */
int      obdEcuOf(uint32_t id, bool ext);  /**< An answer's computer, -1 none.  */
bool     obdIsDiagId(uint32_t id, bool ext); /**< A diagnostic request/answer.  */
uint32_t obdCarId(uint32_t appId);         /**< An app's 11-bit ID in the car's form. */
/** @} */
/** @name A quiet OBD port (obd_wake) and the supply (vbat_pin) - main.cpp
 *  @{ */
float masterSupplyV();        /**< The supply, V; NAN when vbat_pin is not wired.  */
bool  masterEngineByVolts();  /**< At the charging voltage (vbat_run_v).           */
bool  masterQuietPortOn();    /**< Asking a quiet port is allowed now.             */
uint32_t masterQuietPortForMs(); /**< ...for this long (0: not allowed).           */
/** A Mode 01 answer read another way (the OBD chip), decoded and published as
 *  a CAN one is (OBD_POLL_TABLE, SRC_OBD). @return true if it held a value. */
bool  masterObdDecode(uint8_t pid, const uint8_t *d, uint8_t n);
/** The same answer published again, to keep its values in the broadcast
 *  (metric_ttl_ms) between a slow line's readings - not counted as an answer. */
void  masterObdHold(uint8_t pid, const uint8_t *d, uint8_t n);
/** @} */
/** The bitrate the controller runs at (bitrate_kbps, or the one being found). */
uint16_t masterBitrateKbps();
/** false while bitrate_kbps 0 is still finding the bus's rate (listen-only). */
bool masterBitrateFound();
void diagReportObd(bool answered);    /**< OBD-II probe result.            */
bool diagBusAlive();                  /**< Frames seen within the last 2 s.*/
bool masterHeardWithin(uint32_t ms);  /**< A frame within the last @p ms.  */
/** One diagnostic dialogue on the bus at a time. Both engines transmit to
 *  0x7E0 and listen on 0x7E8; interleaving them corrupts both. */
bool diagBusLock(uint32_t timeoutMs);
void diagBusUnlock();
/**
 * @brief May the master transmit right now? False while the bus guard has
 *        requests paused, or has put the controller into listen-only mode,
 *        after seeing bus errors during our own transmissions.
 */
bool diagGuardOk();
/** @brief Clear the guard: resume requests (and leave forced listen-only). */
void diagGuardReset();
/**
 * @brief Milliseconds the master still only listens while the bus settles
 *        (MasterConfig::startDelayS after it came up; 0 = requests allowed).
 *        The full wait while the bus is quiet: it starts when frames do.
 */
uint32_t diagSettleLeftMs();
/** @brief SAE J1979 32-bit supported-PID mask for @p basePid (0x00, 0x20...),
 *         and whether the engine ECU's range bitmap has been received. */
uint32_t masterObdSupportMask(uint8_t basePid, bool &probed);
/** @brief Perform one Mode-01 query through the OBD-II engine under
 *         diagBusLock() (0 = OK, 1 = no reply, 2 = NRC, 3 = busy/refused). */
uint8_t masterObdQueryPid(uint8_t pid, uint32_t waitMs);
/** @brief OBD-II requests the engine computer has answered so far: one more
 *         than there were, and it has answered a question put to it since. */
uint32_t masterEngineAnswers();
/** @} */

/** @brief Counters behind the serial heartbeat and the portal's Live tab. */
struct MasterStats {
    uint32_t canRx;      /**< CAN frames received since boot.          */
    uint32_t obdRx;      /**< OBD replies decoded since boot.          */
    uint32_t espTx;      /**< ESP-NOW frames accepted by the radio.    */
    uint32_t espFail;    /**< ESP-NOW frames the radio refused.        */
    uint32_t espMetrics; /**< Metric entries carried by those frames.  */
    uint32_t lastCanAgeMs; /**< Since the last CAN frame (0xFFFFFFFF = never). */
    bool     night;      /**< Current night-mode decision.             */
    bool     busOff;     /**< TWAI is in bus-off recovery.             */
    bool     busAlive;   /**< Frames within the last 2 s.              */
    bool     ssmActive;  /**< SSM2 engine currently polling.           */
    bool     obdActive;  /**< OBD-II engine currently polling.         */
    uint8_t  ssmAnswers; /**< 0 unknown, 1 yes, 2 no.                  */
    uint8_t  obdAnswers; /**< 0 unknown, 1 yes, 2 no.                  */
    uint8_t  obdSupported; /**< PIDs the ECU reports supporting.       */
    bool     obdPhysical;  /**< OBD requests go to 0x7E0, not 0x7DF.  */
    uint32_t obdLatUs;     /**< How long the ECU takes to answer, typical [us]. */
    uint32_t obdLatMaxUs;  /**< ...and the slowest answer since boot [us].      */
    uint32_t obdLate;      /**< Answers that came after their wait had ended.   */
    uint8_t  obdMulti;     /**< PIDs a request (obd_multi): 1, or as many as the
                                ECU has answered; 0 while not known yet.        */
    bool     silent;     /**< Listen-only by choice (SILENT) or by the
                              guard - not the settle wait below.       */
    uint32_t settleMs;   /**< Settle wait left, ms (0 = over or off).  */
    /** @name Bus health — the answer to "am I overloading the bus?"
     *  @{ */
    uint32_t busBitsRx;  /**< Estimated bits received since boot.      */
    uint32_t canTx;      /**< Frames this node transmitted.            */
    uint16_t bitrate;    /**< kbit/s, for turning bits into a load %.  */
    uint32_t stackMinFree;     /**< Least stack any task has had left [B].          */
    const char *stackMinTask;  /**< ...and which task that was.                     */
    uint32_t tec;        /**< Transmit error counter (ours).           */
    uint32_t rec;        /**< Receive error counter.                   */
    uint32_t busErrors;  /**< Bus errors seen by the controller.       */
    uint32_t arbLost;    /**< Arbitrations we lost (we yielded).       */
    uint32_t txFailed;   /**< Our frames that never made it out.       */
    uint32_t rxMissed;   /**< Frames dropped: receive queue full.      */
    uint32_t rxOverrun;  /**< Frames dropped: controller FIFO overrun. */
    /** @} */
    /** @name Bus guard
     *  @{ */
    uint32_t errWhileTx;   /**< Bus errors in frames we were sending.      */
    uint32_t errIdle;      /**< Bus errors while we were not transmitting.  */
    uint32_t lomTecRead;   /**< TEC read back after the listen-only pin.    */
    uint32_t lomRepins;    /**< Times it was pinned again while listening.  */
    uint8_t  guardTrips;   /**< Times requests were paused this session.    */
    uint32_t guardPauseMs; /**< Pause left, ms (0 = requests allowed).      */
    bool     guardSilent;  /**< A guard forced the controller to listen-only.*/
    bool     rxGuardSilent;/**< The receive-error guard did, specifically.  */
    bool     busOffStorm;  /**< Hard circuit-breaker: >= 3 bus-offs in 30 s.*/
    uint32_t busOffBackoffMs; /**< Exponential post-bus-off TX backoff left. */
    /** @} */
    /** @name Link quality: where the errors come from (main.cpp: missAccount,
     *  radioNoteErrors). Index [0] normal mode, [1] listen-only.
     *  @{ */
    uint32_t rxByMode[2];     /**< Frames received.                            */
    uint32_t errByMode[2];    /**< Bus errors counted.                         */
    uint32_t missed[2];       /**< Periodic frames the master did not receive. */
    uint32_t expected[2];     /**< Periodic frames due over the same gaps.     */
    uint32_t errNearRadio;    /**< Bus errors while the radio was transmitting
                                   or within 3 ms of it.                       */
    uint32_t errRadioChecked; /**< Bus errors checked against the radio.       */
    uint16_t radioHotPermille;/**< Share of bus-up time it was that busy, ‰.   */
    /** @} */
};

/** @brief One periodic CAN ID's missed frames (main.cpp: missAccount). */
struct MissView {
    uint32_t id;
    bool     extd;
    uint32_t periodMs;     /**< Its period, as learned.                  */
    uint32_t missed[2];    /**< [0] normal mode, [1] listen-only.        */
    uint32_t expected[2];  /**< Frames due over the gaps counted.        */
};
/** @brief The periodic IDs, most missed frames first. */
size_t masterMissedIds(MissView *out, size_t max);

/**
 * @brief The master is deaf to the bus for a moment - a flash write (the CAN
 *        interrupt waits for it), a reset-mode register write, a reinstall.
 *        Gaps across it are not counted as missed frames.
 */
void masterBusBlind();
/** @brief ...and a stall: the frames around it were also timed late (a flash
 *         write holds the CAN interrupt off). The gaps next to it are skipped. */
void masterBusStall();
/**
 * @brief Around a flash write: masterBusStall(), and no question of ours on
 *        the bus while it lasts.
 *
 * An erase (30-46 ms a 4 KB block on the car) stops both cores and the CAN
 * receive interrupt with them: an answer that comes meanwhile is lost, and
 * whoever asked waits its whole timeout - a second for SSM2, on the car's
 * recordings the largest single cost there was. So the request in progress is
 * waited for (200 ms at most; the write is not put off longer), and the next
 * one waits for the write. Never call it with the bus lock held.
 * @return what masterFlashEnd() wants back.
 */
bool masterFlashBegin();
void masterFlashEnd(bool held);
/** @brief ...for the length of a block. */
struct FlashWrite {
    FlashWrite() : held(masterFlashBegin()) {}
    ~FlashWrite() { masterFlashEnd(held); }
    FlashWrite(const FlashWrite &) = delete;
    FlashWrite &operator=(const FlashWrite &) = delete;
    const bool held;
};

/** @brief One entry of the persistent evidence log, for the portal. */
struct EvView {
    uint32_t ms;    /**< millis() when it happened.                       */
    uint8_t  type;  /**< Event kind — see masterEventName().              */
    uint8_t  act;   /**< What the master was transmitting at the time.    */
    uint16_t a;     /**< Type-specific detail (reset reason, error count).*/
    uint16_t b;     /**< Type-specific detail.                            */
};

/**
 * @brief Copy the evidence log (boot/reset reasons, guard trips, bus-off,
 *        sleep), oldest first.
 * @return Rows written.
 */
size_t masterEventLog(EvView *out, size_t max);

/**
 * @brief For the test harness (the firmware never calls it, so it is not
 *        linked in): the verifier's in-place move of its counters when the
 *        signal table changes. Row i is marked @p marks[i] going in; coming
 *        out it must hold the mark of row from[i], or 0 where from[i] is 0xFF
 *        (0xFFFF = a row that came out torn).
 */
void masterVerifyCarryTest(uint16_t *marks, const uint8_t *from, size_t n, size_t cap);

/** @brief Plain-word name of an evidence-log event type. */
const char *masterEventName(uint8_t type);

/** @brief Empty the evidence log (before a test drive). */
void masterEventLogClear();

/** @brief One row of the CAN identifier census. */
struct CensusView {
    uint32_t id;     /**< Identifier as received.        */
    uint32_t count;  /**< Frames seen since boot.        */
    uint8_t  dlc;    /**< Payload length of the last.    */
    bool     extd;   /**< 29-bit identifier.             */
    uint16_t periodMs; /**< Learned period [ms]; 0 = unknown / aperiodic. */
    uint8_t  data[8];    /**< Last payload.              */
    uint8_t  changed[8]; /**< Bits that ever toggled.    */
    uint32_t ageMs;      /**< Since the last frame.      */
};

/** @brief One decoded channel currently in the metric store. */
struct MetricViewM {
    uint16_t id;      /**< Metric ID — see MasterPacket.h.  */
    float    value;   /**< Latest engineering value.        */
    uint32_t ageMs;   /**< Milliseconds since last update.  */
    uint8_t  source;  /**< @ref MetricSource.               */
};

/** @brief One task's stack: its size and the least of it ever left free. */
struct StackView {
    const char *name;
    uint32_t    size;     /**< As created [B].                       */
    uint32_t    minFree;  /**< Least left since boot [B].            */
};
/** @brief The CAN Pal's SLNT (can_xcvr 1): 1 silent (its transmitter off),
 *         0 normal, -1 not in use (another transceiver, or not wired). */
int masterSlntState();
/**
 * @brief "Level here": what the car reads standing where it stands becomes the
 *        attitude indicator's 0 (att_pitch0 / att_roll0), and is saved.
 * @param why Out: why not, when it returns false (moving, nothing to read).
 */
bool masterAttitudeLevel(char *why, size_t cap);
/** @brief The CAN transmit and receive GPIOs this boot runs on (can_tx, can_rx). */
int masterCanTxPin();
int masterCanRxPin();

/** @brief Every watched task's stack headroom. */
size_t masterStacks(StackView *out, size_t max);
/**
 * @brief Called by a task started outside main.cpp, as its first act: adds
 *        it to the stack watch under @p name (ssm2, codes, learner, drivelog,
 *        rawrec), each with its row in main.cpp's table.
 */
void masterWatchStack(const char *name, uint16_t size = 0);   ///< size: its stack, if not the table's

/**
 * @brief Copy the current counters.
 * @param[out] out Destination.
 */
void masterGetStats(MasterStats &out);

/**
 * @name The identifier census, a row at a time
 * Nobody needs all of it at once, and a copy of all of it is 4 KB: the portal
 * and the learner each used to keep one.
 * @{
 */
/** @brief Identifiers in the census. */
size_t masterCensusCount();
/**
 * @brief One row, by its index (arrival order; stable until the census is
 *        reset).
 * @param[out] edges When given: its 64 per-bit flip counters as well (see
 *        masterCensusEdges()).
 * @return false when there is no such row (any more).
 */
bool masterCensusRow(size_t index, CensusView &out, uint8_t *edges = nullptr);
/**
 * @brief The rows' indices ordered by identifier, for a list that stays put.
 * @return Indices written.
 */
size_t masterCensusOrder(uint8_t *order, size_t max);
/** @} */

/**
 * @brief How often each bit of one identifier has flipped since the census
 *        was reset: 64 counters (bit n = byte n/8, bit n%8) that wrap at 256.
 * @return false when the identifier is not in the census.
 */
bool masterCensusEdges(uint32_t id, bool extd, uint8_t out[64]);
/** @brief O(1) check whether @p id has ever been received on the bus. */
bool masterIdHeardOnBus(uint32_t id, bool extd);
/** @brief Populate a 256-bit bitmap of 11-bit IDs 0x700..0x7FF heard on the bus. */
void masterHeard7xx(uint8_t map[32]);

/**
 * @brief Copy every metric in the store.
 * @param[out] out Destination array.
 * @param max      Capacity of @p out.
 * @return Rows written.
 */
size_t masterGetMetrics(MetricViewM *out, size_t max);

/**
 * @brief One slot of the metric store, without copying the store.
 * @return false when the slot is empty; slots run 0..masterMetricSlots()-1.
 */
bool masterMetricAt(size_t slot, MetricViewM &out);
/** @brief Slots in the metric store (filled or not). */
size_t masterMetricSlots();

/** @brief Forget every identifier seen so far, for a clean capture. */
void masterResetCensus();

/** @brief Before a restart from the portal: write a pending config save and
 *         the evidence log, which are otherwise flushed only every few seconds. */
void masterBeforeRestart();

/**
 * @brief A restart the portal asked for: @p answer (the page's reply) first,
 *        then masterBeforeRestart() - a held black box is saved there, which
 *        can take a minute - then the restart.
 */
void masterPlannedRestart(void (*answer)());

/** @brief Restart verification: counters cleared, VERIFIED/REJECTED entries
 *         return to AUTO. */
void masterResetSignalVerify();

/**
 * @brief Does the ECU report supporting this OBD-II PID?
 * @return false until the bitmap has been read, and for unsupported PIDs.
 */
bool masterPidSupported(uint8_t pid);
/** @brief Has the engine ECU's Mode-01 supported-PID bitmap been probed? */
bool masterObdSupportKnown();

/** @brief Count one frame this node put on the bus. */
void masterCountTx();
/** @brief The controller is listen-only now (it sends nothing, ACKs nothing). */
bool masterListenOnly();

/**
 * @brief Hand one frame to the controller - the only way the master
 *        transmits. Refused (false) unless the controller is running in normal
 *        mode with its TX pad attached and diagGuardOk() holds; checked and
 *        handed over under the lock every controller change takes, so no start,
 *        stop, reinstall or TEC write can come in between.
 * @param waitMs How long to wait for the lock and for room in the queue.
 */
bool masterTransmit(const twai_message_t &msg, uint32_t waitMs);

/**
 * @brief One kind of bus error the controller reported, from its error-code
 *        capture register: code = type << 6 | direction << 5 | segment
 *        (type 0 bit, 1 form, 2 stuff, 3 other; direction 0 = while
 *        transmitting, 1 = while receiving; segment = where in the frame).
 */
struct ErrKindView {
    uint8_t  code;     /**< The ECC register's low byte.                  */
    bool     silent;   /**< Seen while listen-only (else a normal node).  */
    uint32_t samples;  /**< Times it was the latest error when sampled.   */
    uint32_t errors;   /**< Errors counted alongside those samples.       */
};
/** @brief The error kinds seen this session, most errors first. */
size_t masterErrorKinds(ErrKindView *out, size_t max);
/** @brief Short text for an error kind, e.g. "bit error sending in ACK slot". */
void errKindText(uint8_t code, char *buf, size_t len);

/**
 * @brief Extract a bit field from a payload with the signal decoder's rules.
 * @param start DBC start bit (LSB for Intel, MSB-first numbering for Motorola).
 */
uint64_t masterExtract(const uint8_t *d, uint8_t dlc, uint8_t start, uint8_t len, bool be);

/** @brief OBD-II has finished one full pass, so what it covers is known. */
bool diagObdSettled();
/**
 * @brief Is @p metric read from the bus through a learned signal that is to be
 *        checked against the ECU now and then (learn_recheck_s)? The pollers
 *        then ask for it every learn_recheck_s even though it is covered.
 */
bool masterRecheckWanted(uint16_t metric);

/**
 * @brief Recompute the channels that are derived rather than read — boost,
 *        AFR, injector duty, 12 V rail — from whatever sources are live.
 *        Called by both diagnostic engines after each successful exchange,
 *        and by the broadcaster before every burst (bus-read inputs).
 */
void masterUpdateDerived();

/** @brief The odometer [km]: SSM2's, else OBD-II PID A6. @return false if neither is fresh. */
bool masterOdometer(float &km);
/**
 * @brief "Oil changed now": the odometer becomes the last change.
 * @param[out] why Why not (the odometer not read yet).
 */
bool masterServiceReset(char *why, size_t cap);
