/*
 * The "netd" service of init's registry: client channels, their requests
 * (lib/libnetd/include/net/netd.h) and the watchers that get events.
 *
 * A request is answered at once, except RESOLVE, which dns.c answers when
 * its query ends (service_reply with the client's slot and txid; a client
 * that left meanwhile gets nothing). A watcher is a channel end a client
 * gave with NETD_OP_WATCH: changes are merged into its pending mask and
 * written once per pass of the loop; while its queue is full they wait
 * (NETD_EVENT_OVERFLOW) and the loop waits for room (WRITABLE).
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "netd.h"

#define CLIENTS 24U
#define WATCHERS 16U

typedef struct {
    mx_handle_t channel;
    uint32_t generation;        /* a late reply goes only to the client that asked */
    int may_change;             /* the system, or a subject with MX_PRIV_NET */
} client_t;

typedef struct {
    mx_handle_t channel;
    uint32_t mask;
    uint32_t pending;
    uint32_t ifindex;           /* of the pending events; UINT32_MAX: several */
} watcher_t;

static mx_handle_t registry = MX_HANDLE_INVALID;
static mx_handle_t service = MX_HANDLE_INVALID;
static client_t clients[CLIENTS];
static watcher_t watchers[WATCHERS];
static uint32_t generations, event_seq;
static uint8_t message[NETD_MSG_MAX], reply_buffer[NETD_MSG_MAX];

int service_init(void) {
    for(uint32_t i = 0; i < CLIENTS; i++)
        clients[i].channel = MX_HANDLE_INVALID;
    for(uint32_t i = 0; i < WATCHERS; i++)
        watchers[i].channel = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_register(registry, MX_NETD_SERVICE, &service);
    return st;
}

int service_gone(void) {
    return mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK;
}

void service_wait_add(mx_waitset_t *ws, mx_time_t *deadline) {
    (void) deadline;
    mx_waitset_add(ws, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                   NETD_COOKIE(NETD_SRC_SERVICE, 0));
    for(uint32_t i = 0; i < CLIENTS; i++)
        if(clients[i].channel != MX_HANDLE_INVALID)
            mx_waitset_add(ws, clients[i].channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                           NETD_COOKIE(NETD_SRC_CLIENT, i));
    for(uint32_t i = 0; i < WATCHERS; i++)
        if(watchers[i].channel != MX_HANDLE_INVALID && watchers[i].pending)
            mx_waitset_add(ws, watchers[i].channel, MX_SIGNAL_WRITABLE | MX_SIGNAL_PEER_CLOSED,
                           NETD_COOKIE(NETD_SRC_WATCHER, i));
}

void service_accept(void) {
    for(;;) {
        mx_handle_t channel, subject;
        if(mx_svc_accept_client(service, 0, &channel, &subject) != MX_OK)
            return;
        mx_subject_info_t who;
        int may_change = subject == MX_HANDLE_INVALID ||
                         (mx_subject_get_info(subject, &who) == MX_OK && (who.privs & MX_PRIV_NET));
        if(subject != MX_HANDLE_INVALID)
            mx_handle_close(subject);
        uint32_t slot;
        for(slot = 0; slot < CLIENTS; slot++)
            if(clients[slot].channel == MX_HANDLE_INVALID)
                break;
        if(slot == CLIENTS) {
            mx_handle_close(channel);
            continue;
        }
        clients[slot].channel = channel;
        clients[slot].generation = ++generations;
        clients[slot].may_change = may_change;
    }
}

static void drop_client(uint32_t slot) {
    mx_handle_close(clients[slot].channel);
    clients[slot].channel = MX_HANDLE_INVALID;
}

static void drop_watcher(watcher_t *w) {
    mx_handle_close(w->channel);
    memset(w, 0, sizeof(*w));
    w->channel = MX_HANDLE_INVALID;
}

/* ------------------------------------------------------------------------ */
/* Events                                                                   */
/* ------------------------------------------------------------------------ */

void service_notify(uint32_t events, uint32_t ifindex) {
    for(uint32_t i = 0; i < WATCHERS; i++) {
        watcher_t *w = &watchers[i];
        uint32_t mine = events & w->mask;
        if(w->channel == MX_HANDLE_INVALID || mine == 0)
            continue;
        if(w->pending == 0)
            w->ifindex = ifindex;
        else if(w->ifindex != ifindex)
            w->ifindex = UINT32_MAX;
        w->pending |= mine;
    }
}

static void deliver(watcher_t *w) {
    netd_event_t ev = {
        .version = NETD_PROTOCOL_VERSION,
        .events = w->pending,
        .ifindex = w->ifindex == UINT32_MAX ? 0 : w->ifindex,
        .seq = ++event_seq,
    };
    mx_status_t st = mx_channel_write(w->channel, &ev, sizeof(ev), NULL, 0);
    if(st == MX_OK) {
        w->pending = 0;
        w->ifindex = 0;
    } else if(st == MX_ERR_SHOULD_WAIT) {
        w->pending |= NETD_EVENT_OVERFLOW;
    } else {
        drop_watcher(w);
    }
}

void service_flush(void) {
    for(uint32_t i = 0; i < WATCHERS; i++)
        if(watchers[i].channel != MX_HANDLE_INVALID && watchers[i].pending)
            deliver(&watchers[i]);
}

void service_watcher_ready(uint32_t slot) {
    if(slot >= WATCHERS || watchers[slot].channel == MX_HANDLE_INVALID)
        return;
    if(mx_object_wait_one(watchers[slot].channel, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK)
        drop_watcher(&watchers[slot]);
    else
        deliver(&watchers[slot]);
}

static int add_watcher(mx_handle_t channel, uint32_t mask) {
    if(mask == 0 || (mask & ~NETD_EVENT_ALL))
        return -EINVAL;
    for(uint32_t i = 0; i < WATCHERS; i++) {
        watcher_t *w = &watchers[i];
        if(w->channel != MX_HANDLE_INVALID)
            continue;
        memset(w, 0, sizeof(*w));
        w->channel = channel;
        w->mask = mask;
        return 0;
    }
    return -ENOSPC;
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static int send_reply(mx_handle_t channel, const netd_header_t *request, int status,
                      uint32_t count, uint32_t total, const void *body, uint32_t body_len) {
    netd_header_t *h = (netd_header_t *) reply_buffer;
    memset(h, 0, sizeof(*h));
    h->version = NETD_PROTOCOL_VERSION;
    h->op = request->op;
    h->txid = request->txid;
    h->status = status;
    h->ifindex = request->ifindex;
    memcpy(h->ifname, request->ifname, IFNAMSIZ);
    if(status < 0)
        body_len = 0;
    h->count = status < 0 ? 0 : count;
    h->total = status < 0 ? 0 : total;
    if(body_len > sizeof(reply_buffer) - sizeof(*h))
        body_len = sizeof(reply_buffer) - sizeof(*h);
    if(body_len && body != reply_buffer + sizeof(*h))
        memmove(reply_buffer + sizeof(*h), body, body_len);
    return mx_channel_write(channel, reply_buffer, (uint32_t) sizeof(*h) + body_len, NULL, 0);
}

void service_reply(uint32_t client, uint32_t txid, uint16_t op, int status,
                   const void *body, uint32_t body_len) {
    uint32_t slot = client & 0xFFFF, generation = client >> 16;
    if(slot >= CLIENTS || clients[slot].channel == MX_HANDLE_INVALID ||
       (clients[slot].generation & 0xFFFF) != generation)
        return;
    netd_header_t request;
    memset(&request, 0, sizeof(request));
    request.op = op;
    request.txid = txid;
    if(send_reply(clients[slot].channel, &request, status, status < 0 ? 0 : 1, 1, body,
                  body_len) != MX_OK)
        drop_client(slot);
}

/* The body of a request when it is at least size bytes */
#define BODY(type) (body_len >= sizeof(type) ? (const type *) body : NULL)

static iface_t *interface(const netd_header_t *h) {
    char name[IFNAMSIZ];
    memcpy(name, h->ifname, IFNAMSIZ);
    name[IFNAMSIZ - 1] = 0;
    return iface_find(h->ifindex, name);
}

typedef struct {
    int status;                 /* 0, -errno, or 1: answered later */
    uint32_t count, total, length;
} result_t;

/* The requests that change something: everybody may look and resolve names */
static int is_change(uint16_t op) {
    switch(op) {
    case NETD_OP_SET_UP: case NETD_OP_SET_MTU: case NETD_OP_SET_CONFIG:
    case NETD_OP_ROUTE_ADD: case NETD_OP_ROUTE_DELETE: case NETD_OP_SET_DNS:
    case NETD_OP_WIFI_SCAN: case NETD_OP_WIFI_JOIN: case NETD_OP_WIFI_CONNECT_BSS:
    case NETD_OP_WIFI_DISCONNECT: case NETD_OP_WIFI_FORGET:
        return 1;
    }
    return 0;
}

static result_t handle(uint32_t slot, const netd_header_t *h, const void *body,
                       uint32_t body_len, mx_handle_t handle_in, int *handle_taken,
                       uint8_t *out, uint32_t room) {
    result_t r = {0, 0, 0, 0};
    iface_t *f = NULL;
    if(is_change(h->op) && !clients[slot].may_change) {
        r.status = -EPERM;
        return r;
    }
    switch(h->op) {
    case NETD_OP_GET_INTERFACE: case NETD_OP_SET_UP: case NETD_OP_SET_MTU:
    case NETD_OP_SET_CONFIG: case NETD_OP_GET_LEASE:
        if((f = interface(h)) == NULL) {
            r.status = -ENODEV;
            return r;
        }
        break;
    case NETD_OP_ROUTE_ADD: case NETD_OP_ROUTE_DELETE:
        if((h->ifindex || h->ifname[0]) && (f = interface(h)) == NULL) {
            r.status = -ENODEV;
            return r;
        }
        break;
    }

    switch(h->op) {
    case NETD_OP_GET_INTERFACES:
        r.count = r.total = iface_list((netd_interface_t *) out,
                                       room / sizeof(netd_interface_t));
        r.length = r.count * (uint32_t) sizeof(netd_interface_t);
        break;
    case NETD_OP_GET_INTERFACE: {
        netd_interface_t list[NETD_MAX_INTERFACES];
        uint32_t n = iface_list(list, NETD_MAX_INTERFACES);
        for(uint32_t i = 0; i < n; i++)
            if(list[i].ifindex == f->link.ifindex)
                memcpy(out, &list[i], sizeof(list[i]));
        r.count = r.total = 1;
        r.length = sizeof(netd_interface_t);
        break;
    }
    case NETD_OP_SET_UP: {
        const netd_value_t *v = BODY(netd_value_t);
        r.status = v ? iface_set_up(f, v->value != 0) : -EINVAL;
        break;
    }
    case NETD_OP_SET_MTU: {
        const netd_value_t *v = BODY(netd_value_t);
        r.status = v ? iface_set_mtu(f, v->value) : -EINVAL;
        break;
    }
    case NETD_OP_SET_CONFIG: {
        const netd_if_config_t *c = BODY(netd_if_config_t);
        r.status = c ? iface_set_config(f, c) : -EINVAL;
        break;
    }
    case NETD_OP_GET_LEASE:
        r.status = dhcp_lease(f, (netd_dhcp_lease_t *) out);
        r.count = r.total = 1;
        r.length = sizeof(netd_dhcp_lease_t);
        break;
    case NETD_OP_GET_ROUTES:
        r.count = r.total = iface_routes((netd_route_t *) out, room / sizeof(netd_route_t));
        r.length = r.count * (uint32_t) sizeof(netd_route_t);
        break;
    case NETD_OP_ROUTE_ADD:
    case NETD_OP_ROUTE_DELETE: {
        const netd_route_t *rt = BODY(netd_route_t);
        r.status = rt ? iface_route(f, rt, h->op == NETD_OP_ROUTE_ADD) : -EINVAL;
        break;
    }
    case NETD_OP_GET_SOCKETS:
    case NETD_OP_GET_NEIGHBORS: {
        const netd_range_t *q = BODY(netd_range_t);
        if(q == NULL) {
            r.status = -EINVAL;
        } else if(h->op == NETD_OP_GET_SOCKETS) {
            r.status = stack_sockets(q, (netd_socket_t *) out, &r.count, &r.total);
            r.length = r.count * (uint32_t) sizeof(netd_socket_t);
        } else {
            r.status = stack_neighbors(q, (netd_neighbor_t *) out, &r.count, &r.total);
            r.length = r.count * (uint32_t) sizeof(netd_neighbor_t);
        }
        break;
    }
    case NETD_OP_GET_STATS:
        r.status = stack_stats((net_stats_t *) out);
        r.count = r.total = 1;
        r.length = sizeof(net_stats_t);
        break;
    case NETD_OP_GET_DNS:
        dns_get((netd_dns_config_t *) out);
        r.count = r.total = 1;
        r.length = sizeof(netd_dns_config_t);
        break;
    case NETD_OP_SET_DNS: {
        const netd_dns_config_t *c = BODY(netd_dns_config_t);
        r.status = c ? dns_set(c, NETD_DNS_MANUAL) : -EINVAL;
        break;
    }
    case NETD_OP_RESOLVE: {
        const netd_resolve_t *q = BODY(netd_resolve_t);
        uint32_t client = (clients[slot].generation & 0xFFFF) << 16 | slot;
        r.status = q ? dns_resolve(q, client, h->txid, (netd_resolve_result_t *) out) : -EINVAL;
        r.count = r.total = 1;
        r.length = sizeof(netd_resolve_result_t);
        break;
    }
    case NETD_OP_WATCH: {
        const netd_value_t *v = BODY(netd_value_t);
        if(handle_in == MX_HANDLE_INVALID || v == NULL) {
            r.status = -EINVAL;
            break;
        }
        r.status = add_watcher(handle_in, v->value);
        *handle_taken = r.status == 0;
        break;
    }
    case NETD_OP_WIFI_SCAN: {
        const wifi_scan_request_t *s = BODY(wifi_scan_request_t);
        r.status = s ? wifi_scan(s) : -EINVAL;
        break;
    }
    case NETD_OP_WIFI_RESULTS: {
        const netd_value_t *v = BODY(netd_value_t);
        if(v == NULL) {
            r.status = -EINVAL;
            break;
        }
        r.status = wifi_results(v->value, (wifi_scan_result_t *) out, NETD_MAX_WIFI_RESULTS,
                                &r.count, &r.total);
        r.length = r.count * (uint32_t) sizeof(wifi_scan_result_t);
        break;
    }
    case NETD_OP_WIFI_STATE: {
        const netd_value_t *v = BODY(netd_value_t);
        r.status = wifi_state(v ? v->value : 0, (netd_wifi_state_t *) out);
        r.count = r.total = 1;
        r.length = sizeof(netd_wifi_state_t);
        break;
    }
    case NETD_OP_WIFI_JOIN: {
        const netd_wifi_join_t *j = BODY(netd_wifi_join_t);
        r.status = j ? wifi_join(j) : -EINVAL;
        break;
    }
    case NETD_OP_WIFI_CONNECT_BSS: {
        const wifi_connect_request_t *c = BODY(wifi_connect_request_t);
        r.status = c ? wifi_connect_bss(c) : -EINVAL;
        break;
    }
    case NETD_OP_WIFI_DISCONNECT:
        r.status = wifi_disconnect();
        break;
    case NETD_OP_WIFI_FORGET: {
        const netd_wifi_join_t *j = BODY(netd_wifi_join_t);
        r.status = j ? wifi_forget(j) : -EINVAL;
        break;
    }
    case NETD_OP_WIFI_SAVED:
        r.count = r.total = wifi_saved((netd_wifi_saved_t *) out,
                                       room / sizeof(netd_wifi_saved_t));
        r.length = r.count * (uint32_t) sizeof(netd_wifi_saved_t);
        break;
    default:
        r.status = -EOPNOTSUPP;
    }
    return r;
}

/* One message of the client: 0 to keep it, -1 to drop it */
static int serve(uint32_t slot) {
    mx_handle_t channel = clients[slot].channel;
    mx_handle_t received[1];
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(channel, message, sizeof(message), received, 1,
                                     &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT)
        return 0;
    if(st != MX_OK) {
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        return -1;
    }
    mx_handle_t handle_in = handles ? received[0] : MX_HANDLE_INVALID;
    int taken = 0, result = 0;
    netd_header_t h;
    if(bytes < sizeof(h)) {
        result = -1;
    } else {
        memcpy(&h, message, sizeof(h));
        uint8_t *out = reply_buffer + sizeof(netd_header_t);
        uint32_t room = (uint32_t) (sizeof(reply_buffer) - sizeof(netd_header_t));
        memset(out, 0, room);
        result_t r;
        if(h.version != NETD_PROTOCOL_VERSION)
            r = (result_t) {-EPROTONOSUPPORT, 0, 0, 0};
        else
            r = handle(slot, &h, message + sizeof(h), bytes - (uint32_t) sizeof(h), handle_in,
                       &taken, out, room);
        if(r.status != 1 &&
           send_reply(channel, &h, r.status, r.count, r.total, out, r.length) != MX_OK)
            result = -1;
    }
    /* Requests may carry a Wi-Fi passphrase. */
    netd_wipe(message, bytes);
    if(handles && !taken)
        mx_handle_close(handle_in);
    return result;
}

void service_client_ready(uint32_t slot) {
    if(slot >= CLIENTS || clients[slot].channel == MX_HANDLE_INVALID)
        return;
    /* Everything it sent, then whether it left */
    for(int i = 0; i < 16; i++) {
        mx_signals_t pending = 0;
        mx_object_wait_one(clients[slot].channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                           0, &pending);
        if(pending & MX_SIGNAL_READABLE) {
            if(serve(slot) < 0) {
                drop_client(slot);
                return;
            }
            continue;
        }
        if(pending & MX_SIGNAL_PEER_CLOSED)
            drop_client(slot);
        return;
    }
}
