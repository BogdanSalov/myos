/*
 * Ping sockets: socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP), like Linux's
 * unprivileged ICMP sockets. The program sends an ICMP echo header + data;
 * the kernel puts the socket's identifier (its "port") in the id field and
 * computes the checksum. Echo replies with that identifier come back as
 * ICMP header + data, with the sender as the source address.
 */
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/icmp.h>
#include <net/route.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/netinet/in.h>

static inet_sock_t *socks;
static spinlock_t ping_lock = SPINLOCK_INIT("ping");
static uint16_t rover = 1;

static int used(be16 id) {
    for(inet_sock_t *o = socks; o; o = o->next)
        if(o->lport == id)
            return 1;
    return 0;
}

static int ping_get_port(inet_sock_t *sk, be16 id) {
    int r = 0;
    uint64_t f = spin_lock_irqsave(&ping_lock);
    if(id == 0) {
        for(int i = 0; i < 65535 && id == 0; i++) {
            uint16_t p = rover;
            rover = rover == 65535 ? 1 : rover + 1;
            if(!used(htons(p)))
                id = htons(p);
        }
        if(id == 0)
            r = -EADDRINUSE;
    } else if(used(id)) {
        r = -EADDRINUSE;
    }
    if(r == 0) {
        sk->lport = id;
        sk->bound = 1;
        sk->next = socks;
        socks = sk;
    }
    spin_unlock_irqrestore(&ping_lock, f);
    return r;
}

static void ping_unhash(inet_sock_t *sk) {
    uint64_t f = spin_lock_irqsave(&ping_lock);
    for(inet_sock_t **pp = &socks; *pp; pp = &(*pp)->next) {
        if(*pp == sk) {
            *pp = sk->next;
            break;
        }
    }
    sk->bound = 0;
    spin_unlock_irqrestore(&ping_lock, f);
}

static int64_t ping_sendmsg(inet_sock_t *sk, sock_msg_t *m, be32 daddr, be16 dport, int flags) {
    (void) dport;
    (void) flags;
    uint64_t len = iov_total(m->iov, m->niov);
    if(len < sizeof(struct icmphdr) || len > 65507)
        return -EINVAL;
    rtable_t rt;
    int r = ip_route_output_dev(daddr, sk->laddr, sk->bound_dev, &rt);
    if(r < 0) {
        IP_INC(OutNoRoutes);
        return r;
    }
    if(rt.type == RTN_BROADCAST && !sk->broadcast)
        return -EACCES;
    netbuf_t *nb = netbuf_alloc(len, IP_MAX_HEADERS);
    if(nb == NULL)
        return -ENOBUFS;
    struct icmphdr *h = (struct icmphdr *) netbuf_put(nb, len);
    iov_from(m->iov, m->niov, h, len);
    if(h->type != ICMP_ECHO || h->code != 0) {
        netbuf_free(nb);
        return -EINVAL;
    }
    h->un.echo.id = sk->lport;
    h->checksum = 0;
    h->checksum = net_checksum(h, len);
    ICMP_INC(OutMsgs);
    ICMP_INC(OutEchos);
    r = ip_output(nb, &rt, rt.src, daddr, IPPROTO_ICMP, (uint8_t) sk->ttl);
    return r < 0 ? r : (int64_t) len;
}

static be16 ping_src_port(netbuf_t *nb) {
    (void) nb;
    return 0;
}

void ping_rcv(netbuf_t *nb) {
    struct icmphdr *h = (struct icmphdr *) nb->data;
    be32 daddr = ip_hdr(nb)->daddr;
    uint64_t f = spin_lock_irqsave(&ping_lock);
    for(inet_sock_t *sk = socks; sk; sk = sk->next) {
        if(sk->lport == h->un.echo.id && (!sk->laddr || sk->laddr == daddr) &&
           (!sk->connected || sk->raddr == ip_hdr(nb)->saddr)) {
            inet_deliver(sk, nb);
            spin_unlock_irqrestore(&ping_lock, f);
            return;
        }
    }
    spin_unlock_irqrestore(&ping_lock, f);
    netbuf_free(nb);
}

void ping_err(be32 saddr, be32 daddr, const uint8_t *l4, int err) {
    (void) daddr;
    const struct icmphdr *h = (const struct icmphdr *) l4;
    if(h->type != ICMP_ECHO)
        return;
    uint64_t f = spin_lock_irqsave(&ping_lock);
    for(inet_sock_t *sk = socks; sk; sk = sk->next) {
        if(sk->lport == h->un.echo.id && (!sk->laddr || sk->laddr == saddr)) {
            inet_set_err(sk, err);
            break;
        }
    }
    spin_unlock_irqrestore(&ping_lock, f);
}

const inet_proto_t ping_prot = {
    .protocol = IPPROTO_ICMP,
    .get_port = ping_get_port,
    .unhash = ping_unhash,
    .sendmsg = ping_sendmsg,
    .src_port = ping_src_port,
};
