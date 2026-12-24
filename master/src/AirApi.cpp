/**
 * @file AirApi.cpp
 * @brief See AirApi.h.
 */
#include "AirApi.h"

#include <Arduino.h>
#include <new>

#include "AirPacket.h"
#include "DriveLog.h"
#include "MasterConfig.h"
#include "MasterPacket.h"
#include "MasterTelemetry.h"
#include "Mem.h"
#include "WebPortal.h"

namespace {
constexpr uint8_t  IN_FLIGHT = 4;          ///< Messages with the radio at once.
constexpr uint32_t GONE_MS   = 300;        ///< No word of them for this long: they are.
constexpr uint8_t  DEAF      = 3;          ///< So many running that the node did not take: it asks again when it can.
constexpr uint32_t KEEP_MS   = 10000;      ///< Nothing asked for this long: everything is let go of.
constexpr float    STANDS_KMH = 2.0f;

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* From the Wi-Fi task: the last question, whoever asked it. */
AirAsk            s_in;
uint8_t           s_inMac[6];
bool              s_inNew = false;
uint32_t          s_inMs = 0;
bool              s_inAny = false;
uint8_t           s_flying = 0, s_untaken = 0;

uint32_t s_asks = 0, s_pieces = 0, s_flyMs = 0, s_heardMs = 0;
bool     s_served = false;
char     s_path[48] = "";

/** What is being answered: from the heap, and only while the node asks. */
struct Work {
    uint8_t  mac[6];
    AirAsk   ask;
    bool     going = false;
    uint16_t status = 200;
    uint32_t at = 0, end = 0, total = 0;
    uint8_t  left = 0;
    // An answer in words, the same one for every stretch asked of it
    PortalAnswer doc;
    uint16_t docTag = 0;
    // A recorded drive
    File     file;
    bool     rows = false;
    uint8_t  hz = 10, columns = 0;
    bool     held = false;                 ///< `row` is read, and belongs to the next piece.
    uint8_t  row[4 + 4 * AirRows::COLUMNS];
    AirRows  packer;
    // The message built and not yet taken by the radio
    AirPiece piece;
    size_t   ready = 0;
    ~Work() { memFree(doc.text); if (file) file.close(); }
};
Work *s_work = nullptr;

bool moving() {
    float v; uint32_t age; uint8_t src;
    return metricLookup(METRIC_ID_SPEED, v, age, src) && age < 3000 && v > STANDS_KMH;
}

/** "f" of "/api/log?f=00012.tlg&rows=1". @return false when it is not there. */
bool argument(const char *query, const char *name, char *out, size_t cap) {
    const size_t n = strlen(name);
    for (const char *p = query; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : nullptr) {
        if (strncmp(p, name, n) || p[n] != '=') continue;
        size_t k = 0;
        for (p += n + 1; *p && *p != '&' && k + 1 < cap; p++) out[k++] = *p;
        out[k] = '\0';
        return true;
    }
    return false;
}

uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/** A drive's file: its bytes, or its rows. */
void openDrive(Work &w, const char *query) {
    char name[16], path[32], rows[4];
    if (moving()) { w.status = 503; return; }
    if (!w.ask.at) driveLogFlush();                         // as the page's download does
    if (!argument(query, "f", name, sizeof name) || !driveLogPath(name, path, sizeof path)) { w.status = 404; return; }
    w.file = driveLogOpen(path);
    if (!w.file) { w.status = 404; return; }
    w.total = (uint32_t)w.file.size();
    w.rows = argument(query, "rows", rows, sizeof rows) && rows[0] == '1';
    size_t from = w.ask.at;
    if (w.rows) {
        uint8_t h[16];
        if (w.file.read(h, sizeof h) != sizeof h || memcmp(h, "TLG1", 4) || !h[6] || h[6] > AirRows::COLUMNS) { w.status = 404; return; }
        w.hz = h[5];
        w.columns = h[6];
        const uint32_t head = 16 + 2u * w.columns, row = 4 + 4u * w.columns;
        w.total = w.total > head ? (w.total - head) / row : 0;
        from = head + w.ask.at * row;
        w.held = false;
    }
    if (w.ask.at < w.total && !w.file.seek(from)) w.status = 404;
}

void begin(const AirAsk &ask, const uint8_t mac[6]) {
    if (!s_work && !(s_work = new (std::nothrow) Work())) return;    // it asks again
    Work &w = *s_work;
    if (w.file) w.file.close();
    memcpy(w.mac, mac, 6);
    w.ask = ask;
    w.going = true;
    w.status = 200;
    w.at = ask.at;
    w.total = 0;
    w.rows = false;
    w.ready = 0;
    w.left = ask.pieces && ask.pieces <= AIR_BURST ? ask.pieces : AIR_BURST;
    char path[AIR_PATH];
    strlcpy(path, ask.path, sizeof path);
    char *query = strchr(path, '?');
    if (query) *query++ = '\0';
    if (!strcmp(path, "/api/log")) {
        openDrive(w, query);
    } else {
        // While it is the same question (its tag), the same answer: parts of two would not fit together.
        if (!w.doc.text || w.docTag != ask.head.tag) {
            memFree(w.doc.text);
            if (!Portal.answer(path, query, w.doc)) w.doc.code = 404;
            w.docTag = ask.head.tag;
        }
        w.status = w.doc.text ? (uint16_t)w.doc.code : w.doc.code == 200 ? 503 : (uint16_t)w.doc.code;
        w.total = w.doc.text ? (uint32_t)w.doc.len : 0;
    }
    if (w.status != 200) w.total = 0;
    w.end = ask.until && ask.until < w.total ? ask.until : w.total;
    if (!ask.at) strlcpy(s_path, ask.path, sizeof s_path);
    s_asks++;
}

/** The next message into w.piece. */
void build(Work &w) {
    AirPiece &p = w.piece;
    airHead(p.head, AIR_PIECE, w.ask.head.tag);
    p.status = w.status;
    p.at = w.at;
    p.total = w.total;
    p.count = 0;
    size_t n = 0;
    if (w.at < w.end) {
        if (w.rows) {
            const size_t row = 4 + 4u * w.columns;
            w.packer.begin(w.columns, w.hz);
            while (w.at + p.count < w.end && p.count < 255) {
                if (!w.held && w.file.read(w.row, row) != row) { w.end = w.at + p.count; break; }
                const size_t k = w.packer.pack(le32(w.row), w.row + 4, p.data + n, AIR_DATA - n);
                w.held = !k;
                if (!k) break;
                n += k;
                p.count++;
            }
        } else {
            n = w.end - w.at < AIR_DATA ? w.end - w.at : AIR_DATA;
            if (w.file) n = w.file.read(p.data, n);
            else        memcpy(p.data, w.doc.text + w.at, n);
            p.count = (uint8_t)n;
            if (!n) w.end = w.at;
        }
    }
    w.at += p.count;
    w.left--;
    p.more = p.count && w.left && w.at < w.end;
    w.ready = AIR_PIECE_HEAD + n;
}
}  // namespace

void airApiHeard(const uint8_t *mac, const uint8_t *data, int len) {
    if (!mac || airType(data, len) != AIR_ASK) return;
    portENTER_CRITICAL(&s_mux);
    memset(&s_in, 0, sizeof s_in);
    memcpy(&s_in, data, (size_t)len);
    memcpy(s_inMac, mac, 6);
    s_inNew = s_inAny = true;
    s_inMs = millis();
    portEXIT_CRITICAL(&s_mux);
}

void airApiSent(bool taken) {
    portENTER_CRITICAL(&s_mux);
    if (s_flying) s_flying--;
    s_untaken = taken ? 0 : s_untaken < 255 ? s_untaken + 1 : 255;
    portEXIT_CRITICAL(&s_mux);
}

static bool allowed(const uint8_t mac[6]) {
    char text[18];
    snprintf(text, sizeof text, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    Cfg.lock();
    const bool yes = !strcasecmp(text, Cfg.airNode);
    Cfg.unlock();
    return yes;
}

bool airApiLoop() {
    AirAsk ask;
    uint8_t mac[6];
    bool isNew;
    portENTER_CRITICAL(&s_mux);
    isNew = s_inNew;
    if (isNew) { ask = s_in; memcpy(mac, s_inMac, 6); s_untaken = 0; }
    s_inNew = false;
    portEXIT_CRITICAL(&s_mux);
    const uint32_t now = millis();
    if (isNew && allowed(mac)) {
        s_heardMs = now;
        s_served = true;
        begin(ask, mac);
    }
    if (!s_work) return false;
    Work &w = *s_work;
    if (!w.going) {
        if (now - s_heardMs < KEEP_MS) return true;
        delete s_work;                                      // the node has what it wanted, or is gone
        s_work = nullptr;
        return false;
    }
    if (s_flying && now - s_flyMs > GONE_MS) {
        portENTER_CRITICAL(&s_mux);
        s_flying = 0;
        portEXIT_CRITICAL(&s_mux);
    }
    if (s_untaken >= DEAF) w.going = false;                 // out of reach: the radio is the displays'
    while (w.going && s_flying < IN_FLIGHT) {
        if (!w.ready) build(w);
        portENTER_CRITICAL(&s_mux);
        s_flying++;
        portEXIT_CRITICAL(&s_mux);
        s_flyMs = now;
        if (!masterAirSend(w.mac, (const uint8_t *)&w.piece, w.ready)) {
            airApiSent(true);                               // the radio's queue is full: next time round
            break;
        }
        s_pieces++;
        w.ready = 0;
        if (!w.piece.more) {
            w.going = false;
            if (w.file) w.file.close();                     // not left open: a file that is cannot be deleted
        }
    }
    return true;
}

bool airApiBusy() { return s_served && millis() - s_heardMs < KEEP_MS; }

void airApiStatus(AirApiStatus &out) {
    out = AirApiStatus();
    uint8_t mac[6];
    bool any;
    uint32_t at;
    portENTER_CRITICAL(&s_mux);
    any = s_inAny;
    at = s_inMs;
    memcpy(mac, s_inMac, 6);
    portEXIT_CRITICAL(&s_mux);
    out.asks = s_asks;
    out.pieces = s_pieces;
    strlcpy(out.path, s_path, sizeof out.path);
    if (!any) return;
    snprintf(out.asking, sizeof out.asking, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    out.agoS = (millis() - at) / 1000;
    out.allowed = allowed(mac);
}
