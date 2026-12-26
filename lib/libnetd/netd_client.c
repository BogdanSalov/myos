/*
 * Client side of the netd service: requests over the service channel, the
 * watch channel, and text helpers shared by the network tools.
 */
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <net/netd_client.h>

mx_status_t netd_client_open(netd_client_t *client) {
    if(client == NULL)
        return MX_ERR_INVALID_ARGS;
    client->channel = MX_HANDLE_INVALID;
    client->txid = 0;

    mx_handle_t root = MX_HANDLE_INVALID;
    mx_status_t status = mx_svc_root(&root);
    if(status != MX_OK)
        return status;

    status = mx_svc_connect(root, MX_NETD_SERVICE, &client->channel);
    if(status != MX_OK)
        client->channel = MX_HANDLE_INVALID;
    return status;
}

void netd_client_close(netd_client_t *client) {
    if(client == NULL)
        return;
    if(client->channel != MX_HANDLE_INVALID)
        mx_handle_close(client->channel);
    client->channel = MX_HANDLE_INVALID;
}

static void wipe(void *data, size_t size) {
    volatile uint8_t *p = data;
    while(size--)
        *p++ = 0;
}

static int set_name(netd_header_t *h, const char *name, uint32_t ifindex) {
    h->ifindex = ifindex;
    if(name == NULL)
        return 0;
    size_t length = strlen(name);
    if(length == 0 || length >= IFNAMSIZ)
        return -1;
    memcpy(h->ifname, name, length + 1);
    return 0;
}

mx_status_t netd_client_request(netd_client_t *client, uint16_t op,
                                const char *name, uint32_t ifindex,
                                const void *body, size_t body_len,
                                mx_handle_t handle, netd_header_t *reply,
                                void *out, size_t out_size, size_t *out_len) {
    /* One call at a time per process (the clients are single threaded) */
    static uint8_t buffer[NETD_MSG_MAX];
    if(out_len)
        *out_len = 0;
    if(client == NULL || client->channel == MX_HANDLE_INVALID ||
       body_len > NETD_MSG_MAX - sizeof(netd_header_t) || (body_len && body == NULL))
        return MX_ERR_INVALID_ARGS;

    netd_header_t *h = (netd_header_t *) buffer;
    memset(h, 0, sizeof(*h));
    h->version = NETD_PROTOCOL_VERSION;
    h->op = op;
    h->txid = ++client->txid;
    if(set_name(h, name, ifindex) < 0)
        return MX_ERR_INVALID_ARGS;
    if(body_len)
        memcpy(buffer + sizeof(*h), body, body_len);
    uint32_t txid = h->txid;
    mx_status_t status = mx_channel_write(client->channel, buffer,
                                          (uint32_t) (sizeof(*h) + body_len),
                                          handle != MX_HANDLE_INVALID ? &handle : NULL,
                                          handle != MX_HANDLE_INVALID ? 1 : 0);
    /* Requests may carry a Wi-Fi passphrase. */
    wipe(buffer, sizeof(*h) + body_len);
    if(status != MX_OK)
        return status;

    for(;;) {
        uint32_t bytes = 0, handles = 0;
        mx_handle_t received[1];
        status = mx_channel_read_wait(client->channel, buffer, sizeof(buffer),
                                      received, 1, MX_TIME_INFINITE, &bytes, &handles);
        if(status != MX_OK)
            return status;
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        if(bytes < sizeof(netd_header_t))
            return MX_ERR_IO;
        h = (netd_header_t *) buffer;
        if(h->txid != txid)
            continue;           /* the answer to a call given up before */
        if(h->version != NETD_PROTOCOL_VERSION || h->op != op)
            return MX_ERR_IO;
        if(reply)
            *reply = *h;
        if(h->status < 0)
            return (mx_status_t) h->status;
        size_t length = bytes - sizeof(*h);
        if(length > out_size)
            length = out_size;
        if(length && out)
            memcpy(out, buffer + sizeof(*h), length);
        if(out_len)
            *out_len = length;
        return MX_OK;
    }
}

/* A request with no interface and a reply of one fixed-size structure */
static mx_status_t call_fixed(netd_client_t *client, uint16_t op, const char *name,
                              uint32_t ifindex, const void *body, size_t body_len,
                              void *out, size_t out_size) {
    size_t got = 0;
    mx_status_t status = netd_client_request(client, op, name, ifindex, body, body_len,
                                             MX_HANDLE_INVALID, NULL, out, out_size, &got);
    if(status == MX_OK && out_size && got != out_size)
        return MX_ERR_IO;
    return status;
}

/* A reply of count entries of size each */
static mx_status_t call_list(netd_client_t *client, uint16_t op, const void *body,
                             size_t body_len, void *out, size_t size, uint32_t capacity,
                             uint32_t *count, uint32_t *total) {
    netd_header_t reply;
    size_t got = 0;
    if(count == NULL || (capacity && out == NULL))
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    mx_status_t status = netd_client_request(client, op, NULL, 0, body, body_len,
                                             MX_HANDLE_INVALID, &reply, out,
                                             (size_t) capacity * size, &got);
    if(status != MX_OK)
        return status;
    if(total)
        *total = reply.total;
    *count = (uint32_t) (got / size);
    if(reply.count > *count)
        return MX_ERR_BUFFER_TOO_SMALL;
    return MX_OK;
}

static int name_ok(const char *name, uint32_t ifindex) {
    return name != NULL || ifindex != 0;
}

mx_status_t netd_client_get_interfaces(netd_client_t *client, netd_interface_t *interfaces,
                                       uint32_t capacity, uint32_t *count) {
    return call_list(client, NETD_OP_GET_INTERFACES, NULL, 0, interfaces,
                     sizeof(*interfaces), capacity, count, NULL);
}

mx_status_t netd_client_get_interface(netd_client_t *client, const char *name,
                                      uint32_t ifindex, netd_interface_t *interface) {
    if(interface == NULL || !name_ok(name, ifindex))
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_GET_INTERFACE, name, ifindex, NULL, 0,
                      interface, sizeof(*interface));
}

static mx_status_t set_value(netd_client_t *client, uint16_t op, const char *name,
                             uint32_t ifindex, uint32_t value) {
    if(!name_ok(name, ifindex))
        return MX_ERR_INVALID_ARGS;
    netd_value_t v = {value, 0};
    return call_fixed(client, op, name, ifindex, &v, sizeof(v), NULL, 0);
}

mx_status_t netd_client_set_up(netd_client_t *client, const char *name,
                               uint32_t ifindex, int up) {
    return set_value(client, NETD_OP_SET_UP, name, ifindex, up ? 1U : 0U);
}

mx_status_t netd_client_set_mtu(netd_client_t *client, const char *name,
                                uint32_t ifindex, uint32_t mtu) {
    return set_value(client, NETD_OP_SET_MTU, name, ifindex, mtu);
}

mx_status_t netd_client_set_config(netd_client_t *client, const char *name,
                                   uint32_t ifindex, const netd_if_config_t *config) {
    if(config == NULL || !name_ok(name, ifindex))
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_SET_CONFIG, name, ifindex, config, sizeof(*config),
                      NULL, 0);
}

mx_status_t netd_client_get_lease(netd_client_t *client, const char *name,
                                  uint32_t ifindex, netd_dhcp_lease_t *lease) {
    if(lease == NULL || !name_ok(name, ifindex))
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_GET_LEASE, name, ifindex, NULL, 0, lease, sizeof(*lease));
}

mx_status_t netd_client_get_routes(netd_client_t *client, netd_route_t *routes,
                                   uint32_t capacity, uint32_t *count) {
    return call_list(client, NETD_OP_GET_ROUTES, NULL, 0, routes, sizeof(*routes),
                     capacity, count, NULL);
}

mx_status_t netd_client_route(netd_client_t *client, const char *name, uint32_t ifindex,
                              const netd_route_t *route, int add) {
    if(route == NULL)
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, add ? NETD_OP_ROUTE_ADD : NETD_OP_ROUTE_DELETE, name, ifindex,
                      route, sizeof(*route), NULL, 0);
}

static mx_status_t call_range(netd_client_t *client, uint16_t op, uint32_t first, void *out,
                              size_t size, uint32_t capacity, uint32_t *count, uint32_t *total) {
    netd_range_t range = {first, capacity < NETD_RANGE_MAX ? capacity : NETD_RANGE_MAX};
    return call_list(client, op, &range, sizeof(range), out, size, capacity, count, total);
}

mx_status_t netd_client_get_sockets(netd_client_t *client, uint32_t first, netd_socket_t *sockets,
                                    uint32_t capacity, uint32_t *count, uint32_t *total) {
    return call_range(client, NETD_OP_GET_SOCKETS, first, sockets, sizeof(*sockets), capacity,
                      count, total);
}

mx_status_t netd_client_get_neighbors(netd_client_t *client, uint32_t first, netd_neighbor_t *neighbors,
                                      uint32_t capacity, uint32_t *count, uint32_t *total) {
    return call_range(client, NETD_OP_GET_NEIGHBORS, first, neighbors, sizeof(*neighbors), capacity,
                      count, total);
}

mx_status_t netd_client_get_stats(netd_client_t *client, net_stats_t *stats) {
    if(stats == NULL)
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_GET_STATS, NULL, 0, NULL, 0, stats, sizeof(*stats));
}

mx_status_t netd_client_get_dns(netd_client_t *client, netd_dns_config_t *config) {
    if(config == NULL)
        return MX_ERR_INVALID_ARGS;
    mx_status_t status = call_fixed(client, NETD_OP_GET_DNS, NULL, 0, NULL, 0,
                                    config, sizeof(*config));
    if(status == MX_OK && config->count > NETD_MAX_DNS_SERVERS)
        return MX_ERR_IO;
    return status;
}

mx_status_t netd_client_set_dns(netd_client_t *client, const netd_dns_config_t *config) {
    if(config == NULL || config->count > NETD_MAX_DNS_SERVERS)
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_SET_DNS, NULL, 0, config, sizeof(*config), NULL, 0);
}

mx_status_t netd_client_resolve(netd_client_t *client, const char *name, uint32_t family,
                                const netd_addr_t *server, netd_resolve_result_t *result) {
    if(name == NULL || result == NULL)
        return MX_ERR_INVALID_ARGS;
    size_t length = strlen(name);
    if(length == 0 || length >= NETD_DNS_NAME_MAX)
        return MX_ERR_INVALID_ARGS;
    netd_resolve_t request;
    memset(&request, 0, sizeof(request));
    request.family = family;
    if(server)
        request.server = *server;
    memcpy(request.name, name, length + 1);
    mx_status_t status = call_fixed(client, NETD_OP_RESOLVE, NULL, 0, &request,
                                    sizeof(request), result, sizeof(*result));
    if(status == MX_OK && result->count > NETD_DNS_MAX_ADDRESSES)
        return MX_ERR_IO;
    return status;
}

mx_status_t netd_client_resolve_ipv4(netd_client_t *client, const char *name,
                                     uint32_t *address) {
    netd_addr_t literal;
    if(name == NULL || address == NULL)
        return MX_ERR_INVALID_ARGS;
    if(netd_addr_parse(name, &literal) == 0 && literal.family == NETD_AF_INET &&
       strchr(name, '/') == NULL) {
        *address = netd_addr_get_ipv4(&literal);
        return MX_OK;
    }
    netd_resolve_result_t result;
    mx_status_t status = netd_client_resolve(client, name, NETD_AF_INET, NULL, &result);
    if(status != MX_OK)
        return status;
    for(uint32_t i = 0; i < result.count; i++) {
        if(result.addresses[i].family == NETD_AF_INET) {
            *address = netd_addr_get_ipv4(&result.addresses[i]);
            return MX_OK;
        }
    }
    return MX_ERR_NOT_FOUND;
}

mx_status_t netd_client_watch(netd_client_t *client, uint32_t events, mx_handle_t *out) {
    if(out == NULL)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    mx_handle_t mine, theirs;
    mx_status_t status = mx_channel_create(0, &mine, &theirs);
    if(status != MX_OK)
        return status;
    netd_value_t v = {events, 0};
    status = netd_client_request(client, NETD_OP_WATCH, NULL, 0, &v, sizeof(v), theirs,
                                 NULL, NULL, 0, NULL);
    if(status != MX_OK) {
        mx_handle_close(mine);
        return status;
    }
    *out = mine;
    return MX_OK;
}

mx_status_t netd_watch_read(mx_handle_t watch, mx_duration_t timeout, netd_event_t *event) {
    if(event == NULL)
        return MX_ERR_INVALID_ARGS;
    for(;;) {
        uint32_t bytes = 0, handles = 0;
        mx_status_t status = mx_channel_read_wait(watch, event, sizeof(*event), NULL, 0,
                                                  timeout, &bytes, &handles);
        if(status != MX_OK)
            return status;
        if(bytes == sizeof(*event) && event->version == NETD_PROTOCOL_VERSION)
            return MX_OK;
    }
}

mx_status_t netd_client_wifi_scan(netd_client_t *client, const wifi_scan_request_t *request) {
    if(request == NULL)
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_WIFI_SCAN, NULL, 0, request, sizeof(*request), NULL, 0);
}

mx_status_t netd_client_wifi_results(netd_client_t *client, uint32_t first,
                                     wifi_scan_result_t *results, uint32_t capacity,
                                     uint32_t *count, uint32_t *total) {
    netd_value_t v = {first, 0};
    mx_status_t status = call_list(client, NETD_OP_WIFI_RESULTS, &v, sizeof(v), results,
                                   sizeof(*results), capacity, count, total);
    /* A short page is normal here: ask again from first + count */
    return status == MX_ERR_BUFFER_TOO_SMALL ? MX_OK : status;
}

mx_status_t netd_client_wifi_state(netd_client_t *client, uint32_t flags,
                                   netd_wifi_state_t *state) {
    if(state == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_value_t v = {flags, 0};
    mx_status_t status = call_fixed(client, NETD_OP_WIFI_STATE, NULL, 0, &v, sizeof(v),
                                    state, sizeof(*state));
    if(status == MX_OK && (state->count > NETD_MAX_WIFI_NETWORKS ||
                           state->current_ssid_length > WIFI_SCAN_MAX_SSID_LEN))
        return MX_ERR_IO;
    return status;
}

static mx_status_t wifi_join_request(netd_client_t *client, uint16_t op,
                                     const uint8_t *ssid, size_t ssid_length,
                                     const char *passphrase, uint32_t flags) {
    size_t pass_length = passphrase ? strlen(passphrase) : 0;
    if(ssid == NULL || ssid_length == 0 || ssid_length > WIFI_SCAN_MAX_SSID_LEN ||
       pass_length > WIFI_CONNECT_PASSPHRASE_MAX || flags > 0xFFU)
        return MX_ERR_INVALID_ARGS;
    netd_wifi_join_t join;
    memset(&join, 0, sizeof(join));
    join.ssid_length = (uint8_t) ssid_length;
    memcpy(join.ssid, ssid, ssid_length);
    join.passphrase_length = (uint8_t) pass_length;
    if(pass_length)
        memcpy(join.passphrase, passphrase, pass_length);
    join.flags = (uint8_t) flags;
    mx_status_t status = call_fixed(client, op, NULL, 0, &join, sizeof(join), NULL, 0);
    /* Do not leave the passphrase on the stack. */
    wipe(&join, sizeof(join));
    return status;
}

mx_status_t netd_client_wifi_join(netd_client_t *client, const uint8_t *ssid,
                                  size_t ssid_length, const char *passphrase, uint32_t flags) {
    return wifi_join_request(client, NETD_OP_WIFI_JOIN, ssid, ssid_length, passphrase, flags);
}

mx_status_t netd_client_wifi_connect_bss(netd_client_t *client,
                                         const wifi_connect_request_t *request) {
    if(request == NULL)
        return MX_ERR_INVALID_ARGS;
    return call_fixed(client, NETD_OP_WIFI_CONNECT_BSS, NULL, 0, request, sizeof(*request),
                      NULL, 0);
}

mx_status_t netd_client_wifi_disconnect(netd_client_t *client) {
    return call_fixed(client, NETD_OP_WIFI_DISCONNECT, NULL, 0, NULL, 0, NULL, 0);
}

mx_status_t netd_client_wifi_forget(netd_client_t *client, const uint8_t *ssid,
                                    size_t ssid_length) {
    return wifi_join_request(client, NETD_OP_WIFI_FORGET, ssid, ssid_length, NULL, 0);
}

mx_status_t netd_client_wifi_saved(netd_client_t *client, netd_wifi_saved_t *saved,
                                   uint32_t capacity, uint32_t *count) {
    return call_list(client, NETD_OP_WIFI_SAVED, NULL, 0, saved, sizeof(*saved),
                     capacity, count, NULL);
}

/* ------------------------------------------------------------------------ */
/* Addresses                                                                */
/* ------------------------------------------------------------------------ */

void netd_addr_ipv4(netd_addr_t *addr, uint32_t ipv4, unsigned prefix_len) {
    memset(addr, 0, sizeof(*addr));
    addr->family = NETD_AF_INET;
    addr->prefix_len = (uint8_t) (prefix_len > 32 ? 32 : prefix_len);
    memcpy(addr->bytes, &ipv4, 4);
}

uint32_t netd_addr_get_ipv4(const netd_addr_t *addr) {
    uint32_t v = 0;
    if(addr && addr->family == NETD_AF_INET)
        memcpy(&v, addr->bytes, 4);
    return v;
}

uint32_t netd_prefix_mask(unsigned prefix_len) {
    uint32_t host = prefix_len == 0 ? 0 : prefix_len >= 32 ? 0xFFFFFFFFU :
                    0xFFFFFFFFU << (32 - prefix_len);
    return ((host & 0xFF) << 24) | ((host & 0xFF00) << 8) |
           ((host >> 8) & 0xFF00) | (host >> 24);
}

int netd_mask_prefix(uint32_t mask) {
    uint32_t host = ((mask & 0xFF) << 24) | ((mask & 0xFF00) << 8) |
                    ((mask >> 8) & 0xFF00) | (mask >> 24);
    int n = 0;
    while(n < 32 && (host & (0x80000000U >> n)))
        n++;
    return netd_prefix_mask((unsigned) n) == mask ? n : -1;
}

const char *netd_addr_format(const netd_addr_t *addr, int with_prefix, char *out, size_t size) {
    char text[64];
    size_t n = 0;
    if(size == 0)
        return out;
    if(addr == NULL || (addr->family != NETD_AF_INET && addr->family != NETD_AF_INET6)) {
        snprintf(out, size, "-");
        return out;
    }
    if(addr->family == NETD_AF_INET) {
        const uint8_t *b = addr->bytes;
        n = (size_t) snprintf(text, sizeof(text), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    } else {
        /* RFC 5952: lower case, the longest run (>= 2) of zero groups as "::" */
        uint16_t g[8];
        for(int i = 0; i < 8; i++)
            g[i] = (uint16_t) (addr->bytes[2 * i] << 8 | addr->bytes[2 * i + 1]);
        int best = -1, best_len = 0;
        for(int i = 0; i < 8;) {
            int j = i;
            while(j < 8 && g[j] == 0)
                j++;
            if(j - i > best_len && j - i >= 2) {
                best = i;
                best_len = j - i;
            }
            i = j > i ? j : i + 1;
        }
        for(int i = 0; i < 8; i++) {
            if(i == best) {
                n += (size_t) snprintf(text + n, sizeof(text) - n, "::");
                i += best_len - 1;
                continue;
            }
            n += (size_t) snprintf(text + n, sizeof(text) - n, "%s%x",
                                   (i && i != best + best_len) ? ":" : "", g[i]);
        }
    }
    if(with_prefix)
        snprintf(text + n, sizeof(text) - n, "/%u", addr->prefix_len);
    snprintf(out, size, "%s", text);
    return out;
}

static int parse_ipv4(const char *s, const char *end, uint8_t out[4]) {
    for(int part = 0; part < 4; part++) {
        unsigned v = 0;
        int digits = 0;
        while(s < end && *s >= '0' && *s <= '9' && digits < 4) {
            v = v * 10 + (unsigned) (*s++ - '0');
            digits++;
        }
        if(digits == 0 || v > 255)
            return -1;
        out[part] = (uint8_t) v;
        if(part < 3 && (s >= end || *s++ != '.'))
            return -1;
    }
    return s == end ? 0 : -1;
}

static int hex_digit(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_ipv6(const char *s, const char *end, uint8_t out[16]) {
    uint16_t g[8];
    int count = 0, gap = -1;
    if(s + 1 < end && s[0] == ':' && s[1] == ':') {
        gap = 0;
        s += 2;
    } else if(s < end && *s == ':') {
        return -1;
    }
    while(s < end && count < 8) {
        const char *start = s;
        unsigned v = 0;
        int digits = 0;
        while(s < end && hex_digit(*s) >= 0 && digits < 5) {
            v = v * 16 + (unsigned) hex_digit(*s++);
            digits++;
        }
        if(s < end && *s == '.' && count <= 6) {
            /* An IPv4 tail: two groups */
            uint8_t b[4];
            if(parse_ipv4(start, end, b) < 0)
                return -1;
            g[count++] = (uint16_t) (b[0] << 8 | b[1]);
            g[count++] = (uint16_t) (b[2] << 8 | b[3]);
            s = end;
            break;
        }
        if(digits == 0 || digits > 4)
            return -1;
        g[count++] = (uint16_t) v;
        if(s == end)
            break;
        if(*s++ != ':')
            return -1;
        if(s < end && *s == ':') {
            if(gap >= 0)
                return -1;
            gap = count;
            s++;
        } else if(s == end) {
            return -1;
        }
    }
    if(s != end || (gap < 0 && count != 8) || (gap >= 0 && count > 7))
        return -1;
    uint16_t full[8] = {0};
    if(gap < 0) {
        memcpy(full, g, sizeof(full));
    } else {
        for(int i = 0; i < gap; i++)
            full[i] = g[i];
        for(int i = gap; i < count; i++)
            full[8 - (count - i)] = g[i];
    }
    for(int i = 0; i < 8; i++) {
        out[2 * i] = (uint8_t) (full[i] >> 8);
        out[2 * i + 1] = (uint8_t) full[i];
    }
    return 0;
}

int netd_addr_parse(const char *text, netd_addr_t *out) {
    if(text == NULL || out == NULL)
        return -1;
    memset(out, 0, sizeof(*out));
    const char *slash = strchr(text, '/');
    const char *end = slash ? slash : text + strlen(text);
    unsigned max;
    int colon = 0;
    for(const char *p = text; p < end; p++)
        colon |= *p == ':';
    if(colon) {
        if(parse_ipv6(text, end, out->bytes) < 0)
            return -1;
        out->family = NETD_AF_INET6;
        max = 128;
    } else {
        if(parse_ipv4(text, end, out->bytes) < 0)
            return -1;
        out->family = NETD_AF_INET;
        max = 32;
    }
    out->prefix_len = (uint8_t) max;
    if(slash) {
        unsigned v = 0;
        const char *p = slash + 1;
        if(*p == 0)
            return -1;
        for(; *p; p++) {
            if(*p < '0' || *p > '9' || (v = v * 10 + (unsigned) (*p - '0')) > max)
                return -1;
        }
        out->prefix_len = (uint8_t) v;
    }
    return 0;
}

uint32_t netd_interface_ipv4(const netd_interface_t *interface, uint32_t *netmask) {
    for(uint32_t i = 0; interface && i < interface->address_count && i < NETD_MAX_ADDRESSES; i++) {
        const netd_addr_t *a = &interface->addresses[i];
        if(a->family == NETD_AF_INET) {
            if(netmask)
                *netmask = netd_prefix_mask(a->prefix_len);
            return netd_addr_get_ipv4(a);
        }
    }
    if(netmask)
        *netmask = 0;
    return 0;
}

const char *netd_tcp_state_text(uint32_t state) {
    static const char *const names[] = {
        "?", "ESTABLISHED", "SYN-SENT", "SYN-RECV", "FIN-WAIT-1", "FIN-WAIT-2", "TIME-WAIT",
        "CLOSED", "CLOSE-WAIT", "LAST-ACK", "LISTEN", "CLOSING",
    };
    return names[state <= NETD_TCP_CLOSING ? state : 0];
}

const char *netd_neighbor_state_text(uint32_t state) {
    static const char *const names[] = {"?", "INCOMPLETE", "REACHABLE", "STALE", "FAILED"};
    return names[state <= NETD_NEIGHBOR_FAILED ? state : 0];
}

const char *netd_mode_text(uint32_t mode) {
    switch(mode) {
    case NETD_MODE_MANUAL:   return "manual";
    case NETD_MODE_DHCP:     return "dhcp";
    case NETD_MODE_DISABLED: return "disabled";
    default:                 return "?";
    }
}

const char *netd_dhcp_state_text(uint32_t state) {
    switch(state) {
    case NETD_DHCP_OFF:        return "off";
    case NETD_DHCP_WAIT_LINK:  return "waiting for link";
    case NETD_DHCP_SELECTING:  return "discovering";
    case NETD_DHCP_REQUESTING: return "requesting";
    case NETD_DHCP_BOUND:      return "bound";
    case NETD_DHCP_RENEWING:   return "renewing";
    default:                   return "?";
    }
}

const char *netd_wifi_security_text(uint8_t security) {
    if(security == 0)
        return "Open";
    if(security & WIFI_SECURITY_UNKNOWN)
        return "Protected (unknown)";
    if((security & (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3)) ==
       (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3))
        return "WPA2/WPA3";
    if(security & WIFI_SECURITY_WPA3)
        return "WPA3";
    if(security & WIFI_SECURITY_WPA2)
        return "WPA2";
    if(security & WIFI_SECURITY_WPA)
        return "WPA";
    if(security & WIFI_SECURITY_WEP)
        return "WEP";
    return "Protected";
}

const char *netd_wifi_state_text(uint32_t state) {
    switch(state) {
    case WIFI_CONNECT_IDLE:           return "Disconnected";
    case WIFI_CONNECT_AUTHENTICATING: return "Authenticating";
    case WIFI_CONNECT_ASSOCIATING:    return "Associating";
    case WIFI_CONNECT_WPA2:           return "Negotiating WPA2";
    case WIFI_CONNECT_CONNECTED:      return "Connected";
    case WIFI_CONNECT_FAILED:         return "Connection failed";
    default:                          return "Unknown state";
    }
}

const char *netd_wifi_failure_text(const wifi_connect_status_t *status) {
    if(status == NULL)
        return "Connection failed";
    switch(status->failed_stage) {
    case WIFI_CONNECT_AUTHENTICATING:
        return status->error == -ETIMEDOUT ?
               "The access point did not answer authentication" :
               "Authentication failed";
    case WIFI_CONNECT_ASSOCIATING:
        return status->error == -EINVAL ?
               "Invalid association response from the access point" :
               "Association failed";
    case WIFI_CONNECT_WPA2:
        if(status->error == -ETIMEDOUT)
            return "WPA2 handshake timed out: check the password";
        if(status->error == -ECONNRESET)
            return "The access point ended the handshake: check the password";
        return "WPA2 handshake failed";
    case WIFI_CONNECT_CONNECTED:
        return "The connection to the access point was lost";
    case WIFI_CONNECT_IDLE:
        if(status->error == -ENOENT)
            return "The network is out of range";
        /* fall through */
    default:
        return "Connection failed";
    }
}

int netd_wifi_signal_level(int8_t rssi_dbm) {
    if(rssi_dbm >= 0)
        return 0;     /* not measured */
    if(rssi_dbm >= -55)
        return 4;
    if(rssi_dbm >= -67)
        return 3;
    if(rssi_dbm >= -75)
        return 2;
    if(rssi_dbm >= -85)
        return 1;
    return 0;
}

void netd_wifi_ssid_text(const uint8_t *ssid, size_t length, char *out, size_t size) {
    size_t n = 0;
    if(size == 0)
        return;
    for(size_t i = 0; i < length && n + 1 < size;) {
        uint8_t c = ssid[i];
        size_t seq = c < 0x80 ? 1 : c >= 0xF0 && c < 0xF5 ? 4 :
                     c >= 0xE0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
        int ok = seq != 0 && i + seq <= length && (seq > 1 || c >= 32) && c != 127;
        for(size_t j = 1; ok && j < seq; j++)
            ok = (ssid[i + j] & 0xC0) == 0x80;
        if(!ok || n + seq >= size) {
            out[n++] = '?';
            i++;
            continue;
        }
        memcpy(out + n, ssid + i, seq);
        n += seq;
        i += seq;
    }
    out[n] = 0;
}
