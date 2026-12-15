#include "util.h"
#include <arpa/inet.h>
#include <lib/net/netd_client.h>

/*
 * host [-s server] name
 *
 * DNS transport, resolver selection and parsing are owned by netd. This
 * program is a presentation-only client of the shared netd library.
 */
int main(int argc, char **argv) {
    const char *name = NULL;
    uint32_t server = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            struct in_addr address;
            if(inet_pton(AF_INET, argv[++i], &address) != 1) {
                fprintf(stderr, "host: %s: not an IPv4 address\n", argv[i]);
                return 1;
            }
            server = address.s_addr;
        } else if(name == NULL && argv[i][0] != '-') {
            name = argv[i];
        } else {
            name = NULL;
            break;
        }
    }
    if(name == NULL) {
        fprintf(stderr, "usage: host [-s server] name\n");
        return 1;
    }

    struct in_addr literal;
    if(inet_pton(AF_INET, name, &literal) == 1) {
        printf("%s has address %s\n", name, name);
        return 0;
    }

    netd_client_t client = NETD_CLIENT_INITIALIZER;
    mx_status_t status = netd_client_open(&client);
    if(status != MX_OK) {
        fprintf(stderr, "host: netd is unavailable: %s\n",
                strerror(-status));
        return 1;
    }

    netd_dns_result_t result;
    status = netd_client_resolve_a(&client, name, server, &result);
    netd_client_close(&client);
    if(status != MX_OK) {
        fprintf(stderr, "host: cannot resolve %s: %s\n",
                name, strerror(-status));
        return 1;
    }
    if(result.count == 0) {
        printf("%s has no IPv4 address\n", name);
        return 1;
    }
    for(uint32_t i = 0; i < result.count; i++) {
        struct in_addr address = {result.addresses[i]};
        printf("%s has address %s\n", name, inet_ntoa(address));
    }
    return 0;
}
