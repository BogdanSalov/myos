#include "util.h"
#include <net/if.h>
#include <net/if_arp.h>
#include <net/netd_client.h>

static void __attribute__((noreturn)) usage(void) {
    fprintf(stderr,
        "usage: ifconfig [-a] [interface [address[/prefix]] [netmask mask] [gw address]\n"
        "                [dhcp|static|none] [mtu N] [up|down]]\n");
    exit(1);
}

static void show(netd_client_t *client, const netd_interface_t *info, int verbose) {
    char text[64];
    uint32_t flags = info->flags;
    printf("%s: flags=%u<", info->name, flags);
    const struct { uint32_t bit; const char *name; } names[] = {
        {IFF_UP, "UP"}, {IFF_BROADCAST, "BROADCAST"},
        {IFF_LOOPBACK, "LOOPBACK"}, {IFF_RUNNING, "RUNNING"},
        {IFF_NOARP, "NOARP"}
    };
    int first = 1;
    for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if(flags & names[i].bit) {
            printf("%s%s", first ? "" : ",", names[i].name);
            first = 0;
        }
    }
    printf(">  mtu %u\n", info->mtu);
    for(unsigned i = 0; i < info->address_count && i < NETD_MAX_ADDRESSES; i++) {
        const netd_addr_t *a = &info->addresses[i];
        if(a->family == NETD_AF_INET) {
            uint32_t mask = netd_prefix_mask(a->prefix_len);
            netd_addr_t m;
            netd_addr_ipv4(&m, mask, 32);
            printf("        inet %s", netd_addr_format(a, 0, text, sizeof(text)));
            printf("  netmask %s\n", netd_addr_format(&m, 0, text, sizeof(text)));
        } else {
            printf("        inet6 %s\n", netd_addr_format(a, 1, text, sizeof(text)));
        }
    }
    if(info->hardware_type == ARPHRD_LOOPBACK || (info->features & NETD_IF_LOOPBACK)) {
        printf("        loop\n");
    } else if(info->address_length == 6) {
        const uint8_t *m = info->hardware_address;
        printf("        ether %02x:%02x:%02x:%02x:%02x:%02x\n",
               m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    if(!(info->features & NETD_IF_LOOPBACK)) {
        printf("        config %s", netd_mode_text(info->mode));
        if(info->mode == NETD_MODE_DHCP)
            printf(" (%s)", netd_dhcp_state_text(info->dhcp_state));
        if(info->gateway.family)
            printf("  gateway %s", netd_addr_format(&info->gateway, 0, text, sizeof(text)));
        if(info->connectivity != NETD_NET_UNKNOWN)
            printf("  internet %s", info->connectivity == NETD_NET_ONLINE ? "yes" : "no");
        if(info->driver[0])
            printf("  driver %s", info->driver);
        printf("\n");
    }
    if(verbose) {
        const netd_if_stats_t *s = &info->stats;
        printf("        RX packets %llu  bytes %llu  errors %llu  dropped %llu\n",
               (unsigned long long) s->rx_packets, (unsigned long long) s->rx_bytes,
               (unsigned long long) s->rx_errors, (unsigned long long) s->rx_dropped);
        printf("        TX packets %llu  bytes %llu  errors %llu  dropped %llu\n",
               (unsigned long long) s->tx_packets, (unsigned long long) s->tx_bytes,
               (unsigned long long) s->tx_errors, (unsigned long long) s->tx_dropped);
        netd_dhcp_lease_t lease;
        if(info->mode == NETD_MODE_DHCP &&
           netd_client_get_lease(client, NULL, info->ifindex, &lease) == MX_OK &&
           lease.address.family) {
            printf("        lease %s", netd_addr_format(&lease.address, 1, text, sizeof(text)));
            printf(" from %s, %u of %u s left, renew in %u s\n",
                   netd_addr_format(&lease.server, 0, text, sizeof(text)),
                   lease.remaining_seconds, lease.lease_seconds, lease.renew_seconds);
        }
    }
    printf("\n");
}

static int report(mx_status_t status, const char *operation) {
    if(status == MX_OK)
        return 0;
    int error = status < 0 ? -status : EIO;
    fprintf(stderr, "ifconfig: %s: %s\n", operation, strerror(error));
    return 1;
}

static int finish(netd_client_t *client, int code) {
    netd_client_close(client);
    return code;
}

/* The interface's first IPv4 address, family 0 if none */
static netd_addr_t first_ipv4(const netd_interface_t *info) {
    netd_addr_t none = {0};
    for(unsigned i = 0; i < info->address_count && i < NETD_MAX_ADDRESSES; i++)
        if(info->addresses[i].family == NETD_AF_INET)
            return info->addresses[i];
    return none;
}

int main(int argc, char **argv) {
    netd_client_t client = NETD_CLIENT_INITIALIZER;
    int verbose = 0;
    if(argc > 1 && strcmp(argv[1], "-a") == 0) {
        verbose = 1;
        argv++;
        argc--;
    }
    mx_status_t status = netd_client_open(&client);
    if(report(status, "cannot connect to netd"))
        return 1;

    if(argc == 1) {
        static netd_interface_t interfaces[NETD_MAX_INTERFACES];
        uint32_t count = 0;
        status = netd_client_get_interfaces(&client, interfaces,
                                            NETD_MAX_INTERFACES, &count);
        if(report(status, "cannot enumerate interfaces"))
            return finish(&client, 1);
        for(uint32_t i = 0; i < count; i++)
            show(&client, &interfaces[i], verbose);
        return finish(&client, 0);
    }

    const char *name = argv[1];
    netd_interface_t info;
    status = netd_client_get_interface(&client, name, 0, &info);
    if(report(status, name))
        return finish(&client, 1);
    if(argc == 2) {
        show(&client, &info, 1);
        return finish(&client, 0);
    }

    netd_if_config_t config = { .mode = NETD_MODE_MANUAL };
    config.address = first_ipv4(&info);
    int config_changed = 0, prefix_given = 0;
    for(int i = 2; i < argc; i++) {
        char *arg = argv[i];
        if(strcmp(arg, "up") == 0 || strcmp(arg, "down") == 0) {
            status = netd_client_set_up(&client, name, 0, arg[0] == 'u');
            if(report(status, arg))
                return finish(&client, 1);
        } else if(strcmp(arg, "dhcp") == 0 || strcmp(arg, "none") == 0) {
            netd_if_config_t mode = {
                .mode = arg[0] == 'd' ? NETD_MODE_DHCP : NETD_MODE_DISABLED
            };
            status = netd_client_set_config(&client, name, 0, &mode);
            if(report(status, arg))
                return finish(&client, 1);
        } else if(strcmp(arg, "static") == 0) {
            config_changed = 1;
        } else if(strcmp(arg, "netmask") == 0) {
            netd_addr_t mask;
            int prefix;
            if(++i >= argc || netd_addr_parse(argv[i], &mask) < 0 ||
               mask.family != NETD_AF_INET ||
               (prefix = netd_mask_prefix(netd_addr_get_ipv4(&mask))) < 0)
                usage();
            config.address.prefix_len = (uint8_t) prefix;
            prefix_given = 1;
            config_changed = 1;
        } else if(strcmp(arg, "gw") == 0) {
            if(++i >= argc)
                usage();
            if(strcmp(argv[i], "none") == 0)
                memset(&config.gateway, 0, sizeof(config.gateway));
            else if(netd_addr_parse(argv[i], &config.gateway) < 0)
                usage();
            config.flags |= NETD_CONFIG_GATEWAY;
            config_changed = 1;
        } else if(strcmp(arg, "mtu") == 0) {
            char *end;
            if(++i >= argc)
                usage();
            long mtu = strtol(argv[i], &end, 10);
            if(*end || mtu < 68 || mtu > 65535)
                usage();
            status = netd_client_set_mtu(&client, name, 0, (uint32_t) mtu);
            if(report(status, "set MTU"))
                return finish(&client, 1);
        } else {
            uint8_t old_prefix = config.address.prefix_len;
            if(netd_addr_parse(arg, &config.address) < 0)
                usage();
            if(strchr(arg, '/'))
                prefix_given = 1;
            else if(!prefix_given && config.address.family == NETD_AF_INET)
                config.address.prefix_len = old_prefix;
            config_changed = 1;
        }
    }
    if(!config_changed)
        return finish(&client, 0);
    if(config.address.family == NETD_AF_UNSPEC || config.address.prefix_len == 0) {
        fprintf(stderr, "ifconfig: specify an address with a prefix (ADDR/LEN) or netmask\n");
        return finish(&client, 1);
    }
    status = netd_client_set_config(&client, name, 0, &config);
    return finish(&client, report(status, "configuration failed"));
}
