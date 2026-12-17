#ifndef NET_ETHERNET_H
#define NET_ETHERNET_H

#include <types.h>
#include <net/netdev.h>

/*
 * Ethernet link layer (kernel/net/ethernet/eth.c): headers and the device defaults.
 * The loopback device uses Ethernet framing too (zero addresses), like Linux
 */
typedef struct __attribute__((packed)) eth_hdr {
    uint8_t dst[ETH_ALEN];
    uint8_t src[ETH_ALEN];
    be16 type;
} eth_hdr_t;

extern const header_ops_t eth_header_ops;

// Ethernet defaults for a new device: type, MTU 1500, broadcast address, header ops
void ether_setup(netdev_t *dev);

#endif
