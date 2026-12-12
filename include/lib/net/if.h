#ifndef LIB_NET_IF_H
#define LIB_NET_IF_H

#include "../../types.h"
#include "../sys/socket.h"

/*
 * Network interfaces: ioctl on any socket with a struct ifreq (Linux numbers
 * and layout), e.g. ifconfig:
 *   struct ifreq r; strcpy(r.ifr_name, "eth0");
 *   ioctl(s, SIOCGIFADDR, &r);    // r.ifr_addr is a struct sockaddr_in
 */
#define IFNAMSIZ        16

#define IFF_UP          0x1         // configured up (ifconfig up / down)
#define IFF_BROADCAST   0x2
#define IFF_LOOPBACK    0x8
#define IFF_RUNNING     0x40        // up and the cable is in (link)
#define IFF_NOARP       0x80

struct ifmap {
    unsigned long mem_start, mem_end;
    unsigned short base_addr;
    unsigned char irq, dma, port;
};

struct ifreq {
    char ifr_name[IFNAMSIZ];
    union {
        struct sockaddr ifr_addr;
        struct sockaddr ifr_dstaddr;
        struct sockaddr ifr_broadaddr;
        struct sockaddr ifr_netmask;
        struct sockaddr ifr_hwaddr;     // sa_data: the MAC
        short ifr_flags;
        int ifr_ifindex;
        int ifr_metric;
        int ifr_mtu;
        struct ifmap ifr_map;
        char ifr_slave[IFNAMSIZ];
        char ifr_newname[IFNAMSIZ];
        char *ifr_data;
    };
};

#define SIOCADDRT       0x890B      // struct rtentry (net/route.h)
#define SIOCDELRT       0x890C
#define SIOCGIFNAME     0x8910      // ifr_ifindex -> ifr_name
#define SIOCGIFFLAGS    0x8913
#define SIOCSIFFLAGS    0x8914
#define SIOCGIFADDR     0x8915
#define SIOCSIFADDR     0x8916
#define SIOCGIFBRDADDR  0x8919
#define SIOCGIFNETMASK  0x891B
#define SIOCSIFNETMASK  0x891C
#define SIOCGIFMTU      0x8921
#define SIOCSIFMTU      0x8922
#define SIOCGIFHWADDR   0x8927
#define SIOCGIFINDEX    0x8933
#ifndef FIONREAD
#define FIONREAD        0x541B      // bytes ready to read (the next datagram)
#endif

#define ARPHRD_ETHER    1
#define ARPHRD_LOOPBACK 772

#ifndef __MYOS_KERNEL__
unsigned int if_nametoindex(const char *name);     // 0: no such interface
char *if_indextoname(unsigned int index, char *name);
#endif

#endif
