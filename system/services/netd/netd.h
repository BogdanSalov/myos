#ifndef NETD_INTERNAL_H
#define NETD_INTERNAL_H

/*
 * netd internals. One thread, one event loop (main.c) over handles:
 *
 *   service.c  the "netd" service: clients, requests, watchers (events out)
 *   kctl.c     the kernel's network control channels (mx_net_connect):
 *              requests, and the kernel's events in
 *   iface.c    the interface model: links, addresses, routes as the kernel
 *              has them, plus netd's configuration of each (mode)
 *   stack.c    what the kernel's stack has beside them: sockets, neighbours,
 *              counters
 *   dhcp.c     DHCP client state machines, one per DHCP interface
 *   dns.c      resolver: servers, asynchronous A/AAAA queries, cache
 *   wifi.c     Wi-Fi: networks by SSID, joins, saved passphrases, joining
 *              saved networks by itself
 *   online.c   is there an internet behind the default route
 *   store.c    the files under /config/netd (the VFS is still POSIX)
 *
 * Every module that waits adds its handles to the loop's wait set with a
 * cookie (NETD_SRC_* << 32 | index) and gives the loop its next deadline.
 */
#include <libsys.h>
#include <net/netd_client.h>
#include <net/netctl.h>

#define NETD_SRC_SERVICE  1U    /* the registry's service channel */
#define NETD_SRC_CLIENT   2U    /* index: client slot */
#define NETD_SRC_WATCHER  3U    /* index: watcher slot (room to write) */
#define NETD_SRC_KERNEL   4U    /* the kernel's events channel */
#define NETD_SRC_DHCP     5U    /* index: interface slot */
#define NETD_SRC_DNS      6U    /* index: query slot */
#define NETD_SRC_ONLINE   7U    /* index: target slot */

#define NETD_COOKIE(src, index) ((uint64_t) (src) << 32 | (uint32_t) (index))

#define NETD_NEVER INT64_MAX

/* main.c */
mx_time_t netd_now(void);
void netd_wipe(void *data, size_t size);
/* Earliest deadline: keep the smaller of *deadline and t */
static inline void netd_deadline(mx_time_t *deadline, mx_time_t t) {
    if(t < *deadline)
        *deadline = t;
}

/* kctl.c */
int kctl_open(void);
mx_handle_t kctl_events(void);
/* One request: 0 or -errno; *count / *total of the reply (may be NULL) */
int kctl_call(uint16_t op, uint32_t ifindex, const void *body, uint32_t body_len,
              void *out, uint32_t out_size, uint32_t *count, uint32_t *total);
/* The events that came (NETCTL_EV_*), 0 if none */
uint32_t kctl_take_events(void);

/* iface.c */
typedef struct iface {
    int used;
    netctl_link_t link;
    netd_addr_t addresses[NETD_MAX_ADDRESSES];
    uint32_t address_count;
    netd_addr_t gateway;        /* default route out of it */
    uint32_t mode;              /* NETD_MODE_* */
    int dhcp;                   /* dhcp.c slot, -1: none */
} iface_t;

/* An address of the kernel for a client */
void ip_from_kernel(netd_addr_t *out, const netctl_ip_t *ip);
void iface_init(void);
/* Re-read the kernel's state; posts the events of what changed */
void iface_refresh(void);
iface_t *iface_find(uint32_t ifindex, const char *name);
iface_t *iface_by_slot(int slot);
int iface_slot(const iface_t *iface);
void iface_describe(const iface_t *iface, netd_interface_t *out);
uint32_t iface_list(netd_interface_t *out, uint32_t max);
uint32_t iface_routes(netd_route_t *out, uint32_t max);
int iface_set_up(iface_t *iface, int up);
int iface_set_mtu(iface_t *iface, uint32_t mtu);
int iface_set_config(iface_t *iface, const netd_if_config_t *config);
int iface_route(iface_t *iface, const netd_route_t *route, int add);
/* For DHCP: the address and the default route of a lease (address 0: drop them) */
int iface_apply_lease(iface_t *iface, uint32_t address, uint32_t netmask,
                      uint32_t router, uint32_t old_router);
/* Wi-Fi joined or left a network: the lease belongs to the old one */
void iface_link_changed(uint32_t ifindex);
/* The interface of the default route, NULL if there is none that works */
iface_t *iface_default(void);

/* stack.c: parts of the kernel's lists, 0 or -errno */
int stack_sockets(const netd_range_t *range, netd_socket_t *out, uint32_t *count, uint32_t *total);
int stack_neighbors(const netd_range_t *range, netd_neighbor_t *out, uint32_t *count, uint32_t *total);
int stack_stats(net_stats_t *out);

/* dhcp.c */
void dhcp_init(void);
int dhcp_start(iface_t *iface);
void dhcp_stop(iface_t *iface);
void dhcp_carrier(iface_t *iface, int on);
void dhcp_link_changed(iface_t *iface);
uint32_t dhcp_state(const iface_t *iface);
int dhcp_lease(const iface_t *iface, netd_dhcp_lease_t *out);
int dhcp_is_router(const iface_t *iface, uint32_t router);
void dhcp_wait_add(mx_waitset_t *ws, mx_time_t *deadline);
void dhcp_ready(uint32_t index);
void dhcp_timers(mx_time_t now);

/* dns.c */
void dns_init(void);
void dns_get(netd_dns_config_t *out);
int dns_set(const netd_dns_config_t *config, uint32_t source);
/* A request; answered now (0 / -errno, *result) or later through
 * service_reply (1) */
int dns_resolve(const netd_resolve_t *request, uint32_t client, uint32_t txid,
                netd_resolve_result_t *result);
void dns_wait_add(mx_waitset_t *ws, mx_time_t *deadline);
void dns_ready(uint32_t index);
void dns_timers(mx_time_t now);

/* wifi.c */
void wifi_init(void);
void wifi_kernel_events(uint32_t events);
void wifi_wait_add(mx_time_t *deadline);
void wifi_timers(mx_time_t now);
int wifi_scan(const wifi_scan_request_t *request);
int wifi_results(uint32_t first, wifi_scan_result_t *out, uint32_t max, uint32_t *count,
                 uint32_t *total);
int wifi_state(uint32_t flags, netd_wifi_state_t *out);
int wifi_join(const netd_wifi_join_t *request);
int wifi_connect_bss(const wifi_connect_request_t *request);
int wifi_disconnect(void);
int wifi_forget(const netd_wifi_join_t *request);
uint32_t wifi_saved(netd_wifi_saved_t *out, uint32_t max);
/* The current join state of the wireless interface (for netd_interface_t) */
int wifi_status(uint32_t ifindex, wifi_connect_status_t *out);

/* online.c */
void online_init(void);
/* Links, addresses or routes changed */
void online_update(void);
/* Somebody got no answer: check now, not at the next turn */
void online_suspect(void);
uint8_t online_connectivity(const iface_t *iface);      /* NETD_NET_* */
void online_wait_add(mx_waitset_t *ws, mx_time_t *deadline);
void online_ready(uint32_t index);
void online_timers(mx_time_t now);

/* service.c */
int service_init(void);
void service_wait_add(mx_waitset_t *ws, mx_time_t *deadline);
int service_gone(void);
void service_accept(void);
void service_client_ready(uint32_t slot);
void service_watcher_ready(uint32_t slot);
/* State changed: watchers of events hear about it (ifindex 0: several) */
void service_notify(uint32_t events, uint32_t ifindex);
void service_flush(void);
/* The late reply of a request (dns.c) */
void service_reply(uint32_t client, uint32_t txid, uint16_t op, int status,
                   const void *body, uint32_t body_len);

/* store.c: files of /config/netd */
#define NETD_DNS_FILE_PATH  "/config/netd/dns.cfg"
#define NETD_DHCP_FILE_PATH "/config/netd/dhcp.cfg"
#define NETD_WIFI_FILE_PATH "/config/netd/wifi.cfg"
#define NETD_ONLINE_FILE_PATH "/config/netd/online.cfg"
/* The file's bytes with a 0 after them: length, or -errno */
long store_read(const char *path, char *buffer, size_t size);
int store_write(const char *path, const char *data, size_t length, int private_file);

#endif
