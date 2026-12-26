/*
 * Network control over channels: the handle API of the network stack for the
 * network manager (netd), in place of the SIOC* socket ioctls
 * (shared/net/netctl.h has the messages).
 *
 * net_connect gives the caller the program end of a channel whose other end
 * is here (kchannel). A control channel answers every request from inside
 * the write (recv below runs in the writer's system call): the reply is
 * queued before the write returns. An events channel only gets
 * netctl_event_t: the layers post what changed (netdev_event_post, any
 * context) into one pending mask, and the net thread (the timer below)
 * writes it to every events channel. A full queue keeps a channel's events
 * pending (merged, with NETCTL_EV_OVERFLOW) until it has room.
 */
#include <net/net.h>
#include <net/netctl.h>
#include <net/netdev.h>
#include <net/arp.h>
#include <net/devinet.h>
#include <net/icmp.h>
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/route.h>
#include <net/wireless.h>
#include <net/uaccess.h>
#include <proc/info.h>
#include <proc/kchannel.h>
#include <proc/handle.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/mutex.h>
#include <proc/spinlock.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <shared/handle.h>
#include <shared/net/netctl.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <proc/subject.h>

#define IFINDEX_SEVERAL 0xFFFFFFFFu

typedef struct netctl_conn {
    kchan_t *k;
    int events;                 // an events channel (else control)
    int closed;                 // the program's end is gone
    uint32_t pending;           // events not written yet
    uint32_t ifindex;           // the device of the pending ones (IFINDEX_SEVERAL)
    struct netctl_conn *next;
} netctl_conn_t;

static netctl_conn_t *conns;
static mutex_t conn_lock = MUTEX_INIT;
static volatile uint32_t event_conns;   // events channels open

// Posted, not yet handed to the channels (any context: irq-safe lock)
static spinlock_t post_lock = SPINLOCK_INIT("netctl post");
static uint32_t posted, posted_ifindex;
static volatile uint32_t sweep;
static uint32_t event_seq;

static uint32_t merge_ifindex(uint32_t have, uint32_t pending, uint32_t ifindex) {
    if(pending == 0)
        return ifindex;
    return have == ifindex ? have : IFINDEX_SEVERAL;
}

static void post(netdev_t *dev, uint32_t events) {
    uint32_t ifindex = dev ? (uint32_t) dev->ifindex : IFINDEX_SEVERAL;
    uint64_t f = spin_lock_irqsave(&post_lock);
    posted_ifindex = merge_ifindex(posted_ifindex, posted, ifindex);
    posted |= events;
    spin_unlock_irqrestore(&post_lock, f);
    if(__atomic_load_n(&event_conns, __ATOMIC_ACQUIRE))
        net_kick();
}

static void link_event(netdev_t *dev, int event) {
    (void) event;
    post(dev, NETCTL_EV_LINK);
}

/* ------------------------------------------------------------------------- */
/* Events: the net thread                                                    */
/* ------------------------------------------------------------------------- */

static void deliver(netctl_conn_t *c) {
    if(c->closed || !c->events || c->pending == 0)
        return;
    netctl_event_t ev = {
        .version = NETCTL_VERSION,
        .events = c->pending,
        .ifindex = c->ifindex == IFINDEX_SEVERAL ? 0 : c->ifindex,
        .seq = ++event_seq,
    };
    int r = kchan_write(c->k, &ev, sizeof(ev));
    if(r == 0) {
        c->pending = 0;
        c->ifindex = 0;
    } else if(r == -EAGAIN) {
        c->pending |= NETCTL_EV_OVERFLOW;       // retried at the next pass
    } else {
        c->closed = 1;
    }
}

static void netctl_timer(uint64_t now) {
    (void) now;
    int listening = __atomic_load_n(&event_conns, __ATOMIC_ACQUIRE) != 0;
    int do_sweep = __atomic_exchange_n(&sweep, 0, __ATOMIC_ACQ_REL);
    if(!listening && !do_sweep)
        return;

    mutex_lock(&conn_lock);
    uint64_t f = spin_lock_irqsave(&post_lock);
    uint32_t events = posted, ifindex = posted_ifindex;
    posted = 0;
    posted_ifindex = 0;
    spin_unlock_irqrestore(&post_lock, f);
    for(netctl_conn_t **pp = &conns; *pp;) {
        netctl_conn_t *c = *pp;
        if(c->closed && kchan_peer_closed(c->k)) {
            *pp = c->next;
            if(c->events)
                __atomic_sub_fetch(&event_conns, 1, __ATOMIC_ACQ_REL);
            kchan_close(c->k);
            kfree(c);
            continue;
        }
        if(c->events && events) {
            c->ifindex = merge_ifindex(c->ifindex, c->pending, ifindex);
            c->pending |= events;
        }
        deliver(c);
        pp = &c->next;
    }
    mutex_unlock(&conn_lock);
}

static void netctl_peer_closed(kchan_t *k, void *ctx) {
    (void) k;
    netctl_conn_t *c = ctx;
    c->closed = 1;
    __atomic_store_n(&sweep, 1, __ATOMIC_RELEASE);
    net_kick();
}

/* ------------------------------------------------------------------------- */
/* Requests: the writer's system call                                        */
/* ------------------------------------------------------------------------- */

static int ip4_get(const netctl_ip_t *ip, be32 *addr, be32 *mask) {
    if(ip->family != NETCTL_AF_INET)
        return ip->family == NETCTL_AF_INET6 ? -EAFNOSUPPORT : -EINVAL;
    if(ip->prefix_len > 32)
        return -EINVAL;
    memcpy(addr, ip->addr, 4);
    if(mask)
        *mask = inet_make_mask(ip->prefix_len);
    return 0;
}

static void fill_link(netdev_t *dev, netctl_link_t *l) {
    memset(l, 0, sizeof(*l));
    l->ifindex = (uint32_t) dev->ifindex;
    l->flags = dev->flags | (netdev_running(dev) ? IFF_RUNNING : 0);
    l->mtu = dev->mtu;
    l->type = dev->type;
    l->addr_len = dev->addr_len <= sizeof(l->addr) ? dev->addr_len : sizeof(l->addr);
    memcpy(l->addr, dev->dev_addr, l->addr_len);
    l->features = (dev->wireless ? NETCTL_LINK_WIRELESS : 0) | (dev->irq_driven ? NETCTL_LINK_IRQ : 0);
    memcpy(l->name, dev->name, IFNAMSIZ);
    l->name[IFNAMSIZ - 1] = 0;
    if(dev->driver)
        snprintf(l->driver, sizeof(l->driver), "%s", dev->driver);
    netdev_stats_t *s = &dev->stats;
    l->rx_packets = s->rx_packets;
    l->rx_bytes = s->rx_bytes;
    l->rx_errors = s->rx_errors;
    l->rx_dropped = s->rx_dropped;
    l->tx_packets = s->tx_packets;
    l->tx_bytes = s->tx_bytes;
    l->tx_errors = s->tx_errors;
    l->tx_dropped = s->tx_dropped;
}

// Each handler fills the reply body after rh and returns 0 or -errno
typedef struct {
    const netctl_header_t *h;
    const void *body;
    uint32_t body_len;
    netctl_header_t *rh;
    void *out;                  // reply body
    uint32_t out_max;           // its room
} req_t;

#define BODY(r, type) ((r)->body_len >= sizeof(type) ? (const type *) (r)->body : NULL)

static netdev_t *req_dev(req_t *r) {
    return netdev_by_index((int) r->h->ifindex);
}

static int link_list(req_t *r) {
    netctl_link_t *out = r->out;
    uint32_t max = r->out_max / sizeof(*out);
    if(r->h->ifindex) {
        netdev_t *dev = req_dev(r);
        if(dev == NULL)
            return -ENODEV;
        fill_link(dev, &out[0]);
        r->rh->count = r->rh->total = 1;
        return 0;
    }
    int n = netdev_count();
    for(int i = 0; i < n && r->rh->count < max; i++)
        fill_link(netdev_get(i), &out[r->rh->count++]);
    r->rh->total = (uint32_t) n;
    return 0;
}

static int link_set(req_t *r) {
    const netctl_link_set_t *s = BODY(r, netctl_link_set_t);
    netdev_t *dev = req_dev(r);
    if(s == NULL || (s->change & ~(NETCTL_SET_UP | NETCTL_SET_MTU)))
        return -EINVAL;
    if(dev == NULL)
        return -ENODEV;
    if(s->change & NETCTL_SET_MTU) {
        int e = netdev_set_mtu(dev, s->mtu);
        if(e < 0)
            return e;
    }
    if(s->change & NETCTL_SET_UP)
        return netdev_set_up(dev, s->up != 0);
    return 0;
}

static int addr_list(req_t *r) {
    netctl_addr_t *out = r->out;
    uint32_t max = r->out_max / sizeof(*out);
    int n = netdev_count();
    if(r->h->ifindex && req_dev(r) == NULL)
        return -ENODEV;
    for(int i = 0; i < n && r->rh->count < max; i++) {
        netdev_t *dev = netdev_get(i);
        in_ifaddr_t a;
        if((r->h->ifindex && (uint32_t) dev->ifindex != r->h->ifindex) || inet_get_addr(dev, &a) < 0)
            continue;
        netctl_addr_t *e = &out[r->rh->count++];
        memset(e, 0, sizeof(*e));
        e->ifindex = (uint32_t) dev->ifindex;
        netctl_ip4(&e->local, a.addr, inet_mask_len(a.mask));
        netctl_ip4(&e->broadcast, a.broadcast, 32);
    }
    r->rh->total = r->rh->count;
    return 0;
}

static int addr_change(req_t *r, int add) {
    const netctl_ip_t *ip = BODY(r, netctl_ip_t);
    netdev_t *dev = req_dev(r);
    if(ip == NULL)
        return -EINVAL;
    if(dev == NULL)
        return -ENODEV;
    if(!add && ip->family == 0)
        return inet_set_addr(dev, 0, 0);
    be32 addr, mask;
    int e = ip4_get(ip, &addr, &mask);
    if(e < 0)
        return e;
    if(add)
        return addr ? inet_set_addr(dev, addr, mask) : -EINVAL;
    // Only the address asked for (0: whatever it has)
    in_ifaddr_t cur;
    if(inet_get_addr(dev, &cur) < 0 || (addr && cur.addr != addr))
        return -EADDRNOTAVAIL;
    return inet_set_addr(dev, 0, 0);
}

static int route_list(req_t *r) {
    ip_route_info_t routes[IP_ROUTE_MAX];
    netctl_route_t *out = r->out;
    uint32_t max = r->out_max / sizeof(*out);
    int n = ip_route_dump(routes, IP_ROUTE_MAX);
    for(int i = 0; i < n && r->rh->count < max; i++) {
        ip_route_info_t *e = &routes[i];
        netctl_route_t *o = &out[r->rh->count++];
        memset(o, 0, sizeof(*o));
        o->ifindex = (uint32_t) e->dev->ifindex;
        o->metric = (uint32_t) e->metric;
        o->proto = (uint16_t) (e->proto == RT_PROTO_KERNEL ? NETCTL_RTPROTO_KERNEL : NETCTL_RTPROTO_STATIC);
        o->flags = (uint16_t) ((e->gw ? NETCTL_RT_GATEWAY : 0) | (e->mask == 0xFFFFFFFFU ? NETCTL_RT_HOST : 0));
        netctl_ip4(&o->dst, e->dst, inet_mask_len(e->mask));
        if(e->gw)
            netctl_ip4(&o->gateway, e->gw, 32);
    }
    r->rh->total = (uint32_t) n;
    return 0;
}

static int route_change(req_t *r, int add) {
    const netctl_route_t *rt = BODY(r, netctl_route_t);
    if(rt == NULL || (rt->flags & ~(NETCTL_RT_GATEWAY | NETCTL_RT_HOST)) || rt->metric > 32766)
        return -EINVAL;
    be32 dst, mask, gw = 0;
    int e = ip4_get(&rt->dst, &dst, &mask);
    if(e < 0)
        return e;
    if(rt->flags & NETCTL_RT_HOST)
        mask = 0xFFFFFFFFU;
    if(rt->gateway.family) {
        if((e = ip4_get(&rt->gateway, &gw, NULL)) < 0)
            return e;
    } else if(rt->flags & NETCTL_RT_GATEWAY) {
        return -EINVAL;
    }
    netdev_t *dev = NULL;
    if(rt->ifindex && (dev = netdev_by_index((int) rt->ifindex)) == NULL)
        return -ENODEV;
    if(!add)
        return ip_route_del(dst, mask, gw, dev);
    if(dev == NULL) {
        // The interface whose subnet has the gateway
        rtable_t out;
        if(gw == 0 || ip_route_output(gw, 0, &out) < 0 || out.next_hop != gw || out.type != RTN_UNICAST)
            return -ENETUNREACH;
        dev = out.dev;
    }
    return ip_route_add(dst, mask, gw, dev, (int) rt->metric, RT_PROTO_STATIC);
}

// The wanted part of a list whose entries fill gives (kernel/include/proc/info.h)
static int part_list(req_t *r, info_fill_t fill, uint32_t size) {
    const netctl_range_t *q = BODY(r, netctl_range_t);
    if(q == NULL || q->max > NETCTL_RANGE_MAX || q->first > 0xFFFFFFFFu - q->max)
        return -EINVAL;
    info_buf_t b;
    int e = info_gather(fill, size, q->first + q->max, &b);
    if(e < 0)
        return e;
    uint32_t have = info_stored(&b), room = r->out_max / size;
    uint32_t n = have > q->first ? have - q->first : 0;
    if(n > room)
        n = room;
    memcpy(r->out, b.rec + (uint64_t) q->first * size, n * size);
    r->rh->count = n;
    r->rh->total = b.count;
    kfree(b.rec);
    return 0;
}

static void sockets_list(info_buf_t *b) {
    tcp_list(b);
    udp_list(b);
}

static int stats(req_t *r) {
    net_stats_t *s = r->out;
    s->ip = ip_mib;
    s->icmp = icmp_mib;
    s->udp = udp_mib;
    s->tcp = tcp_mib;
    s->neighbor_dropped = arp_dropped();
    r->rh->count = r->rh->total = 1;
    return 0;
}

static int wifi_request(req_t *r) {
    netdev_t *dev = wireless_dev((int) r->h->ifindex);
    if(dev == NULL)
        return -ENODEV;
    const wireless_ops_t *ops = dev->wireless;
    switch(r->h->op) {
    case NETCTL_WIFI_SCAN: {
        const wifi_scan_request_t *s = BODY(r, wifi_scan_request_t);
        return s ? ops->scan_start(dev, s) : -EINVAL;
    }
    case NETCTL_WIFI_STATUS: {
        netctl_wifi_status_t *st = r->out;
        memset(st, 0, sizeof(*st));
        int e = ops->scan_status(dev, &st->scan);
        if(e == 0)
            e = ops->connect_status(dev, &st->connect);
        r->rh->count = r->rh->total = e == 0;
        return e;
    }
    case NETCTL_WIFI_RESULTS: {
        const netctl_range_t *q = BODY(r, netctl_range_t);
        if(q == NULL || q->max > NETCTL_RANGE_MAX)
            return -EINVAL;
        wifi_scan_status_t st;
        int e = ops->scan_status(dev, &st);
        if(e < 0)
            return e;
        wifi_scan_result_t *out = r->out;
        uint32_t room = r->out_max / sizeof(*out);
        uint32_t max = q->max < room ? q->max : room;
        // One entry per index (valid 0 if the driver has none), so paging by count works
        for(uint32_t i = q->first; i < st.result_count && r->rh->count < max; i++) {
            wifi_scan_result_t *e = &out[r->rh->count++];
            if(ops->scan_result(dev, i, e) < 0) {
                memset(e, 0, sizeof(*e));
                e->index = i;
            }
        }
        r->rh->total = st.result_count;
        return 0;
    }
    case NETCTL_WIFI_CONNECT: {
        const wifi_connect_request_t *c = BODY(r, wifi_connect_request_t);
        return c ? ops->connect(dev, c) : -EINVAL;
    }
    default:        // NETCTL_WIFI_DISCONNECT
        return ops->disconnect(dev);
    }
}

static int netctl_recv(kchan_t *k, void *ctx, const void *bytes, uint32_t n) {
    netctl_conn_t *c = ctx;
    if(c->events)
        return -EACCES;             // the kernel only writes to these
    if(n < sizeof(netctl_header_t) || n > NETCTL_MSG_MAX)
        return -EINVAL;
    uint8_t *reply = kmalloc(NETCTL_MSG_MAX);
    if(reply == NULL)
        return -ENOMEM;
    netctl_header_t h;
    memcpy(&h, bytes, sizeof(h));
    netctl_header_t *rh = (netctl_header_t *) reply;
    memset(rh, 0, sizeof(*rh));
    rh->version = NETCTL_VERSION;
    rh->op = h.op;
    rh->txid = h.txid;
    rh->ifindex = h.ifindex;
    req_t r = {&h, (const uint8_t *) bytes + sizeof(h), n - (uint32_t) sizeof(h), rh,
               reply + sizeof(*rh), NETCTL_MSG_MAX - (uint32_t) sizeof(*rh)};
    int status;
    if(h.version != NETCTL_VERSION) {
        status = -EPROTONOSUPPORT;
    } else {
        switch(h.op) {
        case NETCTL_LINK_LIST:  status = link_list(&r); break;
        case NETCTL_LINK_SET:   status = link_set(&r); break;
        case NETCTL_ADDR_LIST:  status = addr_list(&r); break;
        case NETCTL_ADDR_ADD:   status = addr_change(&r, 1); break;
        case NETCTL_ADDR_DEL:   status = addr_change(&r, 0); break;
        case NETCTL_ROUTE_LIST: status = route_list(&r); break;
        case NETCTL_ROUTE_ADD:  status = route_change(&r, 1); break;
        case NETCTL_ROUTE_DEL:  status = route_change(&r, 0); break;
        case NETCTL_SOCKET_LIST:
            status = part_list(&r, sockets_list, sizeof(netctl_socket_t));
            break;
        case NETCTL_NEIGHBOR_LIST:
            status = part_list(&r, arp_list, sizeof(netctl_neighbor_t));
            break;
        case NETCTL_STATS:      status = stats(&r); break;
        case NETCTL_WIFI_SCAN: case NETCTL_WIFI_STATUS: case NETCTL_WIFI_RESULTS:
        case NETCTL_WIFI_CONNECT: case NETCTL_WIFI_DISCONNECT:
            status = wifi_request(&r);
            break;
        default:
            status = -EOPNOTSUPP;
        }
    }
    uint32_t size = (uint32_t) sizeof(*rh);
    if(status < 0) {
        rh->count = rh->total = 0;
    } else {
        static const uint16_t entry[] = {
            [NETCTL_LINK_LIST] = sizeof(netctl_link_t),
            [NETCTL_ADDR_LIST] = sizeof(netctl_addr_t),
            [NETCTL_ROUTE_LIST] = sizeof(netctl_route_t),
            [NETCTL_SOCKET_LIST] = sizeof(netctl_socket_t),
            [NETCTL_NEIGHBOR_LIST] = sizeof(netctl_neighbor_t),
            [NETCTL_STATS] = sizeof(net_stats_t),
            [NETCTL_WIFI_STATUS] = sizeof(netctl_wifi_status_t),
            [NETCTL_WIFI_RESULTS] = sizeof(wifi_scan_result_t),
        };
        if(h.op < sizeof(entry) / sizeof(entry[0]))
            size += rh->count * entry[h.op];
    }
    rh->status = status;
    int r2 = kchan_write(k, reply, size);
    // A Wi-Fi passphrase may have passed through here
    memset(reply, 0, NETCTL_MSG_MAX);
    kfree(reply);
    return r2;
}

static const kchan_ops_t netctl_kops = {
    .recv = netctl_recv,
    .peer_closed = netctl_peer_closed,
};

uint64_t sys_net_connect(uint64_t kind, uint64_t flags, uint64_t out) {
    if(flags || (kind != NETCTL_CONNECT_CONTROL && kind != NETCTL_CONNECT_EVENTS))
        return (uint64_t) -EINVAL;
    if(kind == NETCTL_CONNECT_CONTROL && !subject_privileged(H_SUBJECT_PRIV_NET))
        return (uint64_t) -EPERM;
    process_t *p = get_cur_proc();
    if(!vmm_user_ok(proc_pdir(p), out, sizeof(int32_t), 1))
        return (uint64_t) -EFAULT;
    netctl_conn_t *c = kmalloc(sizeof(*c));
    if(c == NULL)
        return (uint64_t) -ENOMEM;
    memset(c, 0, sizeof(*c));
    c->events = kind == NETCTL_CONNECT_EVENTS;
    // An events channel is only read by the program
    uint32_t rights = c->events ? (H_RIGHTS_CHANNEL & ~H_RIGHT_WRITE) : H_RIGHTS_CHANNEL;
    int h = kchan_create(p, rights, &netctl_kops, c, &c->k);
    if(h < 0) {
        kfree(c);
        return (uint64_t) (int64_t) h;
    }
    mutex_lock(&conn_lock);
    c->next = conns;
    conns = c;
    if(c->events) {
        // A listener starts from nothing: everything counts as changed
        __atomic_add_fetch(&event_conns, 1, __ATOMIC_ACQ_REL);
        c->pending = NETCTL_EV_LINK | NETCTL_EV_ADDR | NETCTL_EV_ROUTE |
                     NETCTL_EV_WIFI_SCAN | NETCTL_EV_WIFI_CONNECT;
        c->ifindex = IFINDEX_SEVERAL;
    }
    mutex_unlock(&conn_lock);
    if(c->events)
        net_kick();
    int32_t hv = h;
    if(copy_to_user((void *) out, &hv, sizeof(hv)) < 0) {
        handle_close(p, h);         // the timer drops the connection
        return (uint64_t) -EFAULT;
    }
    return 0;
}

void netctl_init() {
    netdev_notifier_register(link_event);
    netdev_event_sink(post);
    net_timer_register(netctl_timer);
}
