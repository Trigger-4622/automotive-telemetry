/**
 * @file Computers.h
 * @brief Every computer on the car's bus that answers a diagnostic request -
 *        found, asked who it is, its data blocks searched, and the blocks
 *        chosen read into the frame table. Nothing here knows any computer,
 *        address or data layout in advance.
 *
 * Find (portal: Car tab, "Find the car's computers"; standing still, the bus
 * up, the master not listening only):
 *  1. To every 11-bit ID from 0x700 to 0x7F7, one TesterPresent ("3E 00": are
 *     you there) - but never to an ID the master has heard on the bus (another
 *     module sends on it: a frame of ours there could collide with one of its
 *     own, the car's 0x705 and 0x706 among them), nor to 0x7DF (every
 *     computer at once) or 0x7E8-0x7EF (the legislated answers). An answer is
 *     taken from whichever ID it comes on, recognised by what it says ("7E 00",
 *     or a refusal "7F 3E ..."), not by where it is expected (isoProbe()).
 *  2. Once to every 29-bit computer at once (0x18DB33F1, ISO 15765-4): each
 *     that answers on 0x18DAF1xx is a computer at 0x18DAxxF1.
 *  3. Each computer found is asked who it is, every way a computer of this
 *     age might answer: OBD-II "01 00" (an emissions computer), Subaru's SSM
 *     "AA" (its system and ROM IDs), KWP2000 "1A 80" (its identification) and
 *     UDS "22 F1 97" / "22 F1 87" (system name, part number), and "1A A0"
 *     (the name, as the scan tool asked the car's A/C unit).
 *  A computer silent to "3E" is asked the scan tool's own hello, "22 F1 00",
 *  before the next ID: any answer, a refusal too, says it is there.
 * Search (a computer's "Find its data"): "21 01" to "21 FE" (KWP2000
 * ReadDataByLocalIdentifier), every block that answers kept with its length.
 * A computer that refuses service 21 outright is left after the first.
 * Identifiers ("Find its identifiers"): "22 hh00" for every hh (UDS/KWP
 * ReadDataByIdentifier), each four-byte answer read as the list of the
 * identifiers hh01-hh20 it has, the last bit saying "ask hh20 for the next
 * 32" - as OBD-II's PID 00 and as the car's A/C unit answered a scan tool
 * (2026-11-28 21:07: 22 4100 ... 41A0, 30 identifiers) - then each one listed
 * read once for its length.
 * Add (a computer the scan did not find - one that does not answer "3E", or
 * answers only to a request ID it hears from a tool): by its request and reply
 * IDs, then asked who it is like the others.
 * Read (the "reads" table: a computer, a block, how often): the answers go
 * into the frame table as frames of their own, extended IDs COMP_PSEUDO_BASE |
 * address << 12 | block << 4 | which eight bytes - "0x750 21 50 · 0-7" on the
 * portal - or, for an identifier read ("22 hhll"), COMP_DID_BASE | the 11-bit
 * request ID's low byte << 16 | the identifier: its first eight bytes, "0x750 22
 * 4101" (11-bit computers only) - so the Map button and teach by doing work on them as on any frame,
 * and a signal mapped there publishes like one. They are never in the raw
 * recording (they are not on the bus; the requests and answers are) nor in
 * the link statistics (they come when asked).
 *
 * Only reading services are ever sent (3E, 01, AA, 1A, 21, 22, and flow
 * control for a long answer): nothing in a computer is changed. One request at
 * a time, through isoProbe() / isoExchange() - the bus lock, the guard, never
 * to a quiet bus or in listen-only - with the OBD-II poller going ahead of it
 * at every turn.
 */
#pragma once
#include <Arduino.h>
#include <driver/twai.h>

/** The computers' answers in the frame table (never on a bus here: the car has
 *  no extended identifiers). */
static constexpr uint32_t COMP_PSEUDO_BASE = 0x1E000000;
static constexpr uint32_t COMP_DID_BASE    = 0x1F000000;   /**< ...an identifier's answer. */
static inline bool compPseudoId(uint32_t id, bool ext) {
    return ext && (id & 0x1E000000u) == COMP_PSEUDO_BASE;
}
/** The frame-table row of identifier @p did of the 11-bit computer at @p tx. */
static inline uint32_t compPseudoDid(uint32_t tx, uint16_t did) {
    return COMP_DID_BASE | (tx & 0xFFu) << 16 | did;
}
/** A request ID as 12 bits: an 11-bit one as it is, a 29-bit 0x18DAttF1 as
 *  0x800 | its target byte. */
static inline uint32_t compAddr12(uint32_t tx) {
    return tx > 0x7FF ? 0x800u | ((tx >> 8) & 0xFF) : tx;
}
static inline uint32_t compPseudo(uint32_t tx, uint8_t lid, uint8_t part) {
    return COMP_PSEUDO_BASE | compAddr12(tx) << 12 | (uint32_t)lid << 4 | (part & 0xF);
}

static constexpr size_t COMP_MAX      = 16;   /**< Computers a scan keeps.          */
static constexpr size_t COMP_MAX_LIDS = 24;   /**< Blocks a search keeps.           */
static constexpr size_t COMP_MAX_OUTS = 24;   /**< Outputs an output search keeps.  */
static constexpr size_t COMP_MAX_DIDS = 40;   /**< Identifiers a search keeps.      */

/** The ways a computer is asked who it is. */
enum CompAsk : uint8_t { ASK_OBD, ASK_SSM, ASK_KWP, ASK_UDS_NAME, ASK_UDS_PART, ASK_KWP_NAME, ASK_N };
/** How one of them went. */
enum CompHow : uint8_t { HOW_NOT_ASKED, HOW_ANSWERED, HOW_REFUSED, HOW_SILENT };

/** @brief One answer to "who are you": how it went, and its start. */
struct CompAnswer {
    uint8_t how = HOW_NOT_ASKED;
    uint8_t code = 0;            /**< The refusal's code (7F xx code).            */
    uint8_t len = 0;             /**< Bytes kept below (of the positive answer).  */
    uint8_t d[18] = {};          /**< The answer, its service byte first.         */
};

/** Where a computer's data search is. */
enum CompSearch : uint8_t { SEARCH_NONE, SEARCH_RUNNING, SEARCH_DONE, SEARCH_NO_SERVICE };
/** Where a computer's output search is (KWP2000 0x30, "report current state"
 *  only). OUT_ALL_REFUSED: the first identifiers were all refused with one
 *  code (outAll) - the service is there, but not for this question in this
 *  session (0x12: no "report current state"; 0x22: conditions; 0x33: security
 *  access; 0x7F/0x80: another diagnostic session). */
enum CompOutputs : uint8_t { OUT_NONE, OUT_RUNNING, OUT_DONE, OUT_NO_SERVICE, OUT_ALL_REFUSED };
/** Where a computer's identifier search is (service 22). DIDS_NO_LIST: it has
 *  service 22 but no list of its identifiers (no "22 hh00" answered with one). */
enum CompDids : uint8_t { DIDS_NONE, DIDS_RUNNING, DIDS_DONE, DIDS_NO_SERVICE, DIDS_NO_LIST };

/** @brief One computer that answered. */
struct CompFound {
    uint32_t   tx = 0, rx = 0;       /**< Its request and reply IDs (29-bit above 0x7FF). */
    uint8_t    hello[8] = {};        /**< Its answer to "3E 00", as received.            */
    CompAnswer ans[ASK_N];
    uint8_t    search = SEARCH_NONE;
    uint8_t    nLids = 0;
    uint8_t    lid[COMP_MAX_LIDS] = {};
    uint8_t    lidLen[COMP_MAX_LIDS] = {};  /**< Bytes of each block (after "61 lid"). */
    uint8_t    outputs = OUT_NONE;          /**< @ref CompOutputs.                      */
    uint8_t    outAll = 0;                  /**< OUT_ALL_REFUSED: the refusal code.      */
    uint8_t    nOut = 0;
    uint8_t    outId[COMP_MAX_OUTS] = {};   /**< Each output identifier that exists...   */
    uint8_t    outCode[COMP_MAX_OUTS] = {}; /**< ...0 if it reported its state, else the
                                                 refusal it gave (not "no such one").     */
    uint8_t    outLen[COMP_MAX_OUTS] = {};  /**< Bytes of state reported (after 70 id 01).*/
    uint8_t    outState[COMP_MAX_OUTS][4] = {};
    bool       added = false;               /**< Added by hand, not found by the scan.   */
    uint8_t    dids = DIDS_NONE;            /**< @ref CompDids.                          */
    uint8_t    nDids = 0;
    uint16_t   did[COMP_MAX_DIDS] = {};     /**< Each identifier listed...               */
    uint8_t    didLen[COMP_MAX_DIDS] = {};  /**< ...its bytes (after "62 hh ll"); 0 if it
                                                 was listed but refused when read.        */
    uint8_t    didCode[COMP_MAX_DIDS] = {}; /**< ...and that refusal's code.             */
};

/** @brief The scan, for the portal. */
struct CompStatus {
    uint8_t  phase = 0;           /**< 0 idle, 1 finding (11-bit), 2 finding (29-bit),
                                       3 asking who they are, 4 searching one's data,
                                       5 verifying direct replies, 6 searching one's
                                       outputs, 7 searching one's identifiers. */
    uint32_t at = 0;              /**< The ID being asked.                       */
    uint8_t  pct = 0;
    bool     scanned = false;     /**< A scan has finished since boot.           */
    int8_t   searching = -1;      /**< The computer whose data is being searched. */
    uint8_t  found = 0;
    uint16_t skipped = 0;         /**< IDs not asked: other modules send on them. */
    char     note[64] = "";       /**< Why the last one stopped, if it did.      */
    bool     learning = false;    /**< "Learn everything" is running.            */
    bool     learned = false;     /**< ...and has finished since boot.           */
};

/** @brief One row of the reads table, as it goes. */
struct CompReadView {
    uint32_t tx = 0, rx = 0;
    uint8_t  lid = 0;
    uint16_t did = 0;             /**< 0: "21 lid"; else "22 did".                */
    uint16_t ms = 0;
    uint32_t reads = 0, fails = 0;
    uint32_t ageMs = UINT32_MAX;  /**< Since its last answer.                    */
    uint8_t  len = 0;             /**< Bytes of its last answer.                 */
    char     note[40] = "";       /**< Why the last read failed.                 */
};

/** @brief At boot, before learnerBegin(): the queue for the RX task. */
void compBegin();
/** @brief The codes task's loop, every 100 ms: a step of the scan, or a read. */
void compStep();
/** @brief Find the computers. @return false (and why): moving, bus quiet... */
bool compRequestScan(char *why, size_t cap);
/** @brief Search computer @p i's data blocks. @return false (and why). */
bool compRequestSearch(size_t i, char *why, size_t cap);
/** @brief Search computer @p i's outputs: "30 <id> 01" (KWP2000
 *  InputOutputControlByLocalIdentifier, reportCurrentState) for every id -
 *  each output's state read, none moved. @return false (and why). */
bool compRequestOutputs(size_t i, char *why, size_t cap);
/** @brief Search computer @p i's identifiers (service 22, the lists at
 *  "22 hh00", then each one read once). @return false (and why). */
bool compRequestDids(size_t i, char *why, size_t cap);
/** @brief Add a computer by its request and reply IDs (both 11-bit or both
 *  29-bit), then ask it who it is. Not to an ID another module sends on, nor
 *  0x7DF or 0x7E8-0x7EF. @return false (and why). */
bool compAdd(uint32_t tx, uint32_t rx, char *why, size_t cap);
/** @brief "Learn everything": find the computers, then ask each one that is
 *  not an emissions computer (it answered OBD-II "01 00", or 0x7E0-0x7E7) for
 *  every data block (21) and every identifier it lists (22) - one after the
 *  other, nothing known in advance. @return false (and why). */
bool compRequestLearn(char *why, size_t cap);
void compGetStatus(CompStatus &out);
/** @brief Computer @p i of the last scan. */
bool compFoundAt(size_t i, CompFound &out);
/** @brief Row @p i of the reads table, as it goes. */
bool compReadAt(size_t i, CompReadView &out);
/** @brief The RX task: an answer to put in the frame table. */
bool compTakeFrame(twai_message_t &out);
