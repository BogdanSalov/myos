#include "util.h"
#include <arpa/inet.h>
#include <net/if.h>
#include <net/netd_client.h>

static void usage(void) {
    fprintf(stderr,
        "usage: ifconfig [interface [address[/prefix]] [netmask mask] [up|down]]\n");
    exit(1);
}

static void print_addr(const char *label, uint32_t value) {
    struct in_addr address = { value };
    printf("        %s %s\n", label, inet_ntoa(address));
}

static void show(const netd_interface_t *info) {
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
    if(info->ipv4_address) {
        print_addr("inet", info->ipv4_address);
        print_addr("netmask", info->ipv4_netmask);
    }
    if(info->address_length == 6) {
        const uint8_t *m = info->hardware_address;
        printf("        ether %02x:%02x:%02x:%02x:%02x:%02x\n",
               m[0], m[1], m[2], m[3], m[4], m[5]);
    } else if(info->hardware_type == ARPHRD_LOOPBACK) {
        printf("        loop\n");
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

static int prefix_mask(const char *s, uint32_t *mask) {
    char *end;
    long prefix = strtol(s, &end, 10);
    if(end == s || *end || prefix < 0 || prefix > 32)
        return -1;
    *mask = prefix ? htonl(0xFFFFFFFFU << (32 - prefix)) : 0;
    return 0;
}

int main(int argc, char **argv) {
    netd_client_t client = NETD_CLIENT_INITIALIZER;
    mx_status_t status = netd_client_open(&client);
    if(report(status, "cannot connect to netd"))
        return 1;

    if(argc == 1) {
        netd_interface_t interfaces[NETD_MAX_INTERFACES];
        uint32_t count = 0;
        status = netd_client_get_interfaces(&client, interfaces,
                                            NETD_MAX_INTERFACES, &count);
        if(report(status, "cannot enumerate interfaces")) {
            netd_client_close(&client);
            return 1;
        }
        for(uint32_t i = 0; i < count; i++)
            show(&interfaces[i]);
        netd_client_close(&client);
        return 0;
    }

    const char *name = argv[1];
    netd_interface_t info;
    status = netd_client_get_interface(&client, name, 0, &info);
    if(report(status, name)) {
        netd_client_close(&client);
        return 1;
    }
    if(argc == 2) {
        show(&info);
        netd_client_close(&client);
        return 0;
    }

    netd_ipv4_config_t ipv4 = {
        .address = info.ipv4_address,
        .netmask = info.ipv4_netmask
    };
    int address_changed = 0;
    for(int i = 2; i < argc; i++) {
        char *arg = argv[i];
        if(strcmp(arg, "up") == 0 || strcmp(arg, "down") == 0) {
            status = netd_client_set_up(&client, name, 0, arg[0] == 'u');
            if(report(status, arg)) {
                netd_client_close(&client);
                return 1;
            }
        } else if(strcmp(arg, "netmask") == 0) {
            struct in_addr mask;
            if(++i >= argc || inet_pton(AF_INET, argv[i], &mask) != 1)
                usage();
            ipv4.netmask = mask.s_addr;
            address_changed = 1;
        } else if(strcmp(arg, "mtu") == 0) {
            char *end;
            if(++i >= argc)
                usage();
            unsigned long mtu = (unsigned long) strtol(argv[i], &end, 10);
            if(*end || mtu < 576U || mtu > 65535U)
                usage();
            status = netd_client_set_mtu(&client, name, 0, (uint32_t) mtu);
            if(report(status, "set MTU")) {
                netd_client_close(&client);
                return 1;
            }
        } else {
            char buffer[INET_ADDRSTRLEN + 4];
            if(strlen(arg) >= sizeof(buffer))
                usage();
            strcpy(buffer, arg);
            char *slash = strchr(buffer, '/');
            if(slash)
                *slash++ = 0;
            struct in_addr address;
            if(inet_pton(AF_INET, buffer, &address) != 1)
                usage();
            ipv4.address = address.s_addr;
            if(slash && prefix_mask(slash, &ipv4.netmask) < 0)
                usage();
            if(!ipv4.netmask) {
                fprintf(stderr, "ifconfig: specify a prefix (ADDR/LEN) or netmask\n");
                netd_client_close(&client);
                return 1;
            }
            address_changed = 1;
        }
    }
    if(address_changed)
        status = netd_client_set_ipv4(&client, name, 0, &ipv4);
    netd_client_close(&client);
    return report(status, "configuration failed");
}
