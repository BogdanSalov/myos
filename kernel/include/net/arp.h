#ifndef NET_ARP_H
#define NET_ARP_H

#include <types.h>
#include <net/netbuf.h>
#include <net/netdev.h>
#include <fs/textbuf.h>

/*
 * ARP and the neighbour table (kernel/net/ipv4/arp.c), RFC 826 with the states of
 * Linux's neighbour code: INCOMPLETE (asked, packets wait in the entry's own
 * queue), REACHABLE (answered recently), STALE (used, being asked again),
 * FAILED (no answer: its packets were dropped).
 */
void arp_init();
// Sends an IPv4 packet (IP header in place) to next_hop on dev. Takes nb: 0 or -errno
int neigh_output(netdev_t *dev, be32 next_hop, netbuf_t *nb);
void arp_announce(netdev_t *dev, be32 addr);    // gratuitous ARP for a new address
struct info_buf;
void arp_list(struct info_buf *b);              // netctl_neighbor_t
uint64_t arp_dropped(void);                     // packets that got no answer
void arp_text(textbuf_t *t);                    // /proc/net/arp

#endif
