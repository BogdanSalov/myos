#ifndef NET_DEVINET_H
#define NET_DEVINET_H

#include <types.h>
#include <net/netbuf.h>
#include <net/netdev.h>

/*
 * IPv4 addresses of the interfaces (kernel/net/ipv4/devinet.c): one address per
 * interface (with its netmask and broadcast), in dev->ip_ptr. Setting one
 * replaces the subnet route and announces it (gratuitous ARP).
 */
typedef struct in_ifaddr {
    be32 addr, mask, broadcast;     // addr 0: none
} in_ifaddr_t;

void devinet_init();
int inet_set_addr(netdev_t *dev, be32 addr, be32 mask);
int inet_get_addr(netdev_t *dev, in_ifaddr_t *out);  // 0, -1 without an address
be32 inet_dev_addr(netdev_t *dev);                   // 0 without one
/*
 * What daddr is for this host: RTN_LOCAL (one of our addresses, 127/8),
 * RTN_BROADCAST (255.255.255.255 or a subnet broadcast), else RTN_UNICAST
 */
int inet_addr_type(be32 addr);
netdev_t *inet_dev_of_addr(be32 addr);              // the interface that has it
int devinet_ioctl(uint64_t req, void *uarg);        // SIOC[GS]IFADDR, NETMASK, BRDADDR
be32 inet_make_mask(int prefix);
int inet_mask_len(be32 mask);

#endif
