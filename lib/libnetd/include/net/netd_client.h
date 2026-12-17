#ifndef LIB_NET_NETD_CLIENT_H
#define LIB_NET_NETD_CLIENT_H

#include <libsys.h>
#include "netd.h"

/*
 * Client-side transport for the netd control-plane service.
 *
 * A client owns one connected service channel. Calls are synchronous and
 * return MX_OK on a successful IPC exchange and server operation; transport
 * errors are returned as mx_status_t, while netd operation errors are
 * returned as the negative errno value supplied in netd_reply_t.status.
 */
typedef struct netd_client {
    mx_handle_t channel;
} netd_client_t;

#define NETD_CLIENT_INITIALIZER { MX_HANDLE_INVALID }

mx_status_t netd_client_open(netd_client_t *client);
void netd_client_close(netd_client_t *client);

mx_status_t netd_client_call(netd_client_t *client,
                             const netd_request_t *request,
                             netd_reply_t *reply);

/* Convenience wrappers for commonly used control-plane operations. */
mx_status_t netd_client_resolve_a(netd_client_t *client,
                                  const char *name,
                                  uint32_t server,
                                  netd_dns_result_t *result);
mx_status_t netd_client_get_interfaces(netd_client_t *client,
                                       netd_interface_t *interfaces,
                                       uint32_t capacity,
                                       uint32_t *count);
mx_status_t netd_client_get_interface(netd_client_t *client,
                                      const char *name,
                                      uint32_t ifindex,
                                      netd_interface_t *interface);
mx_status_t netd_client_set_up(netd_client_t *client,
                               const char *name,
                               uint32_t ifindex,
                               int up);
mx_status_t netd_client_set_mtu(netd_client_t *client,
                                const char *name,
                                uint32_t ifindex,
                                uint32_t mtu);
mx_status_t netd_client_set_ipv4(netd_client_t *client,
                                 const char *name,
                                 uint32_t ifindex,
                                 const netd_ipv4_config_t *config);
mx_status_t netd_client_clear_ipv4(netd_client_t *client,
                                   const char *name,
                                   uint32_t ifindex);
mx_status_t netd_client_route(netd_client_t *client,
                              const char *name,
                              uint32_t ifindex,
                              const netd_route_config_t *route,
                              int add);
mx_status_t netd_client_get_dns(netd_client_t *client,
                                netd_dns_config_t *config);
mx_status_t netd_client_set_dns(netd_client_t *client,
                                const netd_dns_config_t *config);
mx_status_t netd_client_wifi_scan(netd_client_t *client,
                                  const wifi_scan_request_t *request);
mx_status_t netd_client_wifi_scan_status(netd_client_t *client,
                                         wifi_scan_status_t *status);
mx_status_t netd_client_wifi_scan_result(netd_client_t *client,
                                         wifi_scan_result_t *result);
mx_status_t netd_client_wifi_connect(netd_client_t *client,
                                     const wifi_connect_request_t *request);
mx_status_t netd_client_wifi_connect_status(netd_client_t *client,
                                            wifi_connect_status_t *status);
mx_status_t netd_client_wifi_disconnect(netd_client_t *client);

#endif
