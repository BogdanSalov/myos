/*
 * netd: the userspace network control plane.
 *
 * Applications use this IPC API for interface, IPv4, route, DNS and wireless
 * configuration. Hardware-specific work remains behind the generic kernel
 * netdev and wireless interfaces.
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
#include <arpa/inet.h>
#include <net/route.h>
#include <libsys.h>
#include <net/netd.h>

#define NETD_MAX_CLIENTS 32U
#define DNS_CONFIG_PATH "/config/net/dns.cfg"

int netd_dhcp_start_default(void);
int netd_dns_resolve_a(const char *name, uint32_t server, netd_dns_result_t *result);
void netd_wifi_init(int control_socket);
mx_duration_t netd_wifi_tick(void);
int netd_wifi_state(uint32_t flags, netd_wifi_state_t *out);
int netd_wifi_join(const netd_wifi_join_t *request);
int netd_wifi_forget(const netd_wifi_join_t *request);
int netd_wifi_connect_index(const wifi_connect_request_t *request);
int netd_wifi_disconnect(void);

static mx_handle_t registry = MX_HANDLE_INVALID;
static mx_handle_t service = MX_HANDLE_INVALID;
static mx_handle_t clients[NETD_MAX_CLIENTS];
static int control_socket = -1;

static void close_handle(mx_handle_t *h) {
    if(*h != MX_HANDLE_INVALID)
        mx_handle_close(*h);
    *h = MX_HANDLE_INVALID;
}

static void set_sockaddr(struct sockaddr *addr, uint32_t ipv4) {
    struct sockaddr_in *sin = (struct sockaddr_in *) addr;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = ipv4;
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

    if(strncmp(out->name, "wlan", 4) == 0) {
        if(ioctl(control_socket, SIOCGWIFICONNECT,
                 &out->wifi_status) == 0)
            out->wifi_status_valid = 1;
    }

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

static int set_interface_mtu(const netd_request_t *req) {
    netd_interface_t info;
    if(find_interface(req, &info) < 0)
        return -1;
    if(req->value < 576U || req->value > 65535U) {
        errno = EINVAL;
        return -1;
    }
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, info.name, IFNAMSIZ);
    r.ifr_mtu = (int) req->value;
    return ioctl(control_socket, SIOCSIFMTU, &r);
}

static int set_ipv4(const netd_request_t *req) {
    netd_interface_t info;
    if(find_interface(req, &info) < 0)
        return -1;
    if(req->data.ipv4.address == 0 || req->data.ipv4.netmask == 0) {
        errno = EINVAL;
        return -1;
    }
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, info.name, IFNAMSIZ);
    set_sockaddr(&r.ifr_addr, req->data.ipv4.address);
    if(ioctl(control_socket, SIOCSIFADDR, &r) < 0)
        return -1;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, info.name, IFNAMSIZ);
    set_sockaddr(&r.ifr_netmask, req->data.ipv4.netmask);
    return ioctl(control_socket, SIOCSIFNETMASK, &r);
}

static int clear_ipv4(const netd_request_t *req) {
    netd_interface_t info;
    if(find_interface(req, &info) < 0)
        return -1;
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    memcpy(r.ifr_name, info.name, IFNAMSIZ);
    set_sockaddr(&r.ifr_addr, 0);
    return ioctl(control_socket, SIOCSIFADDR, &r);
}

static int change_route(const netd_request_t *req, int add) {
    netd_interface_t info;
    if(req->ifindex || req->ifname[0]) {
        if(find_interface(req, &info) < 0)
            return -1;
    } else {
        errno = EINVAL;
        return -1;
    }
    if(req->data.route.metric > 32766 ||
       (req->data.route.flags & ~(NETD_ROUTE_GATEWAY | NETD_ROUTE_HOST))) {
        errno = EINVAL;
        return -1;
    }
    struct rtentry route;
    memset(&route, 0, sizeof(route));
    set_sockaddr(&route.rt_dst, req->data.route.destination);
    set_sockaddr(&route.rt_genmask, req->data.route.netmask);
    set_sockaddr(&route.rt_gateway, req->data.route.gateway);
    route.rt_flags = RTF_UP;
    if(req->data.route.flags & NETD_ROUTE_GATEWAY)
        route.rt_flags |= RTF_GATEWAY;
    if(req->data.route.flags & NETD_ROUTE_HOST)
        route.rt_flags |= RTF_HOST;
    route.rt_metric = (short) (req->data.route.metric + 1U);
    route.rt_dev = info.name;
    return ioctl(control_socket, add ? SIOCADDRT : SIOCDELRT, &route);
}

static int read_dns(netd_dns_config_t *dns) {
    char buf[1024];
    memset(dns, 0, sizeof(*dns));
    int fd = open(DNS_CONFIG_PATH, O_RDONLY, 0);
    if(fd < 0)
        return -1;
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n < 0)
        return -1;
    buf[n] = 0;
    char *line = buf;
    while(line && *line && dns->count < NETD_MAX_DNS_SERVERS) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        while(*line == ' ' || *line == '\t')
            line++;
        if(strncmp(line, "nameserver", 10) == 0 &&
           (line[10] == ' ' || line[10] == '\t')) {
            char *addr = line + 10;
            while(*addr == ' ' || *addr == '\t')
                addr++;
            char *end = addr;
            while(*end && *end != ' ' && *end != '\t' && *end != '\r')
                end++;
            *end = 0;
            struct in_addr parsed;
            if(inet_pton(AF_INET, addr, &parsed) == 1)
                dns->servers[dns->count++] = parsed.s_addr;
        }
        line = next;
    }
    return 0;
}

static int write_dns(const netd_dns_config_t *dns) {
    if(dns->count > NETD_MAX_DNS_SERVERS) {
        errno = EINVAL;
        return -1;
    }
    char buf[256];
    size_t used = (size_t) snprintf(buf, sizeof(buf),
                                    "# managed by netd\n");
    for(uint32_t i = 0; i < dns->count; i++) {
        struct in_addr addr = {dns->servers[i]};
        char text[INET_ADDRSTRLEN];
        if(dns->servers[i] == 0 || inet_ntop(AF_INET, &addr, text, sizeof(text)) == NULL) {
            errno = EINVAL;
            return -1;
        }
        int n = snprintf(buf + used, sizeof(buf) - used, "nameserver %s\n", text);
        if(n < 0 || (size_t) n >= sizeof(buf) - used) {
            errno = ENOSPC;
            return -1;
        }
        used += (size_t) n;
    }
    int fd = open(DNS_CONFIG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return -1;
    size_t written = 0;
    while(written < used) {
        long n = write(fd, buf + written, (long) (used - written));
        if(n < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return -1;
        }
        if(n == 0) {
            close(fd);
            errno = EIO;
            return -1;
        }
        written += (size_t) n;
    }
    close(fd);
    return 0;
}

static int handle_request(const netd_request_t *req, netd_reply_t *reply) {
    memset(reply, 0, sizeof(*reply));
    reply->version = NETD_PROTOCOL_VERSION;
    reply->operation = req->operation;
    if(req->version != NETD_PROTOCOL_VERSION)
        return -EINVAL;

    switch(req->operation) {
    case NETD_OP_GET_INTERFACES:
        for(uint32_t i = 1; i <= NETD_MAX_INTERFACES &&
                             reply->count < NETD_MAX_INTERFACES; i++) {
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
        return set_interface_up(req) < 0 ? -errno : 0;
    case NETD_OP_SET_MTU:
        return set_interface_mtu(req) < 0 ? -errno : 0;
    case NETD_OP_SET_IPV4:
        return set_ipv4(req) < 0 ? -errno : 0;
    case NETD_OP_CLEAR_IPV4:
        return clear_ipv4(req) < 0 ? -errno : 0;
    case NETD_OP_ROUTE_ADD:
    case NETD_OP_ROUTE_DELETE:
        return change_route(req, req->operation == NETD_OP_ROUTE_ADD) < 0 ? -errno : 0;
    case NETD_OP_GET_DNS:
        if(read_dns(&reply->data.dns) < 0)
            return -errno;
        reply->count = reply->data.dns.count;
        return 0;
    case NETD_OP_SET_DNS:
        return write_dns(&req->data.dns) < 0 ? -errno : 0;
    case NETD_OP_RESOLVE_A:
        if(netd_dns_resolve_a(req->data.dns_query.name,
                              req->data.dns_query.server,
                              &reply->data.dns_result) < 0)
            return -errno;
        reply->count = reply->data.dns_result.count;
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
        return netd_wifi_connect_index(&req->data.connect);
    case NETD_OP_WIFI_DISCONNECT:
        return netd_wifi_disconnect();
    case NETD_OP_WIFI_STATE: {
        int error = netd_wifi_state(req->value, &reply->data.wifi);
        reply->count = reply->data.wifi.count;
        return error;
    }
    case NETD_OP_WIFI_JOIN:
        return netd_wifi_join(&req->data.join);
    case NETD_OP_WIFI_FORGET:
        return netd_wifi_forget(&req->data.join);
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
    reply.status = handle_request(&req, &reply);
    /* Requests may carry a Wi-Fi passphrase. */
    volatile uint8_t *wipe = (volatile uint8_t *) &req;
    for(size_t i = 0; i < sizeof(req); i++)
        wipe[i] = 0;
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
    if(netd_dhcp_start_default() < 0)
        fprintf(stderr, "netd: DHCP worker could not start: %s\n", strerror(errno));
    netd_wifi_init(control_socket);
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
        /* Wi-Fi joins and the startup join are followed by polling. */
        st = mx_waitset_wait(&waitset, netd_wifi_tick(), results,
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
