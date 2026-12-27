/*
 * The IPv4 routing table: a small array under rt_lock. Lookup = longest
 * prefix, then the lowest metric, among routes whose interface is up.
 * Local addresses (ours, 127/8) are not in the table: they always go
 * through lo, like Linux's local table.
 */
#include <net/route.h>
#include <net/devinet.h>
#include <net/loopback.h>
#include <net/uaccess.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/net/route.h>
#include <shared/netinet/in.h>
#include <shared/net/netctl.h>
#include <proc/subject.h>

#define RT_MAX IP_ROUTE_MAX

typedef struct route {
    int used;
    be32 dst, mask, gw;
    netdev_t *dev;
    int metric;
    int proto;
} route_t;

static route_t routes[RT_MAX];
static spinlock_t rt_lock = SPINLOCK_INIT("route");

int ip_route_add(be32 dst, be32 mask, be32 gw, netdev_t *dev, int metric, int proto) {
    if(dev == NULL)
        return -ENODEV;
    dst &= mask;
    int r = -ENOBUFS;
    uint64_t f = spin_lock_irqsave(&rt_lock);
    for(int i = 0; i < RT_MAX; i++) {
        route_t *e = &routes[i];
        if(e->used && e->dst == dst && e->mask == mask && e->metric == metric && e->dev == dev) {
            r = -EEXIST;
            break;
        }
    }
    for(int i = 0; i < RT_MAX && r == -ENOBUFS; i++) {
        if(!routes[i].used) {
            routes[i] = (route_t) {1, dst, mask, gw, dev, metric, proto};
            r = 0;
        }
    }
    spin_unlock_irqrestore(&rt_lock, f);
    if(r == 0)
        netdev_event_post(dev, NETCTL_EV_ROUTE);
    return r;
}

// gw 0 / dev NULL: any
int ip_route_del(be32 dst, be32 mask, be32 gw, netdev_t *dev) {
    int r = -ESRCH;
    uint64_t f = spin_lock_irqsave(&rt_lock);
    for(int i = 0; i < RT_MAX; i++) {
        route_t *e = &routes[i];
        if(e->used && e->dst == (dst & mask) && e->mask == mask && (!gw || e->gw == gw) && (!dev || e->dev == dev)) {
            e->used = 0;
            dev = e->dev;
            r = 0;
            break;
        }
    }
    spin_unlock_irqrestore(&rt_lock, f);
    if(r == 0)
        netdev_event_post(dev, NETCTL_EV_ROUTE);
    return r;
}

void ip_route_flush_dev(netdev_t *dev, int proto) {
    int n = 0;
    uint64_t f = spin_lock_irqsave(&rt_lock);
    for(int i = 0; i < RT_MAX; i++)
        if(routes[i].used && routes[i].dev == dev && (proto == 0 || routes[i].proto == proto)) {
            routes[i].used = 0;
            n++;
        }
    spin_unlock_irqrestore(&rt_lock, f);
    if(n)
        netdev_event_post(dev, NETCTL_EV_ROUTE);
}

int ip_route_dump(ip_route_info_t *out, int max) {
    int n = 0;
    uint64_t f = spin_lock_irqsave(&rt_lock);
    for(int i = 0; i < RT_MAX && n < max; i++) {
        route_t *e = &routes[i];
        if(e->used)
            out[n++] = (ip_route_info_t) {e->dst, e->mask, e->gw, e->dev, e->metric, e->proto};
    }
    spin_unlock_irqrestore(&rt_lock, f);
    return n;
}

// The best route to daddr (rt_lock held), NULL if none
static route_t *lookup(be32 daddr) {
    route_t *best = NULL;
    for(int i = 0; i < RT_MAX; i++) {
        route_t *e = &routes[i];
        if(!e->used || (daddr & e->mask) != e->dst || !(e->dev->flags & IFF_UP))
            continue;
        if(best == NULL || ntohl(e->mask) > ntohl(best->mask) ||
           (e->mask == best->mask && e->metric < best->metric))
            best = e;
    }
    return best;
}

int ip_route_output(be32 daddr, be32 saddr, rtable_t *rt) {
    return ip_route_output_dev(daddr, saddr, NULL, rt);
}

int ip_route_output_dev(be32 daddr, be32 saddr, netdev_t *oif, rtable_t *rt) {
    netdev_t *sdev = NULL;
    if(saddr && (sdev = inet_dev_of_addr(saddr)) == NULL && (saddr & 0xFF) != 127)
        return -EADDRNOTAVAIL;
    int type = inet_addr_type(daddr);
    if(type == RTN_LOCAL) {
        rt->dev = loopback_dev();
        rt->next_hop = daddr;
        rt->src = saddr ? saddr : daddr;
        rt->type = RTN_LOCAL;
        return (rt->dev->flags & IFF_UP) ? 0 : -ENETUNREACH;
    }
    if(daddr == 0xFFFFFFFFU) {
        // Limited broadcast: out of the bound interface (may have no address
        // yet), the source's, else the first interface up with an address (not lo)
        if(oif) {
            if(!(oif->flags & IFF_UP))
                return -ENETDOWN;
            rt->dev = oif;
            rt->next_hop = daddr;
            rt->src = saddr ? saddr : inet_dev_addr(oif);
            rt->type = RTN_BROADCAST;
            return 0;
        }
        netdev_t *dev = sdev;
        for(int i = 0; dev == NULL && i < netdev_count(); i++) {
            netdev_t *d = netdev_get(i);
            if(!(d->flags & IFF_LOOPBACK) && (d->flags & IFF_UP) && inet_dev_addr(d))
                dev = d;
        }
        if(dev == NULL)
            return -ENETUNREACH;
        rt->dev = dev;
        rt->next_hop = daddr;
        rt->src = saddr ? saddr : inet_dev_addr(dev);
        rt->type = RTN_BROADCAST;
        return 0;
    }
    uint64_t f = spin_lock_irqsave(&rt_lock);
    route_t *e = lookup(daddr);
    if(e) {
        rt->dev = e->dev;
        rt->next_hop = e->gw ? e->gw : daddr;
    }
    spin_unlock_irqrestore(&rt_lock, f);
    if(e == NULL || (oif && rt->dev != oif))
        return -ENETUNREACH;
    rt->src = saddr ? saddr : inet_dev_addr(rt->dev);
    rt->type = type;
    return rt->src ? 0 : -EADDRNOTAVAIL;
}

/**
 * route add / del: SIOCADDRT / SIOCDELRT with a struct rtentry
 */
int ip_route_ioctl(uint64_t req, void *uarg) {
    if(req != SIOCADDRT && req != SIOCDELRT)
        return -ENOIOCTLCMD;
    if(!subject_privileged(H_SUBJECT_PRIV_NET))
        return -EPERM;
    struct rtentry rte;
    if(copy_from_user(&rte, uarg, sizeof(rte)) < 0)
        return -EFAULT;
    be32 dst = ((struct sockaddr_in *) &rte.rt_dst)->sin_addr.s_addr;
    be32 gw = (rte.rt_flags & RTF_GATEWAY) ? ((struct sockaddr_in *) &rte.rt_gateway)->sin_addr.s_addr : 0;
    be32 mask = (rte.rt_flags & RTF_HOST) ? 0xFFFFFFFFU : ((struct sockaddr_in *) &rte.rt_genmask)->sin_addr.s_addr;
    netdev_t *dev = NULL;
    if(rte.rt_dev) {
        char name[IFNAMSIZ];
        int64_t n = copy_from_user_string(name, rte.rt_dev, IFNAMSIZ);
        if(n < 0)
            return n == -EFAULT ? -EFAULT : -ENODEV;
        if((dev = netdev_by_name(name)) == NULL)
            return -ENODEV;
    }
    if(req == SIOCDELRT)
        return ip_route_del(dst, mask, gw, dev);
    if(dev == NULL) {
        // The interface whose subnet has the gateway
        rtable_t rt;
        if(gw == 0 || ip_route_output(gw, 0, &rt) < 0 || rt.next_hop != gw || rt.type != RTN_UNICAST)
            return -ENETUNREACH;
        dev = rt.dev;
    }
    // Linux: rt_metric is the metric + 1 (0: metric 0)
    return ip_route_add(dst, mask, gw, dev, rte.rt_metric > 0 ? rte.rt_metric - 1 : 0, RT_PROTO_STATIC);
}

/**
 * /proc/net/route in Linux's format (addresses as raw hex words)
 */
void ip_route_text(textbuf_t *t) {
    route_t copy[RT_MAX];
    uint64_t f = spin_lock_irqsave(&rt_lock);
    memcpy(copy, routes, sizeof(copy));
    spin_unlock_irqrestore(&rt_lock, f);
    tb_printf(t, "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n");
    for(int i = 0; i < RT_MAX; i++) {
        route_t *e = &copy[i];
        if(!e->used)
            continue;
        int flags = RTF_UP | (e->gw ? RTF_GATEWAY : 0) | (e->mask == 0xFFFFFFFFU ? RTF_HOST : 0);
        tb_printf(t, "%s\t%08X\t%08X\t%04X\t0\t0\t%d\t%08X\t0\t0\t0\n", e->dev->name, e->dst, e->gw, flags,
                  e->metric, e->mask);
    }
}
