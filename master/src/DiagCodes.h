/**
 * @file DiagCodes.h
 * @brief Multi-ECU trouble-code scanner & clearer (OBD-II, UDS ISO 14229, and
 *        Subaru KWP2000 ISO 14230 over ISO-TP CAN) plus ECM identity.
 *
 * Scans the engine computer (ECM, 0x7E0) and transmission / Lineartronic CVT
 * computer (TCM, 0x7E1) automatically, and - when "Scan all ECUs" is pressed
 * or `dtc_all_ecus` is enabled - also scans the 5th-gen Subaru BM Legacy's
 * Body Integrated Unit (BIU, 0x750), ABS/VDC (0x7B0), EPS (0x746), Airbag SRS
 * (0x780), Combination Meter (0x7C0), Auto A/C (0x7C4), and any additional
 * computers discovered by Computers.h.
 *
 * Codes are published as METRIC_ID_DTC_TOTAL / DTC_1..8 (MasterPacket.h,
 * DtcText.h) so both screens show them with their module badge. Clearing
 * supports all modules at once (skipping SRS unless targeted directly) or a
 * single module, refused while moving.
 *
 * Every request goes through isoExchange(): the bus lock, the guard, and
 * nothing at all while the bus is quiet or the master listens only.
 */
#pragma once
#include <Arduino.h>

/** @brief One code as read. */
struct DtcEntry {
    uint16_t raw;      /**< The two code bytes (0x1718 = P1718, 0x8221 = B0221). */
    uint8_t  kind;     /**< DtcKind: stored, pending, permanent.                 */
    uint8_t  module;   /**< DtcModule: engine, transmission, body, abs/vdc...    */
};

/** @brief What one list or computer said at the last read. */
enum CodeList : uint8_t {
    LIST_NOT_ASKED = 0,  /**< Not asked yet this boot.                       */
    LIST_ANSWERED  = 1,  /**< Answered (perhaps with no codes).              */
    LIST_NO_REPLY  = 2,  /**< Asked, nothing came back.                      */
    LIST_REFUSED   = 3,  /**< The computer refused this service (NRC).       */
};

/** @brief Diagnostic protocol a computer answered trouble-code reads with. */
enum DtcProto : uint8_t {
    DTC_PROTO_NONE = 0,
    DTC_PROTO_OBD  = 1,  /**< SAE J1979 services 03 / 07 / 0A, clear 04.     */
    DTC_PROTO_UDS  = 2,  /**< ISO 14229 19 02 FF, clear 14 FF FF FF.         */
    DTC_PROTO_KWP  = 3,  /**< ISO 14230 18 00 FF 00, clear 14 FF 00 / 40 00. */
};

static constexpr size_t CODES_MAX     = 32;
static constexpr size_t CODES_ECU_MAX = 12;

/** @brief Per-computer status from the multi-ECU trouble-code scanner. */
struct CodesEcuView {
    uint32_t tx = 0, rx = 0;
    uint8_t  module = 0;        /**< @ref DtcModule.                         */
    uint8_t  state  = 0;        /**< @ref CodeList.                          */
    uint8_t  proto  = 0;        /**< @ref DtcProto.                          */
    uint8_t  count  = 0;        /**< Codes currently held by this computer.  */
    char     label[16] = "";    /**< Human-readable module label.            */
};

/** @brief Everything the portal shows. */
struct CodesStatus {
    bool         haveRead;          /**< A read has finished since boot.          */
    bool         allScanned;        /**< Non-emissions ECUs were scanned too.     */
    uint32_t     readAgeMs;         /**< How long ago it finished.                */
    bool         busy;              /**< Reading or clearing right now.           */
    uint32_t     reads, clears;     /**< Since boot.                              */
    uint8_t      n;                 /**< Codes in @ref codes.                     */
    DtcEntry     codes[CODES_MAX];
    uint8_t      list[2][3];        /**< CodeList for ECM/TCM x stored/pend/perm. */
    uint8_t      nEcus;             /**< Populated entries in @ref ecus.          */
    CodesEcuView ecus[CODES_ECU_MAX];
    bool         tcmFunctional;     /**< The TCM only answered 0x7DF.             */
    char         note[128];         /**< The last read, in plain words.           */
    char         clearNote[160];    /**< The last clear: what each computer did.  */
    char         vin[18];           /**< Service 09 02 ("" until read).           */
    char         calId[2][17];      /**< Service 09 04: up to two IDs.            */
    char         cvn[2][9];         /**< Service 09 06, as hex.                   */
};

/** @brief Start the reader task. After ssm2Begin(). */
void codesBegin();
/** @brief Read codes now. @p allEcus true forces scanning all body/chassis ECUs too. */
void codesRequestRead(bool allEcus = false);
/**
 * @brief Clear codes in all active clearable computers (SRS excluded unless
 *        targeted explicitly via codesRequestClearModule).
 */
bool codesRequestClear(char *why, size_t cap);
/**
 * @brief Clear codes in one specific ECU slot (@p slot >= 0) or all (@p slot < 0).
 * @param[out] why Why it cannot be sent now: car moving, car off, listen-only.
 * @return true when the clear is queued.
 */
bool codesRequestClearModule(int slot, char *why, size_t cap);
/** @brief Snapshot for the portal. */
void codesGetStatus(CodesStatus &out);
/** @brief "P1718" / "B0221" for a code's two bytes. */
void codesName(uint16_t raw, char out[6]);
/** @brief Stored codes read another way (the OBD chip, a car without CAN):
 *         the engine's, published as a CAN read's are. */
void codesFromChip(const uint16_t *raw, uint8_t n);
/** @brief What a code means (include/DtcText.h). */
const char *codesText(uint16_t raw);
