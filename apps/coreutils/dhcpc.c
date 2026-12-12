#include "util.h"
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>

/*
 * dhcpc [-a] [-1] [interface]      DHCP client (RFC 2131), interface eth0 by default
 *
 *   -a   only if the interface has no address yet (init starts "dhcpc -a" at
 *        every boot: it does something only with ip=dhcp on the kernel command line)
 *   -1   get one lease and quit (else it stays and renews the lease)
 *
 * DISCOVER -> OFFER -> REQUEST -> ACK by broadcast from 0.0.0.0, on a socket
 * bound to the interface (SO_BINDTODEVICE). The lease is set with the same
 * ioctls as ifconfig and route (address, netmask, default route), written to
 * /config/net/dhcp.cfg, and its DNS servers to /config/net/dns.cfg.
 */
#define DHCP_CFG    "/config/net/dhcp.cfg"
#define DNS_CFG     "/config/net/dns.cfg"
#define MAX_DNS     3

enum { DISCOVER = 1, OFFER, REQUEST, DECLINE, ACK, NAK };

struct __attribute__((packed)) dhcp_msg {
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
    struct in_addr addr, mask, router, server, dns[MAX_DNS];
    int ndns;
    uint32_t lease;
} lease_t;

static const char *ifname = "eth0";
static int sock, ctl;
static uint8_t mac[6];
static uint32_t xid;

static void die(const char *what) {
    fprintf(stderr, "dhcpc: %s: %s\n", what, strerror(errno));
    exit(1);
}

static int ifr(unsigned long req, struct ifreq *r) {
    snprintf(r->ifr_name, IFNAMSIZ, "%s", ifname);
    return ioctl(ctl, req, r);
}

static void set_sin(struct sockaddr *a, struct in_addr v) {
    struct sockaddr_in *s = (struct sockaddr_in *) a;
    memset(s, 0, sizeof(*s));
    s->sin_family = AF_INET;
    s->sin_addr = v;
}

static void sleep_s(uint32_t s) {
    struct timespec t = {(time_t) s, 0}, rem;
    while(nanosleep(&t, &rem) < 0 && errno == EINTR)
        t = rem;
}

static uint64_t now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000 + (uint64_t) ts.tv_nsec / 1000000;
}

// A message of type with the options it needs (req/server: 0 = left out)
static void send_msg(int type, struct in_addr ciaddr, struct in_addr req, struct in_addr server) {
    struct dhcp_msg m;
    memset(&m, 0, sizeof(m));
    m.op = 1;
    m.htype = 1;
    m.hlen = 6;
    m.xid = xid;
    m.flags = htons(0x8000);            // answer by broadcast: we can't take unicast yet
    m.ciaddr = ciaddr.s_addr;
    memcpy(m.chaddr, mac, 6);
    m.magic = htonl(0x63825363);
    uint8_t *o = m.options;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t) type;
    if(req.s_addr) {
        *o++ = 50; *o++ = 4; memcpy(o, &req, 4); o += 4;
    }
    if(server.s_addr) {
        *o++ = 54; *o++ = 4; memcpy(o, &server, 4); o += 4;
    }
    *o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;  // mask, router, DNS, lease
    *o++ = 12; *o++ = 4; memcpy(o, "myos", 4); o += 4;             // host name
    *o++ = 255;
    struct sockaddr_in to;
    set_sin((struct sockaddr *) &to, (struct in_addr) {htonl(INADDR_BROADCAST)});
    to.sin_port = htons(67);
    if(sendto(sock, &m, sizeof(m), 0, (struct sockaddr *) &to, sizeof(to)) < 0)
        die("sendto");
}

static int parse(const struct dhcp_msg *m, long n, lease_t *l) {
    if(n < (long) __builtin_offsetof(struct dhcp_msg, options) || m->op != 2 || m->xid != xid ||
       memcmp(m->chaddr, mac, 6) != 0 || m->magic != htonl(0x63825363))
        return -1;
    memset(l, 0, sizeof(*l));
    l->addr.s_addr = m->yiaddr;
    const uint8_t *o = m->options, *end = (const uint8_t *) m + n;
    while(o < end && *o != 255) {
        if(*o == 0) {
            o++;
            continue;
        }
        if(o + 2 > end || o + 2 + o[1] > end)
            break;
        int code = o[0], len = o[1];
        const uint8_t *v = o + 2;
        if(code == 53 && len >= 1)
            l->type = v[0];
        else if(code == 1 && len >= 4)
            memcpy(&l->mask, v, 4);
        else if(code == 3 && len >= 4)
            memcpy(&l->router, v, 4);
        else if(code == 54 && len >= 4)
            memcpy(&l->server, v, 4);
        else if(code == 51 && len >= 4)
            l->lease = ((uint32_t) v[0] << 24) | ((uint32_t) v[1] << 16) | ((uint32_t) v[2] << 8) | v[3];
        else if(code == 6)
            for(int i = 0; i + 4 <= len && l->ndns < MAX_DNS; i += 4)
                memcpy(&l->dns[l->ndns++], v + i, 4);
        o += 2 + len;
    }
    return l->type ? 0 : -1;
}

// Waits up to ms for a reply of one of the two types. 0 ok, -1 none
static int wait_reply(int ms, int t1, int t2, lease_t *l) {
    static struct dhcp_msg m;
    uint64_t end = now_ms() + (uint64_t) ms;
    while(1) {
        uint64_t t = now_ms();
        if(t >= end)
            return -1;
        struct pollfd p = {sock, POLLIN, 0};
        if(poll(&p, 1, (int) (end - t)) <= 0)
            continue;
        long n = recv(sock, &m, sizeof(m), 0);
        if(n > 0 && parse(&m, n, l) == 0 && (l->type == t1 || l->type == t2))
            return 0;
    }
}

static int prefix_len(struct in_addr mask) {
    uint32_t m = ntohl(mask.s_addr);
    int n = 0;
    while(m & 0x80000000U) {
        n++;
        m <<= 1;
    }
    return n;
}

static void write_files(const lease_t *l) {
    char a[16], b[16];
    int fd = open(DHCP_CFG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd >= 0) {
        char text[512];
        int n = snprintf(text, sizeof(text), "# written by dhcpc: the lease of %s\ninterface %s\naddress %s\n",
                         ifname, ifname, inet_ntop(AF_INET, &l->addr, a, sizeof(a)));
        n += snprintf(text + n, sizeof(text) - n, "netmask %s\n", inet_ntop(AF_INET, &l->mask, a, sizeof(a)));
        if(l->router.s_addr)
            n += snprintf(text + n, sizeof(text) - n, "router %s\n", inet_ntop(AF_INET, &l->router, a, sizeof(a)));
        for(int i = 0; i < l->ndns; i++)
            n += snprintf(text + n, sizeof(text) - n, "dns %s\n", inet_ntop(AF_INET, &l->dns[i], a, sizeof(a)));
        n += snprintf(text + n, sizeof(text) - n, "server %s\nlease %u\n",
                      inet_ntop(AF_INET, &l->server, b, sizeof(b)), l->lease);
        write(fd, text, (size_t) n);
        close(fd);
    }
    if(l->ndns == 0)
        return;
    fd = open(DNS_CFG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd >= 0) {
        char text[256];
        int n = snprintf(text, sizeof(text), "# written by dhcpc (%s)\n", ifname);
        for(int i = 0; i < l->ndns; i++)
            n += snprintf(text + n, sizeof(text) - n, "nameserver %s\n", inet_ntop(AF_INET, &l->dns[i], a, sizeof(a)));
        write(fd, text, (size_t) n);
        close(fd);
    }
}

static void route_default(int add, struct in_addr gw) {
    struct rtentry rt;
    memset(&rt, 0, sizeof(rt));
    set_sin(&rt.rt_dst, (struct in_addr) {0});
    set_sin(&rt.rt_genmask, (struct in_addr) {0});
    set_sin(&rt.rt_gateway, gw);
    rt.rt_flags = RTF_UP | (gw.s_addr ? RTF_GATEWAY : 0);
    rt.rt_dev = (char *) ifname;
    ioctl(ctl, add ? SIOCADDRT : SIOCDELRT, &rt);
}

static void apply(const lease_t *l, const lease_t *old) {
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    set_sin(&r.ifr_addr, l->addr);
    if(ifr(SIOCSIFADDR, &r) < 0)
        die("SIOCSIFADDR");
    if(l->mask.s_addr) {
        memset(&r, 0, sizeof(r));
        set_sin(&r.ifr_netmask, l->mask);
        ifr(SIOCSIFNETMASK, &r);
    }
    if(old == NULL || old->router.s_addr != l->router.s_addr) {
        route_default(0, (struct in_addr) {0});         // the old default route, if any
        if(l->router.s_addr)
            route_default(1, l->router);
    }
    write_files(l);
    char a[16], g[16];
    printf("dhcpc: %s %s/%d, router %s, lease %u s\n", ifname, inet_ntop(AF_INET, &l->addr, a, sizeof(a)),
           prefix_len(l->mask), l->router.s_addr ? inet_ntop(AF_INET, &l->router, g, sizeof(g)) : "none", l->lease);
}

// DISCOVER ... ACK; retries with growing waits (4, 8, 16, 16... s)
static void obtain(lease_t *l) {
    struct in_addr none = {0};
    for(int attempt = 0; ; attempt++) {
        int wait = attempt < 2 ? 4000 << attempt : 16000;
        xid = (uint32_t) now_ms() * 2654435761U ^ (uint32_t) getpid();
        send_msg(DISCOVER, none, none, none);
        lease_t offer;
        if(wait_reply(wait, OFFER, OFFER, &offer) < 0)
            continue;
        send_msg(REQUEST, none, offer.addr, offer.server);
        if(wait_reply(4000, ACK, NAK, l) == 0 && l->type == ACK) {
            if(!l->server.s_addr)
                l->server = offer.server;
            return;
        }
    }
}

int main(int argc, char **argv) {
    int only_unset = 0, once = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-a") == 0)
            only_unset = 1;
        else if(strcmp(argv[i], "-1") == 0)
            once = 1;
        else if(argv[i][0] == '-') {
            fprintf(stderr, "usage: dhcpc [-a] [-1] [interface]\n");
            return 1;
        } else
            ifname = argv[i];
    }
    ctl = socket(AF_INET, SOCK_DGRAM, 0);
    if(ctl < 0)
        die("socket");
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    if(ifr(SIOCGIFHWADDR, &r) < 0) {
        if(only_unset)
            return 0;                   // no such card: nothing to do at boot
        die(ifname);
    }
    memcpy(mac, r.ifr_hwaddr.sa_data, 6);
    memset(&r, 0, sizeof(r));
    if(only_unset && ifr(SIOCGIFADDR, &r) == 0)
        return 0;                       // configured already (ip= on the command line)
    memset(&r, 0, sizeof(r));
    ifr(SIOCGIFFLAGS, &r);
    r.ifr_flags |= IFF_UP;
    if(ifr(SIOCSIFFLAGS, &r) < 0)
        die("SIOCSIFFLAGS");

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    int on = 1;
    if(sock < 0 || setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t) strlen(ifname)) < 0 ||
       setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) < 0)
        die("socket");
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in me;
    set_sin((struct sockaddr *) &me, (struct in_addr) {0});
    me.sin_port = htons(68);
    if(bind(sock, (struct sockaddr *) &me, sizeof(me)) < 0)
        die("bind port 68");

    lease_t l, old;
    obtain(&l);
    apply(&l, NULL);
    if(once)
        return 0;
    // Renew at half the lease (RENEWING, by broadcast: simpler, servers answer it too);
    // no answer until the lease ends: start again from DISCOVER
    while(1) {
        uint32_t lease = l.lease ? l.lease : 3600;
        uint64_t expires = now_ms() + (uint64_t) lease * 1000;
        sleep_s(lease / 2 ? lease / 2 : 1);
        old = l;
        int ok = 0;
        while(!ok && now_ms() < expires) {
            xid = (uint32_t) now_ms() * 2654435761U;
            send_msg(REQUEST, old.addr, (struct in_addr) {0}, (struct in_addr) {0});
            if(wait_reply(4000, ACK, NAK, &l) == 0) {
                if(l.type == NAK)
                    break;
                ok = 1;
            } else {
                sleep_s(lease / 8 > 60 ? 60 : lease / 8 + 1);
            }
        }
        if(ok) {
            if(l.addr.s_addr == old.addr.s_addr) {
                if(!l.router.s_addr)
                    l.router = old.router;
                write_files(&l);
                continue;
            }
            apply(&l, &old);
            continue;
        }
        obtain(&l);
        apply(&l, &old);
    }
}
