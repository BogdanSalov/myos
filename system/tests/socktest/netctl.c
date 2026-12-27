/*
 * The kernel's network control channels, netd's only way to the kernel
 * (kernel/include/shared/net/netctl.h)
 */

#include <string.h>
#include <errno.h>
#include <net/if.h>
#include <net/netctl.h>
#include <libsys.h>
#include "socktest.h"

// One netctl request: the reply header in *rh, its body in out
static int netctl_call(mx_handle_t c, uint16_t op, const void *body, uint32_t len,
                       netctl_header_t *rh, void *out, uint32_t out_size) {
    static uint8_t buf[NETCTL_MSG_MAX];
    netctl_header_t h = {NETCTL_VERSION, op, 77, 0, 0, 0, 0};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), body, len);
    uint32_t n = 0, nh = 0;
    if(mx_channel_write(c, buf, (uint32_t) sizeof(h) + len, NULL, 0) != MX_OK ||
       mx_channel_read(c, buf, sizeof(buf), NULL, 0, &n, &nh) != MX_OK || n < sizeof(*rh))
        return -1;
    memcpy(rh, buf, sizeof(*rh));
    if(out)
        memcpy(out, buf + sizeof(*rh), n - sizeof(*rh) < out_size ? n - sizeof(*rh) : out_size);
    return rh->txid == 77 && rh->op == op ? 0 : -1;
}

static int wait_net_event(mx_handle_t ev, uint32_t want) {
    netctl_event_t e;
    uint32_t n, nh;
    mx_time_t deadline = mx_deadline_after(MX_SEC(2));
    while(mx_clock_get_monotonic() < deadline) {
        if(mx_channel_read_wait(ev, &e, sizeof(e), NULL, 0, MX_MSEC(200), &n, &nh) == MX_OK &&
           n == sizeof(e) && (e.events & want))
            return 1;
    }
    return 0;
}

void test_netctl(void) {
    mx_handle_t c = MX_HANDLE_INVALID, ev = MX_HANDLE_INVALID;
    netctl_header_t rh;
    static netctl_link_t links[8];
    static netctl_addr_t addrs[8];
    check("netctl: control and events channels",
          mx_net_connect(MX_NET_CONTROL, 0, &c) == MX_OK &&
          mx_net_connect(MX_NET_EVENTS, 0, &ev) == MX_OK &&
          mx_net_connect(7, 0, &(mx_handle_t){0}) == MX_ERR_INVALID_ARGS);
    int lo = 0;
    if(netctl_call(c, NETCTL_LINK_LIST, NULL, 0, &rh, links, sizeof(links)) == 0 && rh.status == 0)
        for(uint32_t i = 0; i < rh.count && i < 8; i++)
            if(strcmp(links[i].name, "lo") == 0 && (links[i].flags & IFF_LOOPBACK))
                lo = (int) links[i].ifindex;
    int have = 0;
    if(netctl_call(c, NETCTL_ADDR_LIST, NULL, 0, &rh, addrs, sizeof(addrs)) == 0 && rh.status == 0)
        for(uint32_t i = 0; i < rh.count && i < 8; i++)
            have |= (int) addrs[i].ifindex == lo && addrs[i].local.family == NETCTL_AF_INET &&
                    addrs[i].local.prefix_len == 8 && addrs[i].local.addr[0] == 127;
    check("netctl: LINK_LIST has lo, ADDR_LIST 127.0.0.1/8 on it", lo > 0 && have);
    check("netctl: an unknown op is refused in the reply",
          netctl_call(c, 0, NULL, 0, &rh, NULL, 0) == 0 && rh.status == -EOPNOTSUPP);
    check("netctl: the events channel is read-only, starts with a full event",
          mx_channel_write(ev, "x", 1, NULL, 0) == MX_ERR_ACCESS_DENIED &&
          wait_net_event(ev, NETCTL_EV_LINK));
    netctl_route_t r;
    memset(&r, 0, sizeof(r));
    r.ifindex = (uint32_t) lo;
    r.dst.family = NETCTL_AF_INET;
    r.dst.prefix_len = 24;
    memcpy(r.dst.addr, "\xc0\x00\x02\x00", 4);   // 192.0.2.0/24
    int added = netctl_call(c, NETCTL_ROUTE_ADD, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == 0;
    check("netctl: ROUTE_ADD posts a ROUTE event", added && wait_net_event(ev, NETCTL_EV_ROUTE));
    check("netctl: ROUTE_DEL",
          netctl_call(c, NETCTL_ROUTE_DEL, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == 0 &&
          netctl_call(c, NETCTL_ROUTE_DEL, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == -ESRCH);
    mx_handle_close(c);
    mx_handle_close(ev);
}
