#include "util.h"
#include <net/if.h>
#include <net/netd_client.h>

static void __attribute__((noreturn)) usage(void) {
    fprintf(stderr,
        "usage: route [-n]\n"
        "       route add|del default gw ADDR [dev IF] [metric N]\n"
        "       route add|del -net ADDR[/LEN] [netmask MASK] [gw ADDR] [dev IF] [metric N]\n"
        "       route add|del -host ADDR [gw ADDR] [dev IF]\n");
    exit(1);
}

static void fail_status(const char *what, mx_status_t status) {
    int error = status < 0 ? -status : EIO;
    fprintf(stderr, "route: %s: %s\n", what, strerror(error));
    exit(1);
}

static const char *proto_text(uint16_t proto) {
    switch(proto) {
    case NETD_ROUTE_PROTO_KERNEL: return "kernel";
    case NETD_ROUTE_PROTO_STATIC: return "static";
    case NETD_ROUTE_PROTO_DHCP: return "dhcp";
    default: return "-";
    }
}

static void show(netd_client_t *client) {
    static netd_route_t routes[NETD_MAX_ROUTES];
    uint32_t count = 0;
    mx_status_t status = netd_client_get_routes(client, routes, NETD_MAX_ROUTES, &count);
    if(status != MX_OK)
        fail_status("cannot list routes", status);
    printf("Kernel IP routing table\n");
    printf("Destination     Gateway         Genmask         Flags Metric Iface  Proto\n");
    for(uint32_t i = 0; i < count; i++) {
        const netd_route_t *r = &routes[i];
        char d[48], g[48], m[48], f[8];
        if(r->destination.family != NETD_AF_INET)
            continue;
        netd_addr_t mask, gw = r->gateway;
        netd_addr_ipv4(&mask, netd_prefix_mask(r->destination.prefix_len), 32);
        if(gw.family == NETD_AF_UNSPEC)
            netd_addr_ipv4(&gw, 0, 32);
        netd_addr_format(&r->destination, 0, d, sizeof(d));
        netd_addr_format(&gw, 0, g, sizeof(g));
        netd_addr_format(&mask, 0, m, sizeof(m));
        snprintf(f, sizeof(f), "U%s%s", r->flags & NETD_ROUTE_GATEWAY ? "G" : "",
                 r->flags & NETD_ROUTE_HOST ? "H" : "");
        printf("%-15s %-15s %-15s %-5s %-6u %-6s %s\n", d, g, m, f, r->metric,
               r->ifname, proto_text(r->proto));
    }
}

static void addr_arg(const char *s, netd_addr_t *out) {
    if(netd_addr_parse(s, out) < 0) {
        fprintf(stderr, "route: %s: not an address\n", s);
        exit(1);
    }
}

int main(int argc, char **argv) {
    netd_client_t client = NETD_CLIENT_INITIALIZER;
    mx_status_t status = netd_client_open(&client);
    if(status != MX_OK)
        fail_status("cannot connect to netd", status);
    if(argc == 1 || (argc == 2 && strcmp(argv[1], "-n") == 0)) {
        show(&client);
        netd_client_close(&client);
        return 0;
    }
    int add = strcmp(argv[1], "add") == 0;
    if(!add && strcmp(argv[1], "del") != 0)
        usage();

    netd_route_t route = {0};
    int host = 0, have_mask = 0, i = 2;
    if(i >= argc)
        usage();
    if(strcmp(argv[i], "default") == 0) {
        i++;
        netd_addr_ipv4(&route.destination, 0, 0);
        have_mask = 1;
    } else if(strcmp(argv[i], "-net") == 0 || strcmp(argv[i], "-host") == 0) {
        host = argv[i][1] == 'h';
        if(++i >= argc)
            usage();
        addr_arg(argv[i], &route.destination);
        have_mask = strchr(argv[i++], '/') != NULL;
    } else {
        usage();
    }

    const char *device = NULL;
    for(; i < argc; i++) {
        if(i + 1 >= argc)
            usage();
        if(strcmp(argv[i], "gw") == 0) {
            addr_arg(argv[++i], &route.gateway);
            route.flags |= NETD_ROUTE_GATEWAY;
        } else if(strcmp(argv[i], "netmask") == 0) {
            netd_addr_t mask;
            int prefix;
            addr_arg(argv[++i], &mask);
            if(mask.family != NETD_AF_INET ||
               (prefix = netd_mask_prefix(netd_addr_get_ipv4(&mask))) < 0)
                usage();
            route.destination.prefix_len = (uint8_t) prefix;
            have_mask = 1;
        } else if(strcmp(argv[i], "dev") == 0) {
            device = argv[++i];
        } else if(strcmp(argv[i], "metric") == 0) {
            char *end;
            long metric = strtol(argv[++i], &end, 10);
            if(*end || metric < 0 || metric > 32766)
                usage();
            route.metric = (uint32_t) metric;
        } else {
            usage();
        }
    }
    if(host) {
        route.flags |= NETD_ROUTE_HOST;
        route.destination.prefix_len = route.destination.family == NETD_AF_INET6 ? 128 : 32;
    } else if(!have_mask) {
        fprintf(stderr, "route: a network route needs ADDR/LEN or netmask\n");
        return 1;
    }
    /* No dev: netd picks the interface the gateway is reachable on */
    status = netd_client_route(&client, device, 0, &route, add);
    netd_client_close(&client);
    if(status != MX_OK)
        fail_status(add ? "add" : "delete", status);
    return 0;
}
