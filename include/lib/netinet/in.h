#ifndef NETINET_IN_H
#define NETINET_IN_H

#include "../../types.h"
#include "../sys/socket.h"

/*
 * IPv4 addresses and ports (shared with the kernel). Addresses and ports in
 * the structures are in network byte order (big endian): htons/htonl
 *
 *   struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(7) };
 *   inet_pton(AF_INET, "192.168.56.1", &a.sin_addr);     // <arpa/inet.h>
 */
typedef uint32_t in_addr_t;
typedef uint16_t in_port_t;

struct in_addr {
    in_addr_t s_addr;
};

struct sockaddr_in {
    sa_family_t sin_family;         // AF_INET
    in_port_t sin_port;
    struct in_addr sin_addr;
    unsigned char sin_zero[8];
};

#define IPPROTO_IP      0
#define IPPROTO_ICMP    1
#define IPPROTO_TCP     6
#define IPPROTO_UDP     17

#define INADDR_ANY          ((in_addr_t) 0x00000000)
#define INADDR_BROADCAST    ((in_addr_t) 0xFFFFFFFF)
#define INADDR_LOOPBACK     ((in_addr_t) 0x7F000001)    // host order: htonl(INADDR_LOOPBACK)
#define INET_ADDRSTRLEN     16

// setsockopt level IPPROTO_IP
#define IP_TTL          2

static inline uint16_t __bswap16(uint16_t v) {
    return (uint16_t) ((v >> 8) | (v << 8));
}

static inline uint32_t __bswap32(uint32_t v) {
    return ((v & 0x000000FFU) << 24) | ((v & 0x0000FF00U) << 8) |
           ((v & 0x00FF0000U) >> 8) | ((v & 0xFF000000U) >> 24);
}

#define htons(x) __bswap16((uint16_t) (x))
#define ntohs(x) __bswap16((uint16_t) (x))
#define htonl(x) __bswap32((uint32_t) (x))
#define ntohl(x) __bswap32((uint32_t) (x))

#endif
