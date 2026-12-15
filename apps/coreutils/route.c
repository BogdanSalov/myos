#include "util.h"
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>
#include <net/netd_client.h>

static void usage(void) {
    fprintf(stderr,
        "usage: route [add|del default gw ADDR dev IF [metric N]]\n"
        "       route [add|del -net ADDR[/LEN] [netmask MASK] [gw ADDR] dev IF [metric N]]\n"
        "       route [add|del -host ADDR [gw ADDR] dev IF]\n");
    exit(1);
}

static struct in_addr word_addr(unsigned long word) {
    struct in_addr address = { (uint32_t) word };
    return address;
}

static void show(void) {
    char text[8192];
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
    char *line = strchr(text, '\n');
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
        unsigned long dst = strtoul(p, &p, 16);
        unsigned long gw = strtoul(p, &p, 16);
        unsigned long flags = strtoul(p, &p, 16);
        strtoul(p, &p, 10);
        strtoul(p, &p, 10);
        unsigned long metric = strtoul(p, &p, 10);
        unsigned long mask = strtoul(p, &p, 16);
        char d[16], g[16], m[16], f[8];
        struct in_addr a_dst = word_addr(dst), a_gw = word_addr(gw), a_mask = word_addr(mask);
        inet_ntop(AF_INET, &a_dst, d, sizeof(d));
        inet_ntop(AF_INET, &a_gw, g, sizeof(g));
        inet_ntop(AF_INET, &a_mask, m, sizeof(m));
        snprintf(f, sizeof(f), "%s%s%s", flags & RTF_UP ? "U" : "",
                 flags & RTF_GATEWAY ? "G" : "", flags & RTF_HOST ? "H" : "");
        printf("%-15s %-15s %-15s %-5s %-6lu %s\n", d, g, m, f, metric, iface);
        line = next;
    }
}

static struct in_addr addr_arg(const char *s) {
    struct in_addr address;
    if(inet_pton(AF_INET, s, &address) != 1) {
        fprintf(stderr, "route: %s: not an IPv4 address\n", s);
        exit(1);
    }
    return address;
}

static int prefix_mask(const char *s, uint32_t *mask) {
    char *end;
    long prefix = strtol(s, &end, 10);
    if(end == s || *end || prefix < 0 || prefix > 32)
        return -1;
    *mask = prefix ? htonl(0xFFFFFFFFU << (32 - prefix)) : 0;
    return 0;
}

int main(int argc, char **argv) {
    if(argc == 1 || (argc == 2 && strcmp(argv[1], "-n") == 0)) {
        show();
        return 0;
    }
    int add = strcmp(argv[1], "add") == 0;
    if(!add && strcmp(argv[1], "del") != 0)
        usage();

    netd_route_config_t route = {0};
    int host = 0, have_mask = 0, i = 2;
    if(i >= argc)
        usage();
    if(strcmp(argv[i], "default") == 0) {
        i++;
        have_mask = 1;
    } else if(strcmp(argv[i], "-net") == 0 || strcmp(argv[i], "-host") == 0) {
        host = argv[i][1] == 'h';
        if(++i >= argc)
            usage();
        char buffer[INET_ADDRSTRLEN + 4];
        if(strlen(argv[i]) >= sizeof(buffer))
            usage();
        strcpy(buffer, argv[i++]);
        char *slash = strchr(buffer, '/');
        if(slash) {
            *slash++ = 0;
            if(prefix_mask(slash, &route.netmask) < 0)
                usage();
            have_mask = 1;
        }
        route.destination = addr_arg(buffer).s_addr;
    } else {
        usage();
    }

    char device[IFNAMSIZ] = "";
    for(; i < argc; i++) {
        if(i + 1 >= argc)
            usage();
        if(strcmp(argv[i], "gw") == 0) {
            route.gateway = addr_arg(argv[++i]).s_addr;
            route.flags |= NETD_ROUTE_GATEWAY;
        } else if(strcmp(argv[i], "netmask") == 0) {
            route.netmask = addr_arg(argv[++i]).s_addr;
            have_mask = 1;
        } else if(strcmp(argv[i], "dev") == 0) {
            if(strlen(argv[i + 1]) >= sizeof(device))
                usage();
            strcpy(device, argv[++i]);
        } else if(strcmp(argv[i], "metric") == 0) {
            char *end;
            unsigned long metric = strtoul(argv[++i], &end, 10);
            if(*end || metric > 32766)
                usage();
            route.metric = (uint32_t) metric;
        } else {
            usage();
        }
    }
    if(host) {
        route.flags |= NETD_ROUTE_HOST;
        route.netmask = 0xFFFFFFFFU;
    } else if(!have_mask) {
        fprintf(stderr, "route: network route requires ADDR/LEN or netmask\n");
        return 1;
    }
    if(device[0] == 0) {
        fprintf(stderr, "route: dev IF is required for netd-managed routes\n");
        return 1;
    }

    netd_client_t client = NETD_CLIENT_INITIALIZER;
    mx_status_t status = netd_client_open(&client);
    if(status == MX_OK)
        status = netd_client_route(&client, device, 0, &route, add);
    netd_client_close(&client);
    if(status != MX_OK) {
        int error = status < 0 ? -status : EIO;
        fprintf(stderr, "route: %s: %s\n", add ? "add" : "delete", strerror(error));
        return 1;
    }
    return 0;
}
