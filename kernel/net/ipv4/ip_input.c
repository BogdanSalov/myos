/*
 * IPv4 input: checks the header, decides whether the packet is for this host
 * (one of our addresses or a broadcast) and hands it to its transport
 * protocol. No forwarding (packets for others are dropped) and no
 * reassembly (fragments are dropped).
 */
#include <net/ip.h>
#include <net/icmp.h>
#include <net/devinet.h>
#include <shared/string.h>

net_ip_stats_t ip_mib;
static void (*inet_protos[256])(netbuf_t *nb);

void inet_add_protocol(uint8_t proto, void (*handler)(netbuf_t *nb)) {
    inet_protos[proto] = handler;
}

void ip_rcv(netbuf_t *nb) {
    IP_INC(InReceives);
    if(nb->pkt_type == PACKET_OTHERHOST || nb->len < IP_HLEN)
        goto drop;
    iphdr_t *ip = (iphdr_t *) nb->data;
    size_t ihl = ip_hdrlen(ip);
    size_t tot = ntohs(ip->tot_len);
    if((ip->ver_ihl >> 4) != 4 || ihl < IP_HLEN || nb->len < ihl || net_checksum(ip, ihl) != 0 ||
       tot < ihl || nb->len < tot) {
        IP_INC(InHdrErrors);
        goto drop;
    }
    if(nb->len > tot)
        netbuf_trim(nb, tot);       // Ethernet padding (frames are at least 60 bytes)
    nb->network_header = nb->data;

    int type = inet_addr_type(ip->daddr);
    if(type == RTN_UNICAST || ip->saddr == 0xFFFFFFFFU || (ip->saddr & 0xF0) == 0xE0) {
        IP_INC(InAddrErrors);       // not ours: we don't forward
        goto drop;
    }
    if(type == RTN_BROADCAST && nb->pkt_type == PACKET_HOST)
        nb->pkt_type = PACKET_BROADCAST;
    if(ntohs(ip->frag_off) & (IP_MF | IP_OFFSET)) {
        IP_INC(ReasmFails);
        goto drop;
    }
    void (*handler)(netbuf_t *) = inet_protos[ip->protocol];
    if(handler == NULL) {
        IP_INC(InUnknownProtos);
        if(type == RTN_LOCAL)
            icmp_send(nb, ICMP_DEST_UNREACH, ICMP_PROT_UNREACH);
        netbuf_free(nb);
        return;
    }
    IP_INC(InDelivers);
    netbuf_pull(nb, ihl);
    nb->transport_header = nb->data;
    handler(nb);
    return;
drop:
    IP_INC(InDiscards);
    netbuf_free(nb);
}

void ip_text_snmp(textbuf_t *t) {
    net_ip_stats_t m = ip_mib;
    tb_printf(t, "Ip: Forwarding DefaultTTL InReceives InHdrErrors InAddrErrors InUnknownProtos InDiscards "
                 "InDelivers OutRequests OutDiscards OutNoRoutes ReasmFails FragFails\n");
    tb_printf(t, "Ip: 2 %d %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n", IP_DEFAULT_TTL,
              (unsigned long) m.InReceives, (unsigned long) m.InHdrErrors, (unsigned long) m.InAddrErrors,
              (unsigned long) m.InUnknownProtos, (unsigned long) m.InDiscards, (unsigned long) m.InDelivers,
              (unsigned long) m.OutRequests, (unsigned long) m.OutDiscards, (unsigned long) m.OutNoRoutes,
              (unsigned long) m.ReasmFails, (unsigned long) m.FragFails);
}
