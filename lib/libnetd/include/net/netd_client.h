#ifndef LIB_NET_NETD_CLIENT_H
#define LIB_NET_NETD_CLIENT_H

#include <libsys.h>
#include "netd.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Client side of the netd service (lib/libnetd).
 *
 * A client owns one channel to netd. Calls are synchronous and return MX_OK
 * when the exchange and the operation succeeded; transport errors come back
 * as mx_status_t, operation errors as the negative errno value of the reply
 * (MX_ERR_* are -errno too). An interface is named by name or by index
 * (name NULL: the index).
 */
typedef struct netd_client {
    mx_handle_t channel;
    uint32_t txid;
} netd_client_t;

#define NETD_CLIENT_INITIALIZER { MX_HANDLE_INVALID, 0 }

mx_status_t netd_client_open(netd_client_t *client);
void netd_client_close(netd_client_t *client);

/*
 * One request: header (op, interface) + body; the reply header goes to
 * reply (may be NULL) and its body to out (at most out_size bytes; *out_len
 * gets its length, may be NULL). handle (MX_HANDLE_INVALID: none) moves to netd.
 */
mx_status_t netd_client_request(netd_client_t *client, uint16_t op,
                                const char *name, uint32_t ifindex,
                                const void *body, size_t body_len,
                                mx_handle_t handle, netd_header_t *reply,
                                void *out, size_t out_size, size_t *out_len);

/* Interfaces */
mx_status_t netd_client_get_interfaces(netd_client_t *client,
                                       netd_interface_t *interfaces,
                                       uint32_t capacity, uint32_t *count);
mx_status_t netd_client_get_interface(netd_client_t *client, const char *name,
                                      uint32_t ifindex, netd_interface_t *interface);
mx_status_t netd_client_set_up(netd_client_t *client, const char *name,
                               uint32_t ifindex, int up);
mx_status_t netd_client_set_mtu(netd_client_t *client, const char *name,
                                uint32_t ifindex, uint32_t mtu);
mx_status_t netd_client_set_config(netd_client_t *client, const char *name,
                                   uint32_t ifindex, const netd_if_config_t *config);
mx_status_t netd_client_get_lease(netd_client_t *client, const char *name,
                                  uint32_t ifindex, netd_dhcp_lease_t *lease);

/* Routes */
mx_status_t netd_client_get_routes(netd_client_t *client, netd_route_t *routes,
                                   uint32_t capacity, uint32_t *count);
mx_status_t netd_client_route(netd_client_t *client, const char *name,
                              uint32_t ifindex, const netd_route_t *route, int add);

/* What the kernel's stack has now. A long list comes in parts: ask again from
 * first + *count while that is below *total */
mx_status_t netd_client_get_sockets(netd_client_t *client, uint32_t first, netd_socket_t *sockets,
                                    uint32_t capacity, uint32_t *count, uint32_t *total);
mx_status_t netd_client_get_neighbors(netd_client_t *client, uint32_t first, netd_neighbor_t *neighbors,
                                      uint32_t capacity, uint32_t *count, uint32_t *total);
/* Counters of the protocols since boot */
mx_status_t netd_client_get_stats(netd_client_t *client, net_stats_t *stats);

/* DNS */
mx_status_t netd_client_get_dns(netd_client_t *client, netd_dns_config_t *config);
mx_status_t netd_client_set_dns(netd_client_t *client, const netd_dns_config_t *config);
/* family NETD_AF_INET / NETD_AF_INET6 / NETD_AF_UNSPEC (both); server NULL: the configured ones */
mx_status_t netd_client_resolve(netd_client_t *client, const char *name,
                                uint32_t family, const netd_addr_t *server,
                                netd_resolve_result_t *result);
/* The first IPv4 address of name (a dotted address is taken as it is) */
mx_status_t netd_client_resolve_ipv4(netd_client_t *client, const char *name,
                                     uint32_t *address);

/*
 * Events: *out gets a channel netd writes netd_event_t to for the changes in
 * events (NETD_EVENT_*). Wait on it (MX_SIGNAL_READABLE) beside other
 * handles; netd_watch_read takes one event (timeout 0: only what is there;
 * MX_ERR_SHOULD_WAIT / MX_ERR_TIMED_OUT when none came). Closing it ends the watch
 */
mx_status_t netd_client_watch(netd_client_t *client, uint32_t events, mx_handle_t *out);
mx_status_t netd_watch_read(mx_handle_t watch, mx_duration_t timeout, netd_event_t *event);

/* Wi-Fi */
mx_status_t netd_client_wifi_scan(netd_client_t *client, const wifi_scan_request_t *request);
/* Raw BSS list of the latest scan from first on: *total gets how many there are */
mx_status_t netd_client_wifi_results(netd_client_t *client, uint32_t first,
                                     wifi_scan_result_t *results, uint32_t capacity,
                                     uint32_t *count, uint32_t *total);
/* flags: NETD_WIFI_STATE_NO_LIST. */
mx_status_t netd_client_wifi_state(netd_client_t *client, uint32_t flags,
                                   netd_wifi_state_t *state);
/* passphrase NULL or "" uses the saved one; flags: NETD_WIFI_JOIN_SAVE. */
mx_status_t netd_client_wifi_join(netd_client_t *client,
                                  const uint8_t *ssid, size_t ssid_length,
                                  const char *passphrase, uint32_t flags);
/* One BSS by its scan index (not saved) */
mx_status_t netd_client_wifi_connect_bss(netd_client_t *client,
                                         const wifi_connect_request_t *request);
mx_status_t netd_client_wifi_disconnect(netd_client_t *client);
mx_status_t netd_client_wifi_forget(netd_client_t *client,
                                    const uint8_t *ssid, size_t ssid_length);
mx_status_t netd_client_wifi_saved(netd_client_t *client, netd_wifi_saved_t *saved,
                                   uint32_t capacity, uint32_t *count);

/* Addresses */
void netd_addr_ipv4(netd_addr_t *addr, uint32_t ipv4, unsigned prefix_len);
/* The IPv4 address (network order), 0 if it is not one */
uint32_t netd_addr_get_ipv4(const netd_addr_t *addr);
/* "a.b.c.d" or an IPv6 address, with "/len" when with_prefix */
const char *netd_addr_format(const netd_addr_t *addr, int with_prefix, char *out, size_t size);
/* "a.b.c.d[/len]" or "x:x::x[/len]": 0, or -1 when it is not an address */
int netd_addr_parse(const char *text, netd_addr_t *out);
/* Network mask of an IPv4 prefix length, network order */
uint32_t netd_prefix_mask(unsigned prefix_len);
/* Prefix length of an IPv4 network mask, -1 if it is not contiguous */
int netd_mask_prefix(uint32_t mask);

/* Presentation helpers shared by the network tools. */
/* "LISTEN", "ESTABLISHED"... of NETD_TCP_*; "REACHABLE"... of NETD_NEIGHBOR_* */
const char *netd_tcp_state_text(uint32_t state);
const char *netd_neighbor_state_text(uint32_t state);
const char *netd_mode_text(uint32_t mode);
const char *netd_dhcp_state_text(uint32_t state);
const char *netd_wifi_security_text(uint8_t security);
/* Short text for a connection state ("Authenticating", "Connected", ...). */
const char *netd_wifi_state_text(uint32_t state);
/* One-line explanation of a failed connection. */
const char *netd_wifi_failure_text(const wifi_connect_status_t *status);
/* 0 (none) .. 4 (excellent) from the signal strength. */
int netd_wifi_signal_level(int8_t rssi_dbm);
/* SSID bytes as printable UTF-8: controls and malformed bytes become '?'. */
void netd_wifi_ssid_text(const uint8_t *ssid, size_t length, char *out, size_t size);
/* The first IPv4 address of an interface, 0 if none */
uint32_t netd_interface_ipv4(const netd_interface_t *interface, uint32_t *netmask);

#ifdef __cplusplus
}
#endif

#endif
