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

mx_status_t netd_client_wifi_state(netd_client_t *client, uint32_t flags,
                                   netd_wifi_state_t *state) {
    if(state == NULL)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = NETD_OP_WIFI_STATE;
    request.value = flags;
    mx_status_t status = netd_client_call(client, &request, &reply);
    if(status != MX_OK)
        return status;
    if(reply.data.wifi.count > NETD_MAX_WIFI_NETWORKS ||
       reply.data.wifi.current_ssid_length > WIFI_SCAN_MAX_SSID_LEN)
        return (-EIO);
    *state = reply.data.wifi;
    return MX_OK;
}

static mx_status_t wifi_join_request(netd_client_t *client, uint32_t operation,
                                     const uint8_t *ssid, size_t ssid_length,
                                     const char *passphrase, uint32_t flags) {
    size_t pass_length = passphrase ? strlen(passphrase) : 0;
    if(ssid == NULL || ssid_length == 0 || ssid_length > WIFI_SCAN_MAX_SSID_LEN ||
       pass_length > WIFI_CONNECT_PASSPHRASE_MAX || flags > 0xFFU)
        return MX_ERR_INVALID_ARGS;
    netd_request_t request;
    netd_reply_t reply;
    memset(&request, 0, sizeof(request));
    request.operation = operation;
    request.data.join.ssid_length = (uint8_t) ssid_length;
    memcpy(request.data.join.ssid, ssid, ssid_length);
    request.data.join.passphrase_length = (uint8_t) pass_length;
    if(pass_length)
        memcpy(request.data.join.passphrase, passphrase, pass_length);
    request.data.join.flags = (uint8_t) flags;
    mx_status_t status = netd_client_call(client, &request, &reply);
    /* Do not leave the passphrase on the stack. */
    volatile uint8_t *wipe = (volatile uint8_t *) &request;
    for(size_t i = 0; i < sizeof(request); i++)
        wipe[i] = 0;
    return status;
}

mx_status_t netd_client_wifi_join(netd_client_t *client,
                                  const uint8_t *ssid, size_t ssid_length,
                                  const char *passphrase, uint32_t flags) {
    return wifi_join_request(client, NETD_OP_WIFI_JOIN, ssid, ssid_length,
                             passphrase, flags);
}

mx_status_t netd_client_wifi_forget(netd_client_t *client,
                                    const uint8_t *ssid, size_t ssid_length) {
    return wifi_join_request(client, NETD_OP_WIFI_FORGET, ssid, ssid_length,
                             NULL, 0);
}

const char *netd_wifi_security_text(uint8_t security) {
    if(security == 0)
        return "Open";
    if(security & WIFI_SECURITY_UNKNOWN)
        return "Protected (unknown)";
    if((security & (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3)) ==
       (WIFI_SECURITY_WPA2 | WIFI_SECURITY_WPA3))
        return "WPA2/WPA3";
    if(security & WIFI_SECURITY_WPA3)
        return "WPA3";
    if(security & WIFI_SECURITY_WPA2)
        return "WPA2";
    if(security & WIFI_SECURITY_WPA)
        return "WPA";
    if(security & WIFI_SECURITY_WEP)
        return "WEP";
    return "Protected";
}

const char *netd_wifi_state_text(uint32_t state) {
    switch(state) {
    case WIFI_CONNECT_IDLE:           return "Disconnected";
    case WIFI_CONNECT_AUTHENTICATING: return "Authenticating";
    case WIFI_CONNECT_ASSOCIATING:    return "Associating";
    case WIFI_CONNECT_WPA2:           return "Negotiating WPA2";
    case WIFI_CONNECT_CONNECTED:      return "Connected";
    case WIFI_CONNECT_FAILED:         return "Connection failed";
    default:                          return "Unknown state";
    }
}

const char *netd_wifi_failure_text(const wifi_connect_status_t *status) {
    if(status == NULL)
        return "Connection failed";
    switch(status->failed_stage) {
    case WIFI_CONNECT_AUTHENTICATING:
        return status->error == -ETIMEDOUT ?
               "The access point did not answer authentication" :
               "Authentication failed";
    case WIFI_CONNECT_ASSOCIATING:
        return status->error == -EINVAL ?
               "Invalid association response from the access point" :
               "Association failed";
    case WIFI_CONNECT_WPA2:
        if(status->error == -ETIMEDOUT)
            return "WPA2 handshake timed out: check the password";
        if(status->error == -ECONNRESET)
            return "The access point ended the handshake: check the password";
        return "WPA2 handshake failed";
    default:
        return "Connection failed";
    }
}

int netd_wifi_signal_level(int8_t rssi_dbm) {
    if(rssi_dbm >= 0)
        return 0;     /* not measured */
    if(rssi_dbm >= -55)
        return 4;
    if(rssi_dbm >= -67)
        return 3;
    if(rssi_dbm >= -75)
        return 2;
    if(rssi_dbm >= -85)
        return 1;
    return 0;
}

void netd_wifi_ssid_text(const uint8_t *ssid, size_t length, char *out, size_t size) {
    size_t n = 0;
    if(size == 0)
        return;
    for(size_t i = 0; i < length && n + 1 < size;) {
        uint8_t c = ssid[i];
        size_t seq = c < 0x80 ? 1 : c >= 0xF0 && c < 0xF5 ? 4 :
                     c >= 0xE0 ? 3 : c >= 0xC2 && c < 0xE0 ? 2 : 0;
        int ok = seq != 0 && i + seq <= length && (seq > 1 || c >= 32) && c != 127;
        for(size_t j = 1; ok && j < seq; j++)
            ok = (ssid[i + j] & 0xC0) == 0x80;
        if(!ok || n + seq >= size) {
            out[n++] = '?';
            i++;
            continue;
        }
        memcpy(out + n, ssid + i, seq);
        n += seq;
        i += seq;
    }
    out[n] = 0;
}
