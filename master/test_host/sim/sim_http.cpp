/**
 * @file sim_http.cpp
 * @brief The portal's network side: WiFiClient, WiFiServer and WebServer of
 *        the Arduino core 2.0.17, as far as the portal uses them, against the
 *        phones a scenario connects (sim::HttpConn).
 *
 * Modelled on the core's own source where it decides what a scenario sees:
 *  - Stream::timedRead() spins for the next byte, up to the Stream's timeout
 *    (1 s; 5 s once a request has been answered - WebServer sets it on a client
 *    object whose timeout an assignment does not touch). Nothing else at the
 *    loop task's priority or below runs meanwhile, core 0's idle task included:
 *    5 s of it is a task watchdog restart (CONFIG_ESP_TASK_WDT_TIMEOUT_S).
 *  - A form's file is read by _uploadReadByte(), which waits for the next byte
 *    as long as the connection is up.
 *  - WiFiClient::write() waits up to 10 x 1 s for room in the send buffer
 *    (CONFIG_LWIP_TCP_SND_BUF_DEFAULT, 5760 bytes).
 *  - A phone out of range looks connected until TCP gives up: keep-alive (2 h,
 *    then 9 probes of 75 s, unless the master sets it) or, with something sent
 *    and not acknowledged, twelve retransmissions, about 8 minutes.
 */
#include <algorithm>
#include <cstdio>
#include <deque>

#include "WebServer.h"
#include "lwip/sockets.h"
#include "sim.h"

namespace sim {
uint64_t httpSpinMaxUs = 0;
int      httpWdtBites  = 0;
std::vector<HttpRoute> httpRoutes;
static std::deque<std::shared_ptr<HttpConn>> s_waiting;
static std::map<int, std::weak_ptr<HttpConn>> s_byFd;
static uint64_t s_spinUs = 0;

static constexpr size_t   SND_BUF = 5760;
static constexpr uint64_t RETRANS_US = 511ull * 1000000;
static constexpr uint64_t WDT_US = 5ull * 1000000;

void httpOpen(std::shared_ptr<HttpConn> c) {
    static int fd = 48;                           // LWIP_SOCKET_OFFSET
    c->fd = ++fd;
    s_byFd[c->fd] = c;
    s_waiting.push_back(std::move(c));
}

/** The loop task blocked: the idle task had its turn. */
static void rested() { s_spinUs = 0; }
static void spin(uint64_t us) {
    simrtos::sleepUs(us);
    s_spinUs += us;
    httpSpinMaxUs = std::max(httpSpinMaxUs, s_spinUs);
    if (s_spinUs >= WDT_US) {
        httpWdtBites++;
        simLog('E', "SIM-BUG: the web server spun for 5 s waiting for a byte: core 0's watchdog "
                    "would have restarted the master");
        s_spinUs = 0;
    }
}
static bool gone(const HttpConn &c) { return simrtos::nowUs() >= c.goneUs; }
/** TCP has given up on it. */
static bool dead(const HttpConn &c) {
    if (!gone(c)) return false;
    const uint64_t quiet = simrtos::nowUs() - c.goneUs;
    return quiet > (uint64_t)(c.keepIdleS + c.keepIntvlS * c.keepCnt) * 1000000 ||
           (c.sendBuf && quiet > RETRANS_US);
}
static bool arrived(const HttpConn &c, size_t i) {
    return i < c.segs.size() && c.segs[i].atUs <= simrtos::nowUs() && c.segs[i].atUs < c.goneUs;
}
static size_t unread(const HttpConn &c) {
    size_t n = 0;
    for (size_t i = c.seg; arrived(c, i); i++) n += c.segs[i].bytes.size() - (i == c.seg ? c.pos : 0);
    return n;
}
/** What the phone has taken of the send buffer by now. */
static void drain(HttpConn &c) {
    const uint64_t now = simrtos::nowUs();
    if (gone(c)) return;
    if (c.outBytesPerS <= 0) { c.sendBuf = 0; return; }
    const uint64_t took = (uint64_t)((now - c.drainUs) / 1e6 * c.outBytesPerS);
    if (!took) return;
    c.sendBuf -= (size_t)std::min<uint64_t>(took, c.sendBuf);
    c.drainUs = now;
}
}  // namespace sim

using namespace sim;

/* ───────────────────────────── the socket ────────────────────────────── */

bool WiFiServer::hasClient() { return _listening && !s_waiting.empty(); }

WiFiClient WiFiServer::available() {
    if (!hasClient()) return WiFiClient();
    std::shared_ptr<HttpConn> c = s_waiting.front();
    s_waiting.pop_front();
    c->accepted = true;
    c->drainUs = simrtos::nowUs();
    // The core's client is closed when the last copy of it goes.
    HttpConn *raw = c.get();
    return WiFiClient(std::shared_ptr<HttpConn>(raw, [c](HttpConn *p) {
        p->closed = true;
        p->closedUs = simrtos::nowUs();
    }));
}

int WiFiClient::fd() const { return _c ? _c->fd : -1; }

bool WiFiClient::connected() {
    if (!_connected || !_c) return false;
    if (dead(*_c) || (simrtos::nowUs() >= _c->closeUs && !unread(*_c))) _connected = false;
    return _connected;
}

int WiFiClient::available() { return _c ? (int)unread(*_c) : 0; }

int WiFiClient::read() {
    if (!_c || !arrived(*_c, _c->seg)) return -1;
    const std::string &b = _c->segs[_c->seg].bytes;
    const int v = (uint8_t)b[_c->pos];
    if (++_c->pos >= b.size()) { _c->seg++; _c->pos = 0; }
    return v;
}

int WiFiClient::timedRead() {
    const uint64_t t0 = simrtos::nowUs();
    do {
        const int c = read();
        if (c >= 0) return c;
        spin(1000);
    } while (simrtos::nowUs() - t0 < _timeout * 1000ull);
    return -1;
}

size_t WiFiClient::readBytes(uint8_t *buf, size_t n) {
    size_t k = 0;
    while (k < n) {
        const int c = timedRead();
        if (c < 0) break;
        buf[k++] = (uint8_t)c;
    }
    return k;
}

String WiFiClient::readStringUntil(char end) {
    std::string s;
    for (int c = timedRead(); c >= 0 && c != end; c = timedRead()) s += (char)c;
    return String(s);
}

size_t WiFiClient::write(const uint8_t *buf, size_t n) {
    if (!_connected || !_c) return 0;
    size_t sent = 0;
    int tries = 10;
    while (tries > 0) {
        // select(): a second for room in the send buffer
        const uint64_t t0 = simrtos::nowUs();
        while (!dead(*_c)) {
            drain(*_c);
            if (_c->sendBuf < SND_BUF || simrtos::nowUs() - t0 >= 1000000) break;
            simrtos::sleepUs(5000);
            rested();
        }
        tries--;
        if (dead(*_c) || simrtos::nowUs() >= _c->closeUs) { stop(); break; }   // send() fails
        if (_c->sendBuf >= SND_BUF) continue;
        const size_t k = std::min(n - sent, SND_BUF - _c->sendBuf);
        if (!gone(*_c)) {
            _c->out.append((const char *)buf + sent, k);
            if (_c->out.size() >= _c->goneAfterOut) _c->goneUs = simrtos::nowUs();
        }
        _c->sendBuf += k;
        sent += k;
        if (sent >= n) break;
        tries = 10;
    }
    return sent;
}

void WiFiClient::flush() {                       // drops what one read of the socket gives
    if (_c && arrived(*_c, _c->seg)) { _c->seg++; _c->pos = 0; }
}

int WiFiClient::setOption(int option, int *value) {
    if (!_c) return -1;
    if (option == TCP_KEEPIDLE)  _c->keepIdleS  = *value;
    if (option == TCP_KEEPINTVL) _c->keepIntvlS = *value;
    if (option == TCP_KEEPCNT)   _c->keepCnt    = *value;
    return 0;
}

int recv(int fd, void *mem, size_t len, int flags) {
    const auto it = s_byFd.find(fd);
    const std::shared_ptr<HttpConn> c = it == s_byFd.end() ? nullptr : it->second.lock();
    if (!c || !(flags & MSG_PEEK) || !(flags & MSG_DONTWAIT)) {
        simLog('E', "SIM-BUG: recv() other than a look at what has arrived");
        return -1;
    }
    if (!arrived(*c, c->seg)) return -1;         // EWOULDBLOCK, or the connection's end
    const std::string &b = c->segs[c->seg].bytes;
    const size_t n = std::min(len, b.size() - c->pos);
    std::memcpy(mem, b.data() + c->pos, n);
    return (int)n;
}

/* ─────────────────────────── the web server ──────────────────────────── */

static std::string lower(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
static std::string trimmed(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
static std::string urlDecode(const std::string &t) {
    std::string d;
    for (size_t i = 0; i < t.size();) {
        const char c = t[i++];
        if (c == '%' && i + 1 < t.size()) {
            const char hex[3] = {t[i], t[i + 1], 0};
            d += (char)std::strtol(hex, nullptr, 16);
            i += 2;
        } else d += c == '+' ? ' ' : c;
    }
    return d;
}

void WebServer::handleClient() {
    if (_currentStatus == HC_NONE) {
        _currentClient = _server.available();
        // The library waits a millisecond here when there is nobody; left out,
        // so that a run without a phone is timed as it always was.
        if (!_currentClient) return;
        _currentStatus = HC_WAIT_READ;
        _statusChange = millis();
    }
    bool keep = false;
    if (_currentClient.connected()) {
        if (_currentClient.available()) {
            s_spinUs = 0;
            if (parseRequest()) {
                _currentClient.setTimeout(HTTP_MAX_SEND_WAIT / 1000);
                _contentLength = LEN_NOT_SET;
                _responseHeaders.clear();
                if (_route) _route->fn();
                else if (_notFound) _notFound();
            }
            rested();
        } else if (millis() - _statusChange <= HTTP_MAX_DATA_WAIT) keep = true;
    }
    if (!keep) {
        _currentClient = WiFiClient();
        _currentStatus = HC_NONE;
        _currentUpload.reset();
        _currentRaw.reset();
    }
}

bool WebServer::parseRequest() {
    WiFiClient &c = _currentClient;
    std::string req = c.readStringUntil('\r').c_str();
    c.readStringUntil('\n');
    _headers.clear();
    const size_t a = req.find(' ');
    const size_t b = a == std::string::npos ? a : req.find(' ', a + 1);
    if (b == std::string::npos) { simLog('D', "Invalid request: %.60s", req.c_str()); return false; }
    const std::string m = req.substr(0, a);
    std::string url = req.substr(a + 1, b - a - 1), search;
    const size_t q = url.find('?');
    if (q != std::string::npos) { search = url.substr(q + 1); url.resize(q); }
    static const struct { const char *name; HTTPMethod m; } METHODS[] =
        {{"DELETE", HTTP_DELETE}, {"GET", HTTP_GET}, {"HEAD", HTTP_HEAD}, {"POST", HTTP_POST}, {"PUT", HTTP_PUT}};
    HTTPMethod method = HTTP_ANY;
    for (const auto &k : METHODS) if (m == k.name) method = k.m;
    if (method == HTTP_ANY) { simLog('D', "Unknown HTTP Method: %.20s", m.c_str()); return false; }
    _route = nullptr;
    for (const Route &r : _routes) if (r.method == method && r.uri == url) { _route = &r; break; }

    size_t length = 0;
    std::string boundary;
    bool form = false, encoded = false;
    for (;;) {
        req = c.readStringUntil('\r').c_str();
        c.readStringUntil('\n');
        if (req.empty()) break;
        const size_t d = req.find(':');
        if (d == std::string::npos) break;
        const std::string name = lower(req.substr(0, d)), value = trimmed(req.substr(d + 1));
        for (const std::string &w : _wanted) if (lower(w) == name) _headers.push_back({name, value});
        if (name == "content-type") {
            encoded = value.rfind("application/x-www-form-urlencoded", 0) == 0;
            form = value.rfind("multipart/", 0) == 0;
            const size_t e = value.find('=');
            if (form) boundary = value.substr(e + 1);           // no '=': the whole of it, as the library does
        } else if (name == "content-length") length = (size_t)std::max(0l, std::strtol(value.c_str(), nullptr, 10));
    }
    if (method != HTTP_POST && method != HTTP_PUT && method != HTTP_DELETE) { parseArguments(search); c.flush(); return true; }

    if (!form && _route && _route->ufn) {
        _currentRaw = std::make_unique<HTTPRaw>();
        HTTPRaw &r = *_currentRaw;
        r.status = RAW_START;
        r.totalSize = r.currentSize = 0;
        _route->ufn();
        r.status = RAW_WRITE;
        while (r.totalSize < length) {
            r.currentSize = c.readBytes(r.buf, HTTP_RAW_BUFLEN);
            r.totalSize += r.currentSize;
            if (!r.currentSize) { r.status = RAW_ABORTED; _route->ufn(); return false; }
            _route->ufn();
        }
        r.status = RAW_END;
        _route->ufn();
    } else if (!form) {
        std::string body;
        while (body.size() < length) {                         // readBytesWithTimeout: 5 s, a millisecond at a time
            int tries = HTTP_MAX_POST_WAIT;
            while (!c.available() && tries-- > 0) { simrtos::sleepUs(1000); rested(); }
            if (!c.available()) return false;
            for (int k = c.available(); k > 0 && body.size() < length; k--) body += (char)c.read();
        }
        if (encoded) parseArguments(search.empty() ? body : search + "&" + body);
        else {
            parseArguments(search);
            if (length) _args.push_back({"plain", body});
        }
    } else {
        parseArguments(search);
        if (!parseForm(boundary)) return false;
    }
    c.flush();
    return true;
}

void WebServer::parseArguments(const std::string &q) {
    _args.clear();
    for (size_t at = 0; at < q.size();) {
        size_t end = q.find('&', at);
        if (end == std::string::npos) end = q.size();
        const size_t eq = q.find('=', at);
        if (eq != std::string::npos && eq < end)
            _args.push_back({urlDecode(q.substr(at, eq - at)), urlDecode(q.substr(eq + 1, end - eq - 1))});
        at = end + 1;
    }
}

void WebServer::uploadWriteByte(uint8_t b) {
    HTTPUpload &u = *_currentUpload;
    if (u.currentSize == HTTP_UPLOAD_BUFLEN) {
        if (_route && _route->ufn) _route->ufn();
        u.totalSize += u.currentSize;
        u.currentSize = 0;
    }
    u.buf[u.currentSize++] = b;
}

int WebServer::uploadReadByte() {
    int r = _currentClient.read();
    if (r < 0) {
        while (!_currentClient.available() && _currentClient.connected()) { simrtos::sleepUs(2000); rested(); }
        r = _currentClient.read();
    }
    return r;
}

bool WebServer::parseForm(const std::string &boundary) {
    WiFiClient &c = _currentClient;
    std::string line;
    for (int k = 0; k < 3 && line.empty(); k++) line = c.readStringUntil('\r').c_str();
    c.readStringUntil('\n');
    if (line != "--" + boundary) return false;
    // The library's loop has no way out when the rest never comes: it would
    // spin until the watchdog.
    const int bites = httpWdtBites;
    while (httpWdtBites == bites) {
        line = c.readStringUntil('\r').c_str();
        c.readStringUntil('\n');
        if (lower(line).rfind("content-disposition", 0) != 0) continue;
        const bool file = line.find("filename=") != std::string::npos;
        line = c.readStringUntil('\r').c_str();
        c.readStringUntil('\n');
        if (lower(line).rfind("content-type", 0) == 0) { c.readStringUntil('\r'); c.readStringUntil('\n'); }
        if (!file) {                                           // a text field: read over
            while (httpWdtBites == bites) {
                line = c.readStringUntil('\r').c_str();
                c.readStringUntil('\n');
                if (line.rfind("--" + boundary, 0) == 0) break;
            }
            if (line == "--" + boundary + "--") return true;
            continue;
        }
        _currentUpload = std::make_unique<HTTPUpload>();
        HTTPUpload &u = *_currentUpload;
        u.status = UPLOAD_FILE_START;
        u.totalSize = u.currentSize = 0;
        if (_route && _route->ufn) _route->ufn();
        u.status = UPLOAD_FILE_WRITE;
        const std::string mark = "\r\n--" + boundary;
        size_t at = 0;
        while (at < mark.size()) {
            const int in = uploadReadByte();
            if (in < 0) {
                u.status = UPLOAD_FILE_ABORTED;
                if (_route && _route->ufn) _route->ufn();
                return false;
            }
            if ((char)in == mark[at]) { at++; continue; }
            for (size_t i = 0; i < at; i++) uploadWriteByte((uint8_t)mark[i]);
            at = (char)in == mark[0] ? 1 : 0;
            if (!at) uploadWriteByte((uint8_t)in);
        }
        if (_route && _route->ufn) _route->ufn();
        u.totalSize += u.currentSize;
        u.status = UPLOAD_FILE_END;
        if (_route && _route->ufn) _route->ufn();
        if (!c.connected()) {
            u.status = UPLOAD_FILE_ABORTED;
            if (_route && _route->ufn) _route->ufn();
            return false;
        }
        line = c.readStringUntil('\r').c_str();
        c.readStringUntil('\n');
        if (line == "--") return true;
    }
    return false;
}

String WebServer::arg(const char *name) {
    for (const auto &a : _args) if (a.first == name) return String(a.second);
    return String();
}
bool WebServer::hasArg(const char *name) {
    for (const auto &a : _args) if (a.first == name) return true;
    return false;
}
String WebServer::header(const char *name) {
    const std::string n = lower(name);
    for (const auto &h : _headers) if (h.first == n) return String(h.second);
    return String();
}

void WebServer::sendHeader(const char *name, const String &value, bool first) {
    const std::string line = std::string(name) + ": " + value.c_str() + "\r\n";
    _responseHeaders = first ? line + _responseHeaders : _responseHeaders + line;
}
void WebServer::send(int code, const char *type, const String &content) {
    send_P(code, type, content.c_str(), content.length());
}
void WebServer::send_P(int code, const char *type, const char *content, size_t n) {
    write("HTTP/1.1 " + std::to_string(code) + " X\r\nContent-Type: " + type + "\r\n" + _responseHeaders +
          "Content-Length: " + std::to_string(_contentLength == LEN_NOT_SET ? n : _contentLength) +
          "\r\nConnection: close\r\n\r\n");
    _responseHeaders.clear();
    if (n) _currentClient.write((const uint8_t *)content, n);
}
