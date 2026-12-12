#ifndef NETINET_IP_ICMP_H
#define NETINET_IP_ICMP_H

#include "../../types.h"

/*
 * ICMP header. Ping sockets (socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)):
 * send an ICMP_ECHO header + data (the kernel sets the id and the checksum),
 * receive ICMP_ECHOREPLY header + data
 */
struct icmphdr {
    uint8_t type;
    uint8_t code;
    uint16_t checksum;
    union {
        struct {
            uint16_t id;
            uint16_t sequence;
        } echo;
        uint32_t gateway;
    } un;
};

#define ICMP_ECHOREPLY      0
#define ICMP_DEST_UNREACH   3
#define ICMP_ECHO           8
#define ICMP_TIME_EXCEEDED  11

// ICMP_DEST_UNREACH codes
#define ICMP_NET_UNREACH    0
#define ICMP_HOST_UNREACH   1
#define ICMP_PROT_UNREACH   2
#define ICMP_PORT_UNREACH   3
#define ICMP_FRAG_NEEDED    4

#endif
