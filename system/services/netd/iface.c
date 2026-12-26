/*
 * The interface model: what the kernel has (links, addresses, routes; read
 * again on its events) plus netd's configuration of each interface: MANUAL
 * (as set by hand or by the kernel's ip=), DHCP or DISABLED.
 *
 * At start an interface that has an IPv4 address already (ip= on the kernel
 * command line, or lo) stays MANUAL; every other one gets DHCP.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "netd.h"

static iface_t ifaces[NETD_MAX_INTERFACES];
static netctl_route_t routes[NETD_MAX_ROUTES];
static uint32_t route_count;
static int started;

static void ip_from_kernel(netd_addr_t *out, const netctl_ip_t *ip) {
    memset(out, 0, sizeof(*out));
    out->family = ip->family;
    out->prefix_len = ip->prefix_len;
    memcpy(out->bytes, ip->addr, sizeof(out->bytes));
}

static int ip_to_kernel(netctl_ip_t *out, const netd_addr_t *addr) {
    memset(out, 0, sizeof(*out));
    if(addr->family == NETD_AF_UNSPEC)
        return 0;
    if(addr->family == NETD_AF_INET6)
        return -EAFNOSUPPORT;   /* the kernel has no IPv6 yet */
    if(addr->family != NETD_AF_INET || addr->prefix_len > 32)
        return -EINVAL;
    out->family = NETCTL_AF_INET;
    out->prefix_len = addr->prefix_len;
    memcpy(out->addr, addr->bytes, 4);
    return 0;
}

static void ip4(netctl_ip_t *out, uint32_t address, unsigned prefix) {
    memset(out, 0, sizeof(*out));
    out->family = NETCTL_AF_INET;
    out->prefix_len = (uint8_t) prefix;
    memcpy(out->addr, &address, 4);
}

iface_t *iface_by_slot(int slot) {
    return slot >= 0 && slot < (int) NETD_MAX_INTERFACES && ifaces[slot].used ? &ifaces[slot] : NULL;
}

int iface_slot(const iface_t *iface) {
    return (int) (iface - ifaces);
}

iface_t *iface_find(uint32_t ifindex, const char *name) {
    for(uint32_t i = 0; i < NETD_MAX_INTERFACES; i++) {
        iface_t *f = &ifaces[i];
        if(!f->used)
            continue;
        if(ifindex ? f->link.ifindex == ifindex :
           (name && name[0] && strncmp(f->link.name, name, IFNAMSIZ) == 0))
            return f;
    }
    return NULL;
}

static int is_default(const netctl_route_t *r) {
    return r->dst.family == NETCTL_AF_INET && r->dst.prefix_len == 0;
}

/* The default route out of each interface, from the route list */
static void find_gateways(netd_addr_t *gateways) {
    for(uint32_t i = 0; i < route_count; i++) {
        const netctl_route_t *r = &routes[i];
        iface_t *f = iface_find(r->ifindex, NULL);
        if(f && is_default(r) && r->gateway.family &&
           gateways[f - ifaces].family == NETD_AF_UNSPEC)
            ip_from_kernel(&gateways[f - ifaces], &r->gateway);
    }
}

static void choose_mode(iface_t *f) {
    if((f->link.flags & IFF_LOOPBACK) || f->address_count) {
        f->mode = NETD_MODE_MANUAL;
        return;
    }
    f->mode = NETD_MODE_DHCP;
    if(dhcp_start(f) < 0)
        fprintf(stderr, "netd: %s: DHCP cannot start\n", f->link.name);
}

static void refresh_once(void) {
    static netctl_link_t links[NETD_MAX_INTERFACES];
    static netctl_addr_t addrs[NETD_MAX_INTERFACES * NETD_MAX_ADDRESSES];
    static netctl_route_t new_routes[NETD_MAX_ROUTES];
    uint32_t nlinks = 0, naddrs = 0, nroutes = 0;
    if(kctl_call(NETCTL_LINK_LIST, 0, NULL, 0, links, sizeof(links), &nlinks, NULL) < 0)
        return;
    if(kctl_call(NETCTL_ADDR_LIST, 0, NULL, 0, addrs, sizeof(addrs), &naddrs, NULL) < 0)
        naddrs = 0;
    if(kctl_call(NETCTL_ROUTE_LIST, 0, NULL, 0, new_routes, sizeof(new_routes), &nroutes,
                 NULL) < 0)
        nroutes = route_count;
    else {
        if(nroutes != route_count || memcmp(new_routes, routes, nroutes * sizeof(routes[0])))
            service_notify(NETD_EVENT_ROUTES, 0);
        memcpy(routes, new_routes, nroutes * sizeof(routes[0]));
        route_count = nroutes;
    }
    if(nlinks > NETD_MAX_INTERFACES)
        nlinks = NETD_MAX_INTERFACES;

    for(uint32_t i = 0; i < nlinks; i++) {
        const netctl_link_t *l = &links[i];
        iface_t *f = iface_find(l->ifindex, NULL);
        int fresh = 0;
        if(f == NULL) {
            for(uint32_t j = 0; j < NETD_MAX_INTERFACES && f == NULL; j++)
                if(!ifaces[j].used)
                    f = &ifaces[j];
            if(f == NULL)
                break;
            memset(f, 0, sizeof(*f));
            f->used = 1;
            f->dhcp = -1;
            fresh = 1;
        }
        iface_t old = *f;
        f->link = *l;
        f->address_count = 0;
        for(uint32_t j = 0; j < naddrs && f->address_count < NETD_MAX_ADDRESSES; j++) {
            if(addrs[j].ifindex != l->ifindex)
                continue;
            netd_addr_t *a = &f->addresses[f->address_count++];
            ip_from_kernel(a, &addrs[j].local);
        }
        if(fresh) {
            if(started)
                choose_mode(f);
            service_notify(NETD_EVENT_INTERFACES, l->ifindex);
            continue;
        }
        int was_running = (old.link.flags & IFF_RUNNING) != 0;
        int running = (l->flags & IFF_RUNNING) != 0;
        if(old.link.flags != l->flags || old.link.mtu != l->mtu ||
           old.address_count != f->address_count ||
           memcmp(old.addresses, f->addresses, sizeof(f->addresses)) != 0 ||
           strncmp(old.link.name, l->name, IFNAMSIZ) != 0)
            service_notify(NETD_EVENT_INTERFACES, l->ifindex);
        if(was_running != running)
            dhcp_carrier(f, running);
    }

    netd_addr_t gateways[NETD_MAX_INTERFACES];
    memset(gateways, 0, sizeof(gateways));
    find_gateways(gateways);
    for(uint32_t i = 0; i < NETD_MAX_INTERFACES; i++) {
        if(!ifaces[i].used)
            continue;
        if(memcmp(&ifaces[i].gateway, &gateways[i], sizeof(gateways[i])) != 0) {
            ifaces[i].gateway = gateways[i];
            service_notify(NETD_EVENT_INTERFACES, ifaces[i].link.ifindex);
        }
    }
}

/* DHCP reacts to what a refresh finds and may change the state again: a
 * refresh asked for meanwhile runs after this one, not inside it */
void iface_refresh(void) {
    static int refreshing, again;
    if(refreshing) {
        again = 1;
        return;
    }
    refreshing = 1;
    do {
        again = 0;
        refresh_once();
    } while(again);
    refreshing = 0;
    online_update();
}

iface_t *iface_default(void) {
    iface_t *best = NULL;
    uint32_t metric = 0;
    for(uint32_t i = 0; i < route_count; i++) {
        iface_t *f = iface_find(routes[i].ifindex, NULL);
        if(f && is_default(&routes[i]) && (f->link.flags & IFF_RUNNING) && f->address_count &&
           (best == NULL || routes[i].metric < metric)) {
            best = f;
            metric = routes[i].metric;
        }
    }
    return best;
}

void iface_init(void) {
    iface_refresh();
    started = 1;
    for(uint32_t i = 0; i < NETD_MAX_INTERFACES; i++)
        if(ifaces[i].used)
            choose_mode(&ifaces[i]);
}

void iface_describe(const iface_t *f, netd_interface_t *out) {
    memset(out, 0, sizeof(*out));
    out->ifindex = f->link.ifindex;
    out->flags = f->link.flags;
    out->mtu = f->link.mtu;
    out->hardware_type = f->link.type;
    out->address_length = f->link.addr_len;
    memcpy(out->hardware_address, f->link.addr, sizeof(out->hardware_address));
    memcpy(out->name, f->link.name, IFNAMSIZ);
    memcpy(out->driver, f->link.driver, sizeof(out->driver));
    out->driver[sizeof(out->driver) - 1] = 0;
    if(f->link.features & NETCTL_LINK_WIRELESS)
        out->features |= NETD_IF_WIRELESS;
    if(f->link.flags & IFF_LOOPBACK)
        out->features |= NETD_IF_LOOPBACK;
    out->mode = (uint8_t) f->mode;
    out->dhcp_state = (uint8_t) dhcp_state(f);
    out->address_count = (uint8_t) f->address_count;
    for(uint32_t i = 0; i < f->address_count; i++) {
        out->addresses[i] = f->addresses[i];
        out->addresses[i].flags = f->mode == NETD_MODE_DHCP ? NETD_ADDR_DHCP : NETD_ADDR_MANUAL;
    }
    out->gateway = f->gateway;
    out->connectivity = online_connectivity(f);
    out->stats = (netd_if_stats_t) {
        f->link.rx_packets, f->link.rx_bytes, f->link.rx_errors, f->link.rx_dropped,
        f->link.tx_packets, f->link.tx_bytes, f->link.tx_errors, f->link.tx_dropped,
    };
    if((f->link.features & NETCTL_LINK_WIRELESS) &&
       wifi_status(f->link.ifindex, &out->wifi_status) == 0)
        out->wifi_status_valid = 1;
}

/* Statistics change all the time: read the links again for a reply */
static void refresh_stats(void) {
    static netctl_link_t links[NETD_MAX_INTERFACES];
    uint32_t n = 0;
    if(kctl_call(NETCTL_LINK_LIST, 0, NULL, 0, links, sizeof(links), &n, NULL) < 0)
        return;
    for(uint32_t i = 0; i < n && i < NETD_MAX_INTERFACES; i++) {
        iface_t *f = iface_find(links[i].ifindex, NULL);
        if(f)
            f->link = links[i];
    }
}

uint32_t iface_list(netd_interface_t *out, uint32_t max) {
    uint32_t n = 0;
    refresh_stats();
    /* In ifindex order */
    for(uint32_t ifindex = 1; ifindex < 256 && n < max; ifindex++) {
        iface_t *f = iface_find(ifindex, NULL);
        if(f)
            iface_describe(f, &out[n++]);
    }
    return n;
}

uint32_t iface_routes(netd_route_t *out, uint32_t max) {
    uint32_t n = 0;
    for(uint32_t i = 0; i < route_count && n < max; i++) {
        const netctl_route_t *r = &routes[i];
        netd_route_t *o = &out[n++];
        memset(o, 0, sizeof(*o));
        o->ifindex = r->ifindex;
        o->metric = r->metric;
        o->flags = (uint16_t) ((r->flags & NETCTL_RT_GATEWAY ? NETD_ROUTE_GATEWAY : 0) |
                               (r->flags & NETCTL_RT_HOST ? NETD_ROUTE_HOST : 0));
        o->proto = r->proto == NETCTL_RTPROTO_KERNEL ? NETD_ROUTE_PROTO_KERNEL :
                   NETD_ROUTE_PROTO_STATIC;
        ip_from_kernel(&o->destination, &r->dst);
        ip_from_kernel(&o->gateway, &r->gateway);
        iface_t *f = iface_find(r->ifindex, NULL);
        if(f) {
            memcpy(o->ifname, f->link.name, IFNAMSIZ);
            uint32_t gw = 0;
            memcpy(&gw, r->gateway.addr, 4);
            if(is_default(r) && gw && dhcp_is_router(f, gw))
                o->proto = NETD_ROUTE_PROTO_DHCP;
        }
    }
    return n;
}

int iface_set_up(iface_t *f, int up) {
    netctl_link_set_t set = {NETCTL_SET_UP, up ? 1U : 0U, 0, 0};
    int e = kctl_call(NETCTL_LINK_SET, f->link.ifindex, &set, sizeof(set), NULL, 0, NULL, NULL);
    iface_refresh();
    return e;
}

int iface_set_mtu(iface_t *f, uint32_t mtu) {
    netctl_link_set_t set = {NETCTL_SET_MTU, 0, mtu, 0};
    int e = kctl_call(NETCTL_LINK_SET, f->link.ifindex, &set, sizeof(set), NULL, 0, NULL, NULL);
    iface_refresh();
    return e;
}

/* Every default route out of the interface (gateway 0: whatever gateway) */
static void drop_default(iface_t *f, uint32_t gateway) {
    netctl_route_t r;
    memset(&r, 0, sizeof(r));
    r.ifindex = f->link.ifindex;
    ip4(&r.dst, 0, 0);
    if(gateway) {
        ip4(&r.gateway, gateway, 32);
        r.flags = NETCTL_RT_GATEWAY;
    }
    for(int i = 0; i < (int) NETD_MAX_ROUTES; i++)
        if(kctl_call(NETCTL_ROUTE_DEL, 0, &r, sizeof(r), NULL, 0, NULL, NULL) < 0)
            break;
}

static int add_default(iface_t *f, uint32_t gateway) {
    netctl_route_t r;
    memset(&r, 0, sizeof(r));
    r.ifindex = f->link.ifindex;
    ip4(&r.dst, 0, 0);
    ip4(&r.gateway, gateway, 32);
    r.flags = NETCTL_RT_GATEWAY;
    int e = kctl_call(NETCTL_ROUTE_ADD, 0, &r, sizeof(r), NULL, 0, NULL, NULL);
    return e == -EEXIST ? 0 : e;
}

static int clear_addresses(iface_t *f) {
    netctl_ip_t any;
    memset(&any, 0, sizeof(any));
    return kctl_call(NETCTL_ADDR_DEL, f->link.ifindex, &any, sizeof(any), NULL, 0, NULL, NULL);
}

int iface_set_config(iface_t *f, const netd_if_config_t *config) {
    int e = 0;
    if(config->flags & ~NETD_CONFIG_GATEWAY)
        return -EINVAL;
    switch(config->mode) {
    case NETD_MODE_MANUAL: {
        netctl_ip_t address;
        netd_addr_t gw = config->gateway;
        if(config->address.family == NETD_AF_UNSPEC || config->address.prefix_len == 0)
            return -EINVAL;
        if((e = ip_to_kernel(&address, &config->address)) < 0)
            return e;
        if((config->flags & NETD_CONFIG_GATEWAY) && gw.family != NETD_AF_UNSPEC &&
           gw.family != NETD_AF_INET)
            return gw.family == NETD_AF_INET6 ? -EAFNOSUPPORT : -EINVAL;
        if(f->mode == NETD_MODE_DHCP)
            dhcp_stop(f);
        f->mode = NETD_MODE_MANUAL;
        e = kctl_call(NETCTL_ADDR_ADD, f->link.ifindex, &address, sizeof(address), NULL, 0,
                      NULL, NULL);
        if(e == 0 && (config->flags & NETD_CONFIG_GATEWAY)) {
            drop_default(f, 0);
            if(gw.family == NETD_AF_INET)
                e = add_default(f, netd_addr_get_ipv4(&gw));
        }
        break;
    }
    case NETD_MODE_DHCP:
        if(f->link.flags & IFF_LOOPBACK)
            return -EINVAL;
        if(f->mode != NETD_MODE_DHCP) {
            f->mode = NETD_MODE_DHCP;
            e = dhcp_start(f);
        }
        break;
    case NETD_MODE_DISABLED:
        if(f->mode == NETD_MODE_DHCP)
            dhcp_stop(f);
        f->mode = NETD_MODE_DISABLED;
        drop_default(f, 0);
        e = clear_addresses(f);
        break;
    default:
        return -EINVAL;
    }
    service_notify(NETD_EVENT_INTERFACES, f->link.ifindex);
    iface_refresh();
    return e;
}

int iface_route(iface_t *f, const netd_route_t *route, int add) {
    netctl_route_t r;
    int e;
    memset(&r, 0, sizeof(r));
    if(route->flags & ~(NETD_ROUTE_GATEWAY | NETD_ROUTE_HOST))
        return -EINVAL;
    if((e = ip_to_kernel(&r.dst, &route->destination)) < 0 ||
       (e = ip_to_kernel(&r.gateway, &route->gateway)) < 0)
        return e;
    if(r.dst.family == 0)
        return -EINVAL;
    r.ifindex = f ? f->link.ifindex : 0;
    r.metric = route->metric;
    r.flags = (uint16_t) ((route->flags & NETD_ROUTE_GATEWAY ? NETCTL_RT_GATEWAY : 0) |
                          (route->flags & NETD_ROUTE_HOST ? NETCTL_RT_HOST : 0));
    e = kctl_call(add ? NETCTL_ROUTE_ADD : NETCTL_ROUTE_DEL, 0, &r, sizeof(r), NULL, 0,
                  NULL, NULL);
    iface_refresh();
    return e;
}

int iface_apply_lease(iface_t *f, uint32_t address, uint32_t netmask, uint32_t router,
                      uint32_t old_router) {
    int e = 0;
    if(address == 0) {
        drop_default(f, old_router);
        clear_addresses(f);
        iface_refresh();
        return 0;
    }
    int prefix = netd_mask_prefix(netmask);
    if(prefix <= 0) {
        /* No (or a broken) mask: the one of the address class */
        uint8_t first = (uint8_t) address;
        prefix = first < 128 ? 8 : first < 192 ? 16 : 24;
    }
    netctl_ip_t ip;
    ip4(&ip, address, (unsigned) prefix);
    e = kctl_call(NETCTL_ADDR_ADD, f->link.ifindex, &ip, sizeof(ip), NULL, 0, NULL, NULL);
    if(e == 0 && router != old_router) {
        if(old_router)
            drop_default(f, old_router);
        if(router)
            e = add_default(f, router);
    }
    iface_refresh();
    return e;
}

void iface_link_changed(uint32_t ifindex) {
    iface_t *f = iface_find(ifindex, NULL);
    if(f)
        dhcp_link_changed(f);
}
