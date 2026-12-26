#ifndef SHARED_NET_NETCTL_H
#define SHARED_NET_NETCTL_H

#include <types.h>
#include <net/if.h>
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

#define NETCTL_VERSION          1u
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
    NETCTL_WIFI_SCAN,           // ifindex (0: the first wireless one), wifi_scan_request_t
    NETCTL_WIFI_STATUS,         // -> netctl_wifi_status_t
    NETCTL_WIFI_RESULTS,        // netctl_wifi_results_t -> wifi_scan_result_t[count]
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
    uint32_t total;             // reply: entries there are (WIFI_RESULTS: more than fit)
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

#define NETCTL_WIFI_RESULTS_MAX 64u

typedef struct netctl_wifi_results {
    uint32_t first;             // index of the first result wanted
    uint32_t max;               // at most this many (<= NETCTL_WIFI_RESULTS_MAX)
} netctl_wifi_results_t;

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
