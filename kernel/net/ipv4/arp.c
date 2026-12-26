/*
 * ARP (RFC 826) and the IPv4 neighbour table.
 *
 * Entry states (like Linux's NUD_*):
 *   INCOMPLETE  a request went out; packets wait in the entry's own queue
 *               (at most NEIGH_QUEUE_MAX, the oldest is dropped); requests
 *               are repeated every second, after NEIGH_PROBES the entry FAILS
 *   REACHABLE   answered less than REACHABLE_NS ago: used as is
 *   STALE       older: still used, but asked again (unicast) once per
 *               second; an answer makes it REACHABLE, NEIGH_PROBES without
 *               one remove it
 *   FAILED      no answer: its packets were dropped, new ones get
 *               EHOSTUNREACH for FAILED_NS, then it is asked again
 *
 * neigh_lock guards the table and the queues; it is never held while sending
 * (what has to go out is collected under it and sent after).
 */
#include <net/arp.h>
#include <net/ip.h>
#include <net/devinet.h>
#include <net/netctl.h>
#include <net/netdev.h>
#include <mm/kheap.h>
#include <proc/info.h>
#include <proc/spinlock.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define ARPOP_REQUEST   1
#define ARPOP_REPLY     2
#define NEIGH_MAX       64
#define NEIGH_QUEUE_MAX 3
#define NEIGH_PROBES    3
#define RETRANS_NS      (1 * NSEC_PER_SEC)
#define REACHABLE_NS    (30 * NSEC_PER_SEC)
#define FAILED_NS       (3 * NSEC_PER_SEC)

enum { NUD_NONE, NUD_INCOMPLETE, NUD_REACHABLE, NUD_STALE, NUD_FAILED };

typedef struct __attribute__((packed)) arphdr {
    be16 htype;
    be16 ptype;
    uint8_t hlen;
    uint8_t plen;
    be16 oper;
    uint8_t sha[ETH_ALEN];
    be32 spa;
    uint8_t tha[ETH_ALEN];
    be32 tpa;
} arphdr_t;

typedef struct neigh {
    int state;                  // NUD_NONE: free slot
    netdev_t *dev;
    be32 ip;
    uint8_t mac[ETH_ALEN];
    uint64_t confirmed;         // clock_ns of the last answer
    uint64_t probed;            // last request sent
    uint64_t updated;           // last state change
    int probes;
    netbuf_queue_t queue;
} neigh_t;

static neigh_t table[NEIGH_MAX];
static spinlock_t neigh_lock = SPINLOCK_INIT("neigh");
static uint64_t dropped;        // packets that waited for an answer that never came

/* ------------------------------------------------------------------------- */
/* Sending ARP                                                               */
/* ------------------------------------------------------------------------- */

static void arp_send(netdev_t *dev, int op, be32 tip, const uint8_t *tha, const uint8_t *dest, be32 sip) {
    netbuf_t *nb = netbuf_alloc(sizeof(arphdr_t), dev->hard_header_len + 16);
    if(nb == NULL)
        return;
    arphdr_t *a = (arphdr_t *) netbuf_put(nb, sizeof(arphdr_t));
    a->htype = htons(ARPHRD_ETHER);
    a->ptype = htons(ETH_P_IP);
    a->hlen = ETH_ALEN;
    a->plen = 4;
    a->oper = htons(op);
    memcpy(a->sha, dev->dev_addr, ETH_ALEN);
    a->spa = sip;
    if(tha)
        memcpy(a->tha, tha, ETH_ALEN);
    else
        memset(a->tha, 0, ETH_ALEN);
    a->tpa = tip;
    nb->dev = dev;
    if(dev->header_ops->create(nb, dev, ETH_P_ARP, dest ? dest : dev->broadcast) < 0) {
        netbuf_free(nb);
        return;
    }
    dev_queue_xmit(nb);
}

// A request for ip; dest NULL: broadcast, else unicast to a MAC we had
static void arp_solicit(netdev_t *dev, be32 ip, const uint8_t *dest) {
    be32 sip = inet_dev_addr(dev);
    if(sip)
        arp_send(dev, ARPOP_REQUEST, ip, NULL, dest, sip);
}

void arp_announce(netdev_t *dev, be32 addr) {
    if(netdev_running(dev))
        arp_send(dev, ARPOP_REQUEST, addr, NULL, NULL, addr);
}

/* ------------------------------------------------------------------------- */
/* The table (neigh_lock held)                                               */
/* ------------------------------------------------------------------------- */

static neigh_t *find(netdev_t *dev, be32 ip) {
    for(int i = 0; i < NEIGH_MAX; i++)
        if(table[i].state != NUD_NONE && table[i].dev == dev && table[i].ip == ip)
            return &table[i];
    return NULL;
}

// A free slot, else the least recently confirmed entry without waiting packets
static neigh_t *create(netdev_t *dev, be32 ip, uint64_t now, netbuf_queue_t *drop) {
    neigh_t *e = NULL;
    for(int i = 0; i < NEIGH_MAX && !e; i++)
        if(table[i].state == NUD_NONE)
            e = &table[i];
    for(int i = 0; i < NEIGH_MAX && !e; i++)
        if(table[i].state != NUD_INCOMPLETE && (e == NULL || table[i].confirmed < e->confirmed))
            e = &table[i];
    if(e == NULL)
        e = &table[0];
    while(e->queue.count)
        nbq_push(drop, nbq_pop(&e->queue));
    memset(e, 0, sizeof(*e));
    e->dev = dev;
    e->ip = ip;
    e->updated = now;
    return e;
}

static void set_state(neigh_t *e, int state, uint64_t now) {
    e->state = state;
    e->updated = now;
    e->probes = 0;
}

/* ------------------------------------------------------------------------- */
/* Output                                                                    */
/* ------------------------------------------------------------------------- */

static int xmit_to(netdev_t *dev, netbuf_t *nb, const uint8_t *mac) {
    nb->dev = dev;
    if(dev->header_ops->create(nb, dev, ETH_P_IP, mac) < 0) {
        netbuf_free(nb);
        return -ENOBUFS;
    }
    return dev_queue_xmit(nb);
}

int neigh_output(netdev_t *dev, be32 next_hop, netbuf_t *nb) {
    if(dev->flags & IFF_NOARP)
        return xmit_to(dev, nb, NULL);         // lo: its own (zero) address
    // Broadcast and multicast need no ARP
    if(next_hop == 0xFFFFFFFFU || inet_addr_type(next_hop) == RTN_BROADCAST)
        return xmit_to(dev, nb, dev->broadcast);
    if((next_hop & 0xF0) == 0xE0) {
        uint32_t h = ntohl(next_hop);
        uint8_t mac[ETH_ALEN] = {0x01, 0x00, 0x5E, (uint8_t) ((h >> 16) & 0x7F), (uint8_t) (h >> 8), (uint8_t) h};
        return xmit_to(dev, nb, mac);
    }

    uint64_t now = clock_ns();
    netbuf_queue_t drop = NETBUF_QUEUE_INIT;
    uint8_t mac[ETH_ALEN];
    int send = 0, ask = 0, unicast_probe = 0, r = 0;
    uint64_t f = spin_lock_irqsave(&neigh_lock);
    neigh_t *e = find(dev, next_hop);
    if(e && e->state == NUD_FAILED && now - e->updated >= FAILED_NS)
        set_state(e, NUD_INCOMPLETE, now);      // ask again
    if(e == NULL) {
        e = create(dev, next_hop, now, &drop);
        set_state(e, NUD_INCOMPLETE, now);
    }
    switch(e->state) {
    case NUD_REACHABLE:
    case NUD_STALE:
        if(e->state == NUD_REACHABLE && now - e->confirmed >= REACHABLE_NS) {
            set_state(e, NUD_STALE, now);
            e->probed = 0;
        }
        memcpy(mac, e->mac, ETH_ALEN);
        send = 1;
        if(e->state == NUD_STALE && now - e->probed >= RETRANS_NS) {
            e->probed = now;
            e->probes++;
            ask = unicast_probe = 1;
        }
        break;
    case NUD_INCOMPLETE:
        if(e->queue.count >= NEIGH_QUEUE_MAX) {
            nbq_push(&drop, nbq_pop(&e->queue));
            dropped++;
        }
        nbq_push(&e->queue, nb);
        if(e->probes == 0 || now - e->probed >= RETRANS_NS) {
            e->probed = now;
            e->probes++;
            ask = 1;
        }
        break;
    default:            // FAILED
        r = -EHOSTUNREACH;
        nbq_push(&drop, nb);
        break;
    }
    spin_unlock_irqrestore(&neigh_lock, f);

    netdev_stat_add(&dev->stats.tx_dropped, drop.count);
    nbq_purge(&drop);
    if(ask)
        arp_solicit(dev, next_hop, unicast_probe ? mac : NULL);
    if(send)
        return xmit_to(dev, nb, mac);
    return r;
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static void arp_rcv(netbuf_t *nb) {
    netdev_t *dev = nb->dev;
    arphdr_t *a = (arphdr_t *) nb->data;
    if(nb->len < sizeof(arphdr_t) || ntohs(a->htype) != ARPHRD_ETHER || ntohs(a->ptype) != ETH_P_IP ||
       a->hlen != ETH_ALEN || a->plen != 4 || (dev->flags & IFF_NOARP) || nb->pkt_type == PACKET_OTHERHOST) {
        netbuf_free(nb);
        return;
    }
    int op = ntohs(a->oper);
    be32 sip = a->spa, tip = a->tpa;
    uint8_t sha[ETH_ALEN];
    memcpy(sha, a->sha, ETH_ALEN);
    netbuf_free(nb);

    be32 local = inet_dev_addr(dev);
    // A probe (sender 0.0.0.0), a group MAC or our own frame: nothing to learn
    if(sip == 0 || (sha[0] & 1) || memcmp(sha, dev->dev_addr, ETH_ALEN) == 0 ||
       inet_addr_type(sip) != RTN_UNICAST) {
        if(op == ARPOP_REQUEST && local && tip == local && sip == 0)
            arp_send(dev, ARPOP_REPLY, sip, sha, sha, local);     // answer address probes
        return;
    }
    int for_us = local && tip == local;

    // RFC 826: update the sender's entry if we have it; add it if the packet
    // is for us (it will talk to us). Its waiting packets go now
    uint64_t now = clock_ns();
    netbuf_queue_t out = NETBUF_QUEUE_INIT, drop = NETBUF_QUEUE_INIT;
    uint64_t f = spin_lock_irqsave(&neigh_lock);
    neigh_t *e = find(dev, sip);
    if(e == NULL && for_us)
        e = create(dev, sip, now, &drop);
    if(e) {
        memcpy(e->mac, sha, ETH_ALEN);
        e->confirmed = now;
        set_state(e, NUD_REACHABLE, now);
        while(e->queue.count)
            nbq_push(&out, nbq_pop(&e->queue));
    }
    spin_unlock_irqrestore(&neigh_lock, f);
    nbq_purge(&drop);

    if(op == ARPOP_REQUEST && for_us)
        arp_send(dev, ARPOP_REPLY, sip, sha, sha, local);
    netbuf_t *p;
    while((p = nbq_pop(&out)))
        xmit_to(dev, p, sha);
}

/* ------------------------------------------------------------------------- */
/* Timers and events                                                         */
/* ------------------------------------------------------------------------- */

static void arp_timer(uint64_t now) {
    struct { netdev_t *dev; be32 ip; int unicast; uint8_t mac[ETH_ALEN]; } ask[NEIGH_MAX];
    int nask = 0;
    netdev_t *unanswered = NULL;
    netbuf_queue_t drop = NETBUF_QUEUE_INIT;
    uint64_t f = spin_lock_irqsave(&neigh_lock);
    for(int i = 0; i < NEIGH_MAX; i++) {
        neigh_t *e = &table[i];
        if(e->state == NUD_INCOMPLETE && now - e->probed >= RETRANS_NS) {
            if(e->probes >= NEIGH_PROBES) {
                dropped += e->queue.count;
                netdev_stat_add(&e->dev->stats.tx_dropped, e->queue.count);
                while(e->queue.count)
                    nbq_push(&drop, nbq_pop(&e->queue));
                set_state(e, NUD_FAILED, now);
                unanswered = e->dev;
            } else {
                e->probed = now;
                e->probes++;
                ask[nask].dev = e->dev;
                ask[nask].ip = e->ip;
                ask[nask++].unicast = 0;
            }
        } else if(e->state == NUD_STALE && e->probes > 0 && now - e->probed >= RETRANS_NS) {
            if(e->probes >= NEIGH_PROBES) {
                set_state(e, NUD_NONE, now);   // gone
            } else {
                e->probed = now;
                e->probes++;
                ask[nask].dev = e->dev;
                ask[nask].ip = e->ip;
                memcpy(ask[nask].mac, e->mac, ETH_ALEN);
                ask[nask++].unicast = 1;
            }
        } else if(e->state == NUD_FAILED && now - e->updated >= FAILED_NS) {
            set_state(e, NUD_NONE, now);
        }
    }
    spin_unlock_irqrestore(&neigh_lock, f);
    nbq_purge(&drop);
    if(unanswered)
        netdev_event_post(unanswered, NETCTL_EV_UNANSWERED);
    for(int i = 0; i < nask; i++)
        arp_solicit(ask[i].dev, ask[i].ip, ask[i].unicast ? ask[i].mac : NULL);
}

// An interface that goes down forgets its neighbours (and their waiting packets)
static void arp_event(netdev_t *dev, int event) {
    if(event != NETDEV_DOWN)
        return;
    netbuf_queue_t drop = NETBUF_QUEUE_INIT;
    uint64_t f = spin_lock_irqsave(&neigh_lock);
    for(int i = 0; i < NEIGH_MAX; i++) {
        if(table[i].state != NUD_NONE && table[i].dev == dev) {
            while(table[i].queue.count)
                nbq_push(&drop, nbq_pop(&table[i].queue));
            table[i].state = NUD_NONE;
        }
    }
    spin_unlock_irqrestore(&neigh_lock, f);
    nbq_purge(&drop);
}

uint64_t arp_dropped(void) {
    return __atomic_load_n(&dropped, __ATOMIC_RELAXED);
}

_Static_assert(NETCTL_NEIGHBOR_INCOMPLETE == NUD_INCOMPLETE && NETCTL_NEIGHBOR_REACHABLE == NUD_REACHABLE &&
               NETCTL_NEIGHBOR_STALE == NUD_STALE && NETCTL_NEIGHBOR_FAILED == NUD_FAILED,
               "NETCTL_NEIGHBOR_* are the states here");

void arp_list(info_buf_t *b) {
    uint64_t f = spin_lock_irqsave(&neigh_lock);
    for(int i = 0; i < NEIGH_MAX; i++) {
        neigh_t *e = &table[i];
        netctl_neighbor_t *r = e->state != NUD_NONE ? info_next(b) : NULL;
        if(r == NULL)
            continue;
        r->ifindex = (uint32_t) e->dev->ifindex;
        r->state = (uint8_t) e->state;
        r->waiting = (uint16_t) e->queue.count;
        netctl_ip4(&r->address, e->ip, 32);
        r->mac_len = ETH_ALEN;
        if(e->state == NUD_REACHABLE || e->state == NUD_STALE)
            memcpy(r->mac, e->mac, ETH_ALEN);
    }
    spin_unlock_irqrestore(&neigh_lock, f);
}

/**
 * /proc/net/arp in Linux's format (flags 0x2: complete), plus the state
 */
void arp_text(textbuf_t *t) {
    static const char *names[] = {"NONE", "INCOMPLETE", "REACHABLE", "STALE", "FAILED"};
    info_buf_t b;
    if(info_gather(arp_list, sizeof(netctl_neighbor_t), 0xFFFFFFFFu, &b) < 0)
        return;
    tb_printf(t, "IP address       HW type     Flags       HW address            Mask     Device   State\n");
    netctl_neighbor_t *e = (netctl_neighbor_t *) b.rec;
    for(uint32_t i = 0; i < info_stored(&b); i++, e++) {
        uint8_t *ip = e->address.addr, *m = e->mac;
        char addr[16];
        snprintf(addr, sizeof(addr), "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
        int complete = e->state == NUD_REACHABLE || e->state == NUD_STALE;
        netdev_t *dev = netdev_by_index((int) e->ifindex);
        tb_printf(t, "%-16s 0x1         0x%-9x %02x:%02x:%02x:%02x:%02x:%02x     *        %-8s %s", addr,
                  complete ? 2 : 0, m[0], m[1], m[2], m[3], m[4], m[5], dev ? dev->name : "?", names[e->state]);
        if(e->waiting)
            tb_printf(t, " (%u waiting)", e->waiting);
        tb_printf(t, "\n");
    }
    kfree(b.rec);
    if(arp_dropped())
        tb_printf(t, "# %lu packets dropped without an answer\n", (unsigned long) arp_dropped());
}

void arp_init() {
    netdev_add_protocol(ETH_P_ARP, arp_rcv);
    net_timer_register(arp_timer);
    netdev_notifier_register(arp_event);
}
