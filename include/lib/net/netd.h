#ifndef LIB_NET_NETD_H
#define LIB_NET_NETD_H

#include "../../types.h"
#include "if.h"
#include "wireless.h"

/*
 * netd client protocol.
 *
 * Clients connect to MX_NETD_SERVICE through libsys's service registry and
 * exchange one fixed-size request/reply pair per channel. The daemon is the
 * policy/control plane for every network interface; hardware-specific work
 * remains behind the kernel's netdev and wireless driver interfaces.
 */
#define MX_NETD_SERVICE "netd"
#define NETD_PROTOCOL_VERSION 1U
#define NETD_MAX_INTERFACES 16U

enum netd_operation {
    NETD_OP_GET_INTERFACES = 1,
    NETD_OP_GET_INTERFACE,
    NETD_OP_SET_UP,
    NETD_OP_WIFI_SCAN,
    NETD_OP_WIFI_SCAN_STATUS,
    NETD_OP_WIFI_SCAN_RESULT,
    NETD_OP_WIFI_CONNECT,
    NETD_OP_WIFI_CONNECT_STATUS
};

typedef struct netd_interface {
    uint32_t ifindex;
    uint32_t flags;
    uint32_t mtu;
    uint16_t hardware_type;
    uint8_t address_length;
    uint8_t reserved;
    uint8_t hardware_address[6];
    uint8_t reserved2[2];
    uint32_t ipv4_address;       /* network byte order; 0 if not configured */
    uint32_t ipv4_netmask;       /* network byte order */
    char name[IFNAMSIZ];
} netd_interface_t;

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
    } data;
} netd_request_t;

typedef struct netd_reply {
    uint32_t version;
    uint32_t operation;
    int32_t status;              /* 0 or a negative MX_ERR_* value */
    uint32_t count;
    union {
        netd_interface_t interfaces[NETD_MAX_INTERFACES];
        netd_interface_t interface;
        wifi_scan_status_t scan_status;
        wifi_scan_result_t scan_result;
        wifi_connect_status_t connect_status;
    } data;
} netd_reply_t;

#endif
