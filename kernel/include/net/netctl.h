#ifndef NET_NETCTL_H
#define NET_NETCTL_H

#include <types.h>
#include <net/ip.h>
#include <shared/net/netctl.h>
#include <shared/string.h>

/*
 * Network control channels (kernel/net/netctl.c, messages in
 * shared/net/netctl.h): the handle API of the stack for netd.
 */
void netctl_init();
// An IPv4 address in its messages, and back
static inline void netctl_ip4(netctl_ip_t *ip, be32 addr, int prefix) {
    memset(ip, 0, sizeof(*ip));
    ip->family = NETCTL_AF_INET;
    ip->prefix_len = (uint8_t) prefix;
    memcpy(ip->addr, &addr, 4);
}

static inline be32 netctl_ip4_addr(const netctl_ip_t *ip) {
    be32 addr;
    memcpy(&addr, ip->addr, 4);
    return addr;
}

// System call: net_connect(NETCTL_CONNECT_CONTROL / EVENTS, 0, int32_t *out)
uint64_t sys_net_connect(uint64_t kind, uint64_t flags, uint64_t out);

#endif
