/**
 * @file PhoneLink.h
 * @brief The phone in the car (apps/shake-logger): the raw recorder's stream as
 *        it is recorded, and the clock its records are stamped with.
 *
 * The phone measures how the body shakes; to put that beside the engine it
 * needs what the car says, and when, to a few milliseconds. The master has both
 * already: the black box (RawRec.h) keeps every frame of the bus with its time.
 * So the phone is handed those pages as they fill - the same bytes the portal's
 * download has - and asks the recorder's clock what it reads. What a frame
 * means, a load, an average or an order of vibration is the phone's to work out.
 *
 * Nothing goes to the car for it: no request, no frame. Off (`phone_link`, the
 * default), nothing is started and no memory is taken. On, and nobody
 * connected, a task waits for a connection. The one thing that changes while a
 * phone records: an event that would hold the black box still, and then write
 * it to the flash, does so when the phone is done - else its stream would stop.
 *
 * Over the master's own Wi-Fi, port PHONE_PORT. Only a phone that knows the
 * pairing key (`phone_key`, on the portal's Settings) is let in: the frames may
 * hold what a tester read, the car's VIN among it.
 *
 * TCP, every message [type u8][length u16][body], little-endian:
 *   master: H  version u8, 16 random bytes, boot u32, firmware text    on connecting
 *   phone:  A  32 bytes: HMAC-SHA256(key, the random bytes)
 *   master: O                                                  in, or
 *           N  the key is wrong, and it hangs up. Hung up on without it: too
 *              slow (3 s), or two are connected already - try again
 *   phone:  S  from u64 (a place in the stream; all ones: where it stands now),
 *              the session's name (not used)
 *   master: P  place u64, 256 bytes: a page of the stream, in order
 *           G  from u64, to u64: gone, overwritten before they were fetched
 *           I  status, every second: lo u64, hi u64 (the stream kept), frames
 *              lost u32, markers u16, free heap u32, frames a second u16, bus
 *              errors u32, flags u8 (PhoneFlags)
 *   phone:  M  what u16: a marker, into the recording too (E4, PHONE_EV_MARKER)
 *           E  the end of its recording;  I  the status, now
 * UDP, the same port: [T][u32][t1 i64] is answered [T][boot u32][t1 i64][t2 i64]
 * [t3 i64], t2 when it came and t3 when the answer went, us of esp_timer - the
 * clock of the frames. Only to the phone that is in.
 *
 * `boot` is drawn anew at every start: a place in the stream, and a time, mean
 * something only within one.
 */
#pragma once
#include <Arduino.h>

constexpr uint16_t PHONE_PORT = 4030;
constexpr uint8_t  PHONE_VERSION = 1;

/** In the recording's evidence records (E4), besides the evidence log's own. */
enum PhoneEvent : uint8_t {
    PHONE_EV_MARKER  = 0x40,    /**< The phone's marker; a: which one.              */
    PHONE_EV_BUTTON  = 0x41,    /**< The button on `marker_pin`; a: which one.      */
    PHONE_EV_SESSION = 0x42,    /**< A phone's recording: a 1 begins, 0 ends.       */
};

/** Why nothing may be coming (status I). */
enum PhoneFlags : uint8_t {
    PHONE_NO_BOX  = 1,          /**< There is no black box: no PSRAM, or bb_on off. */
    PHONE_HELD    = 2,          /**< It is held still or being saved: no new pages. */
};

struct PhoneStatus {
    bool     on;                /**< Listening.                                     */
    bool     in;                /**< A phone is in.                                 */
    bool     recording;         /**< ...and takes the stream.                       */
    uint32_t sentKb;            /**< Of the stream, since this boot.                */
    uint16_t behindKb;          /**< Kept and not sent yet.                         */
    uint16_t refused;           /**< Connections with a wrong key.                  */
    uint16_t markers;           /**< Markers, the phone's and the button's.         */
    char     why[48];           /**< Why it is not listening, if it should.         */
};

/** @brief In setup(), after rawRecBegin(), before the learner sizes its tables.
 *         Does nothing with `phone_link` off. */
void phoneLinkBegin();
/** @brief A phone is taking the stream: the black box is not to stop for an event. */
bool phoneLinkRecording();
void phoneLinkStatus(PhoneStatus &out);
