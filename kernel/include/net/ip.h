#ifndef NET_IP_H
#define NET_IP_H

#include <types.h>
#include <net/netbuf.h>
#include <net/netdev.h>
#include <net/route.h>

/*
 * IPv4 (kernel/net/ipv4/ip_input.c, ip_output.c). Addresses are be32 (network
 * order, as in the packets). No forwarding and no fragmentation: packets for
 * other hosts and fragments are dropped, a packet bigger than the MTU of its
 * interface is refused with EMSGSIZE (DF is set on everything we send).
 */
typedef struct __attribute__((packed)) iphdr {
    uint8_t  ver_ihl;
    uint8_t  tos;
    be16     tot_len;
    be16     id;
    be16     frag_off;
    uint8_t  ttl;
    uint8_t  protocol;
    uint16_t check;
    be32     saddr;
    be32     daddr;
} iphdr_t;

#define IP_HLEN         20
#define IP_DF           0x4000
#define IP_MF           0x2000
#define IP_OFFSET       0x1FFF
#define IP_DEFAULT_TTL  64
#define IP_MAX_HEADERS  (NETBUF_HEADROOM)   // room a sender leaves for IP + link headers

static inline iphdr_t *ip_hdr(netbuf_t *nb) {
    return (iphdr_t *) nb->network_header;
}

static inline size_t ip_hdrlen(const iphdr_t *ip) {
    return (size_t) (ip->ver_ihl & 0x0F) * 4;
}

// Transport protocols: handler(nb) with nb->data at its header (takes nb)
void inet_add_protocol(uint8_t proto, void (*handler)(netbuf_t *nb));

// ETH_P_IP handler
void ip_rcv(netbuf_t *nb);

/*
 * Sends nb (data = the transport header and payload) along a route found by
 * ip_route_output. Pushes the IP header. Takes nb: 0 or -errno
 */
int ip_output(netbuf_t *nb, const rtable_t *rt, be32 saddr, be32 daddr, uint8_t proto, uint8_t ttl);
// Routes and sends (ICMP): saddr 0 = the address of the outgoing interface
int ip_send(netbuf_t *nb, be32 saddr, be32 daddr, uint8_t proto);

// Counters of /proc/net/snmp (RFC 1213 names), atomic adds
typedef struct ip_mib {
    uint64_t InReceives, InHdrErrors, InAddrErrors, InUnknownProtos, InDiscards, InDelivers;
    uint64_t OutRequests, OutDiscards, OutNoRoutes, ReasmFails, FragFails;
} ip_mib_t;
extern ip_mib_t ip_mib;
#define IP_INC(field) __atomic_add_fetch(&ip_mib.field, 1, __ATOMIC_RELAXED)

void inet_init();               // the whole IPv4 stack (kernel/net/ipv4/af_inet.c)
void ip_auto_config();          // eth0 from ip= / gw= (kernel/net/ipv4/ipconfig.c)
void ip_text_snmp(textbuf_t *t);

#endif
