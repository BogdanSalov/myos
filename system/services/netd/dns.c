/*
 * Resolver owned by netd: the server list (/config/netd/dns.cfg, SET_DNS,
 * DHCP), asynchronous A/AAAA queries and a cache.
 *
 * A query is a small state machine in netd's event loop: its UDP socket is a
 * handle in the wait set, timeouts are deadlines. Each phase (A, then AAAA
 * when both families are asked for) tries every server, two sends each.
 * NXDOMAIN ends the query; SERVFAIL and REFUSED go to the next server.
 * Clients asking for a name that is being looked up already wait for the same
 * query; the answer is cached for its TTL (negative ones for 30 s).
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "netd.h"

#define DNS_PORT 53
#define DNS_PACKET_MAX 1500
#define DNS_QUERIES 8U
#define DNS_WAITERS 6U
#define DNS_CACHE 32U
#define DNS_TIMEOUT MX_SEC(2)
#define DNS_SENDS 2
#define DNS_TTL_MIN 5U
#define DNS_TTL_MAX 3600U
#define DNS_NEGATIVE_TTL 30U

#define TYPE_A    1
#define TYPE_AAAA 28

typedef struct {
    uint32_t client, txid;
} waiter_t;

typedef struct {
    int used;
    char name[NETD_DNS_NAME_MAX];
    uint32_t family;
    int shared;                     /* configured servers: cacheable, joinable */
    uint32_t servers[NETD_MAX_DNS_SERVERS];
    int server_count, server, sends;
    uint16_t qtypes[2];
    int phases, phase;
    int fd;
    mx_handle_t handle;
    uint16_t id;
    mx_time_t deadline;
    int nxdomain, answered;
    uint32_t ttl;
    netd_resolve_result_t result;
    waiter_t waiters[DNS_WAITERS];
    uint32_t nwaiters;
} query_t;

typedef struct {
    int used;
    char name[NETD_DNS_NAME_MAX];
    uint32_t family;
    int status;
    mx_time_t expires;
    netd_resolve_result_t result;
} cache_t;

static netd_dns_config_t config;
static query_t queries[DNS_QUERIES];
static cache_t cache[DNS_CACHE];

/* ------------------------------------------------------------------------ */
/* Servers                                                                  */
/* ------------------------------------------------------------------------ */

static void parse_config(const char *text, netd_dns_config_t *out) {
    memset(out, 0, sizeof(*out));
    char line[160];
    while(*text && out->count < NETD_MAX_DNS_SERVERS) {
        const char *eol = strchr(text, '\n');
        size_t n = eol ? (size_t) (eol - text) : strlen(text);
        size_t copy = n < sizeof(line) - 1 ? n : sizeof(line) - 1;
        memcpy(line, text, copy);
        line[copy] = 0;
        text += n + (text[n] == '\n');
        char *p = line;
        while(*p == ' ' || *p == '\t')
            p++;
        if(strncmp(p, "nameserver", 10) != 0 || (p[10] != ' ' && p[10] != '\t'))
            continue;
        p += 10;
        while(*p == ' ' || *p == '\t')
            p++;
        char *end = p;
        while(*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '#')
            end++;
        *end = 0;
        netd_addr_t a;
        if(netd_addr_parse(p, &a) == 0 && strchr(p, '/') == NULL)
            out->servers[out->count++] = a;
    }
}

void dns_init(void) {
    char text[1024];
    if(store_read(NETD_DNS_FILE_PATH, text, sizeof(text)) >= 0)
        parse_config(text, &config);
    config.source = NETD_DNS_FILE;
}

void dns_get(netd_dns_config_t *out) {
    *out = config;
}

static void flush_cache(void) {
    memset(cache, 0, sizeof(cache));
}

int dns_set(const netd_dns_config_t *in, uint32_t source) {
    if(in->count > NETD_MAX_DNS_SERVERS)
        return -EINVAL;
    netd_dns_config_t next;
    memset(&next, 0, sizeof(next));
    char buffer[256];
    size_t used = (size_t) snprintf(buffer, sizeof(buffer), "# managed by netd%s\n",
                                    source == NETD_DNS_DHCP ? " (DHCP)" : "");
    for(uint32_t i = 0; i < in->count; i++) {
        const netd_addr_t *a = &in->servers[i];
        char text[64];
        if(a->family != NETD_AF_INET && a->family != NETD_AF_INET6)
            return -EINVAL;
        next.servers[next.count] = *a;
        next.servers[next.count].prefix_len = a->family == NETD_AF_INET ? 32 : 128;
        next.servers[next.count].flags = 0;
        next.count++;
        int n = snprintf(buffer + used, sizeof(buffer) - used, "nameserver %s\n",
                         netd_addr_format(a, 0, text, sizeof(text)));
        if(n < 0 || (size_t) n >= sizeof(buffer) - used)
            return -ENOSPC;
        used += (size_t) n;
    }
    next.source = source;
    int changed = memcmp(&next, &config, sizeof(next)) != 0;
    int e = store_write(NETD_DNS_FILE_PATH, buffer, used, 0);
    if(e < 0 && source != NETD_DNS_DHCP)
        return e;
    config = next;
    if(changed) {
        flush_cache();
        service_notify(NETD_EVENT_DNS, 0);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Packets                                                                  */
/* ------------------------------------------------------------------------ */

static int encode_query(uint8_t *packet, size_t capacity, uint16_t id, const char *name,
                        uint16_t qtype) {
    memset(packet, 0, 12);
    packet[0] = (uint8_t) (id >> 8);
    packet[1] = (uint8_t) id;
    packet[2] = 0x01;           /* recursion desired */
    packet[5] = 1;              /* one question */
    size_t p = 12;
    const char *label = name;
    while(*label) {
        const char *dot = strchr(label, '.');
        size_t length = dot ? (size_t) (dot - label) : strlen(label);
        if(length == 0 || length > 63 || p + length + 6 > capacity)
            return -1;
        packet[p++] = (uint8_t) length;
        memcpy(packet + p, label, length);
        p += length;
        if(!dot)
            break;
        label = dot + 1;
    }
    packet[p++] = 0;
    packet[p++] = (uint8_t) (qtype >> 8);
    packet[p++] = (uint8_t) qtype;
    packet[p++] = 0;
    packet[p++] = 1;            /* IN */
    return (int) p;
}

static int skip_name(const uint8_t *packet, size_t length, size_t *offset) {
    size_t p = *offset;
    while(p < length) {
        uint8_t size = packet[p];
        if(size == 0) {
            *offset = p + 1;
            return 0;
        }
        if((size & 0xc0) == 0xc0) {
            if(p + 1 >= length)
                return -1;
            *offset = p + 2;
            return 0;
        }
        if(size & 0xc0 || p + 1U + size > length)
            return -1;
        p += 1U + size;
    }
    return -1;
}

static uint16_t be16(const uint8_t *p) {
    return (uint16_t) (p[0] << 8 | p[1]);
}

/* rcode of the answer (0 ok, 3 NXDOMAIN...), its addresses into q; -1 if not ours */
static int parse_answer(query_t *q, const uint8_t *packet, size_t length) {
    if(length < 12 || be16(packet) != q->id || !(packet[2] & 0x80) || (packet[2] & 0x78))
        return -1;
    int rcode = packet[3] & 0x0f;
    if(rcode != 0)
        return rcode;
    uint16_t questions = be16(packet + 4), answers = be16(packet + 6);
    uint16_t qtype = q->qtypes[q->phase];
    size_t offset = 12;
    for(uint16_t i = 0; i < questions; i++) {
        if(skip_name(packet, length, &offset) < 0 || offset + 4 > length)
            return -1;
        offset += 4;
    }
    for(uint16_t i = 0; i < answers; i++) {
        if(skip_name(packet, length, &offset) < 0 || offset + 10 > length)
            return -1;
        uint16_t type = be16(packet + offset), klass = be16(packet + offset + 2);
        uint32_t ttl = (uint32_t) packet[offset + 4] << 24 | (uint32_t) packet[offset + 5] << 16 |
                       (uint32_t) packet[offset + 6] << 8 | packet[offset + 7];
        uint16_t rdlength = be16(packet + offset + 8);
        offset += 10;
        if(offset + rdlength > length)
            return -1;
        netd_resolve_result_t *r = &q->result;
        if(type == qtype && klass == 1 && r->count < NETD_DNS_MAX_ADDRESSES &&
           ((type == TYPE_A && rdlength == 4) || (type == TYPE_AAAA && rdlength == 16))) {
            netd_addr_t *a = &r->addresses[r->count++];
            memset(a, 0, sizeof(*a));
            a->family = type == TYPE_A ? NETD_AF_INET : NETD_AF_INET6;
            a->prefix_len = type == TYPE_A ? 32 : 128;
            memcpy(a->bytes, packet + offset, rdlength);
            if(ttl < q->ttl)
                q->ttl = ttl;
        }
        offset += rdlength;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Queries                                                                  */
/* ------------------------------------------------------------------------ */

static void send_query(query_t *q) {
    uint8_t packet[512];
    static uint16_t counter;
    q->id = (uint16_t) ((uint64_t) netd_now() >> 10 ^ (uint32_t) getpid() * 7919U ^ ++counter * 40503U);
    int length = encode_query(packet, sizeof(packet), q->id, q->name, q->qtypes[q->phase]);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(DNS_PORT);
    to.sin_addr.s_addr = q->servers[q->server];
    if(length > 0)
        (void) sendto(q->fd, packet, (size_t) length, 0, (struct sockaddr *) &to, sizeof(to));
    q->sends++;
    q->deadline = netd_now() + DNS_TIMEOUT;
}

static void cache_put(query_t *q, int status) {
    if(!q->shared)
        return;
    cache_t *slot = NULL;
    mx_time_t now = netd_now();
    for(uint32_t i = 0; i < DNS_CACHE; i++) {
        cache_t *c = &cache[i];
        if(!c->used || c->expires <= now ||
           (c->family == q->family && strcmp(c->name, q->name) == 0)) {
            slot = c;
            break;
        }
        if(slot == NULL || c->expires < slot->expires)
            slot = c;               /* else the one closest to expiring */
    }
    uint32_t ttl = status == 0 && q->result.count ? q->ttl : DNS_NEGATIVE_TTL;
    if(ttl < DNS_TTL_MIN)
        ttl = DNS_TTL_MIN;
    if(ttl > DNS_TTL_MAX)
        ttl = DNS_TTL_MAX;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    memcpy(slot->name, q->name, sizeof(slot->name));
    slot->family = q->family;
    slot->status = status;
    slot->result = q->result;
    slot->result.ttl = ttl;
    slot->expires = now + MX_SEC(ttl);
}

static void finish(query_t *q) {
    int status;
    if(q->result.count)
        status = 0;
    else if(q->nxdomain)
        status = -ENOENT;
    else if(q->answered)
        status = 0;                 /* the name exists, with no address of that family */
    else
        status = -ETIMEDOUT;
    if(q->result.count)
        q->result.ttl = q->ttl;
    if(status != -ETIMEDOUT)
        cache_put(q, status);
    else if(q->shared)
        online_suspect();
    for(uint32_t i = 0; i < q->nwaiters; i++)
        service_reply(q->waiters[i].client, q->waiters[i].txid, NETD_OP_RESOLVE, status,
                      &q->result, sizeof(q->result));
    mx_handle_close(q->handle);
    close(q->fd);
    memset(q, 0, sizeof(*q));
}

/* This phase is over: the next one, or the end */
static void next_phase(query_t *q) {
    if(q->nxdomain || ++q->phase >= q->phases) {
        finish(q);
        return;
    }
    q->server = 0;
    q->sends = 0;
    send_query(q);
}

static void next_server(query_t *q) {
    q->sends = 0;
    if(++q->server >= q->server_count) {
        next_phase(q);
        return;
    }
    send_query(q);
}

void dns_ready(uint32_t index) {
    if(index >= DNS_QUERIES || !queries[index].used)
        return;
    query_t *q = &queries[index];
    for(int i = 0; i < 8 && q->used; i++) {
        uint8_t packet[DNS_PACKET_MAX];
        struct sockaddr_in from;
        socklen_t from_length = sizeof(from);
        long n = recvfrom(q->fd, packet, sizeof(packet), 0, (struct sockaddr *) &from, &from_length);
        if(n <= 0)
            break;
        if(from.sin_addr.s_addr != q->servers[q->server] || from.sin_port != htons(DNS_PORT))
            continue;
        int rcode = parse_answer(q, packet, (size_t) n);
        if(rcode < 0)
            continue;
        if(rcode == 0) {
            q->answered = 1;
            next_phase(q);
        } else if(rcode == 3) {
            q->nxdomain = 1;
            next_phase(q);
        } else {
            next_server(q);         /* SERVFAIL, REFUSED...: another server may know */
        }
    }
}

void dns_timers(mx_time_t now) {
    for(uint32_t i = 0; i < DNS_QUERIES; i++) {
        query_t *q = &queries[i];
        if(!q->used || q->deadline > now)
            continue;
        if(q->sends < DNS_SENDS)
            send_query(q);
        else
            next_server(q);
    }
}

void dns_wait_add(mx_waitset_t *ws, mx_time_t *deadline) {
    for(uint32_t i = 0; i < DNS_QUERIES; i++) {
        query_t *q = &queries[i];
        if(!q->used)
            continue;
        mx_waitset_add(ws, q->handle, MX_SIGNAL_READABLE, NETD_COOKIE(NETD_SRC_DNS, i));
        netd_deadline(deadline, q->deadline);
    }
}

static int normalize(const char *in, char *out) {
    size_t length = 0;
    while(length < NETD_DNS_NAME_MAX && in[length])
        length++;
    if(length == 0 || length >= NETD_DNS_NAME_MAX)
        return length ? -ENAMETOOLONG : -EINVAL;
    memcpy(out, in, length + 1);
    if(out[length - 1] == '.')
        out[--length] = 0;
    if(length == 0 || out[0] == '.')
        return -EINVAL;
    for(size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char) out[i];
        if(c <= 0x20 || c >= 0x7f || c == '/' || c == '\\')
            return -EINVAL;
        if(c >= 'A' && c <= 'Z')
            out[i] = (char) (c - 'A' + 'a');    /* names are case blind: one cache entry */
    }
    return 0;
}

static void add_address(netd_resolve_result_t *r, uint32_t family, const netd_addr_t *a) {
    if((family == NETD_AF_UNSPEC || family == a->family) && r->count < NETD_DNS_MAX_ADDRESSES)
        r->addresses[r->count++] = *a;
}

int dns_resolve(const netd_resolve_t *request, uint32_t client, uint32_t txid,
                netd_resolve_result_t *result) {
    char name[NETD_DNS_NAME_MAX];
    uint32_t family = request->family;
    memset(result, 0, sizeof(*result));
    if(family != NETD_AF_UNSPEC && family != NETD_AF_INET && family != NETD_AF_INET6)
        return -EAFNOSUPPORT;
    if(request->flags & ~NETD_RESOLVE_NO_CACHE)
        return -EINVAL;
    char raw[NETD_DNS_NAME_MAX];
    memcpy(raw, request->name, sizeof(raw));
    raw[sizeof(raw) - 1] = 0;
    netd_addr_t literal;
    if(strchr(raw, '/') == NULL && netd_addr_parse(raw, &literal) == 0) {
        add_address(result, family, &literal);
        return 0;
    }
    int e = normalize(raw, name);
    if(e < 0)
        return e;
    if(strcmp(name, "localhost") == 0) {
        netd_addr_t a;
        netd_addr_ipv4(&a, htonl(INADDR_LOOPBACK), 32);
        add_address(result, family, &a);
        netd_addr_parse("::1", &a);
        add_address(result, family, &a);
        return 0;
    }

    int shared = request->server.family == NETD_AF_UNSPEC;
    mx_time_t now = netd_now();
    if(shared && !(request->flags & NETD_RESOLVE_NO_CACHE)) {
        for(uint32_t i = 0; i < DNS_CACHE; i++) {
            cache_t *c = &cache[i];
            if(c->used && c->expires > now && c->family == family && strcmp(c->name, name) == 0) {
                *result = c->result;
                result->flags = NETD_RESOLVE_CACHED;
                result->ttl = (uint32_t) ((c->expires - now) / MX_SEC(1));
                return c->status;
            }
        }
        for(uint32_t i = 0; i < DNS_QUERIES; i++) {
            query_t *q = &queries[i];
            if(q->used && q->shared && q->family == family && strcmp(q->name, name) == 0 &&
               q->nwaiters < DNS_WAITERS) {
                q->waiters[q->nwaiters++] = (waiter_t) {client, txid};
                return 1;
            }
        }
    }

    query_t *q = NULL;
    for(uint32_t i = 0; i < DNS_QUERIES && q == NULL; i++)
        if(!queries[i].used)
            q = &queries[i];
    if(q == NULL)
        return -EBUSY;
    memset(q, 0, sizeof(*q));
    /* The kernel has no IPv6 yet: only IPv4 servers are asked */
    if(!shared) {
        if(request->server.family != NETD_AF_INET)
            return request->server.family == NETD_AF_INET6 ? -EAFNOSUPPORT : -EINVAL;
        q->servers[q->server_count++] = netd_addr_get_ipv4(&request->server);
    } else {
        for(uint32_t i = 0; i < config.count; i++)
            if(config.servers[i].family == NETD_AF_INET)
                q->servers[q->server_count++] = netd_addr_get_ipv4(&config.servers[i]);
    }
    if(q->server_count == 0)
        return -ENETUNREACH;        /* no DNS server */

    q->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(q->fd < 0)
        return -errno;
    if(fcntl(q->fd, F_SETFL, O_NONBLOCK) < 0 ||
       mx_handle_from_fd(q->fd, MX_RIGHT_WAIT, &q->handle) != MX_OK) {
        int error = errno ? errno : EIO;
        close(q->fd);
        return -error;
    }
    q->used = 1;
    memcpy(q->name, name, sizeof(q->name));
    q->family = family;
    q->shared = shared;
    q->ttl = DNS_TTL_MAX;
    if(family == NETD_AF_INET6) {
        q->qtypes[q->phases++] = TYPE_AAAA;
    } else {
        q->qtypes[q->phases++] = TYPE_A;
        if(family == NETD_AF_UNSPEC)
            q->qtypes[q->phases++] = TYPE_AAAA;
    }
    q->waiters[q->nwaiters++] = (waiter_t) {client, txid};
    send_query(q);
    return 1;
}
