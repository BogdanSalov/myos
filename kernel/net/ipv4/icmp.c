/*
 * ICMP (RFC 792): echo requests are answered (not when sent to a broadcast,
 * like Linux's icmp_echo_ignore_broadcasts), echo replies go to the ping
 * sockets, destination unreachable errors to the socket they are about.
 * Errors we send (port / protocol unreachable) carry the IP header and the
 * first 8 bytes of the packet, and are rate limited.
 */
#include <net/icmp.h>
#include <net/ip.h>
#include <net/inet_sock.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>

#define ICMP_RATE_PER_SEC   20

net_icmp_stats_t icmp_mib;
static uint64_t rate_window;
static uint32_t rate_count;

static void echo_reply(netbuf_t *nb) {
    iphdr_t *ip = ip_hdr(nb);
    if(nb->pkt_type != PACKET_HOST)
        return;                     // sent to a broadcast: no answer
    netbuf_t *r = netbuf_alloc(nb->len, IP_MAX_HEADERS);
    if(r == NULL)
        return;
    struct icmphdr *h = (struct icmphdr *) netbuf_put(r, nb->len);
    memcpy(h, nb->data, nb->len);
    h->type = ICMP_ECHOREPLY;
    h->code = 0;
    h->checksum = 0;
    h->checksum = net_checksum(h, r->len);
    ICMP_INC(OutMsgs);
    ICMP_INC(OutEchoReps);
    ip_send(r, ip->daddr, ip->saddr, IPPROTO_ICMP);
}

// An error about a packet we sent: to the socket it came from
static void icmp_unreach(netbuf_t *nb, struct icmphdr *h) {
    if(nb->len < sizeof(struct icmphdr) + IP_HLEN + 8)
        return;
    iphdr_t *inner = (iphdr_t *) (nb->data + sizeof(struct icmphdr));
    size_t ihl = ip_hdrlen(inner);
    if(ihl < IP_HLEN || nb->len < sizeof(struct icmphdr) + ihl + 8)
        return;
    const uint8_t *l4 = (const uint8_t *) inner + ihl;
    int err = EHOSTUNREACH;
    if(h->type == ICMP_DEST_UNREACH) {
        if(h->code == ICMP_PORT_UNREACH || h->code == ICMP_PROT_UNREACH)
            err = ECONNREFUSED;
        else if(h->code == ICMP_NET_UNREACH)
            err = ENETUNREACH;
        else if(h->code == ICMP_FRAG_NEEDED)
            err = EMSGSIZE;
    }
    inet_err(inner->protocol, inner->saddr, inner->daddr, l4, err);
}

static void icmp_rcv(netbuf_t *nb) {
    ICMP_INC(InMsgs);
    struct icmphdr *h = (struct icmphdr *) nb->data;
    if(nb->len < sizeof(struct icmphdr) || net_checksum(h, nb->len) != 0) {
        ICMP_INC(InErrors);
        netbuf_free(nb);
        return;
    }
    switch(h->type) {
    case ICMP_ECHO:
        ICMP_INC(InEchos);
        echo_reply(nb);
        break;
    case ICMP_ECHOREPLY:
        ICMP_INC(InEchoReps);
        ping_rcv(nb);               // takes it
        return;
    case ICMP_DEST_UNREACH:
        ICMP_INC(InDestUnreachs);
        icmp_unreach(nb, h);
        break;
    case ICMP_TIME_EXCEEDED:
        icmp_unreach(nb, h);
        break;
    }
    netbuf_free(nb);
}

void icmp_send(netbuf_t *nb, uint8_t type, uint8_t code) {
    iphdr_t *ip = ip_hdr(nb);
    if(ip == NULL || nb->pkt_type != PACKET_HOST || (ntohs(ip->frag_off) & IP_OFFSET))
        return;
    // Never about an ICMP error (only about echo and other queries)
    if(ip->protocol == IPPROTO_ICMP) {
        size_t ihl = ip_hdrlen(ip);
        const struct icmphdr *h = (const struct icmphdr *) ((uint8_t *) ip + ihl);
        if(h->type != ICMP_ECHO && h->type != ICMP_ECHOREPLY)
            return;
    }
    uint64_t now = clock_ns();
    if(now - rate_window >= NSEC_PER_SEC) {
        rate_window = now;
        rate_count = 0;
    }
    if(++rate_count > ICMP_RATE_PER_SEC) {
        ICMP_INC(OutRateLimited);
        return;
    }
    size_t quote = ip_hdrlen(ip) + 8;
    size_t have = (size_t) (nb->data + nb->len - (uint8_t *) ip);
    if(quote > have)
        quote = have;
    netbuf_t *r = netbuf_alloc(sizeof(struct icmphdr) + quote, IP_MAX_HEADERS);
    if(r == NULL)
        return;
    struct icmphdr *h = (struct icmphdr *) netbuf_put(r, sizeof(struct icmphdr) + quote);
    memset(h, 0, sizeof(*h));
    h->type = type;
    h->code = code;
    memcpy(h + 1, ip, quote);
    h->checksum = net_checksum(h, r->len);
    ICMP_INC(OutMsgs);
    if(type == ICMP_DEST_UNREACH)
        ICMP_INC(OutDestUnreachs);
    ip_send(r, ip->daddr, ip->saddr, IPPROTO_ICMP);
}

void icmp_init() {
    inet_add_protocol(IPPROTO_ICMP, icmp_rcv);
}

void icmp_text_snmp(textbuf_t *t) {
    net_icmp_stats_t m = icmp_mib;
    tb_printf(t, "Icmp: InMsgs InErrors InDestUnreachs InEchos InEchoReps "
                 "OutMsgs OutDestUnreachs OutEchos OutEchoReps OutRateLimited\n");
    tb_printf(t, "Icmp: %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu\n", (unsigned long) m.InMsgs,
              (unsigned long) m.InErrors, (unsigned long) m.InDestUnreachs, (unsigned long) m.InEchos,
              (unsigned long) m.InEchoReps, (unsigned long) m.OutMsgs, (unsigned long) m.OutDestUnreachs,
              (unsigned long) m.OutEchos, (unsigned long) m.OutEchoReps, (unsigned long) m.OutRateLimited);
}
