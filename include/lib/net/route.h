#ifndef LIB_NET_ROUTE_H
#define LIB_NET_ROUTE_H

#include "../../types.h"
#include "../sys/socket.h"

/*
 * Routes: ioctl(SIOCADDRT / SIOCDELRT) on an AF_INET socket (Linux layout).
 * Default route: rt_dst 0.0.0.0, rt_genmask 0.0.0.0, rt_gateway, RTF_GATEWAY.
 * The table: /proc/net/route
 */
struct rtentry {
    unsigned long rt_pad1;
    struct sockaddr rt_dst;
    struct sockaddr rt_gateway;
    struct sockaddr rt_genmask;
    unsigned short rt_flags;
    short rt_pad2;
    unsigned long rt_pad3;
    void *rt_pad4;
    short rt_metric;
    char *rt_dev;                   // interface name, NULL: chosen by the gateway
    unsigned long rt_mtu;
    unsigned long rt_window;
    unsigned short rt_irtt;
};

#define RTF_UP          0x0001
#define RTF_GATEWAY     0x0002
#define RTF_HOST        0x0004

#endif
