#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>

/*
 * ifconfig                         all interfaces
 * ifconfig <if>                    one
 * ifconfig <if> [addr[/len]] [netmask mask] [mtu n] [up|down]
 *
 * Everything through ioctls on a socket (SIOCGIFFLAGS, SIOCSIFADDR...), the
 * counters from /proc/net/dev
 */
static int sock;

static void ifr_init(const char *name, struct ifreq *r) {
    memset(r, 0, sizeof(*r));
    snprintf(r->ifr_name, IFNAMSIZ, "%s", name);
}

static int ifr(unsigned long req, const char *name, struct ifreq *r) {
    ifr_init(name, r);
    return ioctl(sock, req, r);
}

static struct in_addr sin_addr_of(struct sockaddr *a) {
    return ((struct sockaddr_in *) a)->sin_addr;
}

static void set_sin(struct sockaddr *a, struct in_addr v) {
    struct sockaddr_in *s = (struct sockaddr_in *) a;
    memset(s, 0, sizeof(*s));
    s->sin_family = AF_INET;
    s->sin_addr = v;
}

// The counters of name from /proc/net/dev: rx bytes packets errs drop, tx bytes packets errs drop
static int counters(const char *name, unsigned long c[8]) {
    static char text[8192];
    int fd = open("/proc/net/dev", O_RDONLY);
    if(fd < 0)
        return -1;
    long n = read(fd, text, sizeof(text) - 1);
    close(fd);
    if(n <= 0)
        return -1;
    text[n] = 0;
    for(char *line = text; line && *line; ) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        char *colon = strchr(line, ':');
        if(colon) {
            char *s = line;
            while(*s == ' ')
                s++;
            *colon = 0;
            if(strcmp(s, (char *) name) == 0) {
                char *p = colon + 1;
                for(int i = 0; i < 8; i++)
                    c[i] = (unsigned long) strtol(p, &p, 10);
                return 0;
            }
        }
        line = next;
    }
    return -1;
}

static void show(const char *name) {
    struct ifreq r;
    if(ifr(SIOCGIFFLAGS, name, &r) < 0) {
        fprintf(stderr, "ifconfig: %s: %s\n", name, strerror(errno));
        return;
    }
    int flags = r.ifr_flags & 0xFFFF;
    printf("%s: flags=%d<", name, flags);
    const char *names[] = {"UP", "BROADCAST", NULL, "LOOPBACK", NULL, NULL, "RUNNING", "NOARP"};
    int first = 1;
    for(int b = 0; b < 8; b++) {
        if((flags & (1 << b)) && names[b]) {
            printf("%s%s", first ? "" : ",", names[b]);
            first = 0;
        }
    }
    ifr(SIOCGIFMTU, name, &r);
    printf(">  mtu %d\n", r.ifr_mtu);
    if(ifr(SIOCGIFADDR, name, &r) == 0) {
        printf("        inet %s", inet_ntoa(sin_addr_of(&r.ifr_addr)));
        if(ifr(SIOCGIFNETMASK, name, &r) == 0)
            printf("  netmask %s", inet_ntoa(sin_addr_of(&r.ifr_netmask)));
        if((flags & IFF_BROADCAST) && ifr(SIOCGIFBRDADDR, name, &r) == 0)
            printf("  broadcast %s", inet_ntoa(sin_addr_of(&r.ifr_broadaddr)));
        printf("\n");
    }
    if(ifr(SIOCGIFHWADDR, name, &r) == 0) {
        uint8_t *m = (uint8_t *) r.ifr_hwaddr.sa_data;
        if(r.ifr_hwaddr.sa_family == ARPHRD_LOOPBACK)
            printf("        loop\n");
        else
            printf("        ether %02x:%02x:%02x:%02x:%02x:%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    unsigned long c[8];
    if(counters(name, c) == 0) {
        printf("        RX packets %lu  bytes %lu\n", c[1], c[0]);
        printf("        RX errors %lu  dropped %lu\n", c[2], c[3]);
        printf("        TX packets %lu  bytes %lu\n", c[5], c[4]);
        printf("        TX errors %lu  dropped %lu\n", c[6], c[7]);
    }
    printf("\n");
}

static void usage() {
    fprintf(stderr, "usage: ifconfig [interface [address[/len]] [netmask mask] [mtu n] [up|down]]\n");
    exit(1);
}

static int prefix_mask(const char *s, struct in_addr *mask) {
    char *end;
    long p = strtol(s, &end, 10);
    if(end == s || *end || p < 0 || p > 32)
        return -1;
    mask->s_addr = p ? htonl(0xFFFFFFFFU << (32 - p)) : 0;
    return 0;
}

static int check(int r, const char *what) {
    if(r < 0) {
        fprintf(stderr, "ifconfig: %s: %s\n", what, strerror(errno));
        exit(1);
    }
    return r;
}

int main(int argc, char **argv) {
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if(sock < 0) {
        fail(argv[0], "socket");
        return 1;
    }
    if(argc == 1) {
        struct ifreq r;
        for(int i = 1; ; i++) {
            memset(&r, 0, sizeof(r));
            r.ifr_ifindex = i;
            if(ioctl(sock, SIOCGIFNAME, &r) < 0)
                break;
            show(r.ifr_name);
        }
        return 0;
    }
    const char *name = argv[1];
    if(argc == 2) {
        show(name);
        return 0;
    }
    struct ifreq r;
    for(int i = 2; i < argc; i++) {
        char *a = argv[i];
        if(strcmp(a, "up") == 0 || strcmp(a, "down") == 0) {
            check(ifr(SIOCGIFFLAGS, name, &r), "SIOCGIFFLAGS");
            if(a[0] == 'u')
                r.ifr_flags |= IFF_UP;
            else
                r.ifr_flags &= ~IFF_UP;
            check(ioctl(sock, SIOCSIFFLAGS, &r), "SIOCSIFFLAGS");
        } else if(strcmp(a, "netmask") == 0) {
            struct in_addr m;
            if(++i >= argc || inet_pton(AF_INET, argv[i], &m) != 1)
                usage();
            ifr_init(name, &r);
            set_sin(&r.ifr_netmask, m);
            check(ioctl(sock, SIOCSIFNETMASK, &r), "SIOCSIFNETMASK");
        } else if(strcmp(a, "mtu") == 0) {
            if(++i >= argc)
                usage();
            ifr_init(name, &r);
            r.ifr_mtu = (int) strtol(argv[i], NULL, 10);
            check(ioctl(sock, SIOCSIFMTU, &r), "SIOCSIFMTU");
        } else {
            // address[/len]
            char buf[32];
            snprintf(buf, sizeof(buf), "%s", a);
            char *slash = strchr(buf, '/');
            if(slash)
                *slash++ = 0;
            struct in_addr addr, mask;
            if(inet_pton(AF_INET, buf, &addr) != 1 || (slash && prefix_mask(slash, &mask) < 0))
                usage();
            ifr_init(name, &r);
            set_sin(&r.ifr_addr, addr);
            check(ioctl(sock, SIOCSIFADDR, &r), "SIOCSIFADDR");
            if(slash) {
                ifr_init(name, &r);
                set_sin(&r.ifr_netmask, mask);
                check(ioctl(sock, SIOCSIFNETMASK, &r), "SIOCSIFNETMASK");
            }
        }
    }
    return 0;
}
