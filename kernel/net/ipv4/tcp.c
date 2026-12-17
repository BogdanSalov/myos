/*
 * A deliberately small first TCP implementation (RFC 793 / RFC 9293 core):
 * IPv4 checksum validation, active/passive open, sequence/ACK processing,
 * in-order stream receive, FIN and RST. No options, congestion control,
 * retransmission timer, SACK, window scaling or fragmentation yet.
 */
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/route.h>
#include <net/devinet.h>
#include <net/socket.h>
#include <net/uaccess.h>
#include <fs/poll.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/waitq.h>
#include <mm/kheap.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/netinet/in.h>
#include <shared/poll.h>

#define TCP_HLEN 20
#define TCP_MSS  1200
#define TCP_RCVBUF (64 * 1024)
#define TCP_RETRIES 3
#define TCP_RTO_NS (500ULL * NSEC_PER_MSEC)

enum { TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RECEIVED,
       TCP_ESTABLISHED, TCP_FIN_WAIT, TCP_CLOSE_WAIT, TCP_LAST_ACK };

typedef struct __attribute__((packed)) tcp_hdr {
    be16 source, dest;
    uint32_t seq, ack;
    uint8_t offset, flags;
    be16 window, check, urgent;
} tcp_hdr_t;

#define TF_FIN 0x01
#define TF_SYN 0x02
#define TF_RST 0x04
#define TF_PSH 0x08
#define TF_ACK 0x10

typedef struct tcp_conn tcp_conn_t;
struct tcp_conn {
    socket_t *sock;
    spinlock_t lock;
    waitq_t rx_wq, state_wq, accept_wq;
    int state, err, shut_rd, shut_wr;
    int backlog, pending;
    be32 laddr, raddr;
    be16 lport, rport;
    uint32_t snd_una, snd_nxt, rcv_nxt, iss;
    uint32_t snd_wnd;
    netbuf_queue_t rxq;
    uint32_t rx_bytes;
    tcp_conn_t *next;
    tcp_conn_t *parent;
    tcp_conn_t *accept_head, *accept_tail, *accept_next;
};

static tcp_conn_t *tcp_socks;
static spinlock_t tcp_lock = SPINLOCK_INIT("tcp");
static uint16_t tcp_rover = 49152;

static uint16_t tcp_checksum(be32 src, be32 dst, const void *segment, size_t len) {
    uint8_t pseudo[12];
    memcpy(pseudo, &src, 4);
    memcpy(pseudo + 4, &dst, 4);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_TCP;
    pseudo[10] = (uint8_t)(len >> 8);
    pseudo[11] = (uint8_t)len;
    return csum_fold(csum_add(csum_add(0, pseudo, sizeof(pseudo)), segment, len));
}

static tcp_conn_t *tc(socket_t *s) { return (tcp_conn_t *)s->sk; }

static void tcp_wake(tcp_conn_t *c) {
    waitq_wake(&c->rx_wq);
    waitq_wake(&c->state_wq);
    waitq_wake(&c->accept_wq);
    poll_notify();
}

static tcp_conn_t *tcp_lookup(be32 src, be16 sport, be32 dst, be16 dport) {
    tcp_conn_t *wild = NULL;
    for(tcp_conn_t *c = tcp_socks; c; c = c->next) {
        if(c->lport != dport || (c->laddr && c->laddr != dst))
            continue;
        if(c->state == TCP_LISTEN) { wild = c; continue; }
        if(c->raddr == src && c->rport == sport)
            return c;
    }
    return wild;
}

static int tcp_port_used(be32 addr, be16 port) {
    for(tcp_conn_t *c = tcp_socks; c; c = c->next)
        if(c->lport == port && (!addr || !c->laddr || addr == c->laddr))
            return 1;
    return 0;
}

static int tcp_bind_port(tcp_conn_t *c, be16 port) {
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    if(port == 0) {
        for(unsigned i = 0; i < 16384; i++) {
            uint16_t p = tcp_rover++;
            if(tcp_rover < 49152) tcp_rover = 49152;
            if(!tcp_port_used(c->laddr, htons(p))) { port = htons(p); break; }
        }
    }
    if(port == 0 || tcp_port_used(c->laddr, port)) {
        spin_unlock_irqrestore(&tcp_lock, f);
        return -EADDRINUSE;
    }
    c->lport = port;
    c->next = tcp_socks;
    tcp_socks = c;
    spin_unlock_irqrestore(&tcp_lock, f);
    return 0;
}

static void tcp_unhash(tcp_conn_t *c) {
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    tcp_conn_t **p = &tcp_socks;
    while(*p && *p != c) p = &(*p)->next;
    if(*p) *p = c->next;
    c->next = NULL;
    spin_unlock_irqrestore(&tcp_lock, f);
}

static int tcp_xmit(tcp_conn_t *c, uint8_t flags, uint32_t seq,
                    uint32_t ack, const void *data, size_t len) {
    rtable_t rt;
    int r = ip_route_output(c->raddr, c->laddr, &rt);
    if(r < 0) return r;
    netbuf_t *nb = netbuf_alloc(TCP_HLEN + len, IP_MAX_HEADERS);
    if(!nb) return -ENOBUFS;
    tcp_hdr_t *h = (tcp_hdr_t *)netbuf_put(nb, TCP_HLEN + len);
    memset(h, 0, TCP_HLEN);
    h->source = c->lport;
    h->dest = c->rport;
    h->seq = htonl(seq);
    h->ack = htonl(ack);
    h->offset = 5U << 4;
    h->flags = flags;
    h->window = htons((uint16_t)(TCP_RCVBUF - c->rx_bytes > 65535 ? 65535 : TCP_RCVBUF - c->rx_bytes));
    if(len) memcpy(h + 1, data, len);
    h->check = tcp_checksum(rt.src, c->raddr, h, TCP_HLEN + len);
    nb->transport_header = nb->data;
    return ip_output(nb, &rt, rt.src, c->raddr, IPPROTO_TCP, 0);
}

static void tcp_ack(tcp_conn_t *c) {
    tcp_xmit(c, TF_ACK, c->snd_nxt, c->rcv_nxt, NULL, 0);
}

/* RFC reset generation for a segment that has no matching connection. */
static void tcp_reset_reply(const iphdr_t *ip, const tcp_hdr_t *in, size_t payload_len) {
    if(in->flags & TF_RST) return;
    tcp_conn_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.laddr = ip->daddr; tmp.raddr = ip->saddr;
    tmp.lport = in->dest; tmp.rport = in->source;
    uint32_t seq = 0, ack = 0;
    uint8_t flags = TF_RST;
    if(in->flags & TF_ACK) {
        seq = ntohl(in->ack);
    } else {
        ack = ntohl(in->seq) + (uint32_t)payload_len;
        if(in->flags & TF_SYN) ack++;
        if(in->flags & TF_FIN) ack++;
        flags |= TF_ACK;
    }
    tcp_xmit(&tmp, flags, seq, ack, NULL, 0);
}

static void tcp_rcv(netbuf_t *nb) {
    iphdr_t *ip = ip_hdr(nb);
    if(nb->len < TCP_HLEN) { netbuf_free(nb); return; }
    tcp_hdr_t *h = (tcp_hdr_t *)nb->data;
    size_t hlen = (size_t)(h->offset >> 4) * 4;
    if(hlen < TCP_HLEN || hlen > nb->len ||
       tcp_checksum(ip->saddr, ip->daddr, h, nb->len) != 0) {
        netbuf_free(nb); return;
    }
    be16 sport = h->source, dport = h->dest;
    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    uint8_t flags = h->flags;
    size_t plen = nb->len - hlen;
    tcp_conn_t *c;
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    c = tcp_lookup(ip->saddr, sport, ip->daddr, dport);
    tcp_conn_t *child = NULL;
    if(c && c->state == TCP_LISTEN && (flags & TF_SYN)) {
        child = kmalloc(sizeof(*child));
        if(child) {
            memset(child, 0, sizeof(*child));
            child->lock = (spinlock_t)SPINLOCK_INIT("tcp child");
            child->rx_wq = (waitq_t)WAITQ_INIT;
            child->state_wq = (waitq_t)WAITQ_INIT;
            child->accept_wq = (waitq_t)WAITQ_INIT;
            child->state = TCP_SYN_RECEIVED;
            child->laddr = ip->daddr; child->lport = dport;
            child->raddr = ip->saddr; child->rport = sport;
            child->rcv_nxt = seq + 1;
            child->iss = (uint32_t)clock_ns();
            child->snd_una = child->iss;
            child->snd_nxt = child->iss + 1;
            child->parent = c;
            child->next = tcp_socks; tcp_socks = child;
        }
        spin_unlock_irqrestore(&tcp_lock, f);
        if(child) tcp_xmit(child, TF_SYN | TF_ACK, child->iss, child->rcv_nxt, NULL, 0);
        netbuf_free(nb);
        return;
    }
    spin_unlock_irqrestore(&tcp_lock, f);
    if(!c) { tcp_reset_reply(ip, h, plen); netbuf_free(nb); return; }

    f = spin_lock_irqsave(&c->lock);
    if(flags & TF_RST) {
        c->err = c->state == TCP_SYN_SENT ? ECONNREFUSED : ECONNRESET; c->state = TCP_CLOSED;
        spin_unlock_irqrestore(&c->lock, f); tcp_wake(c); netbuf_free(nb); return;
    }
    if(c->state == TCP_SYN_RECEIVED && (flags & TF_SYN) && seq + 1 == c->rcv_nxt) {
        uint32_t syn_seq = c->iss, syn_ack = c->rcv_nxt;
        spin_unlock_irqrestore(&c->lock, f);
        tcp_xmit(c, TF_SYN | TF_ACK, syn_seq, syn_ack, NULL, 0);
        netbuf_free(nb);
        return;
    }
    if(c->state == TCP_SYN_SENT && (flags & (TF_SYN | TF_ACK)) == (TF_SYN | TF_ACK) &&
       ack == c->snd_nxt) {
        c->snd_una = ack; c->rcv_nxt = seq + 1; c->state = TCP_ESTABLISHED;
        spin_unlock_irqrestore(&c->lock, f);
        tcp_ack(c); tcp_wake(c); netbuf_free(nb); return;
    }
    if(c->state == TCP_SYN_RECEIVED && (flags & TF_ACK) && ack == c->snd_nxt) {
        c->snd_una = ack; c->state = TCP_ESTABLISHED;
        tcp_conn_t *p = c->parent;
        spin_unlock_irqrestore(&c->lock, f);
        if(p) {
            uint64_t pf = spin_lock_irqsave(&p->lock);
            if(p->pending < p->backlog) {
                c->accept_next = NULL;
                if(p->accept_tail) p->accept_tail->accept_next = c;
                else p->accept_head = c;
                p->accept_tail = c;
                p->pending++;
            } else {
                c->err = ECONNREFUSED;
                c->state = TCP_CLOSED;
            }
            spin_unlock_irqrestore(&p->lock, pf);
            tcp_wake(p);
        }
        netbuf_free(nb); return;
    }
    if(c->state != TCP_ESTABLISHED && c->state != TCP_FIN_WAIT && c->state != TCP_CLOSE_WAIT) {
        spin_unlock_irqrestore(&c->lock, f); netbuf_free(nb); return;
    }
    int ack_advanced = 0;
    if(flags & TF_ACK) {
        if((int32_t)(ack - c->snd_una) > 0 && (int32_t)(ack - c->snd_nxt) <= 0) {
            c->snd_una = ack;
            ack_advanced = 1;
        }
    }
    if(seq == c->rcv_nxt && plen && !c->shut_rd && c->rx_bytes + plen <= TCP_RCVBUF) {
        netbuf_pull(nb, hlen);
        nbq_push(&c->rxq, nb); c->rx_bytes += plen;
        c->rcv_nxt += (uint32_t)plen;
        if(flags & TF_FIN) { c->rcv_nxt++; c->state = TCP_CLOSE_WAIT; }
        spin_unlock_irqrestore(&c->lock, f);
        tcp_ack(c); tcp_wake(c); return;
    }
    if((flags & TF_FIN) && seq == c->rcv_nxt) {
        c->rcv_nxt++; c->state = TCP_CLOSE_WAIT;
        spin_unlock_irqrestore(&c->lock, f);
        tcp_ack(c); tcp_wake(c); netbuf_free(nb); return;
    }
    spin_unlock_irqrestore(&c->lock, f);
    if(ack_advanced) tcp_wake(c);
    if(plen || (flags & TF_FIN)) tcp_ack(c);
    netbuf_free(nb);
}

static int tcp_bind(socket_t *s, const struct sockaddr *a, socklen_t len) {
    if(len < sizeof(struct sockaddr_in)) return -EINVAL;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)a;
    if(sin->sin_family != AF_INET) return -EAFNOSUPPORT;
    tcp_conn_t *c = tc(s);
    if(c->lport) return -EINVAL;
    c->laddr = sin->sin_addr.s_addr;
    if(c->laddr && inet_addr_type(c->laddr) == RTN_UNICAST) return -EADDRNOTAVAIL;
    return tcp_bind_port(c, sin->sin_port);
}

static int tcp_connect(socket_t *s, const struct sockaddr *a, socklen_t len) {
    tcp_conn_t *c = tc(s);
    if(len < sizeof(struct sockaddr_in)) return -EINVAL;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)a;
    if(sin->sin_family != AF_INET || sin->sin_port == 0) return -EINVAL;
    if(c->state != TCP_CLOSED) return -EISCONN;
    c->raddr = sin->sin_addr.s_addr; c->rport = sin->sin_port;
    rtable_t rt;
    int r = ip_route_output(c->raddr, c->laddr, &rt);
    if(r < 0) return r;
    if(!c->laddr) c->laddr = rt.src;
    if(!c->lport && (r = tcp_bind_port(c, 0)) < 0) return r;
    c->iss = (uint32_t)clock_ns();
    c->snd_una = c->iss; c->snd_nxt = c->iss + 1;
    c->state = TCP_SYN_SENT;
    if((r = tcp_xmit(c, TF_SYN, c->iss, 0, NULL, 0)) < 0) { c->state = TCP_CLOSED; return r; }
    for(int attempt = 0; attempt < TCP_RETRIES && c->state == TCP_SYN_SENT; attempt++) {
        uint64_t f = irq_save();
        int w = waitq_sleep_ns(&c->state_wq, TCP_RTO_NS);
        irq_restore(f);
        if(w < 0) { c->state = TCP_CLOSED; return -EINTR; }
        if(c->state == TCP_SYN_SENT)
            tcp_xmit(c, TF_SYN, c->iss, 0, NULL, 0);
    }
    if(c->state == TCP_ESTABLISHED) return 0;
    c->state = TCP_CLOSED;
    return c->err ? -c->err : -ETIMEDOUT;
}

static int tcp_listen(socket_t *s, int backlog) {
    tcp_conn_t *c = tc(s);
    if(c->state != TCP_CLOSED) return -EINVAL;
    if(!c->lport) {
        int r = tcp_bind_port(c, 0); if(r < 0) return r;
    }
    c->backlog = backlog < 1 ? 1 : backlog > SOMAXCONN ? SOMAXCONN : backlog;
    c->state = TCP_LISTEN;
    return 0;
}

static int tcp_accept(socket_t *s, socket_t *ns, int nonblock) {
    tcp_conn_t *p = tc(s);
    uint64_t f = spin_lock_irqsave(&p->lock);
    while(!p->accept_head) {
        if(p->err) { int e = p->err; spin_unlock_irqrestore(&p->lock, f); return -e; }
        if(nonblock) { spin_unlock_irqrestore(&p->lock, f); return -EAGAIN; }
        int w = waitq_sleep_lock(&p->accept_wq, s->rcvtimeo_ns, &p->lock);
        if(w < 0) { spin_unlock_irqrestore(&p->lock, f); return -EINTR; }
        if(w == 1 && !p->accept_head) { spin_unlock_irqrestore(&p->lock, f); return -EAGAIN; }
    }
    tcp_conn_t *c = p->accept_head;
    p->accept_head = c->accept_next;
    if(!p->accept_head) p->accept_tail = NULL;
    p->pending--;
    spin_unlock_irqrestore(&p->lock, f);
    ns->sk = c; ns->ops = s->ops;
    c->sock = ns;
    return 0;
}

static int tcp_getname(socket_t *s, struct sockaddr *a, socklen_t *len, int peer) {
    tcp_conn_t *c = tc(s);
    struct sockaddr_in *sin = (struct sockaddr_in *)a;
    if(peer && c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) return -ENOTCONN;
    memset(sin, 0, sizeof(*sin)); sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = peer ? c->raddr : c->laddr;
    sin->sin_port = peer ? c->rport : c->lport;
    *len = sizeof(*sin); return 0;
}

static int tcp_wait_ack(tcp_conn_t *c, uint32_t end_seq) {
    for(;;) {
        uint32_t wake_seq = waitq_seq(&c->state_wq);
        uint64_t f = spin_lock_irqsave(&c->lock);
        int done = (int32_t)(c->snd_una - end_seq) >= 0;
        int err = c->err;
        int closed = c->state == TCP_CLOSED;
        spin_unlock_irqrestore(&c->lock, f);
        if(done) return 0;
        if(err) return -err;
        if(closed) return -ECONNRESET;
        uint64_t timeout = c->sock && c->sock->sndtimeo_ns ? c->sock->sndtimeo_ns : TCP_RTO_NS;
        uint64_t irq = irq_save();
        int w = waitq_sleep_seq(&c->state_wq, wake_seq, timeout);
        irq_restore(irq);
        if(w < 0) return -EINTR;
        if(w == 1) return -ETIMEDOUT;
    }
}

static int64_t tcp_sendmsg(socket_t *s, sock_msg_t *m, int flags) {
    tcp_conn_t *c = tc(s);
    int nonblock = sock_nonblock(s, flags);
    if(c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) return -ENOTCONN;
    if(c->shut_wr) return -EPIPE;
    if(m->nfds) return -EOPNOTSUPP;
    uint64_t len = iov_total(m->iov, m->niov), sent = 0;
    if(len == 0) return 0;
    uint8_t *buf = kmalloc(TCP_MSS);
    if(!buf) return -ENOMEM;
    while(sent < len) {
        size_t n = len - sent > TCP_MSS ? TCP_MSS : (size_t)(len - sent);
        // Copy this segment from the possibly non-contiguous iovec array.
        uint64_t skip = sent, copied = 0;
        for(uint64_t i = 0; i < m->niov && copied < n; i++) {
            size_t k = m->iov[i].iov_len;
            if(skip >= k) { skip -= k; continue; }
            size_t take = k - (size_t)skip;
            if(take > n - copied) take = n - copied;
            memcpy(buf + copied, (uint8_t *)m->iov[i].iov_base + skip, take);
            copied += take;
            skip = 0;
        }
        if(copied != n) { kfree(buf); return sent ? (int64_t)sent : -EINVAL; }
        uint32_t seq = c->snd_nxt;
        c->snd_nxt += (uint32_t)n;
        int r = -ETIMEDOUT;
        int attempts = nonblock ? 1 : TCP_RETRIES;
        for(int attempt = 0; attempt < attempts; attempt++) {
            r = tcp_xmit(c, TF_ACK | TF_PSH, seq, c->rcv_nxt, buf, n);
            if(r < 0 || nonblock) break;
            r = tcp_wait_ack(c, seq + (uint32_t)n);
            if(r == 0) break;
            if(r != -ETIMEDOUT) break;
        }
        if(r < 0) {
            if(r == -ETIMEDOUT) {
                uint64_t f = spin_lock_irqsave(&c->lock);
                c->err = ETIMEDOUT;
                c->state = TCP_CLOSED;
                spin_unlock_irqrestore(&c->lock, f);
                tcp_wake(c);
            }
            kfree(buf);
            return sent ? (int64_t)sent : r;
        }
        sent += n;
    }
    kfree(buf);
    return (int64_t)sent;
}

static int64_t tcp_recvmsg(socket_t *s, sock_msg_t *m, int flags) {
    tcp_conn_t *c = tc(s);
    process_t *me = get_cur_proc();
    uint64_t f = spin_lock_irqsave(&c->lock);
    while(!c->rxq.head) {
        if(c->err) { int e=c->err; c->err=0; spin_unlock_irqrestore(&c->lock,f); return -e; }
        if(c->state == TCP_CLOSE_WAIT || c->state == TCP_CLOSED || c->shut_rd) {
            spin_unlock_irqrestore(&c->lock,f); return 0;
        }
        if(sock_nonblock(s, flags)) { spin_unlock_irqrestore(&c->lock,f); return -EAGAIN; }
        int w=waitq_sleep_lock(&c->rx_wq,s->rcvtimeo_ns,&c->lock);
        if(w<0 || (me && proc_interrupted(me))) { spin_unlock_irqrestore(&c->lock,f); return -EINTR; }
        if(w==1 && !c->rxq.head) { spin_unlock_irqrestore(&c->lock,f); return -EAGAIN; }
    }
    uint64_t room=iov_total(m->iov,m->niov), done=0;
    while(c->rxq.head && done<room) {
        netbuf_t *nb=c->rxq.head;
        size_t n=nb->len < room-done ? nb->len : (size_t)(room-done);
        // copy from this packet into the caller's iovecs at offset done
        uint64_t skip=done, copied=0;
        for(uint64_t i=0;i<m->niov && copied<n;i++) {
            size_t k=m->iov[i].iov_len;
            if(skip>=k) { skip-=k; continue; }
            size_t take=k-(size_t)skip; if(take>n-copied) take=n-copied;
            memcpy((uint8_t *)m->iov[i].iov_base+skip,nb->data+copied,take);
            copied+=take; skip=0;
        }
        done+=n; c->rx_bytes-=n;
        if(n==nb->len) { nbq_pop(&c->rxq); netbuf_free(nb); }
        else { netbuf_pull(nb,n); break; }
    }
    spin_unlock_irqrestore(&c->lock,f);
    return (int64_t)done;
}

static int tcp_shutdown(socket_t *s, int how) {
    tcp_conn_t *c=tc(s);
    if(c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) return -ENOTCONN;
    if(how==SHUT_RD || how==SHUT_RDWR) c->shut_rd=1;
    if((how==SHUT_WR || how==SHUT_RDWR) && !c->shut_wr) {
        c->shut_wr=1;
        tcp_xmit(c,TF_FIN|TF_ACK,c->snd_nxt,c->rcv_nxt,NULL,0);
        c->snd_nxt++; c->state=TCP_FIN_WAIT;
    }
    tcp_wake(c); return 0;
}

static int tcp_poll(socket_t *s) {
    tcp_conn_t *c=tc(s);
    int ev=0;
    uint64_t f=spin_lock_irqsave(&c->lock);
    if(c->state==TCP_LISTEN ? c->accept_head!=NULL : c->rxq.head!=NULL ||
       c->state==TCP_CLOSE_WAIT || c->state==TCP_CLOSED) ev|=POLLIN;
    if(c->state==TCP_ESTABLISHED && !c->shut_wr) ev|=POLLOUT;
    if(c->err) ev|=POLLERR;
    spin_unlock_irqrestore(&c->lock,f);
    return ev;
}

static void tcp_release(socket_t *s) {
    tcp_conn_t *c=tc(s); if(!c) return;
    tcp_unhash(c);
    nbq_purge(&c->rxq);
    tcp_conn_t *p=c->accept_head;
    while(p) { tcp_conn_t *n=p->accept_next; tcp_unhash(p); nbq_purge(&p->rxq); kfree(p); p=n; }
    s->sk=NULL; kfree(c);
}

static const proto_ops_t tcp_ops = {
    .family=AF_INET, .bind=tcp_bind, .connect=tcp_connect, .listen=tcp_listen,
    .accept=tcp_accept, .getname=tcp_getname, .shutdown=tcp_shutdown,
    .sendmsg=tcp_sendmsg, .recvmsg=tcp_recvmsg, .poll=tcp_poll, .release=tcp_release,
};

int tcp_create(socket_t *s, int protocol) {
    if(protocol && protocol != IPPROTO_TCP) return -EPROTONOSUPPORT;
    tcp_conn_t *c=kmalloc(sizeof(*c)); if(!c) return -ENOMEM;
    memset(c,0,sizeof(*c));
    c->lock=(spinlock_t)SPINLOCK_INIT("tcp socket");
    c->rx_wq=(waitq_t)WAITQ_INIT; c->state_wq=(waitq_t)WAITQ_INIT;
    c->accept_wq=(waitq_t)WAITQ_INIT;
    c->sock=s; c->state=TCP_CLOSED; c->snd_wnd=65535;
    s->protocol=IPPROTO_TCP; s->sk=c; s->ops=&tcp_ops;
    return 0;
}


static const char *tcp_state_name(int state) {
    switch(state) {
        case TCP_ESTABLISHED: return "ESTABLISHED";
        case TCP_LISTEN: return "LISTEN";
        case TCP_SYN_SENT: return "SYN-SENT";
        case TCP_SYN_RECEIVED: return "SYN-RECV";
        case TCP_FIN_WAIT: return "FIN-WAIT";
        case TCP_CLOSE_WAIT: return "CLOSE-WAIT";
        case TCP_LAST_ACK: return "LAST-ACK";
        default: return "CLOSED";
    }
}

/* A consistent diagnostic snapshot of all TCP control blocks. */
void tcp_text(textbuf_t *t) {
    tb_printf(t, "  sl  local_address rem_address   st tx_queue rx_queue\n");
    int i = 0;
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    for(tcp_conn_t *c = tcp_socks; c; c = c->next, i++) {
        uint64_t cf = spin_lock_irqsave(&c->lock);
        tb_printf(t, "%4d: %08X:%04X %08X:%04X %02X %08X %08X %s",
                  i, c->laddr, ntohs(c->lport), c->raddr, ntohs(c->rport),
                  c->state == TCP_ESTABLISHED ? 0x01 :
                  c->state == TCP_SYN_SENT ? 0x02 :
                  c->state == TCP_SYN_RECEIVED ? 0x03 :
                  c->state == TCP_FIN_WAIT ? 0x04 :
                  c->state == TCP_CLOSE_WAIT ? 0x08 :
                  c->state == TCP_LISTEN ? 0x0A :
                  c->state == TCP_LAST_ACK ? 0x09 : 0x07,
                  0, c->rx_bytes, tcp_state_name(c->state));
        if(c->pending)
            tb_printf(t, " pending=%d", c->pending);
        if(c->err)
            tb_printf(t, " error=%d", c->err);
        tb_printf(t, "\n");
        spin_unlock_irqrestore(&c->lock, cf);
    }
    spin_unlock_irqrestore(&tcp_lock, f);
}

void tcp_init(void) {
    inet_add_protocol(IPPROTO_TCP, tcp_rcv);
}
