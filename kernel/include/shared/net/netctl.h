#ifndef SHARED_NET_NETCTL_H
#define SHARED_NET_NETCTL_H

#include <types.h>
#include <net/if.h>
#include "stats.h"
#include "wireless.h"

/*
 * Network control over kernel channels (kernel/net/netctl.c): the handle API
 * that replaces the SIOC* socket ioctls for the network manager (netd).
 *
 * net_connect(NETCTL_CONNECT_CONTROL) gives a channel for requests. Every
 * message written to it is one request (netctl_header_t + body); its reply
 * (the same header with status and count, then count entries) is queued on
 * the channel before the write returns, so a write followed by a read is a
 * complete call. A write the kernel cannot answer fails itself (EINVAL for a
 * message shorter than the header, EAGAIN when the reply does not fit in the
 * caller's queue).
 *
 * net_connect(NETCTL_CONNECT_EVENTS) gives a channel the kernel only writes
 * netctl_event_t to: hints that some state changed. They are coalesced, so a
 * reader re-reads the state it cares about; NETCTL_EV_OVERFLOW says events
 * were lost while the queue was full.
 *
 * Addresses carry their family (netctl_ip_t), so IPv6 can use the same
 * messages; the kernel speaks IPv4 only for now (EAFNOSUPPORT otherwise).
 */

#define NETCTL_VERSION          2u
#define NETCTL_MSG_MAX          8192u   // the longest request or reply

// net_connect kinds
#define NETCTL_CONNECT_CONTROL  0u
#define NETCTL_CONNECT_EVENTS   1u

enum netctl_op {
    NETCTL_LINK_LIST = 1,       // -> netctl_link_t[count]; ifindex 0: all, else that one
    NETCTL_LINK_SET,            // ifindex, netctl_link_set_t
    NETCTL_ADDR_LIST,           // -> netctl_addr_t[count]; ifindex 0: all interfaces
    NETCTL_ADDR_ADD,            // ifindex, netctl_ip_t (IPv4: replaces the interface's address)
    NETCTL_ADDR_DEL,            // ifindex, netctl_ip_t (family only: every address of it)
    NETCTL_ROUTE_LIST,          // -> netctl_route_t[count]
    NETCTL_ROUTE_ADD,           // netctl_route_t (its ifindex)
    NETCTL_ROUTE_DEL,           // netctl_route_t (ifindex 0 / no gateway: any)
    NETCTL_SOCKET_LIST,         // netctl_range_t -> netctl_socket_t[count]: TCP, then UDP
    NETCTL_NEIGHBOR_LIST,       // netctl_range_t -> netctl_neighbor_t[count]
    NETCTL_STATS,               // -> net_stats_t
    NETCTL_WIFI_SCAN,           // ifindex (0: the first wireless one), wifi_scan_request_t
    NETCTL_WIFI_STATUS,         // -> netctl_wifi_status_t
    NETCTL_WIFI_RESULTS,        // netctl_range_t -> wifi_scan_result_t[count]
    NETCTL_WIFI_CONNECT,        // wifi_connect_request_t
    NETCTL_WIFI_DISCONNECT,
};

typedef struct netctl_header {
    uint16_t version;           // NETCTL_VERSION
    uint16_t op;                // NETCTL_*
    uint32_t txid;              // the caller's, copied to the reply
    uint32_t ifindex;
    int32_t status;             // reply: 0 or -errno
    uint32_t count;             // reply: entries after the header
    uint32_t total;             // reply: entries there are (more than fit)
} netctl_header_t;

// Address families: the AF_* values of sys/socket.h
#define NETCTL_AF_INET          2u
#define NETCTL_AF_INET6         10u

typedef struct netctl_ip {
    uint8_t family;             // NETCTL_AF_*, 0: none
    uint8_t prefix_len;         // 0..32 / 0..128
    uint16_t flags;
    uint8_t addr[16];           // network order; IPv4 in the first 4 bytes
} netctl_ip_t;

// netctl_link_t.features
#define NETCTL_LINK_WIRELESS    0x01u   // the NETCTL_WIFI_* requests work on it
#define NETCTL_LINK_IRQ         0x02u   // interrupt driven (else polled)

typedef struct netctl_link {
    uint32_t ifindex;
    uint32_t flags;             // IFF_* with IFF_RUNNING (up and carrier)
    uint32_t mtu;
    uint16_t type;              // ARPHRD_*
    uint8_t addr_len;
    uint8_t features;           // NETCTL_LINK_*
    uint8_t addr[8];            // hardware address
    char name[IFNAMSIZ];
    char driver[16];
    uint64_t rx_packets, rx_bytes, rx_errors, rx_dropped;
    uint64_t tx_packets, tx_bytes, tx_errors, tx_dropped;
} netctl_link_t;

// netctl_link_set_t.change
#define NETCTL_SET_UP           0x01u
#define NETCTL_SET_MTU          0x02u

typedef struct netctl_link_set {
    uint32_t change;            // NETCTL_SET_*
    uint32_t up;
    uint32_t mtu;
    uint32_t reserved;
} netctl_link_set_t;

typedef struct netctl_addr {
    uint32_t ifindex;
    uint32_t flags;
    netctl_ip_t local;          // the address and its prefix
    netctl_ip_t broadcast;
} netctl_addr_t;

// netctl_route_t
#define NETCTL_RT_GATEWAY       0x01u
#define NETCTL_RT_HOST          0x02u
#define NETCTL_RTPROTO_KERNEL   2u      // from an interface address
#define NETCTL_RTPROTO_STATIC   4u      // added by hand (route add, netd, gw=)

typedef struct netctl_route {
    uint32_t ifindex;
    uint32_t metric;
    uint16_t proto;             // NETCTL_RTPROTO_*
    uint16_t flags;             // NETCTL_RT_*
    uint32_t reserved;
    netctl_ip_t dst;            // the destination and its prefix
    netctl_ip_t gateway;        // family 0: on the link
} netctl_route_t;

typedef struct netctl_wifi_status {
    wifi_scan_status_t scan;
    wifi_connect_status_t connect;
} netctl_wifi_status_t;

// The part of a list that is wanted
#define NETCTL_RANGE_MAX        64u

typedef struct netctl_range {
    uint32_t first;             // index of the first entry
    uint32_t max;               // at most this many (<= NETCTL_RANGE_MAX)
} netctl_range_t;

// netctl_socket_t.state, Linux's numbers. A UDP socket is ESTABLISHED (connected) or CLOSED
#define NETCTL_TCP_ESTABLISHED  1u
#define NETCTL_TCP_SYN_SENT     2u
#define NETCTL_TCP_SYN_RECEIVED 3u
#define NETCTL_TCP_FIN_WAIT_1   4u
#define NETCTL_TCP_FIN_WAIT_2   5u
#define NETCTL_TCP_TIME_WAIT    6u
#define NETCTL_TCP_CLOSED       7u
#define NETCTL_TCP_CLOSE_WAIT   8u
#define NETCTL_TCP_LAST_ACK     9u
#define NETCTL_TCP_LISTEN       10u
#define NETCTL_TCP_CLOSING      11u

#define NETCTL_SOCKET_ORPHAN    0x01u   // no program has it any more

typedef struct netctl_socket {
    uint8_t protocol;           // IPPROTO_TCP, IPPROTO_UDP
    uint8_t state;              // NETCTL_TCP_*
    uint16_t flags;             // NETCTL_SOCKET_*
    int32_t error;              // pending, a positive errno
    netctl_ip_t local, remote;  // all zeros: any
    uint16_t local_port, remote_port;
    uint32_t send_queue, receive_queue;     // bytes waiting
    uint32_t mss, congestion_window;        // TCP, as the rest but drops
    uint32_t rto_ms, srtt_ms;               // retransmission timeout, round trip time
    uint32_t accept_queue, syn_queue;       // LISTEN: connections waiting for accept, half open ones
    uint64_t drops;             // UDP: datagrams that found the queue full
} netctl_socket_t;

// netctl_neighbor_t.state
#define NETCTL_NEIGHBOR_INCOMPLETE  1u  // asked, no answer yet
#define NETCTL_NEIGHBOR_REACHABLE   2u
#define NETCTL_NEIGHBOR_STALE       3u  // its address is used and checked at the same time
#define NETCTL_NEIGHBOR_FAILED      4u

typedef struct netctl_neighbor {
    uint32_t ifindex;
    uint8_t state;              // NETCTL_NEIGHBOR_*
    uint8_t mac_len;
    uint16_t waiting;           // packets that wait for the answer
    netctl_ip_t address;
    uint8_t mac[8];             // INCOMPLETE, FAILED: zeros
} netctl_neighbor_t;

// netctl_event_t.events
#define NETCTL_EV_LINK          0x01u   // registered, up / down, carrier, MTU
#define NETCTL_EV_ADDR          0x02u
#define NETCTL_EV_ROUTE         0x04u
#define NETCTL_EV_WIFI_SCAN     0x08u   // scan state or results
#define NETCTL_EV_WIFI_CONNECT  0x10u   // join state
#define NETCTL_EV_UNANSWERED    0x20u   // packets got no answer: ARP gave up on a neighbour,
                                        // or TCP keeps retransmitting (the path may be dead)
#define NETCTL_EV_OVERFLOW      0x80000000u

typedef struct netctl_event {
    uint16_t version;           // NETCTL_VERSION
    uint16_t reserved;
    uint32_t events;            // NETCTL_EV_* since the last message
    uint32_t ifindex;           // the one interface they are about; 0: several
    uint32_t seq;               // counts the kernel's event messages
} netctl_event_t;

#endif
