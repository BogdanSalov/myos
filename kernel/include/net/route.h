#ifndef NET_ROUTE_H
#define NET_ROUTE_H

#include <types.h>
#include <net/netbuf.h>
#include <net/netdev.h>
#include <fs/textbuf.h>

/*
 * IPv4 routing table (kernel/net/ipv4/route.c): longest prefix first, then the
 * lowest metric; only routes whose interface is up count. Each interface
 * address adds its subnet route (proto kernel); the default route and others
 * come from gw= on the command line or SIOCADDRT (route add).
 * Local addresses always go through lo.
 */
enum { RTN_UNICAST, RTN_LOCAL, RTN_BROADCAST };

typedef struct rtable {
    netdev_t *dev;              // the outgoing interface
    be32 next_hop;              // the gateway, or the destination itself
    be32 src;                   // preferred source address
    int type;                   // RTN_*
} rtable_t;

#define RT_PROTO_KERNEL 2       // from an interface address
#define RT_PROTO_STATIC 4       // added by hand (or gw=)

// 0, or -ENETUNREACH (no route) / -EADDRNOTAVAIL (saddr is not ours)
int ip_route_output(be32 daddr, be32 saddr, rtable_t *rt);
/*
 * The same, only out of oif (SO_BINDTODEVICE; NULL: any). 255.255.255.255
 * goes out of oif even before it has an address (source 0.0.0.0: DHCP)
 */
int ip_route_output_dev(be32 daddr, be32 saddr, netdev_t *oif, rtable_t *rt);
int ip_route_add(be32 dst, be32 mask, be32 gw, netdev_t *dev, int metric, int proto);
int ip_route_del(be32 dst, be32 mask, be32 gw, netdev_t *dev);
void ip_route_flush_dev(netdev_t *dev, int proto);

// A copy of the table (at most max routes): how many were written
#define IP_ROUTE_MAX 32
typedef struct ip_route_info {
    be32 dst, mask, gw;         // gw 0: on the link
    netdev_t *dev;
    int metric;
    int proto;                  // RT_PROTO_*
} ip_route_info_t;
int ip_route_dump(ip_route_info_t *out, int max);
int ip_route_ioctl(uint64_t req, void *uarg);   // SIOCADDRT/SIOCDELRT, -ENOIOCTLCMD otherwise
void ip_route_text(textbuf_t *t);              // /proc/net/route

#endif
