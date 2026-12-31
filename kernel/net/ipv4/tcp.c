/*
 * TCP (RFC 9293) over IPv4.
 *
 * Each connection (tcp_conn_t) has a 256 KiB send ring and a 256 KiB receive ring.
 * Sending copies the program's data into the send ring and returns; segments
 * leave as the peer's window and the congestion window allow, and stay in the
 * ring until they are acknowledged. Retransmission: RTO from measured RTT
 * (RFC 6298, Karn's rule, exponential backoff), fast retransmit after three
 * duplicate ACKs with NewReno recovery (RFC 6582), slow start and congestion
 * avoidance (RFC 5681, initial window 10 segments, RFC 6928). A zero window
 * from the peer is probed by the persist timer.
 *
 * Receiving: in-order data goes to the receive ring, segments that arrive
 * ahead of a gap wait in a sorted out-of-order list until the gap is filled.
 * The window is the free space of the ring, scaled when both peers negotiate
 * RFC 7323 window scaling. Reading advertises newly available space.
 * SYN and SYN-ACK carry MSS (MTU - 40, at most 1460) and optional WS.
 *
 * Closing: close() sends FIN after the queued data (RST if unread data is
 * left, or SO_LINGER with 0); the connection lives on without its socket
 * ("orphan") through FIN-WAIT, CLOSING, LAST-ACK and TIME-WAIT. Initial
 * sequence numbers and the first ephemeral port are random.
 *
 * Contexts and locks: segments arrive in the "net" kernel thread (tcp_rcv),
 * timers run there too (tcp_timer, ~125 ms), the calls run in the program.
 * tcp_lock guards the connection list; c->lock guards everything in c.
 * Order: tcp_lock -> c->lock, and a child's lock -> its listener's lock.
 * Segments are built under c->lock into a local queue and sent after it is
 * released (tcp_flush). A connection is freed when its last reference goes:
 * the list, the socket (or the listener's accept queue) and short-lived ones
 * taken by lookups and timers.
 *
 * Not done: SACK, timestamps, delayed ACKs, Nagle, urgent
 * data, ICMP errors (path MTU), SYN cookies.
 */
#include <drivers/random.h>
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/netctl.h>
#include <net/route.h>
#include <net/devinet.h>
#include <net/socket.h>
#include <net/uaccess.h>
#include <proc/info.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/waitq.h>
#include <mm/kheap.h>
#include <mm/memory.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/signal.h>
#include <shared/netinet/in.h>
#include <shared/netinet/tcp.h>
#include <shared/net/if.h>
#include <shared/termios.h>
#include <shared/poll.h>

#define TCP_HLEN        20
#define TCP_OPT_MSS_LEN 4
#define TCP_SNDBUF      (256 * 1024)
#define TCP_RCVBUF      (256 * 1024)
#define TCP_MAX_WINDOW  65535U
#define TCP_WS_SHIFT    3U              // represents the receive ring in 8-byte units
#define TCP_OPT_WS_LEN  4U              // NOP + kind/length/shift
#define TCP_MSS_DEFAULT 536U            // RFC 9293: when the peer sends no MSS option
#define TCP_MSS_MAX     1460U           // Ethernet; also caps loopback (one netbuf block)
#define TCP_INIT_CWND   10U             // segments (RFC 6928)
#define TCP_OOO_MAX     64              // segments waiting for a gap

#define MS(x)           ((uint64_t) (x) * NSEC_PER_MSEC)
#define TCP_RTO_INIT    MS(1000)        // RFC 6298
#define TCP_RTO_MIN     MS(200)         // as Linux (RFC 6298 says 1 s)
#define TCP_RTO_MAX     MS(60000)
#define TCP_SYN_RETRIES 6               // ~127 s with backoff, as Linux
#define TCP_SYNACK_RETRIES 5
#define TCP_UNANSWERED  3               // timeouts in a row that make the path suspect
#define TCP_RETRIES     12              // data: several minutes with backoff
#define TCP_TIMEWAIT    MS(60000)
#define TCP_FIN_TIMEOUT MS(60000)       // orphan in FIN-WAIT-2
#define TCP_KEEP_IDLE   7200            // seconds (Linux defaults)
#define TCP_KEEP_INTVL  75
#define TCP_KEEP_CNT    9

enum {
    TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RECEIVED, TCP_ESTABLISHED,
    TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK,
    TCP_TIME_WAIT,
};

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

#define SEQ_LT(a, b)    ((int32_t) ((a) - (b)) < 0)
#define SEQ_LEQ(a, b)   ((int32_t) ((a) - (b)) <= 0)
#define SEQ_GT(a, b)    ((int32_t) ((a) - (b)) > 0)
#define SEQ_GEQ(a, b)   ((int32_t) ((a) - (b)) >= 0)

// A received segment waiting for the gap before it
typedef struct tcp_seg {
    struct tcp_seg *next;
    uint32_t seq;
    int fin;
    netbuf_t *nb;               // data at the payload
} tcp_seg_t;

typedef struct tcp_conn tcp_conn_t;
struct tcp_conn {
    tcp_conn_t *next;           // tcp_conns (tcp_lock)
    int refs;                   // atomic
    int hashed;                 // in tcp_conns (holds a reference)
    int timer_pass;             // tcp_timer: visited in this pass

    spinlock_t lock;
    waitq_t wq;                 // readers, writers, connect, accept
    sigsrc_t src;               // who watches the socket
    uint32_t told_rcv;          // rcv_nxt when they were last told there is data
    int no_room;                // someone was told or saw that it isn't writable
    socket_t *sock;             // NULL: closed by the program (orphan)
    int state;
    int err;                    // pending error (positive errno)
    int ended;                  // reached CLOSED after being used: leaves the list
    int shut_rd, shut_wr;
    int reuse, keepalive, nodelay, linger0;
    int keep_idle, keep_intvl, keep_cnt;
    be32 laddr, raddr;
    be16 lport, rport;
    uint32_t mss;               // send segment size
    uint8_t ws_enabled, snd_wscale; // peer offered WS; peer's receive-window shift

    // Send: sbuf holds the bytes from snd_una on (sent or not)
    uint8_t *sbuf;
    uint32_t sbuf_head, sbuf_len;
    uint32_t iss, snd_una, snd_nxt, snd_max;
    uint32_t snd_wnd, snd_wl1, snd_wl2;
    int fin_queued;             // FIN goes after the data, at fin_seq
    uint32_t fin_seq;
    uint32_t cwnd, ssthresh;
    int dupacks, recovery;
    uint32_t recover;           // NewReno: snd_max when recovery began
    uint64_t srtt, rttvar, rto; // ns; srtt 0: no sample yet; rto before backoff
    int backoff;                // timeouts in a row: the timer waits rto << backoff
    int rtt_timing;
    uint32_t rtt_seq;
    uint64_t rtt_start;
    int retries;
    uint64_t rexmit_at;         // retransmission timer (0: off)
    uint64_t persist_at;        // zero window probe
    uint64_t persist_backoff;
    uint64_t linger_at;         // TIME-WAIT, orphan FIN-WAIT-2
    uint64_t last_rx;
    int keep_probes;

    // Receive: rbuf holds in-order data not read yet
    uint8_t *rbuf;
    uint32_t rbuf_head, rbuf_len;
    uint32_t irs, rcv_nxt, rcv_adv; // rcv_adv: right edge of the advertised window
    int fin_rcvd;
    tcp_seg_t *ooo;
    int ooo_count;

    // Listening
    int backlog, synq, acc_len;
    tcp_conn_t *acc_head, *acc_tail, *acc_next;
    tcp_conn_t *parent;         // SYN-RECEIVED child: its listener (a reference)
};

static tcp_conn_t *tcp_conns;
static spinlock_t tcp_lock = SPINLOCK_INIT("tcp");
static uint16_t tcp_rover;
static int timer_pass;

net_tcp_stats_t tcp_mib;

static tcp_conn_t *tc(socket_t *s) { return (tcp_conn_t *) s->sk; }

// The retransmission timeout with the backoff of the timeouts in a row
static uint64_t tcp_rto(const tcp_conn_t *c) {
    uint64_t r = c->rto << (c->backoff < 16 ? c->backoff : 16);
    return r > TCP_RTO_MAX ? TCP_RTO_MAX : r;
}

static uint32_t tcp_random32(void) {
    return get_random_u32();
}

static uint16_t tcp_checksum(be32 src, be32 dst, const void *segment, size_t len) {
    uint8_t pseudo[12];
    memcpy(pseudo, &src, 4);
    memcpy(pseudo + 4, &dst, 4);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_TCP;
    pseudo[10] = (uint8_t) (len >> 8);
    pseudo[11] = (uint8_t) len;
    return csum_fold(csum_add(csum_add(0, pseudo, sizeof(pseudo)), segment, len));
}

/* ------------------------------------------------------------------------- */
/* References and the connection list                                        */
/* ------------------------------------------------------------------------- */

static void tcp_get(tcp_conn_t *c) {
    __atomic_add_fetch(&c->refs, 1, __ATOMIC_ACQ_REL);
}

static void tcp_free_ooo(tcp_conn_t *c) {
    while(c->ooo) {
        tcp_seg_t *s = c->ooo;
        c->ooo = s->next;
        netbuf_free(s->nb);
        kfree(s);
    }
    c->ooo_count = 0;
}

static void tcp_put(tcp_conn_t *c) {
    if(__atomic_sub_fetch(&c->refs, 1, __ATOMIC_ACQ_REL) != 0)
        return;
    tcp_free_ooo(c);
    kfree(c->sbuf);
    kfree(c->rbuf);
    kfree(c);
}

// Writable for poll (c->lock held): connected with a third of the buffer free
static int tcp_has_room(tcp_conn_t *c) {
    uint32_t free = TCP_SNDBUF - c->sbuf_len;
    return (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) && free >= c->sbuf_len / 2 && free;
}

/*
 * After anything happened to c. The watchers are told only what is new: most
 * segments are plain ACKs, and an edge-triggered watcher must not see
 * data that was announced before as new
 */
static void tcp_wake(tcp_conn_t *c) {
    waitq_wake(&c->wq);
    uint32_t may_set = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->state == TCP_CLOSED || c->err || c->shut_rd || c->shut_wr)
        may_set = SIG_ANY;
    if(c->rcv_nxt != c->told_rcv) {
        c->told_rcv = c->rcv_nxt;       // the FIN counts too
        may_set |= H_SIGNAL_READABLE | H_SIGNAL_READ_ENDED | H_SIGNAL_PEER_CLOSED;
    }
    if(c->no_room && tcp_has_room(c)) {
        c->no_room = 0;
        may_set |= H_SIGNAL_WRITABLE;
    }
    spin_unlock_irqrestore(&c->lock, f);
    if(may_set)
        sigsrc_notify(&c->src, may_set);
}

static tcp_conn_t *tcp_alloc(void) {
    tcp_conn_t *c = kmalloc(sizeof(*c));
    if(c == NULL)
        return NULL;
    memset(c, 0, sizeof(*c));
    c->refs = 1;
    c->lock = (spinlock_t) SPINLOCK_INIT("tcp conn");
    c->wq = (waitq_t) WAITQ_INIT;
    spinlock_init(&c->src.lock, "tcp source");
    c->state = TCP_CLOSED;
    c->mss = TCP_MSS_DEFAULT;
    c->rto = TCP_RTO_INIT;
    c->keep_idle = TCP_KEEP_IDLE;
    c->keep_intvl = TCP_KEEP_INTVL;
    c->keep_cnt = TCP_KEEP_CNT;
    return c;
}

// The rings, once the connection is about to carry data
static int tcp_alloc_bufs(tcp_conn_t *c) {
    if(c->sbuf == NULL)
        c->sbuf = kmalloc(TCP_SNDBUF);
    if(c->rbuf == NULL)
        c->rbuf = kmalloc(TCP_RCVBUF);
    return c->sbuf && c->rbuf ? 0 : -ENOMEM;
}

// The connection a segment belongs to (a reference), else the listener
static tcp_conn_t *tcp_lookup(be32 src, be16 sport, be32 dst, be16 dport) {
    tcp_conn_t *wild = NULL;
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    for(tcp_conn_t *c = tcp_conns; c; c = c->next) {
        if(c->lport != dport || (c->laddr && c->laddr != dst))
            continue;
        if(c->state == TCP_LISTEN) {
            wild = c;
            continue;
        }
        if(c->state != TCP_CLOSED && c->raddr == src && c->rport == sport) {
            wild = c;
            break;
        }
    }
    if(wild)
        tcp_get(wild);
    spin_unlock_irqrestore(&tcp_lock, f);
    return wild;
}

// tcp_lock held. With reuse (SO_REUSEADDR) only listeners and bound sockets clash
static int tcp_port_used(be32 addr, be16 port, int reuse) {
    for(tcp_conn_t *c = tcp_conns; c; c = c->next) {
        if(c->lport != port || (addr && c->laddr && addr != c->laddr))
            continue;
        if(reuse && c->state != TCP_LISTEN && c->state != TCP_CLOSED)
            continue;
        if(reuse && c->state == TCP_CLOSED && c->ended)
            continue;
        return 1;
    }
    return 0;
}

static void tcp_hash_locked(tcp_conn_t *c) {
    tcp_get(c);
    c->hashed = 1;
    c->next = tcp_conns;
    tcp_conns = c;
}

static int tcp_bind_port(tcp_conn_t *c, be16 port) {
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    if(tcp_rover < 49152)
        tcp_rover = 49152 + (uint16_t) (tcp_random32() % 16384);
    if(port == 0) {
        for(unsigned i = 0; i < 16384; i++) {
            uint16_t p = tcp_rover++;
            if(tcp_rover < 49152)
                tcp_rover = 49152;
            if(!tcp_port_used(c->laddr, htons(p), 0)) {
                port = htons(p);
                break;
            }
        }
    }
    if(port == 0 || tcp_port_used(c->laddr, port, c->reuse)) {
        spin_unlock_irqrestore(&tcp_lock, f);
        return -EADDRINUSE;
    }
    c->lport = port;
    tcp_hash_locked(c);
    spin_unlock_irqrestore(&tcp_lock, f);
    return 0;
}

static void tcp_unhash(tcp_conn_t *c) {
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    if(!c->hashed) {
        spin_unlock_irqrestore(&tcp_lock, f);
        return;
    }
    tcp_conn_t **p = &tcp_conns;
    while(*p && *p != c)
        p = &(*p)->next;
    if(*p)
        *p = c->next;
    c->next = NULL;
    c->hashed = 0;
    spin_unlock_irqrestore(&tcp_lock, f);
    tcp_put(c);
}

// After c->lock is released: a connection that ended leaves the list
static void tcp_reap(tcp_conn_t *c) {
    if(__atomic_load_n(&c->ended, __ATOMIC_ACQUIRE))
        tcp_unhash(c);
}

/* ------------------------------------------------------------------------- */
/* Rings                                                                     */
/* ------------------------------------------------------------------------- */

static void ring_put(uint8_t *ring, uint32_t size, uint32_t pos, const uint8_t *src, uint32_t n) {
    pos %= size;
    uint32_t first = size - pos < n ? size - pos : n;
    memcpy(ring + pos, src, first);
    memcpy(ring, src + first, n - first);
}

static void ring_get(const uint8_t *ring, uint32_t size, uint32_t pos, uint8_t *dst, uint32_t n) {
    pos %= size;
    uint32_t first = size - pos < n ? size - pos : n;
    memcpy(dst, ring + pos, first);
    memcpy(dst + first, ring, n - first);
}

// Copies n bytes between the iovecs of a message (from byte off) and buf
static void iov_copy(const struct iovec *iov, uint64_t niov, uint64_t off, uint8_t *buf,
                     uint64_t n, int to_iov) {
    for(uint64_t i = 0; i < niov && n; i++) {
        uint64_t k = iov[i].iov_len;
        if(off >= k) {
            off -= k;
            continue;
        }
        uint64_t take = k - off < n ? k - off : n;
        uint8_t *u = (uint8_t *) iov[i].iov_base + off;
        if(to_iov)
            memcpy(u, buf, take);
        else
            memcpy(buf, u, take);
        buf += take;
        n -= take;
        off = 0;
    }
}

// Ring bytes [pos, pos + n) to the iovecs at off (in two pieces when it wraps)
static void ring_to_iov(const uint8_t *ring, uint32_t size, uint32_t pos, uint32_t n,
                        const struct iovec *iov, uint64_t niov, uint64_t off) {
    pos %= size;
    uint32_t first = size - pos < n ? size - pos : n;
    iov_copy(iov, niov, off, (uint8_t *) ring + pos, first, 1);
    iov_copy(iov, niov, off + first, (uint8_t *) ring, n - first, 1);
}

static void iov_to_ring(uint8_t *ring, uint32_t size, uint32_t pos, uint32_t n,
                        const struct iovec *iov, uint64_t niov, uint64_t off) {
    pos %= size;
    uint32_t first = size - pos < n ? size - pos : n;
    iov_copy(iov, niov, off, ring + pos, first, 0);
    iov_copy(iov, niov, off + first, ring, n - first, 0);
}

/* ------------------------------------------------------------------------- */
/* Output                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t tcp_rcv_window(tcp_conn_t *c) {
    uint32_t free = c->rbuf ? TCP_RCVBUF - c->rbuf_len : 0;
    unsigned shift = c->ws_enabled ? TCP_WS_SHIFT : 0;
    uint32_t max = TCP_MAX_WINDOW << shift;
    if(free > max) free = max;
    return (free >> shift) << shift;
}

/*
 * Builds one segment (c->lock held) and queues it on out. len bytes of data
 * from the send ring at seq. The window field never moves the right edge back.
 */
static void tcp_build(tcp_conn_t *c, netbuf_queue_t *out, uint8_t flags, uint32_t seq,
                      uint32_t len) {
    int syn = (flags & TF_SYN) != 0;
    int offer_ws = syn && (!(flags & TF_ACK) || c->ws_enabled);
    size_t optlen = syn ? TCP_OPT_MSS_LEN + (offer_ws ? TCP_OPT_WS_LEN : 0) : 0;
    netbuf_t *nb = netbuf_alloc(TCP_HLEN + optlen + len, IP_MAX_HEADERS);
    if(nb == NULL)
        return;                 // as if lost: the timers send it again
    tcp_hdr_t *h = (tcp_hdr_t *) netbuf_put(nb, TCP_HLEN + optlen + len);
    memset(h, 0, TCP_HLEN);
    h->source = c->lport;
    h->dest = c->rport;
    h->seq = htonl(seq);
    h->ack = (flags & TF_ACK) ? htonl(c->rcv_nxt) : 0;
    h->offset = (uint8_t) (((TCP_HLEN + optlen) / 4) << 4);
    h->flags = flags;
    // SYN windows are always unscaled, even when the WS option is present.
    unsigned shift = !syn && c->ws_enabled ? TCP_WS_SHIFT : 0;
    uint32_t wnd = tcp_rcv_window(c);
    uint32_t max = TCP_MAX_WINDOW << shift;
    if(wnd > max) wnd = max;
    uint32_t old = SEQ_GT(c->rcv_adv, c->rcv_nxt) ? c->rcv_adv - c->rcv_nxt : 0;
    // Preserve the previously advertised right edge for receive validation.
    // Scaling rounds down by less than one unit; never promise more space
    // than the ring has. RFC 7323 permits this rounding-induced shrink.
    if(syn || wnd >= old) c->rcv_adv = c->rcv_nxt + wnd;
    h->window = htons((uint16_t)(wnd >> shift));
    uint8_t *p = (uint8_t *) (h + 1);
    if(optlen) {
        // MSS we take: what the outgoing interface carries
        uint32_t mss = TCP_MSS_MAX;
        rtable_t rt;
        if(ip_route_output(c->raddr, c->laddr, &rt) == 0 && rt.dev && rt.dev->mtu > 40 &&
           rt.dev->mtu - 40 < mss)
            mss = rt.dev->mtu - 40;
        p[0] = 2;
        p[1] = 4;
        p[2] = (uint8_t) (mss >> 8);
        p[3] = (uint8_t) mss;
        p += TCP_OPT_MSS_LEN;
        if(offer_ws) {
            p[0] = 1; p[1] = 3; p[2] = 3; p[3] = TCP_WS_SHIFT;
            p += TCP_OPT_WS_LEN;
        }
    }
    if(len)
        ring_get(c->sbuf, TCP_SNDBUF, c->sbuf_head + (seq - c->snd_una), p, len);
    h->check = tcp_checksum(c->laddr, c->raddr, h, TCP_HLEN + optlen + len);
    nb->transport_header = nb->data;
    nbq_push(out, nb);
}

// Sends what tcp_build queued (c->lock not held)
static void tcp_flush(tcp_conn_t *c, netbuf_queue_t *out) {
    netbuf_t *nb;
    while((nb = nbq_pop(out)) != NULL) {
        rtable_t rt;
        if(ip_route_output(c->raddr, c->laddr, &rt) < 0) {
            netbuf_free(nb);
            continue;
        }
        ip_output(nb, &rt, c->laddr, c->raddr, IPPROTO_TCP, 0);
    }
}

static void tcp_send_ack(tcp_conn_t *c, netbuf_queue_t *out) {
    tcp_build(c, out, TF_ACK, c->snd_nxt, 0);
}

// The end of the data in the send ring (sequence number)
static uint32_t tcp_data_end(tcp_conn_t *c) {
    return c->fin_queued ? c->fin_seq : c->snd_una + c->sbuf_len;
}

static int tcp_can_send(int state) {
    return state == TCP_ESTABLISHED || state == TCP_CLOSE_WAIT || state == TCP_FIN_WAIT_1 ||
           state == TCP_CLOSING || state == TCP_LAST_ACK;
}

/*
 * Sends new data (and the FIN) as far as the windows allow (c->lock held).
 * Also arms the retransmission timer, or the persist timer for a zero window.
 */
static void tcp_output(tcp_conn_t *c, netbuf_queue_t *out) {
    if(!tcp_can_send(c->state))
        return;
    uint64_t now = clock_ns();
    uint32_t end = tcp_data_end(c);
    while(1) {
        if(c->fin_queued && SEQ_GT(c->snd_nxt, c->fin_seq))
            break;                                      // FIN sent
        uint32_t wnd = c->snd_wnd < c->cwnd ? c->snd_wnd : c->cwnd;
        uint32_t inflight = c->snd_nxt - c->snd_una;
        uint32_t avail = SEQ_LT(c->snd_nxt, end) ? end - c->snd_nxt : 0;
        uint32_t room = inflight < wnd ? wnd - inflight : 0;
        uint32_t n = avail < room ? avail : room;
        if(n > c->mss)
            n = c->mss;
        int fin = c->fin_queued && c->snd_nxt + n == c->fin_seq &&
                  (n > 0 || room > 0 || c->snd_wnd > 0 || inflight == 0);
        if(n == 0 && !fin) {
            if(avail && c->snd_wnd == 0 && inflight == 0 && !c->persist_at) {
                c->persist_backoff = tcp_rto(c);
                c->persist_at = now + c->persist_backoff;
            }
            break;
        }
        uint8_t flags = TF_ACK;
        if(fin)
            flags |= TF_FIN;
        if(n && c->snd_nxt + n == end)
            flags |= TF_PSH;
        tcp_build(c, out, flags, c->snd_nxt, n);
        // Karn: time only segments sent for the first time
        if(!c->rtt_timing && SEQ_GEQ(c->snd_nxt, c->snd_max)) {
            c->rtt_timing = 1;
            c->rtt_seq = c->snd_nxt + n;
            c->rtt_start = now;
        }
        c->snd_nxt += n + (fin ? 1 : 0);
        if(SEQ_GT(c->snd_nxt, c->snd_max))
            c->snd_max = c->snd_nxt;
        if(!c->rexmit_at)
            c->rexmit_at = now + tcp_rto(c);
        c->persist_at = 0;
    }
}

// One segment again from snd_una (fast retransmit, NewReno partial ACK)
static void tcp_retransmit_one(tcp_conn_t *c, netbuf_queue_t *out) {
    uint32_t end = tcp_data_end(c);
    uint32_t n = SEQ_LT(c->snd_una, end) ? end - c->snd_una : 0;
    if(n > c->mss)
        n = c->mss;
    int fin = c->fin_queued && c->snd_una + n == c->fin_seq;
    if(n == 0 && !fin)
        return;
    tcp_build(c, out, TF_ACK | (fin ? TF_FIN : 0), c->snd_una, n);
    tcp_mib.RetransSegs++;
    // Karn: no sample from the timed segment if it is this one
    if(c->rtt_timing && SEQ_LEQ(c->rtt_seq, c->snd_una + n + (fin ? 1 : 0)))
        c->rtt_timing = 0;
    c->rexmit_at = clock_ns() + tcp_rto(c);
}

static void tcp_rtt_sample(tcp_conn_t *c, uint64_t r) {
    if(c->srtt == 0) {
        c->srtt = r ? r : 1;
        c->rttvar = r / 2;
    } else {
        uint64_t d = c->srtt > r ? c->srtt - r : r - c->srtt;
        c->rttvar = (3 * c->rttvar + d) / 4;
        c->srtt = (7 * c->srtt + r) / 8;
    }
    uint64_t rto = c->srtt + (4 * c->rttvar > MS(10) ? 4 * c->rttvar : MS(10));
    c->rto = rto < TCP_RTO_MIN ? TCP_RTO_MIN : rto > TCP_RTO_MAX ? TCP_RTO_MAX : rto;
}

/* ------------------------------------------------------------------------- */
/* State changes                                                             */
/* ------------------------------------------------------------------------- */

// c->lock held. The connection is over: err (0: none) for the program
static void tcp_done(tcp_conn_t *c, int err) {
    if(err)
        c->err = err;
    c->state = TCP_CLOSED;
    c->rexmit_at = c->persist_at = c->linger_at = 0;
    c->fin_rcvd = 1;            // nothing more will come: readers see the end
    tcp_free_ooo(c);
    __atomic_store_n(&c->ended, 1, __ATOMIC_RELEASE);
}

// Rings of a connection that won't carry data again and has no reader
static void tcp_free_bufs(tcp_conn_t *c) {
    kfree(c->sbuf);
    kfree(c->rbuf);
    c->sbuf = c->rbuf = NULL;
    c->sbuf_len = c->rbuf_len = 0;
}

static void tcp_enter_time_wait(tcp_conn_t *c) {
    if(c->sock == NULL)
        tcp_free_bufs(c);
    c->state = TCP_TIME_WAIT;
    c->rexmit_at = c->persist_at = 0;
    c->linger_at = clock_ns() + TCP_TIMEWAIT;
}

// FIN after the queued data (c->lock held); the caller runs tcp_output
static void tcp_queue_fin(tcp_conn_t *c) {
    if(c->fin_queued)
        return;
    c->fin_queued = 1;
    c->fin_seq = c->snd_una + c->sbuf_len;
    if(c->state == TCP_ESTABLISHED || c->state == TCP_SYN_RECEIVED)
        c->state = TCP_FIN_WAIT_1;
    else if(c->state == TCP_CLOSE_WAIT)
        c->state = TCP_LAST_ACK;
}

static void tcp_rst_to(be32 saddr, be32 daddr, be16 sport, be16 dport, uint32_t seq,
                       uint32_t ack, uint8_t flags) {
    rtable_t rt;
    if(ip_route_output(daddr, saddr, &rt) < 0)
        return;
    netbuf_t *nb = netbuf_alloc(TCP_HLEN, IP_MAX_HEADERS);
    if(nb == NULL)
        return;
    tcp_hdr_t *h = (tcp_hdr_t *) netbuf_put(nb, TCP_HLEN);
    memset(h, 0, TCP_HLEN);
    h->source = sport;
    h->dest = dport;
    h->seq = htonl(seq);
    h->ack = htonl(ack);
    h->offset = 5U << 4;
    h->flags = flags;
    h->check = tcp_checksum(saddr, daddr, h, TCP_HLEN);
    nb->transport_header = nb->data;
    tcp_mib.OutRsts++;
    ip_output(nb, &rt, saddr, daddr, IPPROTO_TCP, 0);
}

// RST for a connection (c->lock held or not: addresses don't change)
static void tcp_send_rst(tcp_conn_t *c, uint32_t seq) {
    tcp_rst_to(c->laddr, c->raddr, c->lport, c->rport, seq, 0, TF_RST);
}

// RST answering a segment no connection takes (RFC 9293 3.10.7.1)
static void tcp_reset_reply(const iphdr_t *ip, const tcp_hdr_t *in, size_t plen) {
    if(in->flags & TF_RST)
        return;
    if(in->flags & TF_ACK) {
        tcp_rst_to(ip->daddr, ip->saddr, in->dest, in->source, ntohl(in->ack), 0, TF_RST);
        return;
    }
    uint32_t ack = ntohl(in->seq) + (uint32_t) plen;
    if(in->flags & TF_SYN)
        ack++;
    if(in->flags & TF_FIN)
        ack++;
    tcp_rst_to(ip->daddr, ip->saddr, in->dest, in->source, 0, ack, TF_RST | TF_ACK);
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static uint32_t tcp_parse_mss(const tcp_hdr_t *h, size_t hlen) {
    const uint8_t *p = (const uint8_t *) (h + 1), *end = (const uint8_t *) h + hlen;
    while(p < end) {
        if(p[0] == 0)
            break;
        if(p[0] == 1) {
            p++;
            continue;
        }
        if(p + 1 >= end || p[1] < 2 || p + p[1] > end)
            break;
        if(p[0] == 2 && p[1] == 4)
            return (uint32_t) p[2] << 8 | p[3];
        p += p[1];
    }
    return TCP_MSS_DEFAULT;
}

// WS is only negotiated on SYN/SYN-ACK. RFC 7323 caps the shift at 14.
static void tcp_negotiate_ws(tcp_conn_t *c, const tcp_hdr_t *h, size_t hlen) {
    const uint8_t *p = (const uint8_t *)(h + 1), *end = (const uint8_t *)h + hlen;
    c->ws_enabled = c->snd_wscale = 0;
    while(p < end) {
        if(p[0] == 0) break;
        if(p[0] == 1) { p++; continue; }
        if(end - p < 2 || p[1] < 2 || p[1] > end - p) break;
        if(p[0] == 3 && p[1] == 3) {
            c->ws_enabled = 1;
            c->snd_wscale = p[2] > 14 ? 14 : p[2];
            return;
        }
        p += p[1];
    }
}

static void tcp_set_mss(tcp_conn_t *c, uint32_t peer_mss) {
    uint32_t mss = TCP_MSS_MAX;
    rtable_t rt;
    if(ip_route_output(c->raddr, c->laddr, &rt) == 0 && rt.dev && rt.dev->mtu > 40 &&
       rt.dev->mtu - 40 < mss)
        mss = rt.dev->mtu - 40;
    if(peer_mss && peer_mss < mss)
        mss = peer_mss;
    c->mss = mss < 64 ? 64 : mss;
    c->cwnd = TCP_INIT_CWND * c->mss;
    c->ssthresh = 0x7FFFFFFF;
}

// The FIN at rcv_nxt arrived (c->lock held)
static void tcp_fin_in(tcp_conn_t *c) {
    c->rcv_nxt++;
    c->fin_rcvd = 1;
    switch(c->state) {
        case TCP_SYN_RECEIVED:
        case TCP_ESTABLISHED:
            c->state = TCP_CLOSE_WAIT;
            break;
        case TCP_FIN_WAIT_1:
            // Our FIN not acknowledged yet (else we'd be in FIN-WAIT-2)
            c->state = TCP_CLOSING;
            break;
        case TCP_FIN_WAIT_2:
            tcp_enter_time_wait(c);
            break;
    }
}

static int tcp_receiving(int state) {
    return state == TCP_ESTABLISHED || state == TCP_FIN_WAIT_1 || state == TCP_FIN_WAIT_2 ||
           state == TCP_SYN_RECEIVED;
}

// Data now in order from the out-of-order list (c->lock held)
static void tcp_ooo_drain(tcp_conn_t *c) {
    while(c->ooo && SEQ_LEQ(c->ooo->seq, c->rcv_nxt)) {
        tcp_seg_t *s = c->ooo;
        c->ooo = s->next;
        c->ooo_count--;
        uint32_t skip = c->rcv_nxt - s->seq;
        uint32_t len = (uint32_t) s->nb->len;
        if(skip < len) {
            uint32_t n = len - skip;
            uint32_t room = TCP_RCVBUF - c->rbuf_len;
            if(n > room)
                n = room;
            ring_put(c->rbuf, TCP_RCVBUF, c->rbuf_head + c->rbuf_len, s->nb->data + skip, n);
            c->rbuf_len += n;
            c->rcv_nxt += n;
        }
        if(s->fin && s->seq + len == c->rcv_nxt && tcp_receiving(c->state))
            tcp_fin_in(c);
        netbuf_free(s->nb);
        kfree(s);
    }
}

// Keeps a segment that came ahead of a gap (takes nb; c->lock held)
static void tcp_ooo_insert(tcp_conn_t *c, uint32_t seq, netbuf_t *nb, int fin) {
    if(c->ooo_count >= TCP_OOO_MAX) {
        netbuf_free(nb);
        return;
    }
    tcp_seg_t **p = &c->ooo;
    while(*p && SEQ_LT((*p)->seq, seq))
        p = &(*p)->next;
    if(*p && (*p)->seq == seq && (*p)->nb->len >= nb->len) {
        netbuf_free(nb);            // the same again
        return;
    }
    tcp_seg_t *s = kmalloc(sizeof(*s));
    if(s == NULL) {
        netbuf_free(nb);
        return;
    }
    s->seq = seq;
    s->fin = fin;
    s->nb = nb;
    s->next = *p;
    *p = s;
    c->ooo_count++;
    tcp_mib.OfoQueued++;
}

/*
 * The data and FIN of an acceptable segment (c->lock held; takes nb, data at
 * the payload). Returns 1 if an ACK should go back.
 */
static int tcp_data_in(tcp_conn_t *c, uint32_t seq, netbuf_t *nb, int fin) {
    uint32_t plen = (uint32_t) nb->len;
    int had = plen || fin;
    if(!tcp_receiving(c->state)) {
        // After the peer's FIN: anything new is a mistake; just ACK
        netbuf_free(nb);
        return plen || fin;
    }
    // Cut what we already have
    if(SEQ_LT(seq, c->rcv_nxt)) {
        uint32_t skip = c->rcv_nxt - seq;
        if(skip >= plen) {
            if(fin && seq + plen == c->rcv_nxt) {
                netbuf_free(nb);
                tcp_fin_in(c);
                return 1;
            }
            netbuf_free(nb);
            return 1;               // all old: ACK tells the peer where we are
        }
        netbuf_pull(nb, skip);
        seq += skip;
        plen -= skip;
    }
    // Cut what doesn't fit in the window (the FIN goes with the cut part)
    uint32_t wnd_end = c->rcv_nxt + (TCP_RCVBUF - c->rbuf_len);
    if(SEQ_GT(seq + plen, wnd_end)) {
        uint32_t keep = SEQ_GT(wnd_end, seq) ? wnd_end - seq : 0;
        netbuf_trim(nb, keep);
        plen = keep;
        fin = 0;
    }
    if(seq != c->rcv_nxt) {
        if(plen || fin)
            tcp_ooo_insert(c, seq, nb, fin);
        else
            netbuf_free(nb);
        return had;                 // duplicate ACK: the peer learns of the gap
    }
    if(plen) {
        if(c->shut_rd) {
            c->rcv_nxt += plen;     // read side shut: taken and dropped
        } else {
            ring_put(c->rbuf, TCP_RCVBUF, c->rbuf_head + c->rbuf_len, nb->data, plen);
            c->rbuf_len += plen;
            c->rcv_nxt += plen;
        }
    }
    netbuf_free(nb);
    if(fin)
        tcp_fin_in(c);
    tcp_ooo_drain(c);
    return had;
}

/*
 * The ACK field of a segment in a synchronized state (c->lock held).
 * Returns -1 if the segment must be dropped, else 0.
 */
static int tcp_ack_in(tcp_conn_t *c, uint32_t seq, uint32_t ack, uint32_t wnd, uint32_t plen,
                      int fin, netbuf_queue_t *out) {
    uint64_t now = clock_ns();
    if(SEQ_GT(ack, c->snd_max)) {
        tcp_send_ack(c, out);       // acknowledges something never sent
        return -1;
    }
    if(SEQ_LT(ack, c->snd_una))
        return 0;                   // old: only the data counts
    // Window (RFC 9293 3.10.7.4: only from a newer segment)
    int wnd_changed = 0;
    if(SEQ_LT(c->snd_wl1, seq) || (c->snd_wl1 == seq && SEQ_LEQ(c->snd_wl2, ack))) {
        wnd_changed = c->snd_wnd != wnd;
        c->snd_wnd = wnd;
        c->snd_wl1 = seq;
        c->snd_wl2 = ack;
        if(wnd)
            c->persist_at = 0;
    }
    if(ack == c->snd_una) {
        // Duplicate ACK (RFC 5681): no data, window unchanged, data outstanding
        if(plen == 0 && !fin && !wnd_changed && c->snd_max != c->snd_una) {
            c->dupacks++;
            if(c->dupacks == 3 && !(c->recovery && SEQ_LT(c->snd_una, c->recover))) {
                uint32_t flight = c->snd_max - c->snd_una;
                c->ssthresh = flight / 2 > 2 * c->mss ? flight / 2 : 2 * c->mss;
                c->cwnd = c->ssthresh + 3 * c->mss;
                c->recovery = 1;
                c->recover = c->snd_max;
                tcp_retransmit_one(c, out);
                tcp_mib.FastRetrans++;
            } else if(c->dupacks > 3 && c->recovery) {
                c->cwnd += c->mss;  // a segment left the network
            }
        }
        return 0;
    }
    // New data acknowledged
    uint32_t acked = ack - c->snd_una;
    uint32_t data_end = tcp_data_end(c);
    uint32_t data = SEQ_LT(ack, data_end) ? acked : data_end - c->snd_una;
    if(data > c->sbuf_len)
        data = c->sbuf_len;
    c->sbuf_head = (c->sbuf_head + data) % TCP_SNDBUF;
    c->sbuf_len -= data;
    if(c->fin_queued && SEQ_GT(ack, c->fin_seq))
        c->sbuf_len = 0;
    c->snd_una = ack;
    if(SEQ_LT(c->snd_nxt, ack))
        c->snd_nxt = ack;
    c->retries = 0;
    c->backoff = 0;             // the path works again
    if(c->rtt_timing && SEQ_GEQ(ack, c->rtt_seq)) {
        c->rtt_timing = 0;
        tcp_rtt_sample(c, now - c->rtt_start);
    }
    // Congestion window
    if(c->recovery) {
        if(SEQ_GEQ(ack, c->recover)) {
            c->recovery = 0;
            c->cwnd = c->ssthresh;
        } else {
            // Partial ACK: the next hole goes at once (NewReno)
            c->cwnd = c->cwnd > acked ? c->cwnd - acked + c->mss : c->mss;
            tcp_retransmit_one(c, out);
        }
    } else if(c->cwnd < c->ssthresh) {
        c->cwnd += acked < c->mss ? acked : c->mss;
    } else {
        uint32_t inc = c->mss * c->mss / (c->cwnd ? c->cwnd : 1);
        c->cwnd += inc ? inc : 1;
    }
    if(c->cwnd > 4 * TCP_SNDBUF)
        c->cwnd = 4 * TCP_SNDBUF;
    c->dupacks = 0;
    c->rexmit_at = c->snd_una == c->snd_max ? 0 : now + tcp_rto(c);
    return 0;
}

static void tcp_listen_syn(tcp_conn_t *l, const iphdr_t *ip, const tcp_hdr_t *h, size_t hlen) {
    uint64_t f = spin_lock_irqsave(&l->lock);
    int full = l->state != TCP_LISTEN || l->synq + l->acc_len >= 2 * l->backlog;
    if(!full)
        l->synq++;
    spin_unlock_irqrestore(&l->lock, f);
    if(full)
        return;                 // the peer tries again
    tcp_conn_t *c = tcp_alloc();
    if(c == NULL || tcp_alloc_bufs(c) < 0)
        goto fail;
    c->state = TCP_SYN_RECEIVED;
    c->laddr = ip->daddr;
    c->lport = h->dest;
    c->raddr = ip->saddr;
    c->rport = h->source;
    c->irs = ntohl(h->seq);
    c->rcv_nxt = c->irs + 1;
    c->rcv_adv = c->rcv_nxt;
    c->iss = tcp_random32();
    c->snd_una = c->iss;
    c->snd_nxt = c->snd_max = c->iss + 1;
    c->snd_wnd = ntohs(h->window);
    c->snd_wl1 = c->irs;
    c->snd_wl2 = c->iss;
    c->reuse = l->reuse;
    c->keepalive = l->keepalive;
    c->nodelay = l->nodelay;
    c->keep_idle = l->keep_idle;
    c->keep_intvl = l->keep_intvl;
    c->keep_cnt = l->keep_cnt;
    c->last_rx = clock_ns();
    tcp_set_mss(c, tcp_parse_mss(h, hlen));
    tcp_negotiate_ws(c, h, hlen);
    tcp_get(l);
    c->parent = l;
    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    uint64_t cf = spin_lock_irqsave(&c->lock);
    tcp_build(c, &out, TF_SYN | TF_ACK, c->iss, 0);
    c->rexmit_at = clock_ns() + tcp_rto(c);
    spin_unlock_irqrestore(&c->lock, cf);
    f = spin_lock_irqsave(&tcp_lock);
    tcp_hash_locked(c);
    spin_unlock_irqrestore(&tcp_lock, f);
    tcp_flush(c, &out);
    tcp_put(c);                 // the list keeps it
    return;
fail:
    if(c)
        tcp_put(c);
    f = spin_lock_irqsave(&l->lock);
    l->synq--;
    spin_unlock_irqrestore(&l->lock, f);
}

// A SYN-RECEIVED child is done with its listener: established (to the accept
// queue, 1) or gone (0). c->lock not held.
static void tcp_child_settle(tcp_conn_t *c, int established) {
    uint64_t f = spin_lock_irqsave(&c->lock);
    tcp_conn_t *l = c->parent;
    c->parent = NULL;
    spin_unlock_irqrestore(&c->lock, f);
    if(l == NULL)
        return;
    int queued = 0;
    f = spin_lock_irqsave(&l->lock);
    l->synq--;
    if(established && l->state == TCP_LISTEN && l->acc_len < l->backlog) {
        tcp_get(c);             // the accept queue's reference
        c->acc_next = NULL;
        if(l->acc_tail)
            l->acc_tail->acc_next = c;
        else
            l->acc_head = c;
        l->acc_tail = c;
        l->acc_len++;
        queued = 1;
    }
    spin_unlock_irqrestore(&l->lock, f);
    if(established && !queued) {
        f = spin_lock_irqsave(&c->lock);
        uint32_t seq = c->snd_nxt;
        tcp_done(c, ECONNREFUSED);
        spin_unlock_irqrestore(&c->lock, f);
        tcp_send_rst(c, seq);
        tcp_reap(c);
    }
    if(queued) {
        tcp_mib.PassiveOpens++;
        waitq_wake(&l->wq);
        sigsrc_notify(&l->src, H_SIGNAL_READABLE);
    }
    tcp_put(l);
}

static void tcp_rcv(netbuf_t *nb) {
    iphdr_t *ip = ip_hdr(nb);
    if(nb->len < TCP_HLEN) {
        netbuf_free(nb);
        return;
    }
    tcp_hdr_t *h = (tcp_hdr_t *) nb->data;
    size_t hlen = (size_t) (h->offset >> 4) * 4;
    if(hlen < TCP_HLEN || hlen > nb->len ||
       tcp_checksum(ip->saddr, ip->daddr, h, nb->len) != 0) {
        netbuf_free(nb);
        return;
    }
    uint8_t flags = h->flags;
    be32 saddr = ip->saddr, daddr = ip->daddr;
    be16 sport = h->source, dport = h->dest;
    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    uint32_t wnd = ntohs(h->window);
    uint32_t plen = (uint32_t) (nb->len - hlen);
    int fin = (flags & TF_FIN) != 0;

    tcp_conn_t *c = tcp_lookup(saddr, sport, daddr, dport);
    if(c == NULL) {
        tcp_reset_reply(ip, h, plen);
        netbuf_free(nb);
        return;
    }
    if(c->state == TCP_LISTEN) {
        if(flags & TF_RST)
            ;
        else if(flags & TF_ACK)
            tcp_reset_reply(ip, h, plen);
        else if(flags & TF_SYN)
            tcp_listen_syn(c, ip, h, hlen);
        netbuf_free(nb);
        tcp_put(c);
        return;
    }

    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    int settle = -1;            // SYN-RECEIVED child: 1 established, 0 gone
    int send_rst = 0;
    uint32_t rst_seq = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    c->last_rx = clock_ns();
    c->keep_probes = 0;

    if(c->state == TCP_SYN_SENT) {
        if((flags & TF_ACK) && (SEQ_LEQ(ack, c->iss) || SEQ_GT(ack, c->snd_max))) {
            if(!(flags & TF_RST)) {
                send_rst = 1;
                rst_seq = ack;
            }
            goto drop;
        }
        if(flags & TF_RST) {
            if(flags & TF_ACK)
                tcp_done(c, ECONNREFUSED);
            goto drop;
        }
        if(!(flags & TF_SYN) || !(flags & TF_ACK))
            goto drop;          // simultaneous open is not supported
        c->irs = seq;
        c->rcv_nxt = seq + 1;
        c->rcv_adv = c->rcv_nxt;
        c->snd_una = ack;
        c->snd_wnd = wnd;
        c->snd_wl1 = seq;
        c->snd_wl2 = ack;
        tcp_set_mss(c, tcp_parse_mss(h, hlen));
        tcp_negotiate_ws(c, h, hlen);
        c->rexmit_at = 0;
        c->retries = 0;
        c->backoff = 0;
        if(c->rtt_timing) {
            c->rtt_timing = 0;
            tcp_rtt_sample(c, clock_ns() - c->rtt_start);
        }
        c->state = TCP_ESTABLISHED;
        tcp_mib.ActiveOpens++;
        netbuf_pull(nb, hlen);
        tcp_data_in(c, seq + 1, nb, fin);
        nb = NULL;
        tcp_send_ack(c, &out);
        tcp_output(c, &out);
        goto done;
    }
    if(c->state == TCP_CLOSED)
        goto drop;

    // Acceptable? (RFC 9293 3.10.7.4: some part inside the receive window)
    uint32_t rwnd = SEQ_GT(c->rcv_adv, c->rcv_nxt) ? c->rcv_adv - c->rcv_nxt : 0;
    uint32_t seglen = plen + ((flags & TF_SYN) ? 1 : 0) + (fin ? 1 : 0);
    int ok;
    if(seglen == 0)
        ok = rwnd == 0 ? seq == c->rcv_nxt :
             SEQ_LEQ(c->rcv_nxt, seq) && SEQ_LT(seq, c->rcv_nxt + rwnd);
    else
        ok = rwnd != 0 && ((SEQ_LEQ(c->rcv_nxt, seq) && SEQ_LT(seq, c->rcv_nxt + rwnd)) ||
             (SEQ_LEQ(c->rcv_nxt, seq + seglen - 1) && SEQ_LT(seq + seglen - 1, c->rcv_nxt + rwnd)));
    if(!ok && seglen && rwnd == 0 && seq == c->rcv_nxt)
        ok = -1;                // zero window: ACK and RST/FIN still count, not data
    if(!ok) {
        if(c->state == TCP_SYN_RECEIVED && (flags & TF_SYN) && seq == c->irs) {
            tcp_build(c, &out, TF_SYN | TF_ACK, c->iss, 0);    // our SYN-ACK was lost
            goto drop;
        }
        if(!(flags & TF_RST))
            tcp_send_ack(c, &out);
        goto drop;
    }
    if(flags & TF_RST) {
        if(seq == c->rcv_nxt) {
            int was_child = c->state == TCP_SYN_RECEIVED;
            tcp_done(c, c->state == TCP_CLOSE_WAIT || c->state == TCP_ESTABLISHED ||
                        c->state == TCP_FIN_WAIT_1 || c->state == TCP_FIN_WAIT_2 ?
                        ECONNRESET : c->state == TCP_SYN_RECEIVED ? ECONNREFUSED : 0);
            if(was_child)
                settle = 0;
        } else {
            tcp_send_ack(c, &out);  // challenge ACK (RFC 5961)
        }
        goto drop;
    }
    if(flags & TF_SYN) {
        tcp_send_ack(c, &out);      // challenge ACK (RFC 5961)
        goto drop;
    }
    if(!(flags & TF_ACK))
        goto drop;

    if(c->ws_enabled) wnd <<= c->snd_wscale;
    if(c->state == TCP_SYN_RECEIVED) {
        if(SEQ_LEQ(ack, c->snd_una) || SEQ_GT(ack, c->snd_max)) {
            send_rst = 1;
            rst_seq = ack;
            goto drop;
        }
        c->snd_una = ack;
        c->snd_wnd = wnd;
        c->snd_wl1 = seq;
        c->snd_wl2 = ack;
        c->rexmit_at = 0;
        c->retries = 0;
        c->backoff = 0;
        c->state = TCP_ESTABLISHED;
        settle = 1;
    }

    if(tcp_ack_in(c, seq, ack, wnd, plen, fin, &out) < 0)
        goto drop;
    // Our FIN acknowledged?
    if(c->fin_queued && SEQ_GT(c->snd_una, c->fin_seq)) {
        if(c->state == TCP_FIN_WAIT_1) {
            c->state = TCP_FIN_WAIT_2;
            if(c->sock == NULL)
                c->linger_at = clock_ns() + TCP_FIN_TIMEOUT;
        } else if(c->state == TCP_CLOSING) {
            tcp_enter_time_wait(c);
        } else if(c->state == TCP_LAST_ACK) {
            tcp_done(c, 0);
            goto drop;
        }
    }
    if(c->state == TCP_TIME_WAIT) {
        if(fin) {
            tcp_send_ack(c, &out);  // the peer didn't get our ACK of its FIN
            c->linger_at = clock_ns() + TCP_TIMEWAIT;
        }
        goto drop;
    }
    netbuf_pull(nb, hlen);
    if(ok < 0) {
        netbuf_trim(nb, 0);         // zero window: the data waits
        fin = 0;
    }
    int ack_now = tcp_data_in(c, seq, nb, fin) || ok < 0;
    nb = NULL;
    tcp_output(c, &out);
    if(ack_now && out.count == 0)
        tcp_send_ack(c, &out);
    goto done;

drop:
    if(nb)
        netbuf_free(nb);
done:
    spin_unlock_irqrestore(&c->lock, f);
    tcp_flush(c, &out);
    if(send_rst)
        tcp_rst_to(daddr, saddr, dport, sport, rst_seq, 0, TF_RST);
    if(settle >= 0)
        tcp_child_settle(c, settle);
    tcp_wake(c);
    tcp_reap(c);
    tcp_put(c);
}

/* ------------------------------------------------------------------------- */
/* Timers (the net thread, every ~125 ms)                                    */
/* ------------------------------------------------------------------------- */

static int tcp_timer_due(tcp_conn_t *c, uint64_t now) {
    if((c->rexmit_at && now >= c->rexmit_at) || (c->persist_at && now >= c->persist_at) ||
       (c->linger_at && now >= c->linger_at))
        return 1;
    if(c->keepalive && (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT))
        return now >= c->last_rx + ((uint64_t) c->keep_idle +
                                    (uint64_t) c->keep_probes * c->keep_intvl) * NSEC_PER_SEC;
    return 0;
}

static void tcp_timeout(tcp_conn_t *c, uint64_t now) {
    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    int settle = -1, unanswered = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->linger_at && now >= c->linger_at) {
        // TIME-WAIT over, or an orphan stuck in FIN-WAIT-2
        tcp_done(c, 0);
    } else if(c->rexmit_at && now >= c->rexmit_at) {
        int limit = c->state == TCP_SYN_SENT ? TCP_SYN_RETRIES :
                    c->state == TCP_SYN_RECEIVED ? TCP_SYNACK_RETRIES : TCP_RETRIES;
        if(++c->retries > limit) {
            if(c->state == TCP_SYN_RECEIVED)
                settle = 0;
            tcp_done(c, ETIMEDOUT);
        } else {
            // Told once per stall. A SYN starts with a longer timeout; the
            // peer of SYN-RECEIVED may never have been there
            unanswered = c->state != TCP_SYN_RECEIVED &&
                         c->retries == (c->state == TCP_SYN_SENT ? TCP_UNANSWERED - 1 : TCP_UNANSWERED);
            c->backoff++;
            c->rtt_timing = 0;
            tcp_mib.RetransSegs++;
            if(c->state == TCP_SYN_SENT) {
                tcp_build(c, &out, TF_SYN, c->iss, 0);
            } else if(c->state == TCP_SYN_RECEIVED) {
                tcp_build(c, &out, TF_SYN | TF_ACK, c->iss, 0);
            } else {
                // Everything from snd_una again, one segment at first (RFC 5681)
                uint32_t flight = c->snd_max - c->snd_una;
                c->ssthresh = flight / 2 > 2 * c->mss ? flight / 2 : 2 * c->mss;
                c->cwnd = c->mss;
                c->recovery = 0;
                c->dupacks = 0;
                c->snd_nxt = c->snd_una;
                c->rexmit_at = 0;
                tcp_output(c, &out);
            }
            c->rexmit_at = now + tcp_rto(c);
        }
    } else if(c->persist_at && now >= c->persist_at) {
        if(c->sock == NULL && ++c->retries > TCP_RETRIES) {
            tcp_done(c, ETIMEDOUT);
        } else {
            // Zero window probe: an old sequence number makes the peer ACK
            // with its current window
            tcp_build(c, &out, TF_ACK, c->snd_una - 1, 0);
            c->persist_backoff = c->persist_backoff * 2 > TCP_RTO_MAX ? TCP_RTO_MAX :
                                 c->persist_backoff * 2;
            c->persist_at = now + c->persist_backoff;
        }
    } else if(c->keepalive && (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT)) {
        if(c->keep_probes >= c->keep_cnt) {
            tcp_done(c, ETIMEDOUT);
        } else {
            tcp_build(c, &out, TF_ACK, c->snd_una - 1, 0);
            c->keep_probes++;
        }
    }
    spin_unlock_irqrestore(&c->lock, f);
    tcp_flush(c, &out);
    if(settle >= 0)
        tcp_child_settle(c, settle);
    if(unanswered)
        netdev_event_post(NULL, NETCTL_EV_UNANSWERED);
    tcp_wake(c);
    tcp_reap(c);
}

static void tcp_timer(uint64_t now) {
    int pass = ++timer_pass;
    while(1) {
        tcp_conn_t *due = NULL;
        uint64_t f = spin_lock_irqsave(&tcp_lock);
        for(tcp_conn_t *c = tcp_conns; c; c = c->next) {
            if(c->timer_pass == pass)
                continue;
            if(tcp_timer_due(c, now)) {
                c->timer_pass = pass;
                tcp_get(c);
                due = c;
                break;
            }
        }
        spin_unlock_irqrestore(&tcp_lock, f);
        if(due == NULL)
            break;
        tcp_timeout(due, now);
        tcp_put(due);
    }
}

/* ------------------------------------------------------------------------- */
/* The calls                                                                 */
/* ------------------------------------------------------------------------- */

static int tcp_bind(socket_t *s, const struct sockaddr *a, socklen_t len) {
    if(len < sizeof(struct sockaddr_in))
        return -EINVAL;
    const struct sockaddr_in *sin = (const struct sockaddr_in *) a;
    if(sin->sin_family != AF_INET)
        return -EAFNOSUPPORT;
    tcp_conn_t *c = tc(s);
    if(c->lport || c->state != TCP_CLOSED)
        return -EINVAL;
    if(sin->sin_addr.s_addr && inet_addr_type(sin->sin_addr.s_addr) != RTN_LOCAL)
        return -EADDRNOTAVAIL;
    c->laddr = sin->sin_addr.s_addr;
    int r = tcp_bind_port(c, sin->sin_port);
    if(r < 0)
        c->laddr = 0;
    return r;
}

// Sleeps on c->wq (c->lock held, f its flags). 0 woken, 1 timeout, -EINTR
static int tcp_sleep(tcp_conn_t *c, uint64_t timeout_ns) {
    process_t *me = get_cur_proc();
    waitq_reason("socket");
    int w = waitq_sleep_lock(&c->wq, timeout_ns, &c->lock);
    if(w < 0 || (me && proc_interrupted(me)))
        return -EINTR;
    return w;
}

// The time left of a timeout that started at start (0: none, 1: ran out)
static uint64_t tcp_left(uint64_t timeout, uint64_t start) {
    if(timeout == 0)
        return 0;
    uint64_t gone = clock_ns() - start;
    return gone >= timeout ? 1 : timeout - gone;
}

static int tcp_connect(socket_t *s, const struct sockaddr *a, socklen_t len) {
    tcp_conn_t *c = tc(s);
    if(len < sizeof(struct sockaddr_in))
        return -EINVAL;
    const struct sockaddr_in *sin = (const struct sockaddr_in *) a;
    if(sin->sin_family != AF_INET)
        return -EAFNOSUPPORT;
    int nonblock = sock_nonblock(s, 0);
    uint64_t f = spin_lock_irqsave(&c->lock);
    int state = c->state, err = c->err;
    if(state == TCP_SYN_SENT) {
        spin_unlock_irqrestore(&c->lock, f);
        if(nonblock)
            return -EALREADY;
        f = spin_lock_irqsave(&c->lock);
        goto wait;
    }
    if(state == TCP_CLOSED && c->ended) {
        // A non-blocking connect that failed: report it once
        c->err = 0;
        spin_unlock_irqrestore(&c->lock, f);
        return err ? -err : -EINVAL;
    }
    spin_unlock_irqrestore(&c->lock, f);
    if(state != TCP_CLOSED)
        return state == TCP_LISTEN ? -EINVAL : -EISCONN;
    if(sin->sin_port == 0 || sin->sin_addr.s_addr == 0)
        return -ECONNREFUSED;

    c->raddr = sin->sin_addr.s_addr;
    c->rport = sin->sin_port;
    rtable_t rt;
    int r = ip_route_output(c->raddr, c->laddr, &rt);
    if(r < 0)
        return r;
    if(!c->laddr)
        c->laddr = rt.src;
    if((r = tcp_alloc_bufs(c)) < 0)
        return r;
    if(!c->hashed && (r = tcp_bind_port(c, c->lport)) < 0)
        return r;
    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    f = spin_lock_irqsave(&c->lock);
    c->iss = tcp_random32();
    c->snd_una = c->iss;
    c->snd_nxt = c->snd_max = c->iss + 1;
    c->rcv_adv = 0;
    c->ws_enabled = c->snd_wscale = 0;
    c->state = TCP_SYN_SENT;
    c->rto = TCP_RTO_INIT;
    c->backoff = 0;
    c->retries = 0;
    c->rtt_timing = 1;
    c->rtt_seq = c->iss + 1;
    c->rtt_start = clock_ns();
    c->last_rx = c->rtt_start;
    tcp_build(c, &out, TF_SYN, c->iss, 0);
    c->rexmit_at = c->rtt_start + tcp_rto(c);
    spin_unlock_irqrestore(&c->lock, f);
    tcp_flush(c, &out);
    if(nonblock)
        return -EINPROGRESS;
    f = spin_lock_irqsave(&c->lock);
wait:;
    uint64_t start = clock_ns();
    while(c->state == TCP_SYN_SENT) {
        uint64_t left = tcp_left(s->sndtimeo_ns, start);
        if(left == 1) {
            spin_unlock_irqrestore(&c->lock, f);
            return -EINPROGRESS;        // SO_SNDTIMEO ran out (as Linux)
        }
        int w = tcp_sleep(c, left);
        if(w < 0) {
            spin_unlock_irqrestore(&c->lock, f);
            return -EINTR;              // the connection goes on
        }
    }
    r = 0;
    if(c->state == TCP_CLOSED) {
        r = c->err ? -c->err : -ECONNREFUSED;
        c->err = 0;
    }
    spin_unlock_irqrestore(&c->lock, f);
    return r;
}

static int tcp_listen(socket_t *s, int backlog) {
    tcp_conn_t *c = tc(s);
    if(c->state == TCP_LISTEN) {
        c->backlog = backlog < 1 ? 1 : backlog > SOMAXCONN ? SOMAXCONN : backlog;
        return 0;
    }
    if(c->state != TCP_CLOSED || c->ended)
        return -EINVAL;
    if(!c->lport) {
        int r = tcp_bind_port(c, 0);
        if(r < 0)
            return r;
    }
    uint64_t f = spin_lock_irqsave(&c->lock);
    c->backlog = backlog < 1 ? 1 : backlog > SOMAXCONN ? SOMAXCONN : backlog;
    c->state = TCP_LISTEN;
    spin_unlock_irqrestore(&c->lock, f);
    return 0;
}

static int tcp_accept(socket_t *s, socket_t *ns, int nonblock) {
    tcp_conn_t *l = tc(s);
    uint64_t f = spin_lock_irqsave(&l->lock);
    if(l->state != TCP_LISTEN) {
        spin_unlock_irqrestore(&l->lock, f);
        return -EINVAL;
    }
    while(!l->acc_head) {
        if(nonblock) {
            spin_unlock_irqrestore(&l->lock, f);
            return -EAGAIN;
        }
        int w = tcp_sleep(l, s->rcvtimeo_ns);
        if(w < 0) {
            spin_unlock_irqrestore(&l->lock, f);
            return -EINTR;
        }
        if(w == 1 && !l->acc_head) {
            spin_unlock_irqrestore(&l->lock, f);
            return -EAGAIN;
        }
    }
    tcp_conn_t *c = l->acc_head;
    l->acc_head = c->acc_next;
    if(!l->acc_head)
        l->acc_tail = NULL;
    l->acc_len--;
    spin_unlock_irqrestore(&l->lock, f);
    f = spin_lock_irqsave(&c->lock);
    ns->sk = c;                 // the accept queue's reference goes to the socket
    ns->ops = s->ops;
    ns->protocol = IPPROTO_TCP;
    c->sock = ns;
    spin_unlock_irqrestore(&c->lock, f);
    return 0;
}

static int tcp_getname(socket_t *s, struct sockaddr *a, socklen_t *len, int peer) {
    tcp_conn_t *c = tc(s);
    struct sockaddr_in *sin = (struct sockaddr_in *) a;
    if(peer && (c->state == TCP_CLOSED || c->state == TCP_LISTEN || c->state == TCP_SYN_SENT))
        return -ENOTCONN;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = peer ? c->raddr : c->laddr;
    sin->sin_port = peer ? c->rport : c->lport;
    *len = sizeof(*sin);
    return 0;
}

static int64_t tcp_sendmsg(socket_t *s, sock_msg_t *m, int flags) {
    tcp_conn_t *c = tc(s);
    int nonblock = sock_nonblock(s, flags);
    if(m->nfds)
        return -EOPNOTSUPP;
    uint64_t len = iov_total(m->iov, m->niov), sent = 0;
    uint64_t start = clock_ns();
    int64_t r = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    // Still connecting: wait for it (as Linux)
    while(c->state == TCP_SYN_SENT) {
        if(nonblock) {
            spin_unlock_irqrestore(&c->lock, f);
            return -EAGAIN;
        }
        int w = tcp_sleep(c, tcp_left(s->sndtimeo_ns, start));
        if(w != 0) {
            spin_unlock_irqrestore(&c->lock, f);
            return w < 0 ? -EINTR : -EAGAIN;
        }
    }
    while(1) {
        if(c->err) {
            r = -c->err;
            c->err = 0;
            break;
        }
        if(c->shut_wr || (c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT)) {
            r = c->state == TCP_CLOSED && !c->ended ? -ENOTCONN : -EPIPE;
            break;
        }
        if(sent == len)
            break;
        uint32_t room = TCP_SNDBUF - c->sbuf_len;
        if(room == 0) {
            c->no_room = 1;
            if(nonblock) {
                r = -EAGAIN;
                break;
            }
            uint64_t left = tcp_left(s->sndtimeo_ns, start);
            int w = left == 1 ? 1 : tcp_sleep(c, left);
            if(w < 0) {
                r = -EINTR;
                break;
            }
            if(w == 1 && c->sbuf_len == TCP_SNDBUF) {
                r = -EAGAIN;
                break;
            }
            continue;
        }
        uint32_t n = len - sent < room ? (uint32_t) (len - sent) : room;
        iov_to_ring(c->sbuf, TCP_SNDBUF, c->sbuf_head + c->sbuf_len, n, m->iov, m->niov, sent);
        c->sbuf_len += n;
        sent += n;
        netbuf_queue_t out = NETBUF_QUEUE_INIT;
        tcp_output(c, &out);
        if(out.count) {
            spin_unlock_irqrestore(&c->lock, f);
            tcp_flush(c, &out);
            f = spin_lock_irqsave(&c->lock);
        }
    }
    spin_unlock_irqrestore(&c->lock, f);
    if(sent)
        return (int64_t) sent;
    if(r == -EPIPE && !(flags & MSG_NOSIGNAL)) {
        process_t *me = get_cur_proc();
        if(me && !proc_is_kernel(me))
            proc_signal(me, SIGPIPE);
    }
    return r;
}

// Window update after reading, when the window grew enough (c->lock held)
static void tcp_window_update(tcp_conn_t *c, netbuf_queue_t *out) {
    if(!tcp_receiving(c->state))
        return;
    uint32_t edge = c->rcv_nxt + tcp_rcv_window(c);
    uint32_t step = c->mss < TCP_RCVBUF / 2 ? c->mss : TCP_RCVBUF / 2;
    if(SEQ_GEQ(edge, c->rcv_adv + step) || (c->rcv_adv == c->rcv_nxt && edge != c->rcv_adv))
        tcp_send_ack(c, out);
}

static int64_t tcp_recvmsg(socket_t *s, sock_msg_t *m, int flags) {
    tcp_conn_t *c = tc(s);
    int nonblock = sock_nonblock(s, flags);
    uint64_t room = iov_total(m->iov, m->niov), done = 0;
    int64_t r = 0;
    m->namelen = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->state == TCP_LISTEN || (c->state == TCP_CLOSED && !c->ended) || c->state == TCP_SYN_SENT) {
        int st = c->state;
        if(st != TCP_SYN_SENT || nonblock) {
            spin_unlock_irqrestore(&c->lock, f);
            return st == TCP_SYN_SENT ? -EAGAIN : -ENOTCONN;
        }
    }
    while(done < room) {
        if(c->rbuf_len) {
            uint32_t n = c->rbuf_len < room - done ? c->rbuf_len : (uint32_t) (room - done);
            ring_to_iov(c->rbuf, TCP_RCVBUF, c->rbuf_head, n, m->iov, m->niov, done);
            done += n;
            if(flags & MSG_PEEK)
                break;
            c->rbuf_head = (c->rbuf_head + n) % TCP_RCVBUF;
            c->rbuf_len -= n;
            netbuf_queue_t out = NETBUF_QUEUE_INIT;
            tcp_window_update(c, &out);
            if(out.count) {
                spin_unlock_irqrestore(&c->lock, f);
                tcp_flush(c, &out);
                f = spin_lock_irqsave(&c->lock);
            }
            if(!(flags & MSG_WAITALL))
                break;
            continue;
        }
        if(done && !(flags & MSG_WAITALL))
            break;
        if(c->err) {
            if(!done) {
                r = -c->err;
                c->err = 0;
            }
            break;
        }
        if(c->fin_rcvd || c->shut_rd)
            break;                      // the end of the stream
        if(nonblock) {
            if(!done)
                r = -EAGAIN;
            break;
        }
        int w = tcp_sleep(c, s->rcvtimeo_ns);
        if(w < 0) {
            if(!done)
                r = -EINTR;
            break;
        }
        if(w == 1 && !c->rbuf_len) {
            if(!done)
                r = -EAGAIN;
            break;
        }
    }
    spin_unlock_irqrestore(&c->lock, f);
    return done ? (int64_t) done : r;
}

static int tcp_shutdown(socket_t *s, int how) {
    tcp_conn_t *c = tc(s);
    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->state == TCP_CLOSED || c->state == TCP_SYN_SENT) {
        spin_unlock_irqrestore(&c->lock, f);
        return -ENOTCONN;
    }
    if(c->state == TCP_LISTEN) {
        spin_unlock_irqrestore(&c->lock, f);
        return 0;
    }
    if(how == SHUT_RD || how == SHUT_RDWR) {
        c->shut_rd = 1;
        c->rbuf_head = c->rbuf_len = 0;
    }
    if((how == SHUT_WR || how == SHUT_RDWR) && !c->shut_wr) {
        c->shut_wr = 1;
        tcp_queue_fin(c);
        tcp_output(c, &out);
    }
    spin_unlock_irqrestore(&c->lock, f);
    tcp_flush(c, &out);
    tcp_wake(c);
    return 0;
}

static int tcp_poll(socket_t *s) {
    tcp_conn_t *c = tc(s);
    int ev = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    if(c->state == TCP_LISTEN) {
        if(c->acc_head)
            ev |= POLLIN;
    } else if(c->state == TCP_CLOSED && !c->ended) {
        ev |= POLLOUT | POLLHUP;        // never connected (as Linux)
    } else if(c->state != TCP_SYN_SENT) {
        if(c->rbuf_len || c->fin_rcvd || c->shut_rd)
            ev |= POLLIN;
        if(c->fin_rcvd || c->shut_rd)
            ev |= POLLRDHUP;
        // Shut or closed: writing tells why it can't
        if(c->shut_wr || c->state == TCP_CLOSED || tcp_has_room(c))
            ev |= POLLOUT;
        if(c->state == TCP_CLOSED || (c->shut_wr && c->fin_rcvd))
            ev |= POLLHUP;
    }
    if(c->err)
        ev |= POLLERR;
    if(!(ev & POLLOUT))
        c->no_room = 1;
    spin_unlock_irqrestore(&c->lock, f);
    return ev;
}

static sigsrc_t *tcp_source(socket_t *s) {
    return &tc(s)->src;
}

// Closes a connection the program no longer has: RST, nothing more
static void tcp_abort(tcp_conn_t *c) {
    uint64_t f = spin_lock_irqsave(&c->lock);
    int send = c->state != TCP_CLOSED && c->state != TCP_LISTEN && c->state != TCP_SYN_SENT &&
               c->state != TCP_TIME_WAIT;
    uint32_t seq = c->snd_nxt;
    tcp_done(c, ECONNABORTED);
    spin_unlock_irqrestore(&c->lock, f);
    if(send)
        tcp_send_rst(c, seq);
    tcp_wake(c);
    tcp_reap(c);
}

static void tcp_release_listener(tcp_conn_t *l) {
    uint64_t f = spin_lock_irqsave(&l->lock);
    l->state = TCP_CLOSED;
    tcp_conn_t *q = l->acc_head;
    l->acc_head = l->acc_tail = NULL;
    l->acc_len = 0;
    __atomic_store_n(&l->ended, 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&l->lock, f);
    // Accepted by the kernel but not by the program
    while(q) {
        tcp_conn_t *n = q->acc_next;
        tcp_abort(q);
        tcp_put(q);
        q = n;
    }
    // Children still in the handshake
    while(1) {
        tcp_conn_t *child = NULL;
        f = spin_lock_irqsave(&tcp_lock);
        for(tcp_conn_t *c = tcp_conns; c; c = c->next)
            if(c->parent == l && !c->ended) {
                child = c;
                tcp_get(c);
                break;
            }
        spin_unlock_irqrestore(&tcp_lock, f);
        if(child == NULL)
            break;
        tcp_abort(child);
        tcp_child_settle(child, 0);
        tcp_put(child);
    }
}

static void tcp_release(socket_t *s) {
    tcp_conn_t *c = tc(s);
    if(c == NULL)
        return;
    s->sk = NULL;
    if(c->state == TCP_LISTEN) {
        tcp_release_listener(c);
        tcp_unhash(c);
        tcp_put(c);
        return;
    }
    netbuf_queue_t out = NETBUF_QUEUE_INIT;
    int rst = 0;
    uint32_t seq = 0;
    uint64_t f = spin_lock_irqsave(&c->lock);
    c->sock = NULL;
    switch(c->state) {
        case TCP_CLOSED:
        case TCP_SYN_SENT:
            tcp_done(c, 0);
            break;
        case TCP_SYN_RECEIVED:
        case TCP_ESTABLISHED:
        case TCP_CLOSE_WAIT:
            if(c->rbuf_len || c->linger0) {
                // Unread data (RFC 2525) or SO_LINGER 0: abort
                rst = 1;
                seq = c->snd_nxt;
                tcp_done(c, 0);
                break;
            }
            c->shut_wr = 1;
            tcp_queue_fin(c);
            tcp_output(c, &out);
            break;
        case TCP_FIN_WAIT_2:
            c->linger_at = clock_ns() + TCP_FIN_TIMEOUT;
            break;
        case TCP_TIME_WAIT:
            tcp_free_bufs(c);
            break;
        default:
            break;              // FIN-WAIT-1, CLOSING, LAST-ACK, TIME-WAIT go on
    }
    spin_unlock_irqrestore(&c->lock, f);
    tcp_flush(c, &out);
    if(rst)
        tcp_send_rst(c, seq);
    tcp_reap(c);
    tcp_put(c);                 // the socket's reference
}

static int tcp_ioctl(socket_t *s, uint64_t req, void *uarg) {
    tcp_conn_t *c = tc(s);
    if(req == FIONREAD || req == TIOCOUTQ) {
        uint64_t f = spin_lock_irqsave(&c->lock);
        int n = (int) (req == FIONREAD ? c->rbuf_len : c->sbuf_len);
        spin_unlock_irqrestore(&c->lock, f);
        return copy_to_user_int(uarg, n);
    }
    int r = devinet_ioctl(req, uarg);
    if(r == -ENOIOCTLCMD)
        r = ip_route_ioctl(req, uarg);
    return r;
}

static int tcp_setsockopt(socket_t *s, int level, int name, const void *val, socklen_t len) {
    tcp_conn_t *c = tc(s);
    if(level == SOL_SOCKET && name == SO_LINGER) {
        if(len < sizeof(struct linger))
            return -EINVAL;
        const struct linger *l = (const struct linger *) val;
        c->linger0 = l->l_onoff && l->l_linger == 0;
        return 0;
    }
    if(len < sizeof(int))
        return -EINVAL;
    int v = *(const int *) val;
    if(level == SOL_SOCKET) {
        switch(name) {
            case SO_REUSEADDR: c->reuse = v != 0; return 0;
            case SO_KEEPALIVE: c->keepalive = v != 0; return 0;
            case SO_SNDBUF:
            case SO_RCVBUF: return 0;          // fixed rings
        }
        return -ENOPROTOOPT;
    }
    if(level == IPPROTO_TCP) {
        switch(name) {
            case TCP_NODELAY: c->nodelay = v != 0; return 0;
            case TCP_KEEPIDLE:
            case TCP_KEEPINTVL:
            case TCP_KEEPCNT:
                if(v < 1 || v > 32767)
                    return -EINVAL;
                if(name == TCP_KEEPIDLE)
                    c->keep_idle = v;
                else if(name == TCP_KEEPINTVL)
                    c->keep_intvl = v;
                else
                    c->keep_cnt = v;
                return 0;
        }
    }
    return -ENOPROTOOPT;
}

static int tcp_getsockopt(socket_t *s, int level, int name, void *val, socklen_t *len) {
    tcp_conn_t *c = tc(s);
    if(level == SOL_SOCKET && name == SO_LINGER) {
        if(*len < sizeof(struct linger))
            return -EINVAL;
        struct linger *l = (struct linger *) val;
        l->l_onoff = c->linger0;
        l->l_linger = 0;
        *len = sizeof(*l);
        return 0;
    }
    if(*len < sizeof(int))
        return -EINVAL;
    int v;
    if(level == SOL_SOCKET) {
        switch(name) {
            case SO_ERROR: {
                uint64_t f = spin_lock_irqsave(&c->lock);
                v = c->err;
                c->err = 0;
                spin_unlock_irqrestore(&c->lock, f);
                break;
            }
            case SO_REUSEADDR: v = c->reuse; break;
            case SO_KEEPALIVE: v = c->keepalive; break;
            case SO_SNDBUF: v = TCP_SNDBUF; break;
            case SO_RCVBUF: v = TCP_RCVBUF; break;
            default: return -ENOPROTOOPT;
        }
    } else if(level == IPPROTO_TCP) {
        switch(name) {
            case TCP_NODELAY: v = c->nodelay; break;
            case TCP_MAXSEG: v = (int) c->mss; break;
            case TCP_KEEPIDLE: v = c->keep_idle; break;
            case TCP_KEEPINTVL: v = c->keep_intvl; break;
            case TCP_KEEPCNT: v = c->keep_cnt; break;
            default: return -ENOPROTOOPT;
        }
    } else {
        return -ENOPROTOOPT;
    }
    *(int *) val = v;
    *len = sizeof(int);
    return 0;
}

static const proto_ops_t tcp_ops = {
    .family = AF_INET,
    .bind = tcp_bind,
    .connect = tcp_connect,
    .listen = tcp_listen,
    .accept = tcp_accept,
    .getname = tcp_getname,
    .shutdown = tcp_shutdown,
    .sendmsg = tcp_sendmsg,
    .recvmsg = tcp_recvmsg,
    .poll = tcp_poll,
    .source = tcp_source,
    .ioctl = tcp_ioctl,
    .setsockopt = tcp_setsockopt,
    .getsockopt = tcp_getsockopt,
    .release = tcp_release,
};

int tcp_create(socket_t *s, int protocol) {
    if(protocol && protocol != IPPROTO_TCP)
        return -EPROTONOSUPPORT;
    tcp_conn_t *c = tcp_alloc();
    if(c == NULL)
        return -ENOMEM;
    c->sock = s;
    s->protocol = IPPROTO_TCP;
    s->sk = c;
    s->ops = &tcp_ops;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* What is told about them: netctl, /proc/net/tcp                            */
/* ------------------------------------------------------------------------- */

static const uint8_t told_states[] = {
    [TCP_CLOSED] = NETCTL_TCP_CLOSED,
    [TCP_LISTEN] = NETCTL_TCP_LISTEN,
    [TCP_SYN_SENT] = NETCTL_TCP_SYN_SENT,
    [TCP_SYN_RECEIVED] = NETCTL_TCP_SYN_RECEIVED,
    [TCP_ESTABLISHED] = NETCTL_TCP_ESTABLISHED,
    [TCP_FIN_WAIT_1] = NETCTL_TCP_FIN_WAIT_1,
    [TCP_FIN_WAIT_2] = NETCTL_TCP_FIN_WAIT_2,
    [TCP_CLOSE_WAIT] = NETCTL_TCP_CLOSE_WAIT,
    [TCP_CLOSING] = NETCTL_TCP_CLOSING,
    [TCP_LAST_ACK] = NETCTL_TCP_LAST_ACK,
    [TCP_TIME_WAIT] = NETCTL_TCP_TIME_WAIT,
};

void tcp_list(info_buf_t *b) {
    uint64_t f = spin_lock_irqsave(&tcp_lock);
    for(tcp_conn_t *c = tcp_conns; c; c = c->next) {
        netctl_socket_t *r = info_next(b);
        if(r == NULL)
            continue;
        uint64_t cf = spin_lock_irqsave(&c->lock);
        r->protocol = IPPROTO_TCP;
        r->state = told_states[c->state];
        r->flags = c->sock == NULL ? NETCTL_SOCKET_ORPHAN : 0;
        r->error = c->err;
        netctl_ip4(&r->local, c->laddr, 32);
        netctl_ip4(&r->remote, c->raddr, 32);
        r->local_port = ntohs(c->lport);
        r->remote_port = ntohs(c->rport);
        r->send_queue = c->sbuf_len;
        r->receive_queue = c->rbuf_len;
        r->mss = c->mss;
        r->congestion_window = c->cwnd;
        r->rto_ms = (uint32_t) (tcp_rto(c) / NSEC_PER_MSEC);
        r->srtt_ms = (uint32_t) (c->srtt / NSEC_PER_MSEC);
        if(c->state == TCP_LISTEN) {
            r->accept_queue = (uint32_t) c->acc_len;
            r->syn_queue = (uint32_t) c->synq;
        }
        spin_unlock_irqrestore(&c->lock, cf);
    }
    spin_unlock_irqrestore(&tcp_lock, f);
}

void tcp_text(textbuf_t *t) {
    static const char *names[] = {"?", "ESTABLISHED", "SYN-SENT", "SYN-RECV", "FIN-WAIT-1", "FIN-WAIT-2", "TIME-WAIT",
                                  "CLOSED", "CLOSE-WAIT", "LAST-ACK", "LISTEN", "CLOSING"};     // NETCTL_TCP_*
    info_buf_t b;
    if(info_gather(tcp_list, sizeof(netctl_socket_t), 0xFFFFFFFFu, &b) < 0)
        return;
    tb_printf(t, "  sl  local_address rem_address   st tx_queue rx_queue state mss cwnd rto_ms srtt_ms\n");
    netctl_socket_t *s = (netctl_socket_t *) b.rec;
    for(uint32_t i = 0; i < info_stored(&b); i++, s++) {
        tb_printf(t, "%4u: %08X:%04X %08X:%04X %02X %08X %08X %s %u %u %u %u", i, netctl_ip4_addr(&s->local),
                  s->local_port, netctl_ip4_addr(&s->remote), s->remote_port, s->state, s->send_queue,
                  s->receive_queue, names[s->state], s->mss, s->congestion_window, s->rto_ms, s->srtt_ms);
        if(s->state == NETCTL_TCP_LISTEN)
            tb_printf(t, " queued=%u syn=%u", s->accept_queue, s->syn_queue);
        if(s->flags & NETCTL_SOCKET_ORPHAN)
            tb_printf(t, " orphan");
        if(s->error)
            tb_printf(t, " error=%d", s->error);
        tb_printf(t, "\n");
    }
    kfree(b.rec);
    net_tcp_stats_t m = tcp_mib;
    tb_printf(t, "Tcp: ActiveOpens %lu PassiveOpens %lu RetransSegs %lu FastRetrans %lu OutRsts %lu OfoQueued %lu\n",
              (unsigned long) m.ActiveOpens, (unsigned long) m.PassiveOpens, (unsigned long) m.RetransSegs,
              (unsigned long) m.FastRetrans, (unsigned long) m.OutRsts, (unsigned long) m.OfoQueued);
}

void tcp_init(void) {
    inet_add_protocol(IPPROTO_TCP, tcp_rcv);
    net_timer_register(tcp_timer);
}
