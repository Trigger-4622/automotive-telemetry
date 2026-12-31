/**
 * @file sim_net.cpp
 * @brief lwIP's sockets for the phone link (PhoneLink.cpp): the phones a
 *        scenario connects (sim::Phone), or, with sim::netReal, whoever
 *        connects to this computer (phone_live.py). And the HMAC and the
 *        random numbers it asks for.
 *
 * As the portal's sockets (sim_http.cpp): a send buffer of 5760 bytes that
 * empties at the phone's pace, and a phone out of range that looks connected
 * until TCP's keep-alive gives up on it.
 */
#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>

#include "Arduino.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "sim.h"

namespace sim {
std::deque<Datagram> udpSent;
bool netReal = false;
int  netSockets = 0;

static constexpr size_t SND_BUF = 5760;
struct Sock {
    enum Kind { TCP, LISTEN, UDP, LINE } kind = TCP;
    std::shared_ptr<Phone> phone;
    int keepS = 7200 + 9 * 75, idle = 7200, every = 75, times = 9;
    int real = -1;
};
static std::map<int, Sock> s_socks;
static int s_nextFd = 60;
static std::deque<std::shared_ptr<Phone>> s_waiting;
static std::deque<Datagram> s_udpIn;
static simrtos::Waitable s_news;

void phoneConnect(std::shared_ptr<Phone> p) { s_waiting.push_back(std::move(p)); simrtos::notify(&s_news); }
void Phone::send(const std::string &bytes, uint64_t inUs) {
    in.push_back({simrtos::nowUs() + inUs, bytes});
    simrtos::notify(&s_news);
}
void Phone::close() { closeUs = simrtos::nowUs(); simrtos::notify(&s_news); }
void phoneAsksTime(uint32_t ip, const std::string &bytes, uint64_t inUs) {
    s_udpIn.push_back({simrtos::nowUs() + inUs, ip, 40000, bytes});
    simrtos::notify(&s_news);
}

static bool gone(const Phone &p) { return simrtos::nowUs() >= p.goneUs; }
static bool dead(const Sock &s) {
    return s.phone && gone(*s.phone) && simrtos::nowUs() - s.phone->goneUs > (uint64_t)s.keepS * 1000000;
}
static bool arrived(const Phone &p) { return !p.in.empty() && p.in.front().atUs <= simrtos::nowUs() && p.in.front().atUs < p.goneUs; }
static bool hasRead(const Sock &s) {
    if (s.kind == Sock::LISTEN) return !s_waiting.empty();
    if (s.kind == Sock::UDP) return !s_udpIn.empty() && s_udpIn.front().atUs <= simrtos::nowUs();
    return s.kind == Sock::LINE && (arrived(*s.phone) || simrtos::nowUs() >= s.phone->closeUs || dead(s));
}
/** When something next comes by itself. */
static uint64_t nextUs() {
    uint64_t t = UINT64_MAX;
    if (!s_udpIn.empty()) t = std::min(t, s_udpIn.front().atUs);
    for (const auto &[fd, s] : s_socks) {
        if (s.kind != Sock::LINE) continue;
        if (!s.phone->in.empty()) t = std::min(t, s.phone->in.front().atUs);
        t = std::min(t, s.phone->closeUs);
    }
    return t;
}
static void drain(Phone &p) {
    const uint64_t now = simrtos::nowUs();
    if (gone(p)) return;
    if (p.outBytesPerS <= 0) { p.sendBuf = 0; return; }
    const uint64_t took = (uint64_t)((now - p.drainUs) / 1e6 * p.outBytesPerS);
    if (!took) return;
    p.sendBuf -= (size_t)std::min<uint64_t>(took, p.sendBuf);
    p.drainUs = now;
}
}  // namespace sim

using namespace sim;

int lwip_socket(int, int type, int) {
    const int fd = s_nextFd++;
    Sock s;
    s.kind = type == SOCK_DGRAM ? Sock::UDP : Sock::TCP;
    if (netReal && (s.real = netreal::open(type == SOCK_DGRAM)) < 0) return -1;
    s_socks[fd] = s;
    netSockets++;
    return fd;
}
int lwip_bind(int fd, const struct sockaddr *a, socklen_t) {
    const uint16_t port = lwip_htons(((const struct sockaddr_in *)(const void *)a)->sin_port);
    return netReal ? netreal::bind(s_socks.at(fd).real, port) : 0;
}
int lwip_listen(int fd, int) {
    s_socks.at(fd).kind = Sock::LISTEN;
    return netReal ? netreal::listen(s_socks.at(fd).real) : 0;
}
int lwip_accept(int fd, struct sockaddr *a, socklen_t *) {
    struct sockaddr_in *in = (struct sockaddr_in *)(void *)a;
    Sock s;
    s.kind = Sock::LINE;
    if (netReal) {
        uint32_t ip = 0;
        s.real = netreal::accept(s_socks.at(fd).real, ip);
        if (s.real < 0) { errno = EWOULDBLOCK; return -1; }
        in->sin_addr.s_addr = ip;
    } else {
        if (s_waiting.empty()) { errno = EWOULDBLOCK; return -1; }
        s.phone = s_waiting.front();
        s_waiting.pop_front();
        s.phone->accepted = true;
        s.phone->drainUs = simrtos::nowUs();
        in->sin_addr.s_addr = s.phone->ip;
    }
    const int nfd = s_nextFd++;
    s_socks[nfd] = s;
    netSockets++;
    return nfd;
}
int lwip_setsockopt(int fd, int level, int name, const void *v, socklen_t) {
    Sock &s = s_socks.at(fd);
    if (level != IPPROTO_TCP) return 0;
    const int x = *(const int *)v;
    if (name == TCP_KEEPIDLE) s.idle = x;
    if (name == TCP_KEEPINTVL) s.every = x;
    if (name == TCP_KEEPCNT) s.times = x;
    s.keepS = s.idle + s.every * s.times;
    return 0;
}
int lwip_send(int fd, const void *p, size_t n, int) {
    Sock &s = s_socks.at(fd);
    if (netReal) return netreal::send(s.real, p, n);
    Phone &ph = *s.phone;
    if (dead(s) || simrtos::nowUs() >= ph.closeUs) { errno = ECONNABORTED; return -1; }
    drain(ph);
    const size_t k = std::min(n, SND_BUF - ph.sendBuf);
    if (!k) { errno = EWOULDBLOCK; return -1; }
    ph.sendBuf += k;
    if (!gone(ph)) ph.out.append((const char *)p, k);
    return (int)k;
}
int lwip_recv(int fd, void *p, size_t n, int) {
    Sock &s = s_socks.at(fd);
    if (netReal) return netreal::recv(s.real, p, n);
    Phone &ph = *s.phone;
    if (dead(s)) { errno = ECONNABORTED; return -1; }
    if (!arrived(ph)) {
        if (simrtos::nowUs() >= ph.closeUs) return 0;
        errno = EWOULDBLOCK;
        return -1;
    }
    std::string &b = ph.in.front().bytes;
    const size_t k = std::min(n, b.size());
    std::memcpy(p, b.data(), k);
    b.erase(0, k);
    if (b.empty()) ph.in.pop_front();
    return (int)k;
}
int lwip_recvfrom(int fd, void *p, size_t n, int, struct sockaddr *a, socklen_t *) {
    struct sockaddr_in *in = (struct sockaddr_in *)(void *)a;
    if (netReal) return netreal::recvFrom(s_socks.at(fd).real, p, n, in->sin_addr.s_addr, in->sin_port);
    if (!hasRead(s_socks.at(fd))) { errno = EWOULDBLOCK; return -1; }
    const Datagram d = s_udpIn.front();
    s_udpIn.pop_front();
    in->sin_addr.s_addr = d.ip;
    in->sin_port = d.port;
    const size_t k = std::min(n, d.bytes.size());                 // the rest of a datagram is lost
    std::memcpy(p, d.bytes.data(), k);
    return (int)k;
}
int lwip_sendto(int fd, const void *p, size_t n, int, const struct sockaddr *a, socklen_t) {
    const struct sockaddr_in *to = (const struct sockaddr_in *)(const void *)a;
    if (netReal) return netreal::sendTo(s_socks.at(fd).real, p, n, to->sin_addr.s_addr, to->sin_port);
    udpSent.push_back({simrtos::nowUs(), to->sin_addr.s_addr, to->sin_port, std::string((const char *)p, n)});
    return (int)n;
}
int lwip_close(int fd) {
    const auto it = s_socks.find(fd);
    if (it == s_socks.end()) { simLog('E', "SIM-BUG: a socket closed twice"); return -1; }
    if (it->second.phone) { it->second.phone->closed = true; it->second.phone->closedUs = simrtos::nowUs(); }
    if (netReal) netreal::close(it->second.real);
    s_socks.erase(it);
    netSockets--;
    return 0;
}
int lwip_select(int top, fd_set *in, fd_set *, fd_set *, struct timeval *t) {
    const uint64_t until = simrtos::nowUs() + (uint64_t)t->tv_sec * 1000000 + (uint64_t)t->tv_usec;
    const fd_set asked = *in;
    for (;;) {
        int n = 0;
        FD_ZERO(in);
        for (const auto &[fd, s] : s_socks) {
            if (fd >= top || !FD_ISSET(fd, &asked)) continue;
            if (netReal ? netreal::readable(s.real) : hasRead(s)) { FD_SET(fd, in); n++; }
        }
        const uint64_t now = simrtos::nowUs();
        if (n || now >= until) return n;
        uint64_t wait = until - now;
        const uint64_t next = netReal ? now + 2000 : nextUs();
        if (next > now) wait = std::min(wait, next - now);
        simrtos::block(&s_news, wait);
    }
}

/* ───────────────────────── random numbers, the HMAC ───────────────────────── */

uint32_t esp_random() {
    static uint64_t x = 0x9E3779B97F4A7C15ull;
    if (netReal) x ^= (uint64_t)std::time(nullptr);
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return (uint32_t)(x >> 16);
}
void esp_fill_random(void *p, size_t n) { for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)esp_random(); }

namespace {
struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string all;
    static uint32_t rot(uint32_t x, int n) { return x >> n | x << (32 - n); }
    void block(const uint8_t *b) {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | b[4 * i + 1] << 16 | b[4 * i + 2] << 8 | b[4 * i + 3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + (rot(w[i - 15], 7) ^ rot(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] +
                   (rot(w[i - 2], 17) ^ rot(w[i - 2], 19) ^ w[i - 2] >> 10);
        std::memcpy(v, h, sizeof v);
        for (int i = 0; i < 64; i++) {
            const uint32_t a = v[7] + (rot(v[4], 6) ^ rot(v[4], 11) ^ rot(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            const uint32_t c = (rot(v[0], 2) ^ rot(v[0], 13) ^ rot(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            for (int k = 7; k > 0; k--) v[k] = v[k - 1];
            v[4] += a;
            v[0] = a + c;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    }
    std::string done() {
        const uint64_t bits = all.size() * 8;
        all += (char)0x80;
        while (all.size() % 64 != 56) all += '\0';
        for (int i = 7; i >= 0; i--) all += (char)(bits >> 8 * i);
        for (size_t i = 0; i < all.size(); i += 64) block((const uint8_t *)all.data() + i);
        std::string out;
        for (uint32_t x : h) for (int i = 3; i >= 0; i--) out += (char)(x >> 8 * i);
        return out;
    }
};
}  // namespace

std::string sim::hmacSha256(const std::string &key, const std::string &text) {
    std::string in(64, 0x36), out(64, 0x5c);
    Sha256 k;
    k.all = key;
    const std::string kk = key.size() > 64 ? k.done() : key;
    for (size_t i = 0; i < kk.size(); i++) { in[i] ^= kk[i]; out[i] ^= kk[i]; }
    Sha256 a, b;
    a.all = in + text;
    b.all = out + a.done();
    return b.done();
}
struct mbedtls_md_info_t { int type; };
const mbedtls_md_info_t *mbedtls_md_info_from_type(mbedtls_md_type_t type) {
    static const mbedtls_md_info_t sha = {6};
    return type == MBEDTLS_MD_SHA256 ? &sha : nullptr;
}
int mbedtls_md_hmac(const mbedtls_md_info_t *, const unsigned char *key, size_t kn, const unsigned char *in, size_t n, unsigned char *out) {
    const std::string h = sim::hmacSha256(std::string((const char *)key, kn), std::string((const char *)in, n));
    std::memcpy(out, h.data(), 32);
    return 0;
}
