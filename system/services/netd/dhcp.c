/*
 * DHCP client (RFC 2131), one state machine per DHCP interface, driven by
 * netd's event loop: its socket is a handle in the wait set (an fd bridged
 * with mx_handle_from_fd), retransmissions and renewals are deadlines, and
 * carrier changes come as the kernel's link events. No threads, no sleeps.
 *
 *   WAIT_LINK -carrier-> SELECTING -OFFER-> REQUESTING -ACK-> BOUND
 *   BOUND -T1-> RENEWING -ACK-> BOUND;  NAK / expiry -> SELECTING
 *   carrier lost / Wi-Fi network changed: the lease is dropped -> WAIT_LINK
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include "netd.h"

#define DHCP_MAX 8U
#define DHCP_DNS_MAX 3

enum { DHCP_DISCOVER = 1, DHCP_OFFER, DHCP_REQUEST, DHCP_DECLINE, DHCP_ACK, DHCP_NAK };

struct __attribute__((packed)) dhcp_message {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16];
    uint8_t sname[64], file[128];
    uint32_t magic;
    uint8_t options[312];
};

typedef struct {
    int type;
    uint32_t address, netmask, router, server;
    uint32_t dns[DHCP_DNS_MAX];
    int dns_count;
    uint32_t lease_seconds;
} lease_t;

typedef struct {
    int used;
    int iface;                  /* iface.c slot */
    int fd;
    mx_handle_t handle;         /* fd as a handle: READABLE */
    uint8_t mac[6];
    uint32_t state;             /* NETD_DHCP_* */
    uint32_t xid;
    int tries;                  /* of the current request */
    uint16_t attempts;          /* DISCOVERs since the last lease */
    mx_time_t deadline;         /* next send or check */
    mx_time_t t1, expiry;
    lease_t offer, lease;
    int bound;                  /* lease is applied */
} dhcp_t;

static dhcp_t slots[DHCP_MAX];

static dhcp_t *of(const iface_t *f) {
    return f->dhcp >= 0 && f->dhcp < (int) DHCP_MAX && slots[f->dhcp].used ? &slots[f->dhcp] : NULL;
}

static iface_t *iface_of(dhcp_t *d) {
    return iface_by_slot(d->iface);
}

static void set_state(dhcp_t *d, uint32_t state) {
    if(d->state == state)
        return;
    d->state = state;
    iface_t *f = iface_of(d);
    service_notify(NETD_EVENT_DHCP | NETD_EVENT_INTERFACES, f ? f->link.ifindex : 0);
}

static uint32_t new_xid(void) {
    static uint32_t counter;
    return (uint32_t) netd_now() * 2654435761U ^ (uint32_t) getpid() ^ ++counter * 40503U;
}

static int send_message(dhcp_t *d, int type, uint32_t ciaddr, uint32_t requested,
                        uint32_t server) {
    struct dhcp_message m;
    memset(&m, 0, sizeof(m));
    m.op = 1;
    m.htype = 1;
    m.hlen = 6;
    m.xid = d->xid;
    m.flags = htons(0x8000);
    m.ciaddr = ciaddr;
    memcpy(m.chaddr, d->mac, 6);
    m.magic = htonl(0x63825363);

    uint8_t *o = m.options;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t) type;
    if(requested) {
        *o++ = 50; *o++ = 4;
        memcpy(o, &requested, 4); o += 4;
    }
    if(server) {
        *o++ = 54; *o++ = 4;
        memcpy(o, &server, 4); o += 4;
    }
    *o++ = 55; *o++ = 4;
    *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;
    *o++ = 12; *o++ = 4;
    memcpy(o, "myos", 4); o += 4;
    *o++ = 255;

    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(67);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    return sendto(d->fd, &m, sizeof(m), 0, (struct sockaddr *) &to, sizeof(to)) < 0 ? -errno : 0;
}

static int parse(const struct dhcp_message *m, long length, const dhcp_t *d, lease_t *lease) {
    if(length < (long) __builtin_offsetof(struct dhcp_message, options) ||
       m->op != 2 || m->xid != d->xid || memcmp(m->chaddr, d->mac, 6) != 0 ||
       m->magic != htonl(0x63825363))
        return -1;
    memset(lease, 0, sizeof(*lease));
    lease->address = m->yiaddr;
    const uint8_t *o = m->options;
    const uint8_t *end = (const uint8_t *) m + length;
    while(o < end && *o != 255) {
        if(*o == 0) {
            o++;
            continue;
        }
        if(o + 2 > end || o + 2 + o[1] > end)
            return -1;
        int code = o[0], size = o[1];
        const uint8_t *v = o + 2;
        if(code == 53 && size >= 1)
            lease->type = v[0];
        else if(code == 1 && size >= 4)
            memcpy(&lease->netmask, v, 4);
        else if(code == 3 && size >= 4)
            memcpy(&lease->router, v, 4);
        else if(code == 54 && size >= 4)
            memcpy(&lease->server, v, 4);
        else if(code == 51 && size >= 4)
            lease->lease_seconds = (uint32_t) v[0] << 24 | (uint32_t) v[1] << 16 |
                                   (uint32_t) v[2] << 8 | v[3];
        else if(code == 6)
            for(int i = 0; i + 4 <= size && lease->dns_count < DHCP_DNS_MAX; i += 4)
                memcpy(&lease->dns[lease->dns_count++], v + i, 4);
        o += 2 + size;
    }
    return lease->type ? 0 : -1;
}

static const char *ip_text(uint32_t address, char *out) {
    struct in_addr a = {address};
    return inet_ntop(AF_INET, &a, out, INET_ADDRSTRLEN) ? out : "?";
}

/* /config/netd/dhcp.cfg: the lease for programs that read files */
static void write_lease_file(const char *ifname, const lease_t *l) {
    char buffer[512], a[INET_ADDRSTRLEN], b[INET_ADDRSTRLEN];
    int n = snprintf(buffer, sizeof(buffer), "# managed by netd\ninterface %s\naddress %s\nnetmask %s\n",
                     ifname, ip_text(l->address, a), ip_text(l->netmask, b));
    if(l->router)
        n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "router %s\n", ip_text(l->router, a));
    for(int i = 0; i < l->dns_count; i++)
        n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "dns %s\n", ip_text(l->dns[i], a));
    n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "server %s\nlease %u\n",
                  ip_text(l->server, a), l->lease_seconds);
    if(n > 0 && (size_t) n < sizeof(buffer))
        (void) store_write(NETD_DHCP_FILE_PATH, buffer, (size_t) n, 0);
}

static void drop_lease(dhcp_t *d, const char *why) {
    iface_t *f = iface_of(d);
    if(!d->bound)
        return;
    d->bound = 0;
    if(f) {
        iface_apply_lease(f, 0, 0, 0, d->lease.router);
        printf("netd: %s: DHCP lease dropped (%s)\n", f->link.name, why);
    }
}

static void select_now(dhcp_t *d) {
    d->tries = 0;
    d->attempts = 0;
    d->deadline = netd_now();
    set_state(d, NETD_DHCP_SELECTING);
}

static int carrier(dhcp_t *d) {
    iface_t *f = iface_of(d);
    return f && (f->link.flags & IFF_RUNNING);
}

static void bind_lease(dhcp_t *d, const lease_t *l) {
    iface_t *f = iface_of(d);
    if(f == NULL)
        return;
    lease_t lease = *l;
    if(d->state == NETD_DHCP_RENEWING) {
        /* A renewal may leave options out: keep the old ones */
        if(!lease.router)
            lease.router = d->lease.router;
        if(!lease.netmask)
            lease.netmask = d->lease.netmask;
        if(!lease.dns_count) {
            lease.dns_count = d->lease.dns_count;
            memcpy(lease.dns, d->lease.dns, sizeof(lease.dns));
        }
    }
    if(!lease.server)
        lease.server = d->offer.server;
    uint32_t old_router = d->bound ? d->lease.router : 0;
    if(iface_apply_lease(f, lease.address, lease.netmask, lease.router, old_router) < 0) {
        /* Try the whole exchange again a little later */
        d->deadline = netd_now() + MX_SEC(5);
        set_state(d, NETD_DHCP_SELECTING);
        return;
    }
    int renewed = d->bound && d->lease.address == lease.address;
    d->lease = lease;
    d->bound = 1;
    uint32_t seconds = lease.lease_seconds ? lease.lease_seconds : 3600;
    mx_time_t now = netd_now();
    d->t1 = now + MX_SEC(seconds / 2 ? seconds / 2 : 1);
    d->expiry = now + MX_SEC(seconds);
    d->deadline = d->t1;
    d->attempts = 0;
    set_state(d, NETD_DHCP_BOUND);
    write_lease_file(f->link.name, &lease);
    if(lease.dns_count) {
        netd_dns_config_t dns;
        memset(&dns, 0, sizeof(dns));
        for(int i = 0; i < lease.dns_count; i++)
            netd_addr_ipv4(&dns.servers[dns.count++], lease.dns[i], 32);
        (void) dns_set(&dns, NETD_DNS_DHCP);
    }
    if(!renewed) {
        char a[INET_ADDRSTRLEN], r[INET_ADDRSTRLEN];
        printf("netd: %s: %s/%d, router %s, lease %u s\n", f->link.name, ip_text(lease.address, a),
               netd_mask_prefix(lease.netmask), lease.router ? ip_text(lease.router, r) : "none",
               seconds);
    }
    service_notify(NETD_EVENT_DHCP, f->link.ifindex);
}

static void received(dhcp_t *d, const lease_t *l) {
    switch(d->state) {
    case NETD_DHCP_SELECTING:
        if(l->type != DHCP_OFFER || !l->address)
            return;
        d->offer = *l;
        d->tries = 1;
        d->deadline = netd_now() + MX_SEC(4);
        set_state(d, NETD_DHCP_REQUESTING);
        (void) send_message(d, DHCP_REQUEST, 0, l->address, l->server);
        return;
    case NETD_DHCP_REQUESTING:
        if(l->type == DHCP_ACK)
            bind_lease(d, l);
        else if(l->type == DHCP_NAK)
            select_now(d);
        return;
    case NETD_DHCP_RENEWING:
        if(l->type == DHCP_ACK) {
            bind_lease(d, l);
        } else if(l->type == DHCP_NAK) {
            drop_lease(d, "refused");
            select_now(d);
        }
        return;
    }
}

void dhcp_ready(uint32_t index) {
    if(index >= DHCP_MAX || !slots[index].used)
        return;
    dhcp_t *d = &slots[index];
    for(int i = 0; i < 16; i++) {
        struct dhcp_message m;
        long n = recv(d->fd, &m, sizeof(m), 0);
        if(n <= 0)
            break;
        lease_t l;
        if(parse(&m, n, d, &l) == 0)
            received(d, &l);
        if(!d->used)
            break;
    }
}

static void timer(dhcp_t *d, mx_time_t now) {
    switch(d->state) {
    case NETD_DHCP_SELECTING: {
        d->xid = new_xid();
        int wait = d->attempts < 2 ? 4 << d->attempts : 16;
        if(d->attempts < 0xFFFF)
            d->attempts++;
        d->deadline = now + MX_SEC(send_message(d, DHCP_DISCOVER, 0, 0, 0) < 0 ? 1 : wait);
        if(d->attempts == 1 || d->attempts % 8 == 0)
            service_notify(NETD_EVENT_DHCP, iface_of(d) ? iface_of(d)->link.ifindex : 0);
        return;
    }
    case NETD_DHCP_REQUESTING:
        if(d->tries >= 3) {
            d->deadline = now;
            set_state(d, NETD_DHCP_SELECTING);
            return;
        }
        d->tries++;
        d->deadline = now + MX_SEC(4);
        (void) send_message(d, DHCP_REQUEST, 0, d->offer.address, d->offer.server);
        return;
    case NETD_DHCP_BOUND:
    case NETD_DHCP_RENEWING: {
        if(now >= d->expiry) {
            drop_lease(d, "expired");
            select_now(d);
            return;
        }
        if(d->state == NETD_DHCP_BOUND)
            d->xid = new_xid();
        set_state(d, NETD_DHCP_RENEWING);
        (void) send_message(d, DHCP_REQUEST, d->lease.address, 0, 0);
        mx_duration_t left = d->expiry - now;
        mx_duration_t retry = left / 8 + MX_SEC(1);
        if(retry > MX_SEC(60))
            retry = MX_SEC(60);
        d->deadline = now + retry;
        return;
    }
    default:
        d->deadline = NETD_NEVER;
    }
}

void dhcp_timers(mx_time_t now) {
    for(uint32_t i = 0; i < DHCP_MAX; i++) {
        dhcp_t *d = &slots[i];
        if(d->used && d->deadline <= now)
            timer(d, now);
    }
}

void dhcp_wait_add(mx_waitset_t *ws, mx_time_t *deadline) {
    for(uint32_t i = 0; i < DHCP_MAX; i++) {
        dhcp_t *d = &slots[i];
        if(!d->used)
            continue;
        mx_waitset_add(ws, d->handle, MX_SIGNAL_READABLE, NETD_COOKIE(NETD_SRC_DHCP, i));
        netd_deadline(deadline, d->deadline);
    }
}

static int open_socket(dhcp_t *d, const char *ifname) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int on = 1;
    if(fd < 0)
        return -errno;
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_port = htons(68);
    if(setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t) strlen(ifname)) < 0 ||
       setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) < 0 ||
       setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0 ||
       bind(fd, (struct sockaddr *) &local, sizeof(local)) < 0 ||
       fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        int error = errno;
        close(fd);
        return -error;
    }
    mx_status_t st = mx_handle_from_fd(fd, MX_RIGHT_WAIT, &d->handle);
    if(st != MX_OK) {
        close(fd);
        return st;
    }
    d->fd = fd;
    return 0;
}

int dhcp_start(iface_t *f) {
    if(of(f))
        return 0;
    if(f->link.addr_len != 6)
        return -EOPNOTSUPP;     /* Ethernet hardware addresses only */
    uint32_t i;
    for(i = 0; i < DHCP_MAX && slots[i].used; i++)
        ;
    if(i == DHCP_MAX)
        return -ENOSPC;
    dhcp_t *d = &slots[i];
    memset(d, 0, sizeof(*d));
    int e = open_socket(d, f->link.name);
    if(e < 0)
        return e;
    d->used = 1;
    d->iface = iface_slot(f);
    memcpy(d->mac, f->link.addr, 6);
    d->deadline = NETD_NEVER;
    d->state = NETD_DHCP_WAIT_LINK;
    f->dhcp = (int) i;
    /* DHCP needs the interface up; its carrier comes as a kernel event */
    if(!(f->link.flags & IFF_UP)) {
        netctl_link_set_t set = {NETCTL_SET_UP, 1, 0, 0};
        (void) kctl_call(NETCTL_LINK_SET, f->link.ifindex, &set, sizeof(set), NULL, 0, NULL, NULL);
    }
    if(carrier(d))
        select_now(d);
    service_notify(NETD_EVENT_DHCP | NETD_EVENT_INTERFACES, f->link.ifindex);
    return 0;
}

void dhcp_stop(iface_t *f) {
    dhcp_t *d = of(f);
    if(d == NULL)
        return;
    drop_lease(d, "DHCP stopped");
    mx_handle_close(d->handle);
    close(d->fd);
    memset(d, 0, sizeof(*d));
    f->dhcp = -1;
    service_notify(NETD_EVENT_DHCP | NETD_EVENT_INTERFACES, f->link.ifindex);
}

void dhcp_carrier(iface_t *f, int on) {
    dhcp_t *d = of(f);
    if(d == NULL)
        return;
    if(on) {
        if(d->state == NETD_DHCP_WAIT_LINK)
            select_now(d);
        return;
    }
    drop_lease(d, "link lost");
    d->deadline = NETD_NEVER;
    set_state(d, NETD_DHCP_WAIT_LINK);
}

void dhcp_link_changed(iface_t *f) {
    dhcp_t *d = of(f);
    if(d == NULL)
        return;
    drop_lease(d, "network changed");
    d->deadline = NETD_NEVER;
    set_state(d, NETD_DHCP_WAIT_LINK);
    if(carrier(d))
        select_now(d);
}

uint32_t dhcp_state(const iface_t *f) {
    const dhcp_t *d = of(f);
    return d ? d->state : NETD_DHCP_OFF;
}

int dhcp_is_router(const iface_t *f, uint32_t router) {
    const dhcp_t *d = of(f);
    return d && d->bound && d->lease.router == router;
}

int dhcp_lease(const iface_t *f, netd_dhcp_lease_t *out) {
    const dhcp_t *d = of(f);
    memset(out, 0, sizeof(*out));
    out->ifindex = f->link.ifindex;
    if(d == NULL)
        return 0;
    out->state = (uint8_t) d->state;
    out->attempts = d->attempts;
    if(!d->bound)
        return 0;
    const lease_t *l = &d->lease;
    netd_addr_ipv4(&out->address, l->address, (unsigned) netd_mask_prefix(l->netmask));
    if(l->router)
        netd_addr_ipv4(&out->router, l->router, 32);
    if(l->server)
        netd_addr_ipv4(&out->server, l->server, 32);
    for(int i = 0; i < l->dns_count && i < (int) NETD_MAX_DNS_SERVERS; i++)
        netd_addr_ipv4(&out->dns[out->dns_count++], l->dns[i], 32);
    mx_time_t now = netd_now();
    out->lease_seconds = l->lease_seconds ? l->lease_seconds : 3600;
    out->remaining_seconds = d->expiry > now ? (uint32_t) ((d->expiry - now) / MX_SEC(1)) : 0;
    out->renew_seconds = d->t1 > now ? (uint32_t) ((d->t1 - now) / MX_SEC(1)) : 0;
    return 0;
}

void dhcp_init(void) {
    memset(slots, 0, sizeof(slots));
}
