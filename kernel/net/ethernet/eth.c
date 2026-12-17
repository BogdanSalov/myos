/*
 * Ethernet: builds and parses the 14-byte header (destination, source,
 * ethertype) and classifies received frames (to us, broadcast, multicast,
 * someone else's). The protocols above never see the header.
 */
#include <net/ethernet.h>
#include <net/netbuf.h>
#include <shared/string.h>

static int eth_create(netbuf_t *nb, netdev_t *dev, uint16_t type, const uint8_t *daddr) {
    eth_hdr_t *eth = (eth_hdr_t *) netbuf_push(nb, ETH_HLEN);
    if(eth == NULL)
        return -1;
    memcpy(eth->dst, daddr ? daddr : dev->dev_addr, ETH_ALEN);
    memcpy(eth->src, dev->dev_addr, ETH_ALEN);
    eth->type = htons(type);
    nb->mac_header = nb->data;
    return 0;
}

static int eth_parse(netbuf_t *nb, netdev_t *dev) {
    if(nb->len < ETH_HLEN)
        return -1;
    eth_hdr_t *eth = (eth_hdr_t *) nb->data;
    nb->mac_header = nb->data;
    nb->protocol = ntohs(eth->type);
    if(eth->dst[0] & 1)
        nb->pkt_type = memcmp(eth->dst, dev->broadcast, ETH_ALEN) == 0 ? PACKET_BROADCAST : PACKET_MULTICAST;
    else if(memcmp(eth->dst, dev->dev_addr, ETH_ALEN) == 0)
        nb->pkt_type = PACKET_HOST;
    else
        nb->pkt_type = PACKET_OTHERHOST;
    netbuf_pull(nb, ETH_HLEN);
    return 0;
}

const header_ops_t eth_header_ops = {
    .create = eth_create,
    .parse = eth_parse,
};

void ether_setup(netdev_t *dev) {
    dev->type = ARPHRD_ETHER;
    dev->flags |= IFF_BROADCAST;
    dev->mtu = 1500;
    dev->addr_len = ETH_ALEN;
    dev->hard_header_len = ETH_HLEN;
    memset(dev->broadcast, 0xFF, ETH_ALEN);
    dev->header_ops = &eth_header_ops;
}
