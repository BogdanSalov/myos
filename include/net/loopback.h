#ifndef NET_LOOPBACK_H
#define NET_LOOPBACK_H

#include <net/netdev.h>

void loopback_init();           // registers "lo" (down: inet_init gives it 127.0.0.1/8 and brings it up)
netdev_t *loopback_dev();

#endif
