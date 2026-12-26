/*
 * The AF_INET address family: SOCK_DGRAM sockets for UDP and for ICMP echo
 * ("ping sockets", IPPROTO_ICMP, like Linux's unprivileged ping), with the
 * common work done here: sockaddr_in checks, binding and connecting, the
 * receive queue with blocking, timeouts and MSG_PEEK, options and ioctls.
 * SOCK_STREAM (TCP) is not there yet.
 */
#include <net/inet_sock.h>
#include <net/ip.h>
#include <net/icmp.h>
#include <net/arp.h>
#include <net/devinet.h>
#include <net/route.h>
#include <net/socket.h>
#include <net/uaccess.h>
#include <mm/kheap.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/poll.h>
#include <shared/netinet/in.h>
#include <shared/net/if.h>

#define RCVBUF_DEFAULT  (64 * 1024)
#define RCVBUF_MIN      2048
#define RCVBUF_MAX      (256 * 1024)

static inet_sock_t *isk(socket_t *s) {
    return (inet_sock_t *) s->sk;
}

static void wake(inet_sock_t *sk, uint32_t may_set) {
    waitq_wake(&sk->wq);
    sigsrc_notify(&sk->src, may_set);
}

int inet_deliver(inet_sock_t *sk, netbuf_t *nb) {
    uint64_t f = spin_lock_irqsave(&sk->lock);
    if(sk->shut_rd || sk->rxq.bytes + nb->len > sk->rcvbuf) {
        sk->drops++;
        spin_unlock_irqrestore(&sk->lock, f);
        netbuf_free(nb);
        return -1;
    }
    nbq_push(&sk->rxq, nb);
    spin_unlock_irqrestore(&sk->lock, f);
    wake(sk, H_SIGNAL_READABLE);
    return 0;
}

void inet_set_err(inet_sock_t *sk, int err) {
    uint64_t f = spin_lock_irqsave(&sk->lock);
    sk->err = err;
    spin_unlock_irqrestore(&sk->lock, f);
    wake(sk, SIG_ANY);
}

void inet_err(uint8_t proto, be32 saddr, be32 daddr, const uint8_t *l4, int err) {
    if(proto == IPPROTO_UDP)
        udp_err(saddr, daddr, l4, err);
    else if(proto == IPPROTO_ICMP)
        ping_err(saddr, daddr, l4, err);
}

// A sockaddr_in from the program (kernel copy). 0 or -errno
static int get_sin(const struct sockaddr *a, socklen_t len, be32 *addr, be16 *port) {
    const struct sockaddr_in *sin = (const struct sockaddr_in *) a;
    if(len < sizeof(struct sockaddr_in))
        return -EINVAL;
    if(sin->sin_family != AF_INET)
        return -EAFNOSUPPORT;
    *addr = sin->sin_addr.s_addr;
    *port = sin->sin_port;
    return 0;
}

static int autobind(inet_sock_t *sk) {
    return sk->bound ? 0 : sk->prot->get_port(sk, 0);
}

/* ------------------------------------------------------------------------- */
/* Operations                                                                */
/* ------------------------------------------------------------------------- */

static int inet_bind(socket_t *s, const struct sockaddr *a, socklen_t len) {
    inet_sock_t *sk = isk(s);
    be32 addr;
    be16 port;
    int r = get_sin(a, len, &addr, &port);
    if(r < 0)
        return r;
    if(addr != 0 && inet_addr_type(addr) == RTN_UNICAST)
        return -EADDRNOTAVAIL;
    if(sk->bound)
        return -EINVAL;
    sk->laddr = addr;
    if((r = sk->prot->get_port(sk, port)) < 0)
        sk->laddr = 0;
    return r;
}

static int inet_connect(socket_t *s, const struct sockaddr *a, socklen_t len) {
    inet_sock_t *sk = isk(s);
    if(len >= sizeof(sa_family_t) && a->sa_family == AF_UNSPEC) {
        sk->connected = 0;          // dissolve the association
        sk->raddr = 0;
        sk->rport = 0;
        return 0;
    }
    be32 addr;
    be16 port;
    int r = get_sin(a, len, &addr, &port);
    if(r < 0)
        return r;
    rtable_t rt;
    if((r = ip_route_output(addr, sk->laddr, &rt)) < 0)
        return r;
    if(rt.type == RTN_BROADCAST && !sk->broadcast)
        return -EACCES;
    if((r = autobind(sk)) < 0)
        return r;
    sk->raddr = addr;
    sk->rport = port;
    sk->connected = 1;
    return 0;
}

static int inet_getname(socket_t *s, struct sockaddr *a, socklen_t *len, int peer) {
    inet_sock_t *sk = isk(s);
    struct sockaddr_in *sin = (struct sockaddr_in *) a;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    if(peer) {
        if(!sk->connected)
            return -ENOTCONN;
        sin->sin_addr.s_addr = sk->raddr;
        sin->sin_port = sk->rport;
    } else {
        sin->sin_addr.s_addr = sk->laddr;
        sin->sin_port = sk->lport;
    }
    *len = sizeof(*sin);
    return 0;
}

static int64_t inet_sendmsg(socket_t *s, sock_msg_t *m, int flags) {
    inet_sock_t *sk = isk(s);
    be32 daddr;
    be16 dport;
    if(m->nfds)
        return -EOPNOTSUPP;         // descriptors only travel on AF_UNIX
    if(m->name) {
        int r = get_sin(m->name, m->namelen, &daddr, &dport);
        if(r < 0)
            return r;
    } else if(sk->connected) {
        daddr = sk->raddr;
        dport = sk->rport;
    } else {
        return -EDESTADDRREQ;
    }
    int r = autobind(sk);
    if(r < 0)
        return r;
    return sk->prot->sendmsg(sk, m, daddr, dport, flags);
}

static int64_t inet_recvmsg(socket_t *s, sock_msg_t *m, int flags) {
    inet_sock_t *sk = isk(s);
    process_t *me = get_cur_proc();
    int nonblock = sock_nonblock(s, flags);
    uint64_t f = spin_lock_irqsave(&sk->lock);
    while(sk->rxq.head == NULL) {
        int err = sk->err;
        if(err || sk->shut_rd) {
            sk->err = 0;
            spin_unlock_irqrestore(&sk->lock, f);
            m->namelen = 0;
            return err ? -err : 0;
        }
        if(nonblock) {
            spin_unlock_irqrestore(&sk->lock, f);
            return -EAGAIN;
        }
        waitq_reason("socket");
        int w = waitq_sleep_lock(&sk->wq, s->rcvtimeo_ns, &sk->lock);
        if(w < 0 || (me && proc_interrupted(me))) {
            spin_unlock_irqrestore(&sk->lock, f);
            return -EINTR;
        }
        if(w == 1 && sk->rxq.head == NULL) {
            spin_unlock_irqrestore(&sk->lock, f);
            return -EAGAIN;         // SO_RCVTIMEO ran out
        }
    }
    // Copied under the lock: the buffers were checked by the system call
    netbuf_t *nb = sk->rxq.head;
    uint64_t room = iov_total(m->iov, m->niov);
    uint64_t n = iov_to(m->iov, m->niov, nb->data, nb->len);
    m->flags = nb->len > room ? MSG_TRUNC : 0;
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = ip_hdr(nb)->saddr;
    sin.sin_port = sk->prot->src_port(nb);
    uint64_t full = nb->len;
    if(!(flags & MSG_PEEK))
        nbq_pop(&sk->rxq);
    else
        nb = NULL;
    spin_unlock_irqrestore(&sk->lock, f);
    netbuf_free(nb);
    if(m->name && m->namelen) {
        socklen_t k = m->namelen < sizeof(sin) ? m->namelen : sizeof(sin);
        memcpy(m->name, &sin, k);
        m->namelen = sizeof(sin);
    }
    return (int64_t) ((flags & MSG_TRUNC) ? full : n);
}

static int inet_poll(socket_t *s) {
    inet_sock_t *sk = isk(s);
    uint64_t f = spin_lock_irqsave(&sk->lock);
    int ev = POLLOUT;
    if(sk->rxq.head || sk->shut_rd)
        ev |= POLLIN;
    if(sk->shut_rd)
        ev |= POLLRDHUP;
    if(sk->err)
        ev |= POLLERR;
    spin_unlock_irqrestore(&sk->lock, f);
    return ev;
}

static sigsrc_t *inet_source(socket_t *s) {
    return &isk(s)->src;
}

static int inet_shutdown(socket_t *s, int how) {
    inet_sock_t *sk = isk(s);
    if(!sk->connected)
        return -ENOTCONN;
    if(how != SHUT_WR) {
        uint64_t f = spin_lock_irqsave(&sk->lock);
        sk->shut_rd = 1;
        spin_unlock_irqrestore(&sk->lock, f);
        wake(sk, SIG_ANY);
    }
    return 0;
}

static int inet_ioctl(socket_t *s, uint64_t req, void *uarg) {
    inet_sock_t *sk = isk(s);
    if(req == FIONREAD) {
        uint64_t f = spin_lock_irqsave(&sk->lock);
        int n = sk->rxq.head ? (int) sk->rxq.head->len : 0;
        spin_unlock_irqrestore(&sk->lock, f);
        return copy_to_user_int(uarg, n);
    }
    int r = devinet_ioctl(req, uarg);
    if(r == -ENOIOCTLCMD)
        r = ip_route_ioctl(req, uarg);
    return r;
}

static int inet_setsockopt(socket_t *s, int level, int name, const void *val, socklen_t len) {
    inet_sock_t *sk = isk(s);
    if(level == SOL_SOCKET && name == SO_BINDTODEVICE) {
        char ifname[IFNAMSIZ];
        size_t n = len < IFNAMSIZ - 1 ? len : IFNAMSIZ - 1;
        memcpy(ifname, val, n);
        ifname[n] = 0;
        if(ifname[0] == 0) {
            sk->bound_dev = NULL;
            return 0;
        }
        netdev_t *dev = netdev_by_name(ifname);
        if(dev == NULL)
            return -ENODEV;
        sk->bound_dev = dev;
        return 0;
    }
    if(len < sizeof(int))
        return -EINVAL;
    int v = *(const int *) val;
    if(level == SOL_SOCKET) {
        switch(name) {
        case SO_BROADCAST: sk->broadcast = v != 0; return 0;
        case SO_REUSEADDR: sk->reuse = v != 0; return 0;
        case SO_RCVBUF:
            sk->rcvbuf = v < RCVBUF_MIN ? RCVBUF_MIN : v > RCVBUF_MAX ? RCVBUF_MAX : (uint32_t) v;
            return 0;
        }
    } else if(level == IPPROTO_IP && name == IP_TTL) {
        if(v < 1 || v > 255)
            return -EINVAL;
        sk->ttl = v;
        return 0;
    }
    return -ENOPROTOOPT;
}

static int inet_getsockopt(socket_t *s, int level, int name, void *val, socklen_t *len) {
    inet_sock_t *sk = isk(s);
    if(*len < sizeof(int))
        return -EINVAL;
    int v;
    if(level == SOL_SOCKET) {
        switch(name) {
        case SO_BROADCAST: v = sk->broadcast; break;
        case SO_REUSEADDR: v = sk->reuse; break;
        case SO_RCVBUF: v = (int) sk->rcvbuf; break;
        case SO_ERROR: {
            uint64_t f = spin_lock_irqsave(&sk->lock);
            v = sk->err;
            sk->err = 0;
            spin_unlock_irqrestore(&sk->lock, f);
            break;
        }
        default: return -ENOPROTOOPT;
        }
    } else if(level == IPPROTO_IP && name == IP_TTL) {
        v = sk->ttl ? sk->ttl : IP_DEFAULT_TTL;
    } else {
        return -ENOPROTOOPT;
    }
    *(int *) val = v;
    *len = sizeof(int);
    return 0;
}

static void inet_release(socket_t *s) {
    inet_sock_t *sk = isk(s);
    if(sk == NULL)
        return;
    if(sk->bound)
        sk->prot->unhash(sk);       // no delivery after this
    nbq_purge(&sk->rxq);
    s->sk = NULL;
    kfree(sk);
}

static const proto_ops_t inet_dgram_ops = {
    .family = AF_INET,
    .bind = inet_bind,
    .connect = inet_connect,
    .getname = inet_getname,
    .shutdown = inet_shutdown,
    .sendmsg = inet_sendmsg,
    .recvmsg = inet_recvmsg,
    .poll = inet_poll,
    .source = inet_source,
    .ioctl = inet_ioctl,
    .setsockopt = inet_setsockopt,
    .getsockopt = inet_getsockopt,
    .release = inet_release,
};

static int inet_create(socket_t *s, int protocol) {
    const inet_proto_t *prot;
    if(s->type == SOCK_STREAM)
        return tcp_create(s, protocol);
    if(s->type != SOCK_DGRAM)
        return -ESOCKTNOSUPPORT;
    if(protocol == 0 || protocol == IPPROTO_UDP)
        prot = &udp_prot;
    else if(protocol == IPPROTO_ICMP)
        prot = &ping_prot;
    else
        return -EPROTONOSUPPORT;
    inet_sock_t *sk = kmalloc(sizeof(inet_sock_t));
    if(sk == NULL)
        return -ENOMEM;
    memset(sk, 0, sizeof(*sk));
    sk->sock = s;
    sk->prot = prot;
    sk->lock = (spinlock_t) SPINLOCK_INIT("inet sock");
    sk->wq = (waitq_t) WAITQ_INIT;
    sk->rcvbuf = RCVBUF_DEFAULT;
    s->protocol = prot->protocol;
    s->sk = sk;
    s->ops = &inet_dgram_ops;
    return 0;
}

static const net_proto_family_t inet_family = {
    .family = AF_INET,
    .create = inet_create,
};

void inet_init() {
    devinet_init();
    arp_init();
    netdev_add_protocol(ETH_P_IP, ip_rcv);
    icmp_init();
    udp_init();
    tcp_init();
    sock_register(&inet_family);
}
