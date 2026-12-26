#ifndef SHARED_NET_STATS_H
#define SHARED_NET_STATS_H

#include <types.h>

/*
 * Counters of the network protocols since boot, named as in RFC 1213: the kernel
 * counts in these structures (kernel/net/ipv4), netctl gives them to netd and netd to its
 * clients
 */
typedef struct net_ip_stats {
    uint64_t InReceives, InHdrErrors, InAddrErrors, InUnknownProtos, InDiscards, InDelivers;
    uint64_t OutRequests, OutDiscards, OutNoRoutes, ReasmFails, FragFails;
} net_ip_stats_t;

typedef struct net_icmp_stats {
    uint64_t InMsgs, InErrors, InEchos, InEchoReps, InDestUnreachs;
    uint64_t OutMsgs, OutEchos, OutEchoReps, OutDestUnreachs, OutRateLimited;
} net_icmp_stats_t;

typedef struct net_udp_stats {
    uint64_t InDatagrams, NoPorts, InErrors, OutDatagrams, RcvbufErrors;
} net_udp_stats_t;

typedef struct net_tcp_stats {
    uint64_t ActiveOpens, PassiveOpens, RetransSegs, FastRetrans, OutRsts;
    uint64_t OfoQueued;         // segments that came out of order
} net_tcp_stats_t;

typedef struct net_stats {
    net_ip_stats_t ip;
    net_icmp_stats_t icmp;
    net_udp_stats_t udp;
    net_tcp_stats_t tcp;
    uint64_t neighbor_dropped;  // packets that waited for an answer that never came
} net_stats_t;

#endif
