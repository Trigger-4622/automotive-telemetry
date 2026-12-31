/**
 * @file PhoneLink.cpp
 * @brief See PhoneLink.h.
 */
#include "PhoneLink.h"

#include <errno.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <lwip/sockets.h>
#include <mbedtls/md.h>
#include <new>

#include "MasterConfig.h"
#include "MasterTelemetry.h"
#include "Mem.h"
#include "RawRec.h"

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif

namespace {
constexpr uint32_t PAGE       = RAWREC_PAGE;
constexpr uint64_t FROM_NOW   = UINT64_MAX;
constexpr uint32_t STEP_MS    = 20;       ///< Between looks at the stream while a phone takes it.
constexpr uint32_t IDLE_MS    = 500;      ///< ...and with nobody there: a connection wakes it at once.
constexpr uint32_t ANSWER_MS  = 3000;     ///< To answer the greeting.
constexpr uint32_t STUCK_MS   = 15000;    ///< Not a byte taken for so long: the phone is gone.
constexpr uint32_t REFUSED_MS = 1000;     ///< After a wrong key, nobody for so long.
constexpr uint32_t PRESS_MS   = 40;       ///< The button must hold so long.
/** Five pages a step fill one packet, and are at most 64 KB/s: eight times what
 *  the car's bus makes, and little enough beside the displays' broadcasts. */
constexpr int      PAGES      = 5;
constexpr size_t   OUT        = PAGES * (3 + 8 + PAGE);

/** One connection; two at most: the phone that is in, and one that says it is
 *  (the same phone after its Wi-Fi dropped, the old one not known to be gone). */
struct Line {
    int      fd = -1;
    bool     in = false;
    uint32_t peer = 0;                    ///< Its address, for the time's questions.
    uint32_t sinceMs = 0;
    uint8_t  random[16];
    uint8_t  buf[96];                     ///< Of a message that has not all come.
    size_t   n = 0;
    uint32_t skip = 0;                    ///< Of one too long to be ours.
};
struct Work {
    Line     line[2];
    bool     taking = false;              ///< It asked for the stream.
    uint64_t next = 0;
    uint8_t  out[OUT];
    size_t   outN = 0, outAt = 0;
    uint32_t movedMs = 0;                 ///< When a byte last went.
    uint32_t statusMs = 0;
    bool     statusNow = false;
    uint32_t frames = 0, framesMs = 0;
    uint16_t perS = 0;
};

Work    *s_w = nullptr;                   ///< From the heap, only with phone_link.
int      s_listen = -1, s_udp = -1;
uint32_t s_boot = 0;
bool     s_on = false;
volatile bool s_in = false, s_taking = false;
uint32_t s_refusedMs = 0;
bool     s_refusedNow = false;
volatile uint32_t s_pages = 0, s_behind = 0;
volatile uint16_t s_refused = 0, s_markers = 0;
char     s_why[48] = "";

bool later() { return errno == EWOULDBLOCK; }              ///< Not now, but not gone (lwIP's EAGAIN is the same).
void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }
void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> 8 * i); }
uint64_t get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

/** A message into what goes out next; the caller has seen that it fits. */
uint8_t *message(Work &w, char type, size_t n) {
    uint8_t *p = w.out + w.outN;
    p[0] = (uint8_t)type;
    put16(p + 1, (uint16_t)n);
    w.outN += 3 + n;
    return p + 3;
}

void hangUp(Work &w, Line &l) {
    if (l.fd < 0) return;
    lwip_close(l.fd);
    l.fd = -1;
    if (l.in) {
        if (w.taking) rawRecEvent(PHONE_EV_SESSION, 0, 0);
        w.taking = s_taking = s_in = false;
        w.outN = w.outAt = 0;
        s_behind = 0;
        log_i("phone: gone");
    }
    l.in = false;
    l.n = 0;
    l.skip = 0;
}

/** Straight out: a greeting is the first thing on a new connection, and fits. */
bool sendAll(Line &l, const uint8_t *p, size_t n) { return lwip_send(l.fd, p, n, MSG_DONTWAIT) == (int)n; }

void newLine(Work &w) {
    struct sockaddr_in a = {};
    socklen_t len = sizeof a;
    const int fd = lwip_accept(s_listen, (struct sockaddr *)&a, &len);
    if (fd < 0) return;
    Line *l = w.line[0].fd < 0 ? &w.line[0] : w.line[1].fd < 0 ? &w.line[1] : nullptr;
    if (!l || (s_refusedNow && millis() - s_refusedMs < REFUSED_MS)) { lwip_close(fd); return; }
    const int one = 1, idle = 5, every = 3, times = 3;
    lwip_setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    lwip_setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    lwip_setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &every, sizeof every);
    lwip_setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &times, sizeof times);
    lwip_setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    l->fd = fd;
    l->in = false;
    l->n = 0;
    l->skip = 0;
    l->peer = a.sin_addr.s_addr;
    l->sinceMs = millis();
    esp_fill_random(l->random, sizeof l->random);
    uint8_t h[3 + 21 + 32];
    const size_t fw = strlen(FIRMWARE_VERSION) < 32 ? strlen(FIRMWARE_VERSION) : 32;
    h[0] = 'H';
    put16(h + 1, (uint16_t)(21 + fw));
    h[3] = PHONE_VERSION;
    memcpy(h + 4, l->random, 16);
    put32(h + 20, s_boot);
    memcpy(h + 24, FIRMWARE_VERSION, fw);
    if (!sendAll(*l, h, 24 + fw)) hangUp(w, *l);
}

/** Its key: the greeting's random bytes, signed with it. Every byte compared,
 *  whichever is wrong. */
bool answerRight(const Line &l, const uint8_t *body, size_t n) {
    uint8_t want[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (n != 32 || !Cfg.phoneKey[0] || !md ||
        mbedtls_md_hmac(md, (const uint8_t *)Cfg.phoneKey, strlen(Cfg.phoneKey), l.random, sizeof l.random, want)) return false;
    uint8_t off = 0;
    for (int i = 0; i < 32; i++) off |= want[i] ^ body[i];
    return !off;
}

/** One whole message of a phone's. @return false: hang up. */
bool heard(Work &w, Line &l, char type, const uint8_t *body, size_t n) {
    if (!l.in) {
        if (type != 'A') return false;
        if (!answerRight(l, body, n)) {
            s_refused = s_refused + 1;
            s_refusedMs = millis();
            s_refusedNow = true;
            log_w("phone: a wrong pairing key");
            const uint8_t no[3] = { 'N', 0, 0 };
            sendAll(l, no, sizeof no);
            return false;
        }
        for (Line &o : w.line) if (&o != &l && o.in) hangUp(w, o);      // the one before it, or itself from before
        const uint8_t ok[3] = { 'O', 0, 0 };
        if (!sendAll(l, ok, sizeof ok)) return false;
        l.in = true;
        s_in = true;
        w.movedMs = millis();
        w.statusNow = true;
        log_i("phone: in");
        return true;
    }
    switch (type) {
        case 'S': {
            if (n < 8) return false;
            const uint64_t from = get64(body);
            RawRecLive r;
            rawRecLive(r);
            // Now: from the sector in hand, whose first record is a sync.
            const uint64_t sector = r.hi / RAWREC_SECTOR * RAWREC_SECTOR;
            w.next = from <= r.hi ? from / PAGE * PAGE : sector > r.lo ? sector : r.lo;
            w.taking = s_taking = true;
            rawRecEvent(PHONE_EV_SESSION, 1, 0);
            break;
        }
        case 'E':
            if (w.taking) rawRecEvent(PHONE_EV_SESSION, 0, 0);
            w.taking = s_taking = false;
            s_behind = 0;
            break;
        case 'M':
            if (n < 2) return false;
            rawRecEvent(PHONE_EV_MARKER, (uint16_t)(body[0] | body[1] << 8), 0);
            s_markers = s_markers + 1;
            break;
        case 'I': w.statusNow = true; break;
        default: break;                                                 // a newer app's
    }
    return true;
}

/** What has come on a line. @return false: hang up. */
bool hear(Work &w, Line &l) {
    for (int turn = 0; turn < 8; turn++) {
        if (l.skip) {
            uint8_t junk[64];
            const int k = lwip_recv(l.fd, junk, l.skip < sizeof junk ? l.skip : sizeof junk, MSG_DONTWAIT);
            if (k == 0) return false;
            if (k < 0) return later();
            l.skip -= (uint32_t)k;
            continue;
        }
        const int k = lwip_recv(l.fd, l.buf + l.n, sizeof l.buf - l.n, MSG_DONTWAIT);
        if (k == 0) return false;
        if (k < 0) return later();
        l.n += (size_t)k;
        size_t p = 0;
        while (l.n - p >= 3) {
            const size_t n = (size_t)(l.buf[p + 1] | l.buf[p + 2] << 8);
            if (3 + n > sizeof l.buf) {                                  // none of ours is so long
                if (!l.in) return false;
                l.skip = (uint32_t)(3 + n - (l.n - p));
                l.n = p = 0;
                break;
            }
            if (l.n - p < 3 + n) break;
            if (!heard(w, l, (char)l.buf[p], l.buf + p + 3, n)) return false;
            p += 3 + n;
        }
        if (p) { memmove(l.buf, l.buf + p, l.n - p); l.n -= p; }
    }
    return true;
}

/** What the recorder's clock reads, for the phone that is in. */
void timeQuestions(const Work &w) {
    uint8_t b[32];
    struct sockaddr_in a = {};
    socklen_t len = sizeof a;
    for (int i = 0; i < 4; i++) {
        const int n = lwip_recvfrom(s_udp, b, sizeof b, MSG_DONTWAIT, (struct sockaddr *)&a, &len);
        const uint64_t t2 = (uint64_t)esp_timer_get_time();
        if (n < 0) return;
        bool his = false;
        for (const Line &l : w.line) his |= l.in && l.peer == a.sin_addr.s_addr;
        if (n < 13 || b[0] != 'T' || !his) continue;
        put32(b + 1, s_boot);                                            // his own time stays behind it
        put64(b + 13, t2);
        put64(b + 21, (uint64_t)esp_timer_get_time());
        lwip_sendto(s_udp, b, 29, MSG_DONTWAIT, (const struct sockaddr *)&a, len);
    }
}

void statusMessage(Work &w) {
    RawRecLive r;
    rawRecLive(r);
    const uint32_t now = millis();
    if (now - w.framesMs >= 900) {
        const uint32_t d = r.frames - w.frames;
        w.perS = w.framesMs ? (uint16_t)((uint64_t)d * 1000 / (now - w.framesMs)) : 0;
        w.frames = r.frames;
        w.framesMs = now;
    }
    MemStats m;
    memStats(m);
    MasterStats st;
    masterGetStats(st);
    uint8_t *p = message(w, 'I', 33);
    put64(p, r.lo);
    put64(p + 8, r.hi);
    put32(p + 16, r.lost);
    put16(p + 20, s_markers);
    put32(p + 22, m.intFree);
    put16(p + 26, w.perS);
    put32(p + 28, st.busErrors);
    p[32] = (uint8_t)((r.on ? 0 : PHONE_NO_BOX) | (r.still ? PHONE_HELD : 0));
    w.statusMs = now;
    w.statusNow = false;
}

/** The next packet: the status when it is due, else pages. */
void fill(Work &w) {
    w.outN = w.outAt = 0;
    if (w.statusNow || millis() - w.statusMs >= 1000) statusMessage(w);
    if (!w.taking) return;
    while (w.outN + 3 + 8 + PAGE <= sizeof w.out) {
        RawRecLive r;
        rawRecLive(r);
        if (w.next < r.lo) {                                             // it was away too long, or is too slow
            uint8_t *p = message(w, 'G', 16);
            put64(p, w.next);
            put64(p + 8, r.lo);
            w.next = r.lo;
            continue;
        }
        s_behind = (uint32_t)((r.hi - w.next) / 1024);
        if (w.next + PAGE > r.hi) return;
        uint8_t *p = message(w, 'P', 8 + PAGE);
        put64(p, w.next);
        if (!rawRecLiveRead(w.next, p + 8)) { w.outN -= 3 + 8 + PAGE; continue; }    // overwritten just now
        w.next += PAGE;
        s_pages = s_pages + 1;
    }
}

/** @return false: hang up. */
bool speak(Work &w, Line &l) {
    for (int turn = 0; turn < 2; turn++) {
        if (w.outAt >= w.outN) { if (turn) return true; fill(w); if (!w.outN) { w.movedMs = millis(); return true; } }
        const int k = lwip_send(l.fd, w.out + w.outAt, w.outN - w.outAt, MSG_DONTWAIT);
        if (k < 0 && !later()) return false;
        if (k <= 0) return millis() - w.movedMs < STUCK_MS;
        w.outAt += (size_t)k;
        w.movedMs = millis();
    }
    return true;
}

/** The button on marker_pin, to ground. */
void button() {
    static bool down = false, said = false;
    static uint32_t at = 0;
    if (Cfg.markerPin < 0) return;
    const bool now = digitalRead(Cfg.markerPin) == LOW;
    if (now != down) { down = now; at = millis(); if (!now) said = false; }
    if (!down || said || millis() - at < PRESS_MS) return;
    said = true;
    s_markers = s_markers + 1;
    rawRecEvent(PHONE_EV_BUTTON, s_markers, 0);
}

bool openPort() {
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = lwip_htons(PHONE_PORT);
    a.sin_addr.s_addr = 0;
    s_listen = lwip_socket(AF_INET, SOCK_STREAM, 0);
    s_udp = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    const int one = 1;
    if (s_listen >= 0) lwip_setsockopt(s_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (s_listen >= 0 && s_udp >= 0 && !lwip_bind(s_listen, (const struct sockaddr *)&a, sizeof a) &&
        !lwip_listen(s_listen, 2) && !lwip_bind(s_udp, (const struct sockaddr *)&a, sizeof a)) return true;
    if (s_listen >= 0) lwip_close(s_listen);
    if (s_udp >= 0) lwip_close(s_udp);
    s_listen = s_udp = -1;
    return false;
}

void task(void *) {
    masterWatchStack("phone", 4096);
    while (!openPort()) { strlcpy(s_why, "no socket to listen on", sizeof s_why); vTaskDelay(pdMS_TO_TICKS(5000)); }
    s_why[0] = '\0';
    s_on = true;
    log_i("phone: listening on port %u", (unsigned)PHONE_PORT);
    Work &w = *s_w;
    for (;;) {
        fd_set in;
        FD_ZERO(&in);
        FD_SET(s_listen, &in);
        FD_SET(s_udp, &in);
        int top = s_listen > s_udp ? s_listen : s_udp;
        for (const Line &l : w.line) if (l.fd >= 0) { FD_SET(l.fd, &in); if (l.fd > top) top = l.fd; }
        const uint32_t ms = w.taking || Cfg.markerPin >= 0 ? STEP_MS : IDLE_MS;
        struct timeval t = { 0, (long)ms * 1000 };
        const int n = lwip_select(top + 1, &in, nullptr, nullptr, &t);
        if (n > 0 && FD_ISSET(s_udp, &in)) timeQuestions(w);             // first: a clock is waited for
        if (n > 0) for (Line &l : w.line) if (l.fd >= 0 && FD_ISSET(l.fd, &in) && !hear(w, l)) hangUp(w, l);
        if (n > 0 && FD_ISSET(s_listen, &in)) newLine(w);
        for (Line &l : w.line) {
            if (l.fd >= 0 && !l.in && millis() - l.sinceMs >= ANSWER_MS) hangUp(w, l);
            if (l.in && !speak(w, l)) hangUp(w, l);
        }
        button();
        if (n < 0) vTaskDelay(pdMS_TO_TICKS(STEP_MS));
    }
}
} // namespace

void phoneLinkBegin() {
    if (!Cfg.phoneLink) return;
    if (!Cfg.portalOn) { strlcpy(s_why, "the portal's Wi-Fi is off", sizeof s_why); return; }
    s_w = new (std::nothrow) Work;
    if (!s_w) { strlcpy(s_why, "no memory", sizeof s_why); return; }
    do s_boot = esp_random(); while (!s_boot);
    if (Cfg.markerPin >= 0) pinMode(Cfg.markerPin, INPUT_PULLUP);
    if (xTaskCreatePinnedToCore(task, "phone", 4096, nullptr, 6, nullptr, 0) != pdPASS) {
        delete s_w;
        s_w = nullptr;
        strlcpy(s_why, "no memory", sizeof s_why);
    }
}

bool phoneLinkRecording() { return s_taking; }

void phoneLinkStatus(PhoneStatus &out) {
    out = {};
    out.on = s_on;
    out.in = s_in;
    out.recording = s_taking;
    out.sentKb = s_pages / (1024 / PAGE);
    out.behindKb = (uint16_t)(s_behind > 65535 ? 65535 : s_behind);
    out.refused = s_refused;
    out.markers = s_markers;
    strlcpy(out.why, s_why, sizeof out.why);
}
