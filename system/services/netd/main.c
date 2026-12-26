/*
 * netd: the userspace network control plane.
 *
 * Programs reach it through the "netd" service (lib/libnetd); netd reaches
 * the kernel through its network control channels (mx_net_connect). One
 * thread runs one loop over a wait set: the service and client channels,
 * the kernel's events channel, the DHCP, DNS and online check sockets (fds
 * bridged to handles) and the earliest deadline of the modules (netd.h has the map).
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "netd.h"

mx_time_t netd_now(void) {
    return mx_clock_get_monotonic();
}

void netd_wipe(void *data, size_t size) {
    volatile uint8_t *p = data;
    while(size--)
        *p++ = 0;
}

static void kernel_events(void) {
    uint32_t events = kctl_take_events();
    if(events & (NETCTL_EV_LINK | NETCTL_EV_ADDR | NETCTL_EV_ROUTE | NETCTL_EV_OVERFLOW))
        iface_refresh();
    if(events & (NETCTL_EV_WIFI_SCAN | NETCTL_EV_WIFI_CONNECT | NETCTL_EV_LINK |
                 NETCTL_EV_OVERFLOW))
        wifi_kernel_events(events);
    if(events & NETCTL_EV_UNANSWERED)
        online_suspect();
}

int main(void) {
    mx_status_t st = kctl_open();
    if(st != MX_OK) {
        fprintf(stderr, "netd: no network control channel: %s\n", strerror(-st));
        return 1;
    }
    st = service_init();
    if(st != MX_OK) {
        fprintf(stderr, "netd: cannot register service '%s': %s\n", MX_NETD_SERVICE,
                strerror(-st));
        return 1;
    }
    printf("netd: registered '%s', protocol v%u\n", MX_NETD_SERVICE, NETD_PROTOCOL_VERSION);
    dhcp_init();
    dns_init();
    online_init();
    iface_init();
    wifi_init();

    for(;;) {
        mx_waitset_t ws;
        mx_wait_result_t results[MX_WAIT_MANY_MAX];
        uint32_t count = 0;
        mx_time_t deadline = NETD_NEVER;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, kctl_events(), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                       NETD_COOKIE(NETD_SRC_KERNEL, 0));
        service_wait_add(&ws, &deadline);
        dhcp_wait_add(&ws, &deadline);
        dns_wait_add(&ws, &deadline);
        wifi_wait_add(&deadline);
        online_wait_add(&ws, &deadline);

        mx_time_t now = netd_now();
        mx_duration_t timeout = deadline == NETD_NEVER ? MX_TIME_INFINITE :
                                deadline > now ? deadline - now : 0;
        st = mx_waitset_wait(&ws, timeout, results, MX_WAIT_MANY_MAX, &count);
        if(st != MX_OK)
            count = 0;
        if(service_gone()) {
            fprintf(stderr, "netd: service registry disconnected\n");
            return 1;
        }
        for(uint32_t i = 0; i < count; i++) {
            uint32_t src = (uint32_t) (results[i].cookie >> 32);
            uint32_t index = (uint32_t) results[i].cookie;
            switch(src) {
            case NETD_SRC_SERVICE: service_accept(); break;
            case NETD_SRC_CLIENT:  service_client_ready(index); break;
            case NETD_SRC_WATCHER: service_watcher_ready(index); break;
            case NETD_SRC_KERNEL:  kernel_events(); break;
            case NETD_SRC_DHCP:    dhcp_ready(index); break;
            case NETD_SRC_DNS:     dns_ready(index); break;
            case NETD_SRC_ONLINE:  online_ready(index); break;
            }
        }
        now = netd_now();
        dhcp_timers(now);
        dns_timers(now);
        wifi_timers(now);
        online_timers(now);
        service_flush();
    }
}
