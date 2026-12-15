/*
 * netd: the userspace network control plane.
 *
 * It exposes one stable IPC protocol to all network-aware applications.
 * Interface enumeration and link administration use the generic netdev
 * socket ABI. Wireless operations use the shared wireless ABI; no driver
 * names, PCI identifiers, or private driver structures appear here.
 *
 * This first implementation is deliberately synchronous: one request and
 * one reply per client channel. Event subscriptions, DHCP orchestration,
 * persistent profiles, and policy routing can be layered onto this protocol
 * after the basic service is exercised by clients.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <netinet/in.h>
#include <libsys.h>
#include <net/netd.h>

#define NETD_MAX_CLIENTS 32U

static mx_handle_t registry = MX_HANDLE_INVALID;
static mx_handle_t service = MX_HANDLE_INVALID;
static mx_handle_t clients[NETD_MAX_CLIENTS];
static int control_socket = -1;

static void close_handle(mx_handle_t *h) {
    if(*h != MX_HANDLE_INVALID)
        mx_handle_close(*h);
    *h = MX_HANDLE_INVALID;
}

static int interface_name(uint32_t index, char name[IFNAMSIZ]) {
    struct ifreq req;
    memset(&req, 0, sizeof(req));
    req.ifr_ifindex = (int) index;
    if(ioctl(control_socket, SIOCGIFNAME, &req) < 0)
        return -1;
    memcpy(name, req.ifr_name, IFNAMSIZ);
    name[IFNAMSIZ - 1] = 0;
    return 0;
}

static int read_interface(uint32_t index, netd_interface_t *out) {
    struct ifreq req;
    memset(out, 0, sizeof(*out));
    if(interface_name(index, out->name) < 0)
        return -1;

    out->ifindex = index;
    memset(&req, 0, sizeof(req));
    memcpy(req.ifr_name, out->name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFFLAGS, &req) < 0)
        return -1;
    out->flags = (uint32_t) (unsigned short) req.ifr_flags;

    memset(&req, 0, sizeof(req));
    memcpy(req.ifr_name, out->name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFMTU, &req) == 0 && req.ifr_mtu > 0)
        out->mtu = (uint32_t) req.ifr_mtu;

    memset(&req, 0, sizeof(req));
    memcpy(req.ifr_name, out->name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFHWADDR, &req) == 0) {
        out->hardware_type = (uint16_t) req.ifr_hwaddr.sa_family;
        if(out->hardware_type == ARPHRD_ETHER) {
            out->address_length = 6;
            memcpy(out->hardware_address, req.ifr_hwaddr.sa_data, 6);
        }
    }

    memset(&req, 0, sizeof(req));
    memcpy(req.ifr_name, out->name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFADDR, &req) == 0 &&
       ((struct sockaddr_in *) &req.ifr_addr)->sin_family == AF_INET)
        out->ipv4_address = ((struct sockaddr_in *) &req.ifr_addr)->sin_addr.s_addr;

    memset(&req, 0, sizeof(req));
    memcpy(req.ifr_name, out->name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFNETMASK, &req) == 0 &&
       ((struct sockaddr_in *) &req.ifr_netmask)->sin_family == AF_INET)
        out->ipv4_netmask = ((struct sockaddr_in *) &req.ifr_netmask)->sin_addr.s_addr;
    return 0;
}

static int find_interface(const netd_request_t *req, netd_interface_t *out) {
    if(req->ifindex)
        return read_interface(req->ifindex, out);
    if(req->ifname[0]) {
        struct ifreq r;
        memset(&r, 0, sizeof(r));
        memcpy(r.ifr_name, req->ifname, IFNAMSIZ);
        r.ifr_name[IFNAMSIZ - 1] = 0;
        if(ioctl(control_socket, SIOCGIFINDEX, &r) < 0)
            return -1;
        return read_interface((uint32_t) r.ifr_ifindex, out);
    }
    errno = EINVAL;
    return -1;
}

static int set_interface_up(const netd_request_t *req) {
    netd_interface_t info;
    if(find_interface(req, &info) < 0)
        return -1;
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, info.name, IFNAMSIZ);
    if(ioctl(control_socket, SIOCGIFFLAGS, &r) < 0)
        return -1;
    if(req->value)
        r.ifr_flags |= IFF_UP;
    else
        r.ifr_flags &= (short) ~IFF_UP;
    return ioctl(control_socket, SIOCSIFFLAGS, &r);
}

static int handle_request(const netd_request_t *req, netd_reply_t *reply) {
    memset(reply, 0, sizeof(*reply));
    reply->version = NETD_PROTOCOL_VERSION;
    reply->operation = req->operation;
    if(req->version != NETD_PROTOCOL_VERSION)
        return -EINVAL;

    switch(req->operation) {
    case NETD_OP_GET_INTERFACES:
        for(uint32_t i = 1; i <= NETD_MAX_INTERFACES; i++) {
            netd_interface_t *d = &reply->data.interfaces[reply->count];
            if(read_interface(i, d) < 0)
                break;
            reply->count++;
        }
        return 0;

    case NETD_OP_GET_INTERFACE:
        if(find_interface(req, &reply->data.interface) < 0)
            return -errno;
        reply->count = 1;
        return 0;

    case NETD_OP_SET_UP:
        if(set_interface_up(req) < 0)
            return -errno;
        return 0;

    case NETD_OP_WIFI_SCAN:
        return ioctl(control_socket, SIOCWIFISCAN, (void *) &req->data.scan) < 0 ? -errno : 0;

    case NETD_OP_WIFI_SCAN_STATUS:
        return ioctl(control_socket, SIOCGWIFISTATUS, &reply->data.scan_status) < 0 ? -errno : 0;

    case NETD_OP_WIFI_SCAN_RESULT: {
        wifi_scan_result_t result = req->data.scan_result;
        if(ioctl(control_socket, SIOCGWIFISCANRESULT, &result) < 0)
            return -errno;
        reply->data.scan_result = result;
        return 0;
    }

    case NETD_OP_WIFI_CONNECT:
        return ioctl(control_socket, SIOCWIFICONNECT, (void *) &req->data.connect) < 0 ? -errno : 0;

    case NETD_OP_WIFI_CONNECT_STATUS:
        return ioctl(control_socket, SIOCGWIFICONNECT, &reply->data.connect_status) < 0 ? -errno : 0;

    default:
        return -EINVAL;
    }
}

static int serve_client(mx_handle_t channel) {
    netd_request_t req;
    netd_reply_t reply;
    mx_handle_t received[1];
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read_wait(channel, &req, sizeof(req), received, 1,
                                          0, &bytes, &handles);
    for(uint32_t i = 0; i < handles; i++)
        mx_handle_close(received[i]);
    if(st == MX_ERR_SHOULD_WAIT || st == MX_ERR_TIMED_OUT)
        return 1;
    if(st != MX_OK || bytes != sizeof(req))
        return 0;

    int result = handle_request(&req, &reply);
    reply.status = result;
    if(mx_channel_write(channel, &reply, sizeof(reply), NULL, 0) != MX_OK)
        return 0;
    return 1;
}

static void accept_clients(void) {
    for(;;) {
        mx_handle_t channel;
        if(mx_svc_accept(service, 0, &channel) != MX_OK)
            return;
        uint32_t slot;
        for(slot = 0; slot < NETD_MAX_CLIENTS; slot++)
            if(clients[slot] == MX_HANDLE_INVALID)
                break;
        if(slot == NETD_MAX_CLIENTS)
            mx_handle_close(channel);
        else
            clients[slot] = channel;
    }
}

int main(void) {
    for(uint32_t i = 0; i < NETD_MAX_CLIENTS; i++)
        clients[i] = MX_HANDLE_INVALID;

    control_socket = socket(AF_INET, SOCK_DGRAM, 0);
    if(control_socket < 0) {
        fprintf(stderr, "netd: cannot open network control socket: %s\n", strerror(errno));
        return 1;
    }

    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_register(registry, MX_NETD_SERVICE, &service);
    if(st != MX_OK) {
        fprintf(stderr, "netd: cannot register service '%s': %s\n",
                MX_NETD_SERVICE, strerror(-st));
        close(control_socket);
        return 1;
    }
    printf("netd: registered '%s', protocol v%u\n",
           MX_NETD_SERVICE, NETD_PROTOCOL_VERSION);

    for(;;) {
        mx_waitset_t waitset;
        mx_wait_result_t results[1 + NETD_MAX_CLIENTS];
        uint32_t count = 0;
        mx_waitset_init(&waitset);
        mx_waitset_add(&waitset, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(uint32_t i = 0; i < NETD_MAX_CLIENTS; i++)
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&waitset, clients[i],
                               MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
        st = mx_waitset_wait(&waitset, MX_TIME_INFINITE, results,
                             1 + NETD_MAX_CLIENTS, &count);
        if(st != MX_OK && st != MX_ERR_INTERRUPTED)
            continue;
        if(mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK) {
            fprintf(stderr, "netd: service registry disconnected\n");
            return 1;
        }
        accept_clients();
        for(uint32_t i = 0; i < NETD_MAX_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID)
                continue;
            mx_signals_t pending = 0;
            if(mx_object_wait_one(clients[i],
                    MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, &pending) != MX_OK)
                continue;
            if(pending & MX_SIGNAL_READABLE) {
                if(!serve_client(clients[i])) {
                    close_handle(&clients[i]);
                    continue;
                }
            }
            if(clients[i] != MX_HANDLE_INVALID &&
               mx_object_wait_one(clients[i], MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK)
                close_handle(&clients[i]);
        }
    }
}
