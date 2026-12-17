#ifndef ARPA_INET_H
#define ARPA_INET_H

#include <netinet/in.h>

/*
 * Text <-> IPv4 address (lib/libc/inet.c). Only dotted decimal "a.b.c.d"
 * (no host names: there is no DNS)
 */
#ifndef __MYOS_KERNEL__
int inet_pton(int af, const char *src, void *dst);     // 1 ok, 0 not an address
const char *inet_ntop(int af, const void *src, char *dst, socklen_t size);
int inet_aton(const char *s, struct in_addr *out);     // 1 ok
in_addr_t inet_addr(const char *s);                    // INADDR_NONE if bad
char *inet_ntoa(struct in_addr a);                     // static buffer
#endif

#define INADDR_NONE ((in_addr_t) 0xFFFFFFFF)

#endif
