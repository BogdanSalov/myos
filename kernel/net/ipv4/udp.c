/*
 * UDP (RFC 768): the bound sockets in a list under udp_lock, the checksum
 * with the pseudo header, port unreachable for datagrams nobody waits for.
 * A unicast datagram goes to the best matching socket (connected > bound to
 * the address > bound to any); a broadcast one too (no copies to several).
 */
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/icmp.h>
#include <net/netctl.h>
#include <net/route.h>
#include <proc/info.h>
#include <proc/spinlock.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/netinet/in.h>

#define UDP_HLEN        8
#define UDP_MAX_PAYLOAD 65507
#define EPHEMERAL_LOW   32768       // Linux's ip_local_port_range
#define EPHEMERAL_HIGH  60999

typedef struct __attribute__((packed)) udphdr {
    be16 source;
    be16 dest;
    be16 len;
    uint16_t check;
} udphdr_t;

net_udp_stats_t udp_mib;
#define UDP_INC(field) __atomic_add_fetch(&udp_mib.field, 1, __ATOMIC_RELAXED)

static inet_sock_t *socks;
static spinlock_t udp_lock = SPINLOCK_INIT("udp");
static uint16_t rover = EPHEMERAL_LOW;

static uint16_t udp_csum(be32 saddr, be32 daddr, const void *udp, size_t len) {
    uint8_t pseudo[12];
    memcpy(pseudo, &saddr, 4);
    memcpy(pseudo + 4, &daddr, 4);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_UDP;
    pseudo[10] = (uint8_t) (len >> 8);
    pseudo[11] = (uint8_t) len;
    return csum_fold(csum_add(csum_add(0, pseudo, 12), udp, len));
}

// Is port taken for sk's address? (udp_lock held)
static int port_used(inet_sock_t *sk, be16 port) {
    for(inet_sock_t *o = socks; o; o = o->next) {
        if(o == sk || o->lport != port)
            continue;
        if(o->laddr && sk->laddr && o->laddr != sk->laddr)
            continue;               // different addresses
        if(o->reuse && sk->reuse)
            continue;
        return 1;
    }
    return 0;
}

static int udp_get_port(inet_sock_t *sk, be16 port) {
    int r = 0;
    uint64_t f = spin_lock_irqsave(&udp_lock);
    if(port == 0) {
        int span = EPHEMERAL_HIGH - EPHEMERAL_LOW + 1;
        for(int i = 0; i < span && port == 0; i++) {
            uint16_t p = rover;
            rover = rover >= EPHEMERAL_HIGH ? EPHEMERAL_LOW : rover + 1;
            if(!port_used(sk, htons(p)))
                port = htons(p);
        }
        if(port == 0)
            r = -EADDRINUSE;
    } else if(port_used(sk, port)) {
        r = -EADDRINUSE;
    }
    if(r == 0) {
        sk->lport = port;
        sk->bound = 1;
        sk->next = socks;
        socks = sk;
    }
    spin_unlock_irqrestore(&udp_lock, f);
    return r;
}

static void udp_unhash(inet_sock_t *sk) {
    uint64_t f = spin_lock_irqsave(&udp_lock);
    for(inet_sock_t **pp = &socks; *pp; pp = &(*pp)->next) {
        if(*pp == sk) {
            *pp = sk->next;
            break;
        }
    }
    sk->bound = 0;
    spin_unlock_irqrestore(&udp_lock, f);
}

// The best socket for a datagram (udp_lock held)
static inet_sock_t *lookup(netdev_t *dev, be32 saddr, be16 sport, be32 daddr, be16 dport) {
    inet_sock_t *best = NULL;
    int best_score = -1;
    for(inet_sock_t *sk = socks; sk; sk = sk->next) {
        if(sk->lport != dport || (sk->laddr && sk->laddr != daddr) || (sk->bound_dev && sk->bound_dev != dev))
            continue;
        if(sk->connected && (sk->raddr != saddr || sk->rport != sport))
            continue;
        int score = (sk->laddr ? 2 : 0) + (sk->connected ? 4 : 0);
        if(score > best_score) {
            best = sk;
            best_score = score;
        }
    }
    return best;
}

static void udp_rcv(netbuf_t *nb) {
    iphdr_t *ip = ip_hdr(nb);
    udphdr_t *uh = (udphdr_t *) nb->data;
    size_t ulen = nb->len >= UDP_HLEN ? ntohs(uh->len) : 0;
    if(ulen < UDP_HLEN || ulen > nb->len ||
       (uh->check && udp_csum(ip->saddr, ip->daddr, uh, ulen) != 0)) {
        UDP_INC(InErrors);
        netbuf_free(nb);
        return;
    }
    if(nb->len > ulen)
        netbuf_trim(nb, ulen);
    be16 sport = uh->source, dport = uh->dest;
    uint64_t f = spin_lock_irqsave(&udp_lock);
    inet_sock_t *sk = lookup(nb->dev, ip->saddr, sport, ip->daddr, dport);
    if(sk) {
        netbuf_pull(nb, UDP_HLEN);  // data at the payload, transport_header stays
        UDP_INC(InDatagrams);
        if(inet_deliver(sk, nb) < 0)
            UDP_INC(RcvbufErrors);
        spin_unlock_irqrestore(&udp_lock, f);
        return;
    }
    spin_unlock_irqrestore(&udp_lock, f);
    UDP_INC(NoPorts);
    icmp_send(nb, ICMP_DEST_UNREACH, ICMP_PORT_UNREACH);   // not for broadcasts (icmp_send checks)
    netbuf_free(nb);
}

static int64_t udp_sendmsg(inet_sock_t *sk, sock_msg_t *m, be32 daddr, be16 dport, int flags) {
    (void) flags;
    uint64_t len = iov_total(m->iov, m->niov);
    if(len > UDP_MAX_PAYLOAD)
        return -EMSGSIZE;
    if(dport == 0)
        return -EINVAL;
    rtable_t rt;
    int r = ip_route_output_dev(daddr, sk->laddr, sk->bound_dev, &rt);
    if(r < 0) {
        IP_INC(OutNoRoutes);
        return r;
    }
    if(rt.type == RTN_BROADCAST && !sk->broadcast)
        return -EACCES;
    netbuf_t *nb = netbuf_alloc(UDP_HLEN + len, IP_MAX_HEADERS);
    if(nb == NULL)
        return -ENOBUFS;
    udphdr_t *uh = (udphdr_t *) netbuf_put(nb, UDP_HLEN + len);
    iov_from(m->iov, m->niov, uh + 1, len);
    uh->source = sk->lport;
    uh->dest = dport;
    uh->len = htons((uint16_t) (UDP_HLEN + len));
    uh->check = 0;
    uh->check = udp_csum(rt.src, daddr, uh, UDP_HLEN + len);
    if(uh->check == 0)
        uh->check = 0xFFFF;         // 0 means "no checksum"
    nb->transport_header = nb->data;
    UDP_INC(OutDatagrams);
    r = ip_output(nb, &rt, rt.src, daddr, IPPROTO_UDP, (uint8_t) sk->ttl);
    return r < 0 ? r : (int64_t) len;
}

static be16 udp_src_port(netbuf_t *nb) {
    return ((udphdr_t *) nb->transport_header)->source;
}

/**
 * ICMP error about a datagram we sent: reported to a connected socket only
 * (like Linux without IP_RECVERR)
 */
void udp_err(be32 saddr, be32 daddr, const uint8_t *l4, int err) {
    const udphdr_t *uh = (const udphdr_t *) l4;
    uint64_t f = spin_lock_irqsave(&udp_lock);
    for(inet_sock_t *sk = socks; sk; sk = sk->next) {
        if(sk->lport == uh->source && sk->connected && sk->raddr == daddr && sk->rport == uh->dest &&
           (!sk->laddr || sk->laddr == saddr)) {
            inet_set_err(sk, err);
            break;
        }
    }
    spin_unlock_irqrestore(&udp_lock, f);
}

const inet_proto_t udp_prot = {
    .protocol = IPPROTO_UDP,
    .get_port = udp_get_port,
    .unhash = udp_unhash,
    .sendmsg = udp_sendmsg,
    .src_port = udp_src_port,
};

void udp_list(info_buf_t *b) {
    uint64_t f = spin_lock_irqsave(&udp_lock);
    for(inet_sock_t *sk = socks; sk; sk = sk->next) {
        netctl_socket_t *r = info_next(b);
        if(r == NULL)
            continue;
        r->protocol = IPPROTO_UDP;
        r->state = sk->connected ? NETCTL_TCP_ESTABLISHED : NETCTL_TCP_CLOSED;
        r->error = sk->err;
        netctl_ip4(&r->local, sk->laddr, 32);
        netctl_ip4(&r->remote, sk->raddr, 32);
        r->local_port = ntohs(sk->lport);
        r->remote_port = ntohs(sk->rport);
        r->receive_queue = (uint32_t) sk->rxq.bytes;
        r->drops = sk->drops;
    }
    spin_unlock_irqrestore(&udp_lock, f);
}

/**
 * /proc/net/udp (Linux's columns that mean something here)
 */
void udp_text(textbuf_t *t) {
    info_buf_t b;
    if(info_gather(udp_list, sizeof(netctl_socket_t), 0xFFFFFFFFu, &b) < 0)
        return;
    tb_printf(t, "  sl  local_address rem_address   st rx_queue drops\n");
    netctl_socket_t *s = (netctl_socket_t *) b.rec;
    for(uint32_t i = 0; i < info_stored(&b); i++, s++)
        tb_printf(t, "%4u: %08X:%04X %08X:%04X %02X %08X %lu\n", i, netctl_ip4_addr(&s->local), s->local_port,
                  netctl_ip4_addr(&s->remote), s->remote_port, s->state, s->receive_queue, (unsigned long) s->drops);
    kfree(b.rec);
}

void udp_text_snmp(textbuf_t *t) {
    net_udp_stats_t m = udp_mib;
    tb_printf(t, "Udp: InDatagrams NoPorts InErrors OutDatagrams RcvbufErrors\n");
    tb_printf(t, "Udp: %lu %lu %lu %lu %lu\n", (unsigned long) m.InDatagrams, (unsigned long) m.NoPorts,
              (unsigned long) m.InErrors, (unsigned long) m.OutDatagrams, (unsigned long) m.RcvbufErrors);
}

void udp_init() {
    inet_add_protocol(IPPROTO_UDP, udp_rcv);
}
