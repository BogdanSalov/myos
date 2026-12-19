#ifndef NET_NETCTL_H
#define NET_NETCTL_H

#include <types.h>

/*
 * Network control channels (kernel/net/netctl.c, messages in
 * shared/net/netctl.h): the handle API of the stack for netd.
 */
void netctl_init();
// System call: net_connect(NETCTL_CONNECT_CONTROL / EVENTS, 0, int32_t *out)
uint64_t sys_net_connect(uint64_t kind, uint64_t flags, uint64_t out);

#endif
