/**
 * @file ObdChip.cpp
 * @brief OBD-II that is not CAN, through an ELM327-compatible chip - see
 *        ObdChip.h.
 */
#include "ObdChip.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include "DiagCodes.h"
#include "MasterConfig.h"
#include "MasterTelemetry.h"

/* ── the serial line: UART2 on the board (UART0 is the log, UART1 the HC-05) ── */
#if defined(ESP_PLATFORM)
static HardwareSerial *s_chipUart = nullptr;      // made only with chip_on
extern "C" bool chipSerialStart(int rxPin, int txPin, uint32_t baud) {
    if (!s_chipUart) s_chipUart = new (std::nothrow) HardwareSerial(2);
    if (!s_chipUart) return false;
    s_chipUart->setRxBufferSize(1024);
    s_chipUart->begin(baud, SERIAL_8N1, rxPin, txPin);
    return true;
}
extern "C" void chipSerialWrite(const uint8_t *data, size_t len) {
    if (s_chipUart && data && len) s_chipUart->write(data, len);
}
extern "C" size_t chipSerialRead(uint8_t *data, size_t max, uint32_t waitMs) {
    if (!s_chipUart) return 0;
    const uint32_t t0 = millis();
    while (!s_chipUart->available()) {
        if (millis() - t0 >= waitMs) return 0;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    size_t n = 0;
    while (n < max && s_chipUart->available()) data[n++] = (uint8_t)s_chipUart->read();
    return n;
}
#endif

/* Everything but a pointer from the heap, and only with chip_on: static RAM
 * is the learner's heap too (CLAUDE.md), and a master without a chip pays
 * nothing for it. */
static constexpr size_t ANSWER_CAP = 512;
static constexpr size_t ROWS_MAX   = 96;
struct ChipRow { uint8_t pid; uint16_t periodMs; uint32_t dueMs; };
struct ChipMem {
    ObdChipStatus st;
    uint8_t       support[32];          /**< Bit p: the engine computer has PID p. */
    char          ans[ANSWER_CAP];      /**< The last answer.                      */
    ChipRow       rows[ROWS_MAX];
};
static ChipMem       *s_m = nullptr;
static portMUX_TYPE   s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool  s_reading = false;

void obdChipGetStatus(ObdChipStatus &out) {
    if (!s_m) { out = ObdChipStatus(); return; }
    portENTER_CRITICAL(&s_mux);
    out = s_m->st;
    portEXIT_CRITICAL(&s_mux);
}
bool obdChipReading() { return s_reading; }

const char *obdChipProtoName(uint8_t p) {
    switch (p) {
        case 1: return "J1850 PWM";
        case 2: return "J1850 VPW";
        case 3: return "ISO 9141-2";
        case 4: return "ISO 14230-4 KWP (5-baud init)";
        case 5: return "ISO 14230-4 KWP (fast init)";
        case 6: return "ISO 15765-4 CAN 11-bit 500k";
        case 7: return "ISO 15765-4 CAN 29-bit 500k";
        case 8: return "ISO 15765-4 CAN 11-bit 250k";
        case 9: return "ISO 15765-4 CAN 29-bit 250k";
        default: return "";
    }
}

static void setState(uint8_t state, const char *why) {
    portENTER_CRITICAL(&s_mux);
    s_m->st.state = state;
    if (why) strlcpy(s_m->st.why, why, sizeof s_m->st.why);
    portEXIT_CRITICAL(&s_mux);
    s_reading = state == CHIP_READING;
}

/* ── talking to the chip ──────────────────────────────────────────────────── */


/** Send @p cmd, collect the answer up to the chip's '>' prompt (at most
 *  @p waitMs): lines separated by '\n', the echo of the command dropped.
 *  @return true when the prompt came. */
static bool chipAsk(const char *cmd, uint32_t waitMs) {
    uint8_t b[64];
    while (chipSerialRead(b, sizeof b, 0)) {}                // whatever was left over
    chipSerialWrite((const uint8_t *)cmd, strlen(cmd));
    chipSerialWrite((const uint8_t *)"\r", 1);
    size_t n = 0;
    bool prompt = false;
    const uint32_t t0 = millis();
    while (!prompt && millis() - t0 < waitMs) {
        const size_t got = chipSerialRead(b, sizeof b, 20);
        for (size_t i = 0; i < got && !prompt; i++) {
            if (b[i] == '>') { prompt = true; break; }
            if (!b[i]) continue;
            const char ch = (b[i] == '\r' || b[i] == '\n') ? '\n' : (char)b[i];
            if (n + 1 < ANSWER_CAP) s_m->ans[n++] = ch;
        }
    }
    s_m->ans[n] = '\0';
    // The echo (on until ATE0): the command's own text as the first line.
    const size_t cl = strlen(cmd);
    if (!strncmp(s_m->ans, cmd, cl) && (s_m->ans[cl] == '\n' || !s_m->ans[cl])) memmove(s_m->ans, s_m->ans + cl, n - cl + 1);
    return prompt;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/** One line's bytes, if it is nothing but hex (spaces allowed, a CAN-style
 *  "n:" frame prefix dropped). @return bytes, or -1 for a line of words. */
static int lineBytes(const char *line, size_t len, uint8_t *out, int max) {
    size_t i = 0;
    if (len >= 2 && line[1] == ':' && hexVal(line[0]) >= 0) i = 2;
    int n = 0, hi = -1;
    for (; i < len; i++) {
        if (line[i] == ' ') continue;
        const int v = hexVal(line[i]);
        if (v < 0) return -1;
        if (hi < 0) hi = v;
        else { if (n < max) out[n++] = (uint8_t)(hi << 4 | v); hi = -1; }
    }
    return hi < 0 ? n : -1;
}

/** Visit every all-hex line of the last answer. */
template <typename F> static void eachLine(F f) {
    const char *p = s_m->ans;
    while (*p) {
        const char *e = strchr(p, '\n');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        uint8_t b[64];
        const int n = len ? lineBytes(p, len, b, sizeof b) : -1;
        if (n > 0) f(b, n);
        if (!e) break;
        p = e + 1;
    }
}

/** The data of the first "41 pid ..." line. @return its length, or -1. */
static int pidAnswer(uint8_t pid, uint8_t *out, int max) {
    int got = -1;
    eachLine([&](const uint8_t *b, int n) {
        if (got >= 0 || n < 2 || b[0] != 0x41 || b[1] != pid) return;
        got = 0;
        for (int i = 2; i < n && got < max; i++) out[got++] = b[i];
    });
    return got;
}

static bool answerSays(const char *what) { return strstr(s_m->ans, what) != nullptr; }

/* ── what the car offers ──────────────────────────────────────────────────── */

static bool supported(uint8_t pid) { return s_m->support[pid >> 3] & (1u << (pid & 7)); }

/** The bitmaps 0x00, 0x20 ... 0xC0, each asked only if the one before says
 *  it is there. @return the PIDs found. */
static uint16_t readSupport() {
    memset(s_m->support, 0, sizeof s_m->support);
    uint16_t count = 0;
    for (uint16_t base = 0; base <= 0xC0; base += 0x20) {
        char cmd[8];
        snprintf(cmd, sizeof cmd, "01%02X", (unsigned)base);
        if (!chipAsk(cmd, 3000)) break;
        uint8_t bits[4] = {0, 0, 0, 0};
        bool any = false;
        eachLine([&](const uint8_t *b, int n) {         // every computer's list, together
            if (n >= 6 && b[0] == 0x41 && b[1] == base) {
                for (int k = 0; k < 4; k++) bits[k] |= b[2 + k];
                any = true;
            }
        });
        if (!any) break;
        for (uint8_t i = 0; i < 32; i++) {
            if (!((bits[i / 8] >> (7 - i % 8)) & 1)) continue;
            const uint16_t p = base + 1 + i;
            if (p <= 0xFF) { s_m->support[p >> 3] |= (uint8_t)(1u << (p & 7)); count++; }
        }
        if (!(bits[3] & 1)) break;                       // base + 0x20 not there
    }
    return count;
}

/** The VIN (09 02): on the K-line five messages "49 02 n" of four bytes each,
 *  on CAN-style output one message over numbered lines. Into the settings,
 *  as the code reader does with a CAN car's. */
static void readVin() {
    if (!chipAsk("0902", 5000)) return;
    char vin[18];
    size_t n = 0;
    uint8_t all[64];
    int total = 0;
    eachLine([&](const uint8_t *b, int len) {
        int from = 0;
        if (len >= 3 && b[0] == 0x49 && b[1] == 0x02) from = 3;   // a message's own header
        for (int i = from; i < len && total < (int)sizeof all; i++) all[total++] = b[i];
    });
    for (int i = 0; i < total && n < 17; i++)
        if (all[i] >= '0' && all[i] <= 'Z') vin[n++] = (char)all[i];   // printable VIN characters
    vin[n] = '\0';
    if (n != 17) return;
    log_i("OBD chip: VIN %s", vin);
    Cfg.lock();
    if (strcmp(Cfg.vin, vin)) {
        strlcpy(Cfg.vin, vin, sizeof Cfg.vin);
        Cfg.requestSave();
    }
    Cfg.unlock();
}

/** The stored trouble codes (03): "43" and three codes a message. */
static void readCodes() {
    if (!chipAsk("03", 5000)) return;
    uint16_t raw[8];
    uint8_t n = 0;
    bool answered = answerSays("NO DATA");               // no codes is an answer too
    eachLine([&](const uint8_t *b, int len) {
        if (len < 1 || b[0] != 0x43) return;
        answered = true;
        for (int i = 1; i + 1 < len; i += 2) {
            const uint16_t c = (uint16_t)(b[i] << 8 | b[i + 1]);
            if (c && n < 8) raw[n++] = c;
        }
    });
    if (answered) codesFromChip(raw, n);
}

/* ── the task ─────────────────────────────────────────────────────────────── */

/** K-line first (most such cars), then J1850. Never a CAN protocol: the
 *  master reads CAN cars itself, and a search at a wrong bitrate would
 *  disturb a live bus. chip_proto names one to use alone. */
static const uint8_t SEARCH[] = { 3, 4, 5, 1, 2 };

static bool waitForTheCar() {
    // The car on by obd_wake, and the master's own CAN controller has heard
    // nothing for 15 s since: a car without CAN on its OBD port.
    if (!masterQuietPortOn()) { setState(CHIP_WAITING, "waiting for the car (Ask an OBD port that says nothing)"); return false; }
    if (masterHeardWithin(15000) || masterQuietPortForMs() < 15000) {
        if (masterHeardWithin(15000)) setState(CHIP_CAN_CAR, "the car speaks CAN - the master reads it itself");
        else setState(CHIP_WAITING, "listening for CAN first (15 s)");
        return false;
    }
    return true;
}

static bool chipReset(char *version, size_t cap) {
    if (!chipAsk("ATZ", 3000)) return false;
    // "ELM327 v1.5", "STN1110 v4.2.1": the line with the chip's name.
    version[0] = '\0';
    const char *v = strstr(s_m->ans, "ELM");
    if (!v) v = strstr(s_m->ans, "STN");
    if (!v) v = strstr(s_m->ans, "OBD");
    if (v) {
        size_t k = 0;
        while (v[k] && v[k] != '\n' && k + 1 < cap) { version[k] = v[k]; k++; }
        version[k] = '\0';
    }
    for (const char *c : {"ATE0", "ATL0", "ATS0", "ATH0", "ATAT1"}) chipAsk(c, 1000);
    return true;
}

static void obdChipTask(void *) {
    masterWatchStack("chip");
    ChipRow *rows = s_m->rows;
    char version[24] = "";
    bool haveChip = false;
    for (;;) {
        if (!waitForTheCar()) { vTaskDelay(pdMS_TO_TICKS(500)); continue; }

        if (!haveChip) {
            if (!chipReset(version, sizeof version)) {
                char why[72];
                snprintf(why, sizeof why, "no answer from the chip (RX GPIO %d, TX GPIO %d, %u baud)",
                         (int)Cfg.chipRxPin, (int)Cfg.chipTxPin, (unsigned)Cfg.chipBaud);
                setState(CHIP_NO_CHIP, why);
                vTaskDelay(pdMS_TO_TICKS(10000));
                continue;
            }
            haveChip = true;
            portENTER_CRITICAL(&s_mux);
            strlcpy(s_m->st.version, version, sizeof s_m->st.version);
            portEXIT_CRITICAL(&s_mux);
            log_i("OBD chip: %s", version[0] ? version : "(it did not say what it is)");
        }

        // Which protocol the car answers.
        setState(CHIP_SEARCH, "finding the car's protocol");
        uint8_t proto = 0;
        const uint8_t only = Cfg.chipProto;
        for (uint8_t k = 0; !proto && k < (only ? 1 : sizeof SEARCH); k++) {
            const uint8_t p = only ? only : SEARCH[k];
            char cmd[8];
            snprintf(cmd, sizeof cmd, "ATSP%X", (unsigned)p);
            chipAsk(cmd, 1000);
            if (!chipAsk("0100", 12000)) continue;        // a 5-baud K-line init takes seconds
            uint8_t d[8];
            if (pidAnswer(0x00, d, sizeof d) >= 4) proto = p;
            if (!waitForTheCar()) break;
        }
        if (!proto) {
            if (s_m->st.state == CHIP_SEARCH) setState(CHIP_NO_CAR, "no protocol answered - the car off, or not OBD-II");
            vTaskDelay(pdMS_TO_TICKS(10000));
            haveChip = false;                              // reset it next time: it may have hung
            continue;
        }
        const uint16_t pids = readSupport();
        portENTER_CRITICAL(&s_mux);
        s_m->st.proto = proto;
        s_m->st.pids = pids;
        portEXIT_CRITICAL(&s_mux);
        log_i("OBD chip: the car answers %s - %u PIDs", obdChipProtoName(proto), (unsigned)pids);
        readVin();

        // The rows the CAN poller asks (Cfg.pids) that this car has, at their
        // periods - not faster than the K-line carries (250 ms).
        size_t nRows = 0;
        Cfg.lock();
        for (const auto &r : Cfg.pids)
            if (r.enabled && supported(r.pid) && nRows < ROWS_MAX)
                rows[nRows++] = { r.pid, (uint16_t)(r.periodMs < 250 ? 250 : r.periodMs), 0 };
        Cfg.unlock();
        char why[72];
        snprintf(why, sizeof why, "reading the car: %s, %u PIDs", obdChipProtoName(proto), (unsigned)nRows);
        setState(CHIP_READING, why);

        uint32_t codesAt = millis() - 55000u;              // the first codes 5 s in
        uint8_t silent = 0;
        while (waitForTheCar()) {
            const uint32_t now = millis();
            if (now - codesAt >= 60000u) { codesAt = now; readCodes(); }
            int pick = -1;
            uint32_t worst = 0;
            for (size_t i = 0; i < nRows; i++) {
                const uint32_t late = now - rows[i].dueMs;   // elapsed since due (never a signed deadline)
                if (late < 0x80000000u && (pick < 0 || late > worst)) { pick = (int)i; worst = late; }
            }
            if (pick < 0) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
            ChipRow &r = rows[pick];
            r.dueMs = now + r.periodMs;
            char cmd[8];
            snprintf(cmd, sizeof cmd, "01%02X", (unsigned)r.pid);
            const bool prompt = chipAsk(cmd, 3000);
            uint8_t d[8];
            const int n = prompt ? pidAnswer(r.pid, d, sizeof d) : -1;
            if (n > 0 && masterObdDecode(r.pid, d, (uint8_t)n)) {
                silent = 0;
                portENTER_CRITICAL(&s_mux);
                s_m->st.answers++;
                portEXIT_CRITICAL(&s_mux);
            } else {
                portENTER_CRITICAL(&s_mux);
                s_m->st.noData++;
                portEXIT_CRITICAL(&s_mux);
                if (++silent >= 8) {                       // the car went off under us
                    setState(CHIP_NO_CAR, "the car stopped answering");
                    break;
                }
            }
        }
        s_reading = false;
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void obdChipBegin() {
    if (!Cfg.chipOn) return;
    s_m = new (std::nothrow) ChipMem();
    if (!s_m) { log_e("OBD chip: no memory for it (%u bytes)", (unsigned)sizeof(ChipMem)); return; }
    chipSerialStart(Cfg.chipRxPin, Cfg.chipTxPin, Cfg.chipBaud);
    log_i("OBD chip: UART2 at %u baud, RX GPIO %d (its TX), TX GPIO %d (its RX)", (unsigned)Cfg.chipBaud,
          (int)Cfg.chipRxPin, (int)Cfg.chipTxPin);
    setState(CHIP_WAITING, "starting");
    xTaskCreatePinnedToCore(obdChipTask, "chip", 5120, nullptr, 1, nullptr, 0);
}
