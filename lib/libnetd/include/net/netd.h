#ifndef LIB_NET_NETD_H
#define LIB_NET_NETD_H

#include <types.h>
#include <net/if.h>
#include <net/wireless.h>

#define MX_NETD_SERVICE "netd"
#define NETD_PROTOCOL_VERSION 4U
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
    NETD_OP_WIFI_DISCONNECT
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
    } data;
} netd_reply_t;

#endif
