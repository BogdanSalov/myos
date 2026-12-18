#ifndef LIB_NET_NETD_H
#define LIB_NET_NETD_H

#include <types.h>
#include <net/if.h>
#include <net/wireless.h>

#define MX_NETD_SERVICE "netd"
#define NETD_PROTOCOL_VERSION 5U
#define NETD_MAX_INTERFACES 16U
#define NETD_MAX_DNS_SERVERS 3U

enum netd_operation {
    NETD_OP_GET_INTERFACES = 1,
    NETD_OP_GET_INTERFACE,
    NETD_OP_SET_UP,
    NETD_OP_WIFI_SCAN,
    NETD_OP_WIFI_SCAN_STATUS,
    NETD_OP_WIFI_SCAN_RESULT,
    NETD_OP_WIFI_CONNECT,
    NETD_OP_WIFI_CONNECT_STATUS,
    NETD_OP_SET_IPV4,
    NETD_OP_CLEAR_IPV4,
    NETD_OP_ROUTE_ADD,
    NETD_OP_ROUTE_DELETE,
    NETD_OP_GET_DNS,
    NETD_OP_SET_DNS,
    NETD_OP_RESOLVE_A,
    NETD_OP_SET_MTU,
    NETD_OP_WIFI_DISCONNECT,
    NETD_OP_WIFI_STATE,          /* value: NETD_WIFI_STATE_* */
    NETD_OP_WIFI_JOIN,
    NETD_OP_WIFI_FORGET
};

typedef struct netd_interface {
    uint32_t ifindex;
    uint32_t flags;
    uint32_t mtu;
    uint16_t hardware_type;
    uint8_t address_length;
    uint8_t wifi_status_valid;
    uint8_t hardware_address[6];
    uint8_t reserved2[2];
    uint32_t ipv4_address;       /* network byte order; 0 if not configured */
    uint32_t ipv4_netmask;       /* network byte order */
    wifi_connect_status_t wifi_status;
    char name[IFNAMSIZ];
} netd_interface_t;

typedef struct netd_ipv4_config {
    uint32_t address;            /* network byte order */
    uint32_t netmask;            /* network byte order */
} netd_ipv4_config_t;

typedef struct netd_route_config {
    uint32_t destination;        /* network byte order */
    uint32_t netmask;            /* network byte order */
    uint32_t gateway;            /* network byte order; 0 means on-link */
    uint32_t metric;
    uint32_t flags;              /* NETD_ROUTE_GATEWAY, NETD_ROUTE_HOST */
} netd_route_config_t;

#define NETD_ROUTE_GATEWAY 0x01U
#define NETD_ROUTE_HOST    0x02U

typedef struct netd_dns_config {
    uint32_t count;
    uint32_t servers[NETD_MAX_DNS_SERVERS]; /* network byte order */
} netd_dns_config_t;

#define NETD_DNS_NAME_MAX 256U
#define NETD_DNS_MAX_ADDRESSES 8U

typedef struct netd_dns_query {
    char name[NETD_DNS_NAME_MAX];
    uint32_t server;
} netd_dns_query_t;

typedef struct netd_dns_result {
    uint32_t count;
    uint32_t addresses[NETD_DNS_MAX_ADDRESSES];
} netd_dns_result_t;

/*
 * Wi-Fi networks as netd presents them: one entry per SSID from the latest
 * scan, represented by its strongest BSS. Hidden (empty) SSIDs are left out.
 */
#define NETD_MAX_WIFI_NETWORKS 32U
#define NETD_WIFI_PASSPHRASE_MIN 8U

#define NETD_WIFI_NETWORK_CURRENT   0x01U /* joined or being joined */
#define NETD_WIFI_NETWORK_SAVED     0x02U /* netd remembers its passphrase */
#define NETD_WIFI_NETWORK_SUPPORTED 0x04U /* WPA2-PSK: netd can join it */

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

typedef struct netd_wifi_state {
    wifi_scan_status_t scan;
    wifi_connect_status_t connect;
    uint8_t current_ssid_length; /* last network netd started to join */
    uint8_t current_ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t autojoin;            /* netd is joining a saved network by itself */
    uint8_t reserved[2];
    uint32_t count;              /* entries in networks, current one first */
    netd_wifi_network_t networks[NETD_MAX_WIFI_NETWORKS];
} netd_wifi_state_t;

#define NETD_WIFI_JOIN_SAVE 0x01U  /* remember the passphrase once connected */

/* Join by SSID: netd picks the strongest BSS of the latest scan, leaves the
 * current network first, and restarts DHCP. passphrase_length 0 uses the
 * saved passphrase. NETD_OP_WIFI_FORGET uses only the SSID. */
typedef struct netd_wifi_join {
    uint8_t ssid_length;
    uint8_t ssid[WIFI_SCAN_MAX_SSID_LEN];
    uint8_t passphrase_length;
    uint8_t passphrase[WIFI_CONNECT_PASSPHRASE_MAX];
    uint8_t flags;               /* NETD_WIFI_JOIN_* */
} netd_wifi_join_t;

typedef struct netd_request {
    uint32_t version;
    uint32_t operation;
    uint32_t ifindex;
    uint32_t value;
    char ifname[IFNAMSIZ];
    union {
        wifi_scan_request_t scan;
        wifi_connect_request_t connect;
        wifi_scan_result_t scan_result;
        netd_ipv4_config_t ipv4;
        netd_route_config_t route;
        netd_dns_config_t dns;
        netd_dns_query_t dns_query;
        netd_wifi_join_t join;
    } data;
} netd_request_t;

typedef struct netd_reply {
    uint32_t version;
    uint32_t operation;
    int32_t status;              /* 0 or a negative errno value */
    uint32_t count;
    union {
        netd_interface_t interfaces[NETD_MAX_INTERFACES];
        netd_interface_t interface;
        wifi_scan_status_t scan_status;
        wifi_scan_result_t scan_result;
        wifi_connect_status_t connect_status;
        netd_dns_config_t dns;
        netd_dns_result_t dns_result;
        netd_wifi_state_t wifi;
    } data;
} netd_reply_t;

#endif
