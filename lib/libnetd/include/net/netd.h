#ifndef LIB_NET_NETD_H
#define LIB_NET_NETD_H

#include <types.h>
#include <net/if.h>
#include <net/stats.h>
#include <net/wireless.h>

/*
 * netd protocol: the network manager's service "netd" in init's registry.
 *
 * A client connects with mx_svc_connect and gets a channel. Each request is
 * one message: netd_header_t, then the body of its operation. The reply is
 * the same header (status, count, total) and the reply body. Replies carry
 * the request's txid; a slow request (RESOLVE) is answered later, so replies
 * may come in another order than the requests.
 *
 * NETD_OP_WATCH carries one handle: the end of a channel netd keeps and
 * writes netd_event_t to whenever the state a client asked about changes
 * (interfaces, routes, DNS, DHCP, Wi-Fi). Events are hints: the client reads
 * the state again; several changes may come as one event.
 *
 * Addresses carry their family (netd_addr_t), so the same messages will carry
 * IPv6 once the kernel speaks it; the resolver already returns AAAA records.
 */

#define MX_NETD_SERVICE "netd"
#define NETD_PROTOCOL_VERSION 8U
#define NETD_MSG_MAX 16384U

#define NETD_MAX_INTERFACES 16U
#define NETD_MAX_ADDRESSES 4U          /* per interface */
#define NETD_MAX_ROUTES 32U
#define NETD_MAX_DNS_SERVERS 3U

enum netd_operation {
    NETD_OP_GET_INTERFACES = 1,  /* -> netd_interface_t[count] */
    NETD_OP_GET_INTERFACE,       /* interface -> netd_interface_t */
    NETD_OP_SET_UP,              /* interface, netd_value_t (0/1) */
    NETD_OP_SET_MTU,             /* interface, netd_value_t */
    NETD_OP_SET_CONFIG,          /* interface, netd_if_config_t */
    NETD_OP_GET_LEASE,           /* interface -> netd_dhcp_lease_t */
    NETD_OP_GET_ROUTES,          /* -> netd_route_t[count] */
    NETD_OP_ROUTE_ADD,           /* interface, netd_route_t */
    NETD_OP_ROUTE_DELETE,        /* interface, netd_route_t */
    NETD_OP_GET_SOCKETS,         /* netd_range_t -> netd_socket_t[count], total: TCP, then UDP */
    NETD_OP_GET_NEIGHBORS,       /* netd_range_t -> netd_neighbor_t[count], total */
    NETD_OP_GET_STATS,           /* -> net_stats_t */
    NETD_OP_GET_DNS,             /* -> netd_dns_config_t */
    NETD_OP_SET_DNS,             /* netd_dns_config_t */
    NETD_OP_RESOLVE,             /* netd_resolve_t -> netd_resolve_result_t */
    NETD_OP_WATCH,               /* netd_value_t (NETD_EVENT_* mask) + a channel end */
    NETD_OP_WIFI_SCAN,           /* wifi_scan_request_t */
    NETD_OP_WIFI_RESULTS,        /* netd_value_t (first) -> wifi_scan_result_t[count], total */
    NETD_OP_WIFI_STATE,          /* netd_value_t (NETD_WIFI_STATE_*) -> netd_wifi_state_t */
    NETD_OP_WIFI_JOIN,           /* netd_wifi_join_t */
    NETD_OP_WIFI_CONNECT_BSS,    /* wifi_connect_request_t (one BSS by scan index) */
    NETD_OP_WIFI_DISCONNECT,
    NETD_OP_WIFI_FORGET,         /* netd_wifi_join_t (SSID only) */
    NETD_OP_WIFI_SAVED,          /* -> netd_wifi_saved_t[count] */
};

typedef struct netd_header {
    uint16_t version;            /* NETD_PROTOCOL_VERSION */
    uint16_t op;                 /* NETD_OP_* */
    uint32_t txid;               /* the client's; copied to the reply */
    int32_t status;              /* reply: 0 or a negative errno value */
    uint32_t count;              /* reply: entries in the body */
    uint32_t total;              /* reply: entries there are (more than fit) */
    uint32_t ifindex;            /* request: the interface, by index ... */
    char ifname[IFNAMSIZ];       /* ... or by name */
} netd_header_t;

typedef struct netd_value {
    uint32_t value;
    uint32_t reserved;
} netd_value_t;

/* Address families: the AF_* values of sys/socket.h */
#define NETD_AF_UNSPEC 0U
#define NETD_AF_INET   2U
#define NETD_AF_INET6  10U

/* netd_addr_t.flags */
#define NETD_ADDR_DHCP    0x01U      /* from a DHCP lease */
#define NETD_ADDR_MANUAL  0x02U      /* set by hand or on the kernel command line */

typedef struct netd_addr {
    uint8_t family;              /* NETD_AF_*; NETD_AF_UNSPEC: none */
    uint8_t prefix_len;          /* 0..32 / 0..128 */
    uint16_t flags;              /* NETD_ADDR_* */
    uint8_t bytes[16];           /* network order; IPv4 in the first 4 */
} netd_addr_t;

/* How netd configures an interface's addresses */
#define NETD_MODE_MANUAL   0U    /* as set by hand (ifconfig) or the kernel (ip=) */
#define NETD_MODE_DHCP     1U    /* a DHCP lease */
#define NETD_MODE_DISABLED 2U    /* no address */

/* DHCP client state of an interface */
#define NETD_DHCP_OFF        0U  /* not in DHCP mode */
#define NETD_DHCP_WAIT_LINK  1U  /* waiting for a carrier */
#define NETD_DHCP_SELECTING  2U  /* DISCOVER sent */
#define NETD_DHCP_REQUESTING 3U  /* REQUEST for an offer sent */
#define NETD_DHCP_BOUND      4U
#define NETD_DHCP_RENEWING   5U

/* netd_interface_t.features */
#define NETD_IF_WIRELESS 0x01U
#define NETD_IF_LOOPBACK 0x02U

/* netd_interface_t.connectivity: what lies behind the default route. netd
 * opens a TCP connection to a known host (/config/netd/online.cfg) when the
 * network changes, when traffic gets no answer, and now and then. */
#define NETD_NET_UNKNOWN 0U      /* not checked yet, or not the default route */
#define NETD_NET_LIMITED 1U      /* an address, but nothing outside answers */
#define NETD_NET_ONLINE  2U

typedef struct netd_if_stats {
    uint64_t rx_packets, rx_bytes, rx_errors, rx_dropped;
    uint64_t tx_packets, tx_bytes, tx_errors, tx_dropped;
} netd_if_stats_t;

typedef struct netd_interface {
    uint32_t ifindex;
    uint32_t flags;              /* IFF_* with IFF_RUNNING */
    uint32_t mtu;
    uint16_t hardware_type;      /* ARPHRD_* */
    uint8_t address_length;
    uint8_t features;            /* NETD_IF_* */
    uint8_t hardware_address[8];
    char name[IFNAMSIZ];
    char driver[16];
    uint8_t mode;                /* NETD_MODE_* */
    uint8_t dhcp_state;          /* NETD_DHCP_* */
    uint8_t address_count;
    uint8_t wifi_status_valid;
    netd_addr_t addresses[NETD_MAX_ADDRESSES];
    netd_addr_t gateway;         /* default route out of it; family 0: none */
    netd_if_stats_t stats;
    wifi_connect_status_t wifi_status;
    uint8_t connectivity;        /* NETD_NET_* */
    uint8_t reserved[3];
} netd_interface_t;

/* netd_if_config_t.flags */
#define NETD_CONFIG_GATEWAY 0x01U    /* MANUAL: also set (or with family 0 remove) the default route */

typedef struct netd_if_config {
    uint32_t mode;               /* NETD_MODE_* */
    uint32_t flags;              /* NETD_CONFIG_* */
    netd_addr_t address;         /* MANUAL: the address and its prefix */
    netd_addr_t gateway;
} netd_if_config_t;

typedef struct netd_dhcp_lease {
    uint32_t ifindex;
    uint8_t state;               /* NETD_DHCP_* */
    uint8_t dns_count;
    uint16_t attempts;           /* DISCOVERs since the last lease */
    netd_addr_t address;
    netd_addr_t router;
    netd_addr_t server;
    netd_addr_t dns[NETD_MAX_DNS_SERVERS];
    uint32_t lease_seconds;      /* as granted */
    uint32_t remaining_seconds;  /* until it expires */
    uint32_t renew_seconds;      /* until netd renews it */
    uint32_t reserved;
} netd_dhcp_lease_t;

/* netd_route_t */
#define NETD_ROUTE_GATEWAY 0x01U
#define NETD_ROUTE_HOST    0x02U
#define NETD_ROUTE_PROTO_KERNEL 2U   /* from an interface address */
#define NETD_ROUTE_PROTO_STATIC 4U   /* by hand */
#define NETD_ROUTE_PROTO_DHCP   16U  /* from a DHCP lease */

typedef struct netd_route {
    uint32_t ifindex;
    uint32_t metric;
    uint16_t flags;              /* NETD_ROUTE_* */
    uint16_t proto;              /* NETD_ROUTE_PROTO_* */
    char ifname[IFNAMSIZ];
    netd_addr_t destination;     /* with its prefix */
    netd_addr_t gateway;         /* family 0: on the link */
} netd_route_t;

/* The part of a long list a client wants */
#define NETD_RANGE_MAX 64U           /* entries in one reply */

typedef struct netd_range {
    uint32_t first;
    uint32_t max;                /* <= NETD_RANGE_MAX */
} netd_range_t;

/* netd_socket_t.state, Linux's numbers. A UDP socket is ESTABLISHED (connected) or CLOSED */
#define NETD_TCP_ESTABLISHED  1U
#define NETD_TCP_SYN_SENT     2U
#define NETD_TCP_SYN_RECEIVED 3U
#define NETD_TCP_FIN_WAIT_1   4U
#define NETD_TCP_FIN_WAIT_2   5U
#define NETD_TCP_TIME_WAIT    6U
#define NETD_TCP_CLOSED       7U
#define NETD_TCP_CLOSE_WAIT   8U
#define NETD_TCP_LAST_ACK     9U
#define NETD_TCP_LISTEN       10U
#define NETD_TCP_CLOSING      11U

#define NETD_SOCKET_ORPHAN 0x01U     /* flags: no program has it any more */

typedef struct netd_socket {
    uint8_t protocol;            /* IPPROTO_TCP, IPPROTO_UDP */
    uint8_t state;               /* NETD_TCP_* */
    uint16_t flags;              /* NETD_SOCKET_* */
    int32_t error;               /* pending, a positive errno value */
    netd_addr_t local, remote;   /* all zeros: any */
    uint16_t local_port, remote_port;
    uint32_t send_queue, receive_queue;     /* bytes waiting */
    uint32_t mss, congestion_window;        /* TCP, as the rest but drops */
    uint32_t rto_ms, srtt_ms;               /* retransmission timeout, round trip time */
    uint32_t accept_queue, syn_queue;       /* LISTEN: connections waiting, half open ones */
    uint64_t drops;              /* UDP: datagrams that found the queue full */
} netd_socket_t;

/* netd_neighbor_t.state */
#define NETD_NEIGHBOR_INCOMPLETE 1U  /* asked, no answer yet */
#define NETD_NEIGHBOR_REACHABLE  2U
#define NETD_NEIGHBOR_STALE      3U  /* used, and asked again at the same time */
#define NETD_NEIGHBOR_FAILED     4U

typedef struct netd_neighbor {
    uint32_t ifindex;
    uint8_t state;               /* NETD_NEIGHBOR_* */
    uint8_t address_length;
    uint16_t waiting;            /* packets that wait for the answer */
    char ifname[IFNAMSIZ];
    netd_addr_t address;
    uint8_t hardware_address[8]; /* INCOMPLETE, FAILED: zeros */
} netd_neighbor_t;

/* netd_dns_config_t.source */
#define NETD_DNS_FILE   0U       /* /config/netd/dns.cfg as staged */
#define NETD_DNS_MANUAL 1U       /* SET_DNS */
#define NETD_DNS_DHCP   2U       /* the last DHCP lease */

typedef struct netd_dns_config {
    uint32_t count;
    uint32_t source;             /* NETD_DNS_*; ignored by SET_DNS */
    netd_addr_t servers[NETD_MAX_DNS_SERVERS];
} netd_dns_config_t;

#define NETD_DNS_NAME_MAX 256U
#define NETD_DNS_MAX_ADDRESSES 8U

/* netd_resolve_t.flags */
#define NETD_RESOLVE_NO_CACHE 0x01U

typedef struct netd_resolve {
    uint32_t family;             /* NETD_AF_INET (A), NETD_AF_INET6 (AAAA), UNSPEC: both */
    uint32_t flags;              /* NETD_RESOLVE_* */
    netd_addr_t server;          /* family 0: the configured servers */
    char name[NETD_DNS_NAME_MAX];
} netd_resolve_t;

/* netd_resolve_result_t.flags */
#define NETD_RESOLVE_CACHED 0x01U

typedef struct netd_resolve_result {
    uint32_t count;
    uint32_t ttl;                /* seconds the answer stays valid */
    uint32_t flags;              /* NETD_RESOLVE_CACHED */
    uint32_t reserved;
    netd_addr_t addresses[NETD_DNS_MAX_ADDRESSES];   /* IPv4 first */
} netd_resolve_result_t;

/* Events of NETD_OP_WATCH */
#define NETD_EVENT_INTERFACES   0x01U  /* links, flags, addresses, connectivity; not statistics */
#define NETD_EVENT_ROUTES       0x02U
#define NETD_EVENT_DNS          0x04U
#define NETD_EVENT_DHCP         0x08U  /* a lease changed state */
#define NETD_EVENT_WIFI_SCAN    0x10U
#define NETD_EVENT_WIFI_CONNECT 0x20U
#define NETD_EVENT_WIFI_SAVED   0x40U
#define NETD_EVENT_ALL          0x7FU
#define NETD_EVENT_OVERFLOW     0x80000000U  /* events were merged while the queue was full */

typedef struct netd_event {
    uint16_t version;            /* NETD_PROTOCOL_VERSION */
    uint16_t reserved;
    uint32_t events;             /* NETD_EVENT_* */
    uint32_t ifindex;            /* the one interface they are about; 0: several or none */
    uint32_t seq;
} netd_event_t;

/*
 * Wi-Fi networks as netd presents them: one entry per SSID from the latest
 * complete scan (kept while the next one runs), represented by its strongest
 * BSS. Hidden (empty) SSIDs are left out.
 */
#define NETD_MAX_WIFI_NETWORKS 32U
#define NETD_MAX_WIFI_RESULTS 64U      /* per NETD_OP_WIFI_RESULTS reply */
#define NETD_MAX_WIFI_SAVED 16U
#define NETD_WIFI_PASSPHRASE_MIN 8U

#define NETD_WIFI_NETWORK_CURRENT   0x01U /* joined or being joined */
#define NETD_WIFI_NETWORK_SAVED     0x02U /* netd remembers its passphrase */
#define NETD_WIFI_NETWORK_SUPPORTED 0x04U /* WPA2-PSK: netd can join it */
#define NETD_WIFI_NETWORK_REFUSED   0x08U /* its last join failed in the WPA2 handshake:
                                             most likely a wrong passphrase */

typedef struct netd_wifi_network {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t security;            /* WIFI_SECURITY_* */
    int8_t rssi_dbm;
    uint8_t band;                /* 1 = 2.4 GHz, 2 = 5 GHz, 3 = 6 GHz */
    uint8_t channel;
    uint8_t flags;               /* NETD_WIFI_NETWORK_* */
    uint8_t bssid[6];
    uint16_t bss_count;          /* access points seen with this SSID */
} netd_wifi_network_t;

#define NETD_WIFI_STATE_NO_LIST 1U /* request value: skip the network list */

/* netd_wifi_state_t.autojoin. netd joins saved networks by itself whenever one
 * is in range and nothing is joined; WIFI_DISCONNECT stops that until the
 * next join (or start). */
#define NETD_WIFI_AUTO_ENABLED 0x01U
#define NETD_WIFI_AUTO_JOINED  0x02U  /* the current network is netd's choice */

typedef struct netd_wifi_state {
    wifi_scan_status_t scan;
    wifi_connect_status_t connect;
    uint32_t ifindex;            /* the wireless interface */
    uint8_t current_ssid_length; /* last network netd started to join */
    uint8_t current_ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t autojoin;            /* NETD_WIFI_AUTO_* */
    uint8_t reserved[2];
    uint32_t count;              /* entries in networks, current one first */
    uint64_t list_time;          /* when their scan ended, monotonic ns; 0: no scan yet */
    netd_wifi_network_t networks[NETD_MAX_WIFI_NETWORKS];
} netd_wifi_state_t;

#define NETD_WIFI_JOIN_SAVE 0x01U  /* remember the passphrase once connected */

/* Join by SSID: netd picks the strongest BSS of the latest scan (waits for the
 * one that runs), leaves the current network first, and restarts DHCP. passphrase_length 0 uses the
 * saved passphrase. NETD_OP_WIFI_FORGET uses only the SSID. */
typedef struct netd_wifi_join {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t passphrase_length;
    uint8_t passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
    uint8_t flags;               /* NETD_WIFI_JOIN_* */
} netd_wifi_join_t;

typedef struct netd_wifi_saved {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t reserved[3];
} netd_wifi_saved_t;

#endif
