#ifndef NET_INET_SOCK_H
#define NET_INET_SOCK_H

#include <types.h>
#include <net/netbuf.h>
#include <net/socket.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <fs/textbuf.h>
#include <shared/net/stats.h>

/*
 * AF_INET datagram sockets (kernel/net/ipv4/af_inet.c): the part UDP and ping
 * sockets share (addresses, the receive queue, blocking, options), with the
 * protocol specific part in inet_proto_t (kernel/net/ipv4/udp.c, ping.c).
 *
 * Each protocol keeps its bound sockets in a table under its own lock and
 * delivers with that lock held, so a socket taken out of the table
 * (unhash, at release) gets nothing more. Lock order: table lock -> sk->lock.
 */
typedef struct inet_sock inet_sock_t;

typedef struct inet_proto {
    int protocol;               // IPPROTO_UDP, IPPROTO_ICMP
    // Binds port (0: a free one) and enters the table. 0, -EADDRINUSE
    int (*get_port)(inet_sock_t *sk, be16 port);
    void (*unhash)(inet_sock_t *sk);
    // Sends the program's data to daddr:dport. Bytes sent or -errno
    int64_t (*sendmsg)(inet_sock_t *sk, sock_msg_t *m, be32 daddr, be16 dport, int flags);
    // The source port of a received datagram (nb->data at its payload)
    be16 (*src_port)(netbuf_t *nb);
} inet_proto_t;

struct inet_sock {
    socket_t *sock;
    const inet_proto_t *prot;
    spinlock_t lock;            // rxq, err, shut_rd
    waitq_t wq;
    sigsrc_t src;               // who watches it
    netbuf_queue_t rxq;         // received datagrams, data at the payload
    uint32_t rcvbuf;            // bytes the queue may hold
    be32 laddr, raddr;          // local (0: any), remote (connected)
    be16 lport, rport;          // ping sockets: lport = ICMP identifier
    int bound, connected, shut_rd;
    int err;                    // pending error (ICMP), positive errno
    int broadcast, reuse;       // SO_BROADCAST, SO_REUSEADDR
    int ttl;
    struct netdev *bound_dev;   // SO_BINDTODEVICE (NULL: any)
    uint64_t drops;             // queue full
    inet_sock_t *next;          // the protocol's table
};

// Received datagram for sk (the protocol's table lock held). Takes nb: 0, -1 dropped
int inet_deliver(inet_sock_t *sk, netbuf_t *nb);
void inet_set_err(inet_sock_t *sk, int err);
// An ICMP error about a packet we sent (saddr/daddr/l4 = its headers)
void inet_err(uint8_t proto, be32 saddr, be32 daddr, const uint8_t *l4, int err);

extern net_udp_stats_t udp_mib;
extern net_tcp_stats_t tcp_mib;
extern const inet_proto_t udp_prot;
extern const inet_proto_t ping_prot;
void udp_init();
int tcp_create(socket_t *s, int protocol);
void tcp_init(void);
struct info_buf;
void tcp_list(struct info_buf *b);      // netctl_socket_t
void tcp_text(textbuf_t *t);
void udp_err(be32 saddr, be32 daddr, const uint8_t *l4, int err);
void udp_list(struct info_buf *b);
void udp_text(textbuf_t *t);
void udp_text_snmp(textbuf_t *t);
void ping_rcv(netbuf_t *nb);    // an echo reply (nb->data at the ICMP header), takes nb
void ping_err(be32 saddr, be32 daddr, const uint8_t *l4, int err);

#endif
