/** @file sockets.h — host mock: lwIP's sockets, what the portal uses of them. */
#pragma once
#include <cstddef>

#define TCP_KEEPIDLE  0x03
#define TCP_KEEPINTVL 0x04
#define TCP_KEEPCNT   0x05
#define MSG_PEEK      0x01
#define MSG_DONTWAIT  0x08

/** MSG_PEEK looks at the first segment that has not been read, no further
 *  (lwIP's lwip_recv_tcp: "do we need to support peeking more than one pbuf?"). */
int recv(int fd, void *mem, size_t len, int flags);
