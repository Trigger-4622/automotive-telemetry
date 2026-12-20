#pragma once
/**
 * @file ObdChip.h
 * @brief OBD-II that is not CAN - the K-line (ISO 9141-2, ISO 14230-4
 *        KWP2000) and SAE J1850 (PWM, VPW): most cars before 2008 - through
 *        an ELM327-compatible chip (ELM327, STN1110/2120, OBDLink) on UART2.
 *
 * The master's own CAN controller reads CAN cars; these speak something else
 * on other OBD pins (7 and 15 for the K-line, 2 and 10 for J1850), and a chip
 * made for it - the inside of a cheap ELM327 dongle, or an STN board - does
 * the protocol. The master asks it in its AT language over a serial line:
 * which protocol the car answers (`chip_proto`, or a search of the K-line and
 * J1850 ones - never CAN, which the master reads itself and which a wrong
 * bitrate would disturb), which PIDs the engine computer supports, then those
 * PIDs at their periods (Cfg.pids, the same rows as the CAN poller), decoded
 * by the same table (OBD_POLL_TABLE), the VIN once and the trouble codes
 * every minute.
 *
 * Or, `chip_kind` 1, no chip at all: a K-line transceiver (L9637D, MC33660)
 * between the same UART and OBD pin 7, the master speaking ISO 9141-2 and
 * ISO 14230-4 KWP2000 itself - fast init or the address at 5 baud from the TX
 * pin as a GPIO (chipTxDrive), each answer written as the chip writes it so
 * everything below reads both alike (ObdChip.cpp, "a K-line transceiver").
 * J1850 needs the chip.
 * Off unless `chip_on` (a reboot setting), and only while the car is on by
 * `obd_wake` (a non-CAN car's CAN pins are silent: to the master it is always
 * off) and the master's CAN controller has heard nothing for 15 s - a CAN car
 * is read the master's own way, and the chip stands down. While the chip
 * reads a car, the CAN poller stands down instead (diagObdWanted()).
 */
#include <stddef.h>
#include <stdint.h>

/** What the chip is doing (ObdChipStatus::state). */
enum ObdChipState : uint8_t {
    CHIP_OFF      = 0,   /**< chip_on is off: no task, no UART.               */
    CHIP_WAITING  = 1,   /**< Waiting for the car (obd_wake) or the CAN check.*/
    CHIP_NO_CHIP  = 2,   /**< The chip does not answer on its serial line.    */
    CHIP_SEARCH   = 3,   /**< Finding the car's protocol.                     */
    CHIP_NO_CAR   = 4,   /**< No protocol answered: the car off, or not OBD.  */
    CHIP_READING  = 5,   /**< Reading the car.                                */
    CHIP_CAN_CAR  = 6,   /**< The car speaks CAN: the master reads it itself. */
};

struct ObdChipStatus {
    uint8_t  state = CHIP_OFF;   /**< ObdChipState.                            */
    char     version[24] = "";   /**< What the chip says it is ("ELM327 v1.5").*/
    uint8_t  proto = 0;          /**< The ELM protocol number found (0 none).  */
    uint16_t pids = 0;           /**< PIDs the engine computer supports.       */
    uint32_t answers = 0;        /**< PID answers decoded.                     */
    uint32_t noData = 0;         /**< Requests unanswered ("NO DATA").         */
    char     why[72] = "";       /**< The last thing worth saying, in words.   */
};

/** Start the chip's task when chip_on (setup(), before learnerBegin()). */
void obdChipBegin();
void obdChipGetStatus(ObdChipStatus &out);
/** The chip is reading a car right now: the CAN poller stands down. */
bool obdChipReading();
/** "ISO 9141-2" for ELM protocol 3, and so on. */
const char *obdChipProtoName(uint8_t proto);

/** @name The serial line to the chip (UART2 on the board; the simulator's
 *  ELM327 model in test_host/sim/sim_chip.cpp)
 *  @{ */
extern "C" bool   chipSerialStart(int rxPin, int txPin, uint32_t baud);
extern "C" void   chipSerialWrite(const uint8_t *data, size_t len);
/** Whatever has arrived, waiting up to @p waitMs for the first byte. */
extern "C" size_t chipSerialRead(uint8_t *data, size_t max, uint32_t waitMs);
/** The TX pin as a GPIO at @p level (the UART let go of it; chipSerialStart
 *  takes it back): a K-line's wake-up patterns. */
extern "C" void   chipTxDrive(int txPin, int level);
/** @} */
