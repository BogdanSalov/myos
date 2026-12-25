/*
 * IPv4 addresses of the interfaces: one per interface, kept in dev->ip_ptr.
 * Setting an address replaces its subnet route (proto kernel) and announces
 * it with a gratuitous ARP. inet_addr_type tells what an address is for this
 * host (ours, a broadcast, someone else's), which decides local delivery.
 */
#include <net/devinet.h>
#include <net/route.h>
#include <net/arp.h>
#include <net/uaccess.h>
#include <mm/kheap.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/netinet/in.h>
#include <shared/net/netctl.h>
#include <proc/subject.h>

static spinlock_t inet_lock = SPINLOCK_INIT("devinet");

static in_ifaddr_t *ifa(netdev_t *dev) {
    return (in_ifaddr_t *) dev->ip_ptr;
}

be32 inet_make_mask(int prefix) {
    return htonl(prefix <= 0 ? 0 : 0xFFFFFFFFU << (32 - prefix));
}

int inet_mask_len(be32 mask) {
    int n = 0;
    for(uint32_t m = ntohl(mask); m & 0x80000000U; m <<= 1)
        n++;
    return n;
}

static int mask_ok(be32 mask) {
    uint32_t m = ntohl(mask);
    return (m & (~m >> 1)) == 0;        // ones, then zeros
}

int inet_get_addr(netdev_t *dev, in_ifaddr_t *out) {
    if(dev == NULL || dev->ip_ptr == NULL)
        return -1;
    uint64_t f = spin_lock_irqsave(&inet_lock);
    *out = *ifa(dev);
    spin_unlock_irqrestore(&inet_lock, f);
    return out->addr ? 0 : -1;
}

be32 inet_dev_addr(netdev_t *dev) {
    in_ifaddr_t a;
    return inet_get_addr(dev, &a) == 0 ? a.addr : 0;
}

int inet_set_addr(netdev_t *dev, be32 addr, be32 mask) {
    if(dev->ip_ptr == NULL)
        return -ENODEV;
    if(!mask_ok(mask))
        return -EINVAL;
    uint8_t first = (uint8_t) addr;
    if(addr != 0 && (first >= 224 || (first == 127 && !(dev->flags & IFF_LOOPBACK))))
        return -EINVAL;
    in_ifaddr_t old;
    uint64_t f = spin_lock_irqsave(&inet_lock);
    old = *ifa(dev);
    ifa(dev)->addr = addr;
    ifa(dev)->mask = mask;
    ifa(dev)->broadcast = addr ? (addr | ~mask) : 0;
    spin_unlock_irqrestore(&inet_lock, f);

    if(old.addr)
        ip_route_del(old.addr & old.mask, old.mask, 0, dev);
    if(addr) {
        if(mask != 0xFFFFFFFFU)
            ip_route_add(addr & mask, mask, 0, dev, 0, RT_PROTO_KERNEL);
        if(!(dev->flags & IFF_NOARP))
            arp_announce(dev, addr);
    }
    if(old.addr != addr || old.mask != mask)
        netdev_event_post(dev, NETCTL_EV_ADDR);
    return 0;
}

int inet_addr_type(be32 addr) {
    if(addr == 0xFFFFFFFFU)
        return RTN_BROADCAST;
    if((addr & 0xFF) == 127)
        return RTN_LOCAL;
    int type = RTN_UNICAST;
    int n = netdev_count();
    uint64_t f = spin_lock_irqsave(&inet_lock);
    for(int i = 0; i < n && type == RTN_UNICAST; i++) {
        in_ifaddr_t *a = ifa(netdev_get(i));
        if(a == NULL || a->addr == 0)
            continue;
        if(a->addr == addr)
            type = RTN_LOCAL;
        else if(a->broadcast == addr && a->mask != 0xFFFFFFFFU)
            type = RTN_BROADCAST;
    }
    spin_unlock_irqrestore(&inet_lock, f);
    return type;
}

netdev_t *inet_dev_of_addr(be32 addr) {
    netdev_t *found = NULL;
    int n = netdev_count();
    uint64_t f = spin_lock_irqsave(&inet_lock);
    for(int i = 0; i < n && !found; i++) {
        netdev_t *d = netdev_get(i);
        if(ifa(d) && ifa(d)->addr && ifa(d)->addr == addr)
            found = d;
    }
    spin_unlock_irqrestore(&inet_lock, f);
    return found;
}

int devinet_ioctl(uint64_t req, void *uarg) {
    switch(req) {
    case SIOCGIFADDR: case SIOCSIFADDR: case SIOCGIFNETMASK: case SIOCSIFNETMASK: case SIOCGIFBRDADDR:
        break;
    default:
        return -ENOIOCTLCMD;
    }
    if((req == SIOCSIFADDR || req == SIOCSIFNETMASK) && !subject_privileged(H_SUBJECT_PRIV_NET))
        return -EPERM;
    struct ifreq r;
    if(copy_from_user(&r, uarg, sizeof(r)) < 0)
        return -EFAULT;
    r.ifr_name[IFNAMSIZ - 1] = 0;
    netdev_t *dev = netdev_by_name(r.ifr_name);
    if(dev == NULL || dev->ip_ptr == NULL)
        return -ENODEV;
    struct sockaddr_in *sin = (struct sockaddr_in *) &r.ifr_addr;
    in_ifaddr_t cur;
    int have = inet_get_addr(dev, &cur) == 0;
    if(req == SIOCSIFADDR || req == SIOCSIFNETMASK) {
        if(sin->sin_family != AF_INET)
            return -EINVAL;
        if(req == SIOCSIFADDR) {
            // A new address gets the mask of its class unless one was set (like Linux)
            be32 a = sin->sin_addr.s_addr;
            uint8_t first = (uint8_t) a;
            be32 mask = have ? cur.mask : inet_make_mask(first < 128 ? 8 : first < 192 ? 16 : 24);
            return inet_set_addr(dev, a, mask);
        }
        if(!have)
            return -EADDRNOTAVAIL;
        return inet_set_addr(dev, cur.addr, sin->sin_addr.s_addr);
    }
    if(!have)
        return -EADDRNOTAVAIL;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = req == SIOCGIFADDR ? cur.addr : req == SIOCGIFNETMASK ? cur.mask : cur.broadcast;
    return copy_to_user(uarg, &r, sizeof(r));
}

// Every interface gets its IPv4 block when it registers
static void devinet_event(netdev_t *dev, int event) {
    if(event == NETDEV_REGISTER && dev->ip_ptr == NULL) {
        in_ifaddr_t *a = kmalloc(sizeof(in_ifaddr_t));
        if(a) {
            memset(a, 0, sizeof(*a));
            dev->ip_ptr = a;
        }
    }
    // Back up: announce the address again (the switch may have forgotten us)
    if(event == NETDEV_UP && !(dev->flags & IFF_NOARP)) {
        be32 addr = inet_dev_addr(dev);
        if(addr)
            arp_announce(dev, addr);
    }
}

void devinet_init() {
    netdev_notifier_register(devinet_event);
}
