/*
 * IPv4 output: a fresh 20-byte header (no options), the identification
 * counter, DF set (we never fragment: a packet bigger than the interface's
 * MTU is refused with EMSGSIZE), then the neighbour layer.
 */
#include <net/ip.h>
#include <net/arp.h>
#include <net/route.h>
#include <shared/string.h>
#include <shared/errno.h>

static uint16_t ip_ident;

int ip_output(netbuf_t *nb, const rtable_t *rt, be32 saddr, be32 daddr, uint8_t proto, uint8_t ttl) {
    IP_INC(OutRequests);
    if(nb->len + IP_HLEN > rt->dev->mtu) {
        IP_INC(FragFails);
        netbuf_free(nb);
        return -EMSGSIZE;
    }
    iphdr_t *ip = (iphdr_t *) netbuf_push(nb, IP_HLEN);
    if(ip == NULL) {
        IP_INC(OutDiscards);
        netbuf_free(nb);
        return -ENOBUFS;
    }
    ip->ver_ihl = 0x45;
    ip->tos = 0;
    ip->tot_len = htons((uint16_t) nb->len);
    ip->id = htons(__atomic_add_fetch(&ip_ident, 1, __ATOMIC_RELAXED));
    ip->frag_off = htons(IP_DF);
    ip->ttl = ttl ? ttl : IP_DEFAULT_TTL;
    ip->protocol = proto;
    ip->check = 0;
    ip->saddr = saddr;
    ip->daddr = daddr;
    ip->check = net_checksum(ip, IP_HLEN);
    nb->network_header = nb->data;
    return neigh_output(rt->dev, rt->next_hop, nb);
}

int ip_send(netbuf_t *nb, be32 saddr, be32 daddr, uint8_t proto) {
    rtable_t rt;
    int r = ip_route_output(daddr, saddr, &rt);
    if(r < 0) {
        IP_INC(OutNoRoutes);
        netbuf_free(nb);
        return r;
    }
    return ip_output(nb, &rt, saddr ? saddr : rt.src, daddr, proto, 0);
}
