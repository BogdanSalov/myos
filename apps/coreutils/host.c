#include "util.h"
#include <net/netd_client.h>

/*
 * host [-4|-6] [-s server] name
 *
 * DNS transport, the servers, caching and parsing belong to netd; this
 * program only asks it and prints the answer.
 */
int main(int argc, char **argv) {
    const char *name = NULL;
    netd_addr_t server = {0};
    uint32_t family = NETD_AF_UNSPEC;
    int have_server = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            if(netd_addr_parse(argv[++i], &server) < 0) {
                fprintf(stderr, "host: %s: not an address\n", argv[i]);
                return 1;
            }
            have_server = 1;
        } else if(strcmp(argv[i], "-4") == 0) {
            family = NETD_AF_INET;
        } else if(strcmp(argv[i], "-6") == 0) {
            family = NETD_AF_INET6;
        } else if(name == NULL && argv[i][0] != '-') {
            name = argv[i];
        } else {
            name = NULL;
            break;
        }
    }
    if(name == NULL) {
        fprintf(stderr, "usage: host [-4|-6] [-s server] name\n");
        return 1;
    }

    netd_client_t client = NETD_CLIENT_INITIALIZER;
    mx_status_t status = netd_client_open(&client);
    if(status != MX_OK) {
        fprintf(stderr, "host: netd is unavailable: %s\n", strerror(-status));
        return 1;
    }
    netd_resolve_result_t result;
    status = netd_client_resolve(&client, name, family, have_server ? &server : NULL, &result);
    netd_client_close(&client);
    if(status == -ENOENT) {
        printf("Host %s not found: 3(NXDOMAIN)\n", name);
        return 1;
    }
    if(status != MX_OK) {
        fprintf(stderr, "host: cannot resolve %s: %s\n", name,
                status == MX_ERR_TIMED_OUT ? "no answer from the DNS servers" :
                status == -ENETUNREACH ? "no DNS server configured" : strerror(-status));
        return 1;
    }
    if(result.count == 0) {
        printf("%s has no %saddress\n", name,
               family == NETD_AF_INET ? "IPv4 " : family == NETD_AF_INET6 ? "IPv6 " : "");
        return 1;
    }
    for(uint32_t i = 0; i < result.count; i++) {
        char text[64];
        const netd_addr_t *a = &result.addresses[i];
        printf("%s has %saddress %s\n", name, a->family == NETD_AF_INET6 ? "IPv6 " : "",
               netd_addr_format(a, 0, text, sizeof(text)));
    }
    return 0;
}
