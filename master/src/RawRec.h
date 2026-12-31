/**
 * @file RawRec.h
 * @brief The raw bus recorder: every frame on the bus, and the master's own,
 *        to the 8 MB "logs" partition - for analysis off the car; and, with
 *        PSRAM, the black box: the bus's last minutes, always.
 *
 * The black box (PSRAM, `bb_on`): every record goes first into the recorder's
 * ring in internal RAM - written in microseconds by the receive task, and
 * usable while the flash is being written - and the recorder's task moves
 * each full page on into a ring in PSRAM that holds the stream's last
 * minutes (about ten on this car; sized from the PSRAM the learner leaves).
 * Nothing goes to the flash for it while nothing happens: the logs partition
 * is left alone. An event (`bb_events`: the check-engine light coming on, a
 * new trouble code, a bus-off - each once a drive - or "Keep" on the portal)
 * holds what is there and the minute after, then stops it rolling until it
 * is saved: to /bb/blackbox.rec on the drive logs' file system, beside them,
 * the next time the car stands still or before the master sleeps or
 * restarts; then it rolls again. The portal downloads it straight from PSRAM
 * too. A recording armed with `history` starts with the black box's minutes:
 * written to the flash first, then the live stream, so a power cut loses
 * only what is not on the flash yet; when the flash is full the recording
 * carries on in the black box, and the download joins the two.
 *
 * Armed from the portal (Bus tab). Arming erases the whole partition - the
 * drive logs with it - and drive logging stays off while a recording has the
 * partition. The recording runs whenever the bus does, across sleeps and
 * restarts (each one a new "session" in it), until it is stopped, the
 * partition is full, or the partition is given back to the drive logs.
 *
 * Why the partition is erased first: a flash erase holds the CAN interrupt off
 * for tens of milliseconds - the receive interrupt is not in IRAM in this
 * Arduino core (CONFIG_TWAI_ISR_IN_IRAM is not set) - and the controller's
 * 64-byte receive FIFO holds about five frames, under 5 ms of this car's bus.
 * Erased beforehand, the recording only ever programs 256-byte pages (well
 * under a millisecond each), which the FIFO rides out. Frames the controller
 * does drop are counted into the recording where they happened.
 *
 * Format (all little-endian; master/tools/canrec.py reads it):
 *   Sector 0 (4096 bytes): the header - "CANREC1\0", u16 version (3; 2 did
 *     not forget the indices at a sync; 1 had no E6/E7 and cut a DLC of 9-15
 *     to 8),
 *     u16 page size (256), u32 data offset (4096), u32 partition size,
 *     u32 bitrate [kbit/s], u32 uptime at arming [ms], char[32] firmware,
 *     then at offset 64 a byte that is 0x00 once the recording was stopped.
 *   From 4096 on, records, none crossing a 256-byte page; the rest of a page
 *   is 0xFF. The first page that starts with 0xFF is the end. A black box
 *   saved or downloaded is the same: a header, then its pages; so is a
 *   recording that ran on into the black box (its pages after the flash's).
 *   dt below is the time since the previous record, an unsigned LEB128 in
 *   10 us units; E1 and E2 carry absolute times (esp_timer, us since boot).
 *     0x00..0xDF  a frame of that ID index, as the bytes that changed since
 *                 its previous frame: [idx][dt][mask][the bytes whose mask bit
 *                 is set, data[0] = bit 0]; length as before. An index defined
 *                 by a frame of the master's is the master's own frames.
 *     0xE0  a frame in full: [E0][dt][flags][idx if flags bit 3][id: 2 bytes,
 *           or 4 if extended][dlc][data]. dlc is the one on the wire, 0-15;
 *           9-15 carry 8 bytes, a remote frame none. flags: bit 0 extended, bit 1 remote,
 *           bit 2 sent by the master, bit 3 defines (or redefines) the index:
 *           the next delta records of it are against this frame (and sent by
 *           the master if bit 2 is set).
 *     0xE1  sync, the first record of every 4 KB sector of the stream: [E1]
 *           [u64 us][u32 frames recorded so far][u16 session][u8 flags: bit 0
 *           listen-only]. Forget every index (version 3): each sector can be
 *           read on its own, so the black box can let its oldest go. (A
 *           recording armed without the black box's minutes starts at a page,
 *           so its syncs need not fall on the partition's sectors.)
 *     0xE2  a session begins (arming, a boot, a wake): [E2][u64 us][u16
 *           session][u8 reset reason]. Forget every index.
 *     0xE3  frames lost: [E3][dt][u16 count][u8 why: 1 the recorder's buffer
 *           was full, 2 the controller dropped them].
 *     0xE4  an evidence-log event: [E4][dt][u8 type][u16 a][u16 b]; type
 *           0x80 | RawRecBbWhy is the black box being held (a: 0).
 *     0xE5  stopped: [E5][dt].
 *     0xE6  bus errors - error frames on the line - since the last: [E6][dt]
 *           [u16 count][u8 the controller's error-code capture: bits 6-7 the
 *           kind (bit, form, stuff, other), bit 5 set while receiving, bits
 *           0-4 where in the frame][u8 flags: bit 0 listen-only, bit 1 while
 *           the master sent][u8 TEC][u8 REC].
 *     0xE7  the master was deaf to the bus (a flash write, the controller in
 *           reset mode, a reinstall): [E7][dt][u16 times], at the first.
 *     0xFF  nothing more in this page.
 */
#pragma once
#include <Arduino.h>
#include <driver/twai.h>
#include "FrameBits.h"

constexpr uint32_t RAWREC_PAGE   = 256;     /**< No record crosses one.              */
constexpr uint32_t RAWREC_SECTOR = 4096;    /**< Each of the stream's starts with a sync. */

enum RawRecState : uint8_t {
    RR_NONE = 0,      /**< No "logs" partition (the older partition table).   */
    RR_OFF,           /**< The partition is the drive logs'.                  */
    RR_ERASING,       /**< Being erased for a recording.                      */
    RR_RECORDING,     /**< Recording whenever the bus is up.                  */
    RR_FULL,          /**< The partition is full.                             */
    RR_STOPPED,       /**< Stopped from the portal.                           */
};

struct RawRecStatus {
    RawRecState state;
    uint32_t used;         /**< Bytes of records on the partition (and buffered). */
    uint32_t cap;          /**< What the records may take.                       */
    uint32_t frames;       /**< Frames recorded since this boot (the bus's).     */
    uint32_t txFrames;     /**< ...of them the master's own.                     */
    uint32_t lost;         /**< Frames lost since this boot (buffer + controller). */
    uint16_t session;      /**< This boot's session number in the recording.    */
    uint32_t rate;         /**< Bytes a second while the bus is up (recent).     */
    uint8_t  erasePct;     /**< Progress of the erase.                           */
    char     note[64];     /**< Why it stopped, if it did.                       */
    uint32_t tailBytes;    /**< Of the recording, in PSRAM after the flash filled. */
    // The black box (PSRAM).
    bool     bbOn;         /**< There is one (PSRAM, bb_on).                     */
    uint32_t bbSize;       /**< Its ring, bytes.                                 */
    uint32_t bbBytes;      /**< Bytes it holds now.                              */
    uint32_t bbSpanMs;     /**< ...covering this much time.                      */
    uint8_t  bbState;      /**< RawRecBbState.                                   */
    uint8_t  bbWhy;        /**< What it holds for (RawRecBbWhy), when holding.   */
    uint32_t bbHeldAgoMs;  /**< How long ago that happened.                      */
    uint8_t  bbSavePct;    /**< Progress of a save.                              */
    uint32_t bbSavedBytes; /**< /bb/blackbox.rec's size, 0 = none.               */
    char     bbNote[80];   /**< The last save, or why it cannot be saved.        */
};

enum RawRecBbState : uint8_t {
    BB_OFF = 0,           /**< No black box (no PSRAM, or bb_on false).          */
    BB_ROLLING,           /**< Keeping the last minutes.                         */
    BB_WINDOW,            /**< An event: the minute after it is still coming.    */
    BB_HELD,              /**< Held, not rolling: waits to be saved.             */
    BB_SAVING,            /**< Being written to the logs partition.              */
};

/** What a black box was held for (bb_events is a mask of the automatic ones). */
enum RawRecBbWhy : uint8_t {
    BBW_MANUAL = 0,       /**< "Keep" on the portal.                             */
    BBW_MIL    = 1,       /**< The check-engine light came on.                   */
    BBW_CODE   = 2,       /**< A new trouble code.                               */
    BBW_BUSOFF = 4,       /**< The controller went bus-off.                      */
};

/** @brief In setup(), before driveLogBegin(): find a recording on the
 *         partition and carry on with it. Starts the recorder's task. */
void rawRecBegin();
/** @brief The recorder has the "logs" partition: the drive logs leave it be. */
bool rawRecOwnsPartition();
/** @brief Recording now: flash writes that would cost it frames wait. */
bool rawRecActive();
/** @brief Every frame as the controller hands it over (the receive task).
 *  @param data Its payload, payloadOf().
 *  @param tUs  When it was taken from the driver, esp_timer_get_time(). */
void rawRecRx(const twai_message_t &m, const Payload &data, uint64_t tUs);
/** @brief A frame of the master's, handed to the controller. */
void rawRecTx(const twai_message_t &m);
/** @brief Frames the controller dropped (its FIFO or the driver's queue). */
void rawRecLost(uint32_t n);
/** @brief Bus errors: @p n since the last call, the latest one's error-code
 *         capture, the mode, whether the master was sending, the counters. */
void rawRecErrors(uint32_t n, uint8_t ecc, bool listenOnly, bool ours, uint8_t tec, uint8_t rec);
/** @brief The master is deaf to the bus for a moment (masterBusBlind()). */
void rawRecDeaf();
/** @brief An evidence-log event, into the recording too. */
void rawRecEvent(uint8_t type, uint16_t a, uint16_t b);
/**
 * @brief Erase the partition - every drive log with it - and record.
 * @param history Start the recording with the black box's minutes (PSRAM).
 * @return false (and why) when it cannot: no partition, the car moving, an
 *         erase already running.
 */
bool rawRecArm(char *why, size_t cap, bool history = false);
/** @brief Stop for good (the recording stays until armed again or released). */
void rawRecStop();
/** @brief Give the partition back to the drive logs (the recording goes). */
bool rawRecRelease(char *why, size_t cap);
/** @brief Write what is buffered (before a sleep, a restart, a download). */
void rawRecFlush();
void rawRecStatus(RawRecStatus &out);
/** @brief Bytes to download: the header sector and the records - on the
 *         flash, then any the recording has in the black box after the flash
 *         filled. Fixes what rawRecRead() returns until the next call. */
uint32_t rawRecSize();
/** @brief Read the recording for a download (false: gone from the black box
 *         meanwhile, or a read error). */
bool rawRecRead(uint32_t offset, uint8_t *buf, size_t n);

/** @brief Something worth keeping happened (RawRecBbWhy): hold the black box. */
void rawRecTrigger(uint8_t why);
/** @brief Let a held black box roll again unsaved (the portal's Resume). */
void rawRecBbResume();
/** @brief Before a sleep or a restart: a held black box is saved now. */
void rawRecBeforeSleep();
/** @brief The black box as a file of the recording's format: header and
 *         pages, oldest first (a held one: what it holds). Fixes what
 *         rawRecBbRead() returns until the next call; 0 = none. */
uint32_t rawRecBbSize();
bool rawRecBbRead(uint32_t offset, uint8_t *buf, size_t n);
/** The black box's stream, for a phone that takes it as it is recorded (PhoneLink.h). */
struct RawRecLive {
    bool     on;           /**< There is a black box.                            */
    bool     still;        /**< It is held or being saved: nothing is added.     */
    uint64_t lo, hi;       /**< It holds this much of the stream, whole pages.   */
    uint32_t frames, lost; /**< As in RawRecStatus.                              */
};
/** @brief In microseconds, unlike rawRecStatus(), which asks the file system too. */
void rawRecLive(RawRecLive &out);
/** @brief One page of it. @return false: not there (any more). */
bool rawRecLiveRead(uint64_t pos, uint8_t *page);
/** @brief The saved black box (/bb/blackbox.rec), for the portal. */
const char *rawRecBbSavedPath();
