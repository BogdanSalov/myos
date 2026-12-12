#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>

/*
 * route                                            the table (/proc/net/route)
 * route add|del default gw <addr> [dev <if>] [metric <n>]
 * route add|del -net <addr> netmask <mask> [gw <addr>] [dev <if>] [metric <n>]
 * route add|del -net <addr>/<len> ...
 * route add|del -host <addr> [gw <addr>] [dev <if>]
 *
 * Changes go through ioctl(SIOCADDRT / SIOCDELRT) with a struct rtentry
 */
static void usage() {
    fprintf(stderr, "usage: route [add|del default gw ADDR | -net ADDR[/LEN] [netmask MASK] | -host ADDR]\n"
                    "             [gw ADDR] [dev IF] [metric N]\n");
    exit(1);
}

static struct in_addr word_addr(unsigned long w) {
    struct in_addr a;
    a.s_addr = (uint32_t) w;            // /proc/net/route: the raw word (network order)
    return a;
}

static void show() {
    static char text[8192];
    int fd = open("/proc/net/route", O_RDONLY);
    if(fd < 0) {
        fprintf(stderr, "route: /proc/net/route: %s\n", strerror(errno));
        exit(1);
    }
    long n = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[n > 0 ? n : 0] = 0;
    printf("Kernel IP routing table\n");
    printf("Destination     Gateway         Genmask         Flags Metric Iface\n");
    char *line = strchr(text, '\n');            // skip the header
    while(line && *++line) {
        char *next = strchr(line, '\n');
        if(next)
            *next = 0;
        char iface[IFNAMSIZ + 1];
        int k = 0;
        while(*line && *line != '\t' && k < IFNAMSIZ)
            iface[k++] = *line++;
        iface[k] = 0;
        char *p = line;
        unsigned long dst = (unsigned long) strtol(p, &p, 16);
        unsigned long gw = (unsigned long) strtol(p, &p, 16);
        unsigned long flags = (unsigned long) strtol(p, &p, 16);
        strtol(p, &p, 10);                      // RefCnt
        strtol(p, &p, 10);                      // Use
        long metric = strtol(p, &p, 10);
        unsigned long mask = (unsigned long) strtol(p, &p, 16);
        char d[16], g[16], m[16], f[8];
        struct in_addr a_dst = word_addr(dst), a_gw = word_addr(gw), a_mask = word_addr(mask);
        inet_ntop(AF_INET, &a_dst, d, sizeof(d));
        inet_ntop(AF_INET, &a_gw, g, sizeof(g));
        inet_ntop(AF_INET, &a_mask, m, sizeof(m));
        snprintf(f, sizeof(f), "%s%s%s", flags & RTF_UP ? "U" : "", flags & RTF_GATEWAY ? "G" : "",
                 flags & RTF_HOST ? "H" : "");
        printf("%-15s %-15s %-15s %-5s %-6ld %s\n", d, g, m, f, metric, iface);
        line = next;
    }
}

static struct in_addr addr_arg(char *s) {
    struct in_addr a;
    if(inet_pton(AF_INET, s, &a) != 1) {
        fprintf(stderr, "route: %s: not an IPv4 address\n", s);
        exit(1);
    }
    return a;
}

static void set_sin(struct sockaddr *sa, struct in_addr a) {
    struct sockaddr_in *s = (struct sockaddr_in *) sa;
    memset(s, 0, sizeof(*s));
    s->sin_family = AF_INET;
    s->sin_addr = a;
}

int main(int argc, char **argv) {
    if(argc == 1 || (argc == 2 && strcmp(argv[1], "-n") == 0)) {
        show();
        return 0;
    }
    int add = strcmp(argv[1], "add") == 0;
    if(!add && strcmp(argv[1], "del") != 0)
        usage();
    struct rtentry rt;
    memset(&rt, 0, sizeof(rt));
    struct in_addr dst = {0}, mask = {0}, gw = {0};
    int have_mask = 0, host = 0, i = 2;
    if(i >= argc)
        usage();
    if(strcmp(argv[i], "default") == 0) {
        i++;
    } else if(strcmp(argv[i], "-net") == 0 || strcmp(argv[i], "-host") == 0) {
        host = argv[i][1] == 'h';
        if(++i >= argc)
            usage();
        char buf[32];
        snprintf(buf, sizeof(buf), "%s", argv[i++]);
        char *slash = strchr(buf, '/');
        if(slash) {
            *slash++ = 0;
            long p = strtol(slash, NULL, 10);
            if(p < 0 || p > 32)
                usage();
            mask.s_addr = p ? htonl(0xFFFFFFFFU << (32 - p)) : 0;
            have_mask = 1;
        }
        dst = addr_arg(buf);
    } else {
        usage();
    }
    char dev[IFNAMSIZ] = "";
    for(; i < argc; i++) {
        if(i + 1 >= argc)
            usage();
        if(strcmp(argv[i], "gw") == 0) {
            gw = addr_arg(argv[++i]);
            rt.rt_flags |= RTF_GATEWAY;
        } else if(strcmp(argv[i], "netmask") == 0) {
            mask = addr_arg(argv[++i]);
            have_mask = 1;
        } else if(strcmp(argv[i], "dev") == 0) {
            snprintf(dev, sizeof(dev), "%s", argv[++i]);
        } else if(strcmp(argv[i], "metric") == 0) {
            rt.rt_metric = (short) (strtol(argv[++i], NULL, 10) + 1);
        } else {
            usage();
        }
    }
    if(host) {
        rt.rt_flags |= RTF_HOST;
        mask.s_addr = 0xFFFFFFFFU;
    } else if(dst.s_addr && !have_mask) {
        fprintf(stderr, "route: -net needs a netmask (or ADDR/LEN)\n");
        return 1;
    }
    rt.rt_flags |= RTF_UP;
    set_sin(&rt.rt_dst, dst);
    set_sin(&rt.rt_genmask, mask);
    set_sin(&rt.rt_gateway, gw);
    rt.rt_dev = dev[0] ? dev : NULL;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if(s < 0 || ioctl(s, add ? SIOCADDRT : SIOCDELRT, &rt) < 0) {
        fprintf(stderr, "route: %s: %s\n", add ? "SIOCADDRT" : "SIOCDELRT", strerror(errno));
        return 1;
    }
    return 0;
}
