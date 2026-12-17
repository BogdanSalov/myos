/*
 * Boot time configuration of the first Ethernet interface from the kernel
 * command line, like Linux's ip= (but simpler):
 *
 *     ip=a.b.c.d[/len]    address of eth0
 *     ip=off              leave eth0 down, unconfigured
 *     ip=dhcp             eth0 up without an address: the program dhcpc (started
 *                         by init, /config/init.cfg) asks a DHCP server
 *     ip=qemu             10.0.2.15/24, gateway 10.0.2.2 (QEMU's user network)
 *     gw=a.b.c.d          default route (default 10.0.2.2 only with ip=qemu;
 *                         gw=none: no default route)
 *
 * Without ip=: ip=qemu in a virtual machine (CPUID hypervisor bit; the tests
 * expect that address), ip=dhcp on a real computer, whose network is a
 * router's LAN where 10.0.2.15 means nothing.
 *
 * It only uses the interfaces of the stack (inet_set_addr, netdev_set_up,
 * ip_route_add), the same as ifconfig and route do from user space.
 */
#include <net/ip.h>
#include <net/devinet.h>
#include <net/route.h>
#include <net/netdev.h>
#include <drivers/cpu.h>
#include <boot_info.h>
#include <shared/string.h>
#include <kmsg.h>

#define MAKE_IP(a, b, c, d) htonl(((uint32_t) (a) << 24) | ((b) << 16) | ((c) << 8) | (d))

// "a.b.c.d" or "a.b.c.d/len" (prefix may be NULL: no "/len" allowed). 0, -1 bad
static int parse_ip(const char *s, be32 *ip, int *prefix) {
    uint32_t v = 0;
    for(int part = 0; part < 4; part++) {
        if(*s < '0' || *s > '9')
            return -1;
        uint32_t n = 0;
        for(int digits = 0; *s >= '0' && *s <= '9'; s++, digits++) {
            n = n * 10 + (uint32_t) (*s - '0');
            if(digits >= 3 || n > 255)
                return -1;
        }
        v = (v << 8) | n;
        if(part < 3 && *s++ != '.')
            return -1;
    }
    if(*s == '/' && prefix) {
        s++;
        int p = 0, digits = 0;
        for(; *s >= '0' && *s <= '9' && digits < 2; s++, digits++)
            p = p * 10 + (*s - '0');
        if(digits == 0 || p > 32)
            return -1;
        *prefix = p;
    }
    if(*s)
        return -1;
    *ip = htonl(v);
    return 0;
}

static void fmt_ip(be32 a, char *buf, size_t n) {
    uint32_t h = ntohl(a);
    snprintf(buf, n, "%u.%u.%u.%u", h >> 24, (h >> 16) & 0xFF, (h >> 8) & 0xFF, h & 0xFF);
}

void ip_auto_config() {
    netdev_t *dev = NULL;
    for(int i = 0; i < netdev_count() && dev == NULL; i++)
        if(netdev_get(i)->type == ARPHRD_ETHER)
            dev = netdev_get(i);
    if(dev == NULL)
        return;

    be32 ip = MAKE_IP(10, 0, 2, 15), gw = MAKE_IP(10, 0, 2, 2);
    int prefix = 24;
    char v[40];
    int have_ip = cmdline_get("ip", v, sizeof(v)) != 0;
    const char *mode = have_ip ? v : cpu_hypervisor() ? "qemu" : "dhcp";
    if(strcmp(mode, "off") == 0) {
        printk("net: ip=off, %s not configured\n", dev->name);
        return;
    }
    if(strcmp(mode, "dhcp") == 0) {
        netdev_set_up(dev, 1);
        printk("net: %s up, the address comes from DHCP (dhcpc)%s\n", dev->name,
               have_ip ? "" : ": real computer, no ip=");
        return;
    }
    if(strcmp(mode, "qemu") != 0) {
        gw = 0;
        if(parse_ip(v, &ip, &prefix) != 0) {
            printk(KERN_ERR "net: bad ip=%s, using 10.0.2.15/24\n", v);
            ip = MAKE_IP(10, 0, 2, 15);
            prefix = 24;
            gw = MAKE_IP(10, 0, 2, 2);
        }
    }
    if(cmdline_get("gw", v, sizeof(v))) {
        if(strcmp(v, "none") == 0)
            gw = 0;
        else if(parse_ip(v, &gw, NULL) != 0) {
            printk(KERN_ERR "net: bad gw=%s\n", v);
            gw = 0;
        }
    }

    be32 mask = inet_make_mask(prefix);
    inet_set_addr(dev, ip, mask);
    netdev_set_up(dev, 1);
    if(gw)
        ip_route_add(0, 0, gw, dev, 0, RT_PROTO_STATIC);

    char a[16], g[16];
    fmt_ip(ip, a, sizeof(a));
    fmt_ip(gw, g, sizeof(g));
    printk("net: %s %s/%d, gateway %s\n", dev->name, a, prefix, gw ? g : "none");
}
