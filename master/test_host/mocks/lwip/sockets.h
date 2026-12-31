/** @file sockets.h — host mock: lwIP's sockets, what the portal and the phone
 *  link (PhoneLink.cpp) use of them. sim_net.cpp has the other end. */
#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <sys/time.h>
#if __has_include(<sys/select.h>)
#include <sys/select.h>
#else
struct fd_set { uint32_t bits[8]; };
#define FD_ZERO(s)     (*(s) = {})
#define FD_SET(n, s)   ((s)->bits[(n) / 32] |= 1u << ((n) % 32))
#define FD_ISSET(n, s) ((s)->bits[(n) / 32] >> ((n) % 32) & 1)
#endif

#define TCP_NODELAY   0x01
#define TCP_KEEPIDLE  0x03
#define TCP_KEEPINTVL 0x04
#define TCP_KEEPCNT   0x05
#define MSG_PEEK      0x01
#define MSG_DONTWAIT  0x08
#define AF_INET       2
#define SOCK_STREAM   1
#define SOCK_DGRAM    2
#define SOL_SOCKET    0xfff
#define SO_REUSEADDR  0x0004
#define SO_KEEPALIVE  0x0008
#define IPPROTO_TCP   6

typedef unsigned int socklen_t;
struct in_addr { uint32_t s_addr; };
struct sockaddr { uint8_t sa_len, sa_family; char sa_data[14]; };
struct sockaddr_in { uint8_t sin_len, sin_family; uint16_t sin_port; struct in_addr sin_addr; char sin_zero[8]; };

/** MSG_PEEK looks at the first segment that has not been read, no further
 *  (lwIP's lwip_recv_tcp: "do we need to support peeking more than one pbuf?"). */
int recv(int fd, void *mem, size_t len, int flags);

inline uint16_t lwip_htons(uint16_t v) { return (uint16_t)(v << 8 | v >> 8); }
int lwip_socket(int domain, int type, int protocol);
int lwip_bind(int fd, const struct sockaddr *a, socklen_t len);
int lwip_listen(int fd, int backlog);
int lwip_accept(int fd, struct sockaddr *a, socklen_t *len);
int lwip_setsockopt(int fd, int level, int name, const void *v, socklen_t len);
int lwip_send(int fd, const void *p, size_t n, int flags);
int lwip_recv(int fd, void *p, size_t n, int flags);
int lwip_sendto(int fd, const void *p, size_t n, int flags, const struct sockaddr *a, socklen_t len);
int lwip_recvfrom(int fd, void *p, size_t n, int flags, struct sockaddr *a, socklen_t *len);
int lwip_close(int fd);
int lwip_select(int top, fd_set *in, fd_set *out, fd_set *err, struct timeval *t);
