#include "util.h"
#include <arpa/inet.h>
#include <libsys.h>
#include <net/netd.h>

/*
 * host [-s server] name
 *
 * DNS transport, resolver selection and parsing are owned by netd. This
 * program is deliberately a small presentation-only IPC client.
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

    mx_handle_t root = MX_HANDLE_INVALID, service = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&root);
    if(st != MX_OK) {
        fprintf(stderr, "host: cannot access service registry: %s\n", strerror(-st));
        return 1;
    }
    st = mx_svc_connect(root, MX_NETD_SERVICE, &service);
    if(st != MX_OK) {
        fprintf(stderr, "host: netd is unavailable: %s\n", strerror(-st));
        return 1;
    }

    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    memset(&reply, 0, sizeof(reply));
    request.version = NETD_PROTOCOL_VERSION;
    request.operation = NETD_OP_RESOLVE_A;
    request.data.dns_query.server = server;
    size_t length = strlen(name);
    if(length >= sizeof(request.data.dns_query.name)) {
        fprintf(stderr, "host: name is too long\n");
        mx_handle_close(service);
        return 1;
    }
    memcpy(request.data.dns_query.name, name, length + 1);

    mx_channel_call_args_t call = {
        &request, 0, sizeof(request), 0,
        &reply, NULL, sizeof(reply), 0
    };
    uint32_t received_bytes = 0, received_handles = 0;
    st = mx_channel_call(service, &call, MX_TIME_INFINITE,
                         &received_bytes, &received_handles);
    mx_handle_close(service);
    if(st != MX_OK || received_bytes != sizeof(reply)) {
        fprintf(stderr, "host: netd request failed: %s\n",
                st == MX_OK ? "invalid reply" : strerror(-st));
        return 1;
    }
    if(reply.status < 0) {
        fprintf(stderr, "host: cannot resolve %s: %s\n", name,
                strerror(-reply.status));
        return 1;
    }
    if(reply.data.dns_result.count == 0) {
        printf("%s has no IPv4 address\n", name);
        return 1;
    }
    for(uint32_t i = 0; i < reply.data.dns_result.count &&
                        i < NETD_DNS_MAX_ADDRESSES; i++) {
        struct in_addr address = {reply.data.dns_result.addresses[i]};
        printf("%s has address %s\n", name, inet_ntoa(address));
    }
    return 0;
}
