/*
 * What clients ask about the kernel's stack beside interfaces and routes: its
 * sockets, the neighbour table and the counters. netd keeps none of it, each
 * request reads it from the kernel
 */
#include <string.h>
#include <errno.h>
#include "netd.h"

_Static_assert(NETD_RANGE_MAX == NETCTL_RANGE_MAX, "a part for a client is one of the kernel's");
_Static_assert(NETD_TCP_CLOSING == NETCTL_TCP_CLOSING && NETD_SOCKET_ORPHAN == NETCTL_SOCKET_ORPHAN &&
               NETD_NEIGHBOR_FAILED == NETCTL_NEIGHBOR_FAILED, "the states are the kernel's");

static int list(uint16_t op, const netd_range_t *range, void *out, uint32_t size, uint32_t *count,
                uint32_t *total) {
    netctl_range_t q = {range->first, range->max};
    return kctl_call(op, 0, &q, sizeof(q), out, size, count, total);
}

int stack_sockets(const netd_range_t *range, netd_socket_t *out, uint32_t *count, uint32_t *total) {
    static netctl_socket_t sockets[NETCTL_RANGE_MAX];
    int e = list(NETCTL_SOCKET_LIST, range, sockets, sizeof(sockets), count, total);
    for(uint32_t i = 0; i < *count; i++) {
        const netctl_socket_t *s = &sockets[i];
        out[i] = (netd_socket_t) {
            .protocol = s->protocol, .state = s->state, .flags = s->flags, .error = s->error,
            .local_port = s->local_port, .remote_port = s->remote_port,
            .send_queue = s->send_queue, .receive_queue = s->receive_queue,
            .mss = s->mss, .congestion_window = s->congestion_window,
            .rto_ms = s->rto_ms, .srtt_ms = s->srtt_ms,
            .accept_queue = s->accept_queue, .syn_queue = s->syn_queue, .drops = s->drops,
        };
        ip_from_kernel(&out[i].local, &s->local);
        ip_from_kernel(&out[i].remote, &s->remote);
    }
    return e;
}

int stack_neighbors(const netd_range_t *range, netd_neighbor_t *out, uint32_t *count, uint32_t *total) {
    static netctl_neighbor_t neighbors[NETCTL_RANGE_MAX];
    int e = list(NETCTL_NEIGHBOR_LIST, range, neighbors, sizeof(neighbors), count, total);
    for(uint32_t i = 0; i < *count; i++) {
        const netctl_neighbor_t *n = &neighbors[i];
        const iface_t *f = iface_find(n->ifindex, NULL);
        out[i] = (netd_neighbor_t) {
            .ifindex = n->ifindex, .state = n->state, .address_length = n->mac_len, .waiting = n->waiting,
        };
        if(f)
            memcpy(out[i].ifname, f->link.name, IFNAMSIZ);
        memcpy(out[i].hardware_address, n->mac, sizeof(n->mac));
        ip_from_kernel(&out[i].address, &n->address);
    }
    return e;
}

int stack_stats(net_stats_t *out) {
    return kctl_call(NETCTL_STATS, 0, NULL, 0, out, sizeof(*out), NULL, NULL);
}
