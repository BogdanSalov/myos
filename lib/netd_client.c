#include <string.h>
#include <errno.h>
#include <net/netd_client.h>

mx_status_t netd_client_open(netd_client_t *client) {
    if(client == NULL)
        return MX_ERR_INVALID_ARGS;
    client->channel = MX_HANDLE_INVALID;

    mx_handle_t root = MX_HANDLE_INVALID;
    mx_status_t status = mx_svc_root(&root);
    if(status != MX_OK)
        return status;

    status = mx_svc_connect(root, MX_NETD_SERVICE, &client->channel);
    if(status != MX_OK)
        client->channel = MX_HANDLE_INVALID;
    return status;
}

void netd_client_close(netd_client_t *client) {
    if(client == NULL)
        return;
    if(client->channel != MX_HANDLE_INVALID)
        mx_handle_close(client->channel);
    client->channel = MX_HANDLE_INVALID;
}

mx_status_t netd_client_call(netd_client_t *client,
                             const netd_request_t *request,
                             netd_reply_t *reply) {
    if(client == NULL || request == NULL || reply == NULL ||
       client->channel == MX_HANDLE_INVALID)
        return MX_ERR_INVALID_ARGS;

    netd_request_t wire_request = *request;
    wire_request.version = NETD_PROTOCOL_VERSION;
    memset(reply, 0, sizeof(*reply));

    mx_channel_call_args_t call = {
        &wire_request, 0, sizeof(wire_request), 0,
        reply, NULL, sizeof(*reply), 0
    };
    uint32_t received_bytes = 0;
    uint32_t received_handles = 0;
    mx_status_t status = mx_channel_call(client->channel, &call,
                                         MX_TIME_INFINITE,
                                         &received_bytes,
                                         &received_handles);
    if(status != MX_OK)
        return status;
    if(received_handles != 0 || received_bytes != sizeof(*reply))
        return (-EIO);
    if(reply->version != NETD_PROTOCOL_VERSION ||
       reply->operation != request->operation)
        return (-EIO);
    if(reply->status < 0)
        return (mx_status_t) reply->status;
    return MX_OK;
}

mx_status_t netd_client_resolve_a(netd_client_t *client,
                                  const char *name,
                                  uint32_t server,
                                  netd_dns_result_t *result) {
    if(name == NULL || result == NULL)
        return MX_ERR_INVALID_ARGS;
    size_t length = strlen(name);
    if(length == 0 || length >= NETD_DNS_NAME_MAX)
        return MX_ERR_INVALID_ARGS;

    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_RESOLVE_A;
    request.data.dns_query.server = server;
    memcpy(request.data.dns_query.name, name, length + 1);

    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status != MX_OK)
        return status;
    if(reply.data.dns_result.count > NETD_DNS_MAX_ADDRESSES)
        return (-EIO);
    *result = reply.data.dns_result;
    return MX_OK;
}

mx_status_t netd_client_get_interfaces(netd_client_t *client,
                                       netd_interface_t *interfaces,
                                       uint32_t capacity,
                                       uint32_t *count) {
    if(count == NULL || (capacity != 0 && interfaces == NULL))
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    if(capacity > NETD_MAX_INTERFACES)
        capacity = NETD_MAX_INTERFACES;

    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_GET_INTERFACES;

    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status != MX_OK)
        return status;
    if(reply.count > NETD_MAX_INTERFACES)
        return (-EIO);
    *count = reply.count;
    if(reply.count > capacity)
        return MX_ERR_BUFFER_TOO_SMALL;
    if(reply.count != 0)
        memcpy(interfaces, reply.data.interfaces,
               reply.count * sizeof(*interfaces));
    return MX_OK;
}

mx_status_t netd_client_get_interface(netd_client_t *client,
                                      const char *name,
                                      uint32_t ifindex,
                                      netd_interface_t *interface) {
    if(interface == NULL || (name == NULL && ifindex == 0))
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_GET_INTERFACE;
    request.ifindex = ifindex;
    if(name != NULL) {
        size_t length = strlen(name);
        if(length == 0 || length >= IFNAMSIZ)
            return MX_ERR_INVALID_ARGS;
        memcpy(request.ifname, name, length + 1);
    }

    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status != MX_OK)
        return status;
    if(reply.count != 1)
        return (-EIO);
    *interface = reply.data.interface;
    return MX_OK;
}

mx_status_t netd_client_set_up(netd_client_t *client,
                               const char *name,
                               uint32_t ifindex,
                               int up) {
    if(name == NULL && ifindex == 0)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_SET_UP;
    request.ifindex = ifindex;
    request.value = up ? 1U : 0U;
    if(name != NULL) {
        size_t length = strlen(name);
        if(length == 0 || length >= IFNAMSIZ)
            return MX_ERR_INVALID_ARGS;
        memcpy(request.ifname, name, length + 1);
    }
    return netd_client_call(client, &request, &reply);
}

static mx_status_t netd_client_interface_request(netd_client_t *client,
                                                 const char *name,
                                                 uint32_t ifindex,
                                                 uint32_t operation,
                                                 const void *data,
                                                 size_t data_size,
                                                 uint32_t value) {
    if((name == NULL && ifindex == 0) || data_size > sizeof(((netd_request_t *) 0)->data))
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = operation;
    request.ifindex = ifindex;
    request.value = value;
    if(name != NULL) {
        size_t length = strlen(name);
        if(length == 0 || length >= IFNAMSIZ)
            return MX_ERR_INVALID_ARGS;
        memcpy(request.ifname, name, length + 1);
    }
    if(data != NULL && data_size != 0)
        memcpy(&request.data, data, data_size);
    return netd_client_call(client, &request, &reply);
}

mx_status_t netd_client_set_mtu(netd_client_t *client,
                                const char *name,
                                uint32_t ifindex,
                                uint32_t mtu) {
    if(mtu < 576U || mtu > 65535U)
        return MX_ERR_INVALID_ARGS;
    return netd_client_interface_request(client, name, ifindex,
                                         NETD_OP_SET_MTU, NULL, 0, mtu);
}

mx_status_t netd_client_set_ipv4(netd_client_t *client,
                                 const char *name,
                                 uint32_t ifindex,
                                 const netd_ipv4_config_t *config) {
    if(config == NULL)
        return MX_ERR_INVALID_ARGS;
    return netd_client_interface_request(client, name, ifindex,
                                         NETD_OP_SET_IPV4, config,
                                         sizeof(*config), 0);
}

mx_status_t netd_client_clear_ipv4(netd_client_t *client,
                                   const char *name,
                                   uint32_t ifindex) {
    return netd_client_interface_request(client, name, ifindex,
                                         NETD_OP_CLEAR_IPV4, NULL, 0, 0);
}

mx_status_t netd_client_route(netd_client_t *client,
                              const char *name,
                              uint32_t ifindex,
                              const netd_route_config_t *route,
                              int add) {
    if(route == NULL)
        return MX_ERR_INVALID_ARGS;
    return netd_client_interface_request(client, name, ifindex,
                                         add ? NETD_OP_ROUTE_ADD : NETD_OP_ROUTE_DELETE,
                                         route, sizeof(*route), 0);
}

mx_status_t netd_client_get_dns(netd_client_t *client,
                                netd_dns_config_t *config) {
    if(config == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_GET_DNS;
    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status != MX_OK)
        return status;
    if(reply.data.dns.count > NETD_MAX_DNS_SERVERS)
        return (-EIO);
    *config = reply.data.dns;
    return MX_OK;
}

mx_status_t netd_client_set_dns(netd_client_t *client,
                                const netd_dns_config_t *config) {
    if(config == NULL || config->count > NETD_MAX_DNS_SERVERS)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_SET_DNS;
    request.data.dns = *config;
    return netd_client_call(client, &request, &reply);
}

mx_status_t netd_client_wifi_scan(netd_client_t *client,
                                  const wifi_scan_request_t *scan) {
    if(scan == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_SCAN;
    request.data.scan = *scan;
    return netd_client_call(client, &request, &reply);
}

mx_status_t netd_client_wifi_scan_status(netd_client_t *client,
                                         wifi_scan_status_t *scan_status) {
    if(scan_status == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_SCAN_STATUS;
    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status == MX_OK)
        *scan_status = reply.data.scan_status;
    return status;
}

mx_status_t netd_client_wifi_scan_result(netd_client_t *client,
                                         wifi_scan_result_t *scan_result) {
    if(scan_result == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_SCAN_RESULT;
    request.data.scan_result = *scan_result;
    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status == MX_OK)
        *scan_result = reply.data.scan_result;
    return status;
}

mx_status_t netd_client_wifi_connect(netd_client_t *client,
                                     const wifi_connect_request_t *connect) {
    if(connect == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_CONNECT;
    request.data.connect = *connect;
    return netd_client_call(client, &request, &reply);
}

mx_status_t netd_client_wifi_connect_status(netd_client_t *client,
                                            wifi_connect_status_t *connect_status) {
    if(connect_status == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_CONNECT_STATUS;
    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status == MX_OK)
        *connect_status = reply.data.connect_status;
    return status;
}

mx_status_t netd_client_wifi_disconnect(netd_client_t *client) {
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_DISCONNECT;
    return netd_client_call(client, &request, &reply);
}
