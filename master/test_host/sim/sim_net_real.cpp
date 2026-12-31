/** @file sim_net_real.cpp — this computer's own sockets for sim_net.cpp
 *  (phone_live.py): apart, because their names are lwIP's. */
#include <cstddef>
#include <cstdint>

namespace sim::netreal {
int  open(bool udp);
int  bind(int fd, uint16_t port);
int  listen(int fd);
int  accept(int fd, uint32_t &ip);
bool readable(int fd);
int  send(int fd, const void *p, size_t n);
int  recv(int fd, void *p, size_t n);
int  recvFrom(int fd, void *p, size_t n, uint32_t &ip, uint16_t &port);
int  sendTo(int fd, const void *p, size_t n, uint32_t ip, uint16_t port);
void close(int fd);
}

#ifndef _WIN32
#include <arpa/inet.h>
#include <cstdlib>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace sim::netreal {
int open(bool udp) { return ::socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0); }
int bind(int fd, uint16_t port) {
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(std::getenv("PHONE_ANYWHERE") ? INADDR_ANY : INADDR_LOOPBACK);
    return ::bind(fd, (const sockaddr *)&a, sizeof a);
}
int listen(int fd) { return ::listen(fd, 2); }
int accept(int fd, uint32_t &ip) {
    if (!readable(fd)) return -1;
    sockaddr_in a{};
    socklen_t len = sizeof a;
    const int n = ::accept(fd, (sockaddr *)&a, &len), one = 1;
    if (n >= 0) ::setsockopt(n, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    ip = a.sin_addr.s_addr;
    return n;
}
bool readable(int fd) { pollfd p{fd, POLLIN, 0}; return ::poll(&p, 1, 0) > 0; }
int send(int fd, const void *p, size_t n) { return (int)::send(fd, p, n, MSG_DONTWAIT | MSG_NOSIGNAL); }
int recv(int fd, void *p, size_t n) { return (int)::recv(fd, p, n, MSG_DONTWAIT); }
int recvFrom(int fd, void *p, size_t n, uint32_t &ip, uint16_t &port) {
    sockaddr_in a{};
    socklen_t len = sizeof a;
    const int k = (int)::recvfrom(fd, p, n, MSG_DONTWAIT, (sockaddr *)&a, &len);
    ip = a.sin_addr.s_addr;
    port = a.sin_port;
    return k;
}
int sendTo(int fd, const void *p, size_t n, uint32_t ip, uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port = port;
    return (int)::sendto(fd, p, n, MSG_DONTWAIT, (const sockaddr *)&a, sizeof a);
}
void close(int fd) { ::close(fd); }
}
#else
namespace sim::netreal {
int  open(bool) { return -1; }
int  bind(int, uint16_t) { return -1; }
int  listen(int) { return -1; }
int  accept(int, uint32_t &) { return -1; }
bool readable(int) { return false; }
int  send(int, const void *, size_t) { return -1; }
int  recv(int, void *, size_t) { return -1; }
int  recvFrom(int, void *, size_t, uint32_t &, uint16_t &) { return -1; }
int  sendTo(int, const void *, size_t, uint32_t, uint16_t) { return -1; }
void close(int) {}
}
#endif
