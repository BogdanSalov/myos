/*
 * DHCP lease manager, hosted inside netd.
 *
 * This is an internal netd worker, not a separately privileged application.
 * It owns DHCP discovery/renewal and applies leases before publishing DNS.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>

#define DHCP_CFG "/config/net/dhcp.cfg"
#define DNS_CFG "/config/net/dns.cfg"
#define DHCP_DNS_MAX 3

enum { DHCP_DISCOVER = 1, DHCP_OFFER, DHCP_REQUEST, DHCP_DECLINE, DHCP_ACK, DHCP_NAK };

struct __attribute__((packed)) dhcp_message {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16];
    uint8_t sname[64], file[128];
    uint32_t magic;
    uint8_t options[312];
};

typedef struct dhcp_lease {
    int type;
    struct in_addr address, netmask, router, server;
    struct in_addr dns[DHCP_DNS_MAX];
    int dns_count;
    uint32_t lease_seconds;
} dhcp_lease_t;

#define DHCP_MAX_INTERFACES 8U

typedef struct dhcp_worker_context {
    pthread_t thread;
    char ifname[IFNAMSIZ];
    int started;
    unsigned link_generation; /* bumped when netd changes the link (Wi-Fi join) */
} dhcp_worker_context_t;

static dhcp_worker_context_t dhcp_workers[DHCP_MAX_INTERFACES];
static pthread_mutex_t dhcp_workers_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000 + (uint64_t) ts.tv_nsec / 1000000;
}

static void sleep_seconds(uint32_t seconds) {
    struct timespec req = {(time_t) seconds, 0}, rem;
    while(nanosleep(&req, &rem) < 0 && errno == EINTR)
        req = rem;
}

static void sockaddr_ipv4(struct sockaddr *out, struct in_addr address) {
    struct sockaddr_in *sin = (struct sockaddr_in *) out;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_addr = address;
}

static int dhcp_send(int fd, uint32_t xid, const uint8_t mac[6], int type,
                     struct in_addr ciaddr, struct in_addr requested,
                     struct in_addr server) {
    struct dhcp_message message;
    memset(&message, 0, sizeof(message));
    message.op = 1;
    message.htype = 1;
    message.hlen = 6;
    message.xid = xid;
    message.flags = htons(0x8000);
    message.ciaddr = ciaddr.s_addr;
    memcpy(message.chaddr, mac, 6);
    message.magic = htonl(0x63825363);

    uint8_t *option = message.options;
    *option++ = 53; *option++ = 1; *option++ = (uint8_t) type;
    if(requested.s_addr) {
        *option++ = 50; *option++ = 4;
        memcpy(option, &requested, 4); option += 4;
    }
    if(server.s_addr) {
        *option++ = 54; *option++ = 4;
        memcpy(option, &server, 4); option += 4;
    }
    *option++ = 55; *option++ = 4;
    *option++ = 1; *option++ = 3; *option++ = 6; *option++ = 51;
    *option++ = 12; *option++ = 4;
    memcpy(option, "myos", 4); option += 4;
    *option++ = 255;

    struct sockaddr_in destination;
    sockaddr_ipv4((struct sockaddr *) &destination,
                  (struct in_addr) {htonl(INADDR_BROADCAST)});
    destination.sin_port = htons(67);
    return sendto(fd, &message, sizeof(message), 0,
                  (struct sockaddr *) &destination, sizeof(destination)) < 0 ? -1 : 0;
}

static int dhcp_parse(const struct dhcp_message *message, long length,
                      uint32_t xid, const uint8_t mac[6], dhcp_lease_t *lease) {
    if(length < (long) __builtin_offsetof(struct dhcp_message, options) ||
       message->op != 2 || message->xid != xid ||
       memcmp(message->chaddr, mac, 6) != 0 ||
       message->magic != htonl(0x63825363))
        return -1;

    memset(lease, 0, sizeof(*lease));
    lease->address.s_addr = message->yiaddr;
    const uint8_t *option = message->options;
    const uint8_t *end = (const uint8_t *) message + length;
    while(option < end && *option != 255) {
        if(*option == 0) {
            option++;
            continue;
        }
        if(option + 2 > end || option + 2 + option[1] > end)
            return -1;
        int code = option[0], size = option[1];
        const uint8_t *value = option + 2;
        if(code == 53 && size >= 1)
            lease->type = value[0];
        else if(code == 1 && size >= 4)
            memcpy(&lease->netmask, value, 4);
        else if(code == 3 && size >= 4)
            memcpy(&lease->router, value, 4);
        else if(code == 54 && size >= 4)
            memcpy(&lease->server, value, 4);
        else if(code == 51 && size >= 4)
            lease->lease_seconds = ((uint32_t) value[0] << 24) |
                ((uint32_t) value[1] << 16) | ((uint32_t) value[2] << 8) | value[3];
        else if(code == 6) {
            for(int i = 0; i + 4 <= size && lease->dns_count < DHCP_DNS_MAX; i += 4)
                memcpy(&lease->dns[lease->dns_count++], value + i, 4);
        }
        option += 2 + size;
    }
    return lease->type ? 0 : -1;
}

static int dhcp_wait(int fd, uint32_t xid, const uint8_t mac[6], int timeout_ms,
                     int type_a, int type_b, dhcp_lease_t *lease) {
    uint64_t deadline = monotonic_ms() + (uint64_t) timeout_ms;
    struct dhcp_message message;
    while(monotonic_ms() < deadline) {
        uint64_t now = monotonic_ms();
        struct pollfd pfd = {fd, POLLIN, 0};
        int remaining = (int) (deadline - now);
        int ready = poll(&pfd, 1, remaining);
        if(ready <= 0)
            continue;
        long n = recv(fd, &message, sizeof(message), 0);
        if(n > 0 && dhcp_parse(&message, n, xid, mac, lease) == 0 &&
           (lease->type == type_a || lease->type == type_b))
            return 0;
    }
    return -1;
}

static int write_dns(const dhcp_lease_t *lease) {
    char buffer[256];
    size_t used = (size_t) snprintf(buffer, sizeof(buffer), "# managed by netd (DHCP)\n");
    for(int i = 0; i < lease->dns_count; i++) {
        char address[INET_ADDRSTRLEN];
        if(!inet_ntop(AF_INET, &lease->dns[i], address, sizeof(address)))
            return -1;
        int n = snprintf(buffer + used, sizeof(buffer) - used, "nameserver %s\n", address);
        if(n < 0 || (size_t) n >= sizeof(buffer) - used) {
            errno = ENOSPC;
            return -1;
        }
        used += (size_t) n;
    }
    int fd = open(DNS_CFG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0)
        return -1;
    size_t done = 0;
    while(done < used) {
        long n = write(fd, buffer + done, (long) (used - done));
        if(n <= 0) {
            int saved = n < 0 ? errno : EIO;
            close(fd);
            errno = saved;
            return -1;
        }
        done += (size_t) n;
    }
    close(fd);
    return 0;
}

static void write_lease(const char *ifname, const dhcp_lease_t *lease) {
    char address[16], mask[16], router[16], server[16], dns[16];
    int fd = open(DHCP_CFG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd >= 0) {
        char buffer[512];
        int n = snprintf(buffer, sizeof(buffer),
            "# managed by netd\ninterface %s\naddress %s\nnetmask %s\n",
            ifname, inet_ntop(AF_INET, &lease->address, address, sizeof(address)),
            inet_ntop(AF_INET, &lease->netmask, mask, sizeof(mask)));
        if(lease->router.s_addr)
            n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "router %s\n",
                          inet_ntop(AF_INET, &lease->router, router, sizeof(router)));
        for(int i = 0; i < lease->dns_count; i++)
            n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "dns %s\n",
                          inet_ntop(AF_INET, &lease->dns[i], dns, sizeof(dns)));
        n += snprintf(buffer + n, sizeof(buffer) - (size_t) n, "server %s\nlease %u\n",
                      inet_ntop(AF_INET, &lease->server, server, sizeof(server)),
                      lease->lease_seconds);
        if(n > 0 && (size_t) n < sizeof(buffer))
            (void) write(fd, buffer, (size_t) n);
        close(fd);
    }
    (void) write_dns(lease);
}

static int apply_lease(int ctl, const char *ifname, const dhcp_lease_t *lease,
                       const dhcp_lease_t *previous) {
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
    sockaddr_ipv4(&request.ifr_addr, lease->address);
    if(ioctl(ctl, SIOCSIFADDR, &request) < 0)
        return -1;

    if(lease->netmask.s_addr) {
        memset(&request, 0, sizeof(request));
        snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
        sockaddr_ipv4(&request.ifr_netmask, lease->netmask);
        if(ioctl(ctl, SIOCSIFNETMASK, &request) < 0)
            return -1;
    }

    if(previous == NULL || previous->router.s_addr != lease->router.s_addr) {
        struct rtentry route;
        memset(&route, 0, sizeof(route));
        sockaddr_ipv4(&route.rt_dst, (struct in_addr) {0});
        sockaddr_ipv4(&route.rt_genmask, (struct in_addr) {0});
        sockaddr_ipv4(&route.rt_gateway, previous ? previous->router : (struct in_addr) {0});
        route.rt_flags = RTF_UP | (previous && previous->router.s_addr ? RTF_GATEWAY : 0);
        route.rt_dev = (char *) ifname;
        (void) ioctl(ctl, SIOCDELRT, &route);
        if(lease->router.s_addr) {
            sockaddr_ipv4(&route.rt_gateway, lease->router);
            route.rt_flags = RTF_UP | RTF_GATEWAY;
            if(ioctl(ctl, SIOCADDRT, &route) < 0)
                return -1;
        }
    }
    write_lease(ifname, lease);
    return 0;
}

static int interface_has_carrier(int ctl, const char *ifname) {
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
    if(ioctl(ctl, SIOCGIFFLAGS, &request) < 0)
        return 0;
    return (request.ifr_flags & IFF_RUNNING) != 0;
}

static void wait_for_carrier(int ctl, const char *ifname) {
    while(!interface_has_carrier(ctl, ifname))
        sleep_seconds(1);
}

static unsigned link_generation(dhcp_worker_context_t *context) {
    return __atomic_load_n(&context->link_generation, __ATOMIC_ACQUIRE);
}

/* The lease is bound to the link it was obtained on: a lost carrier or a new
 * Wi-Fi network means discovery starts again. */
static int link_lost(int ctl, dhcp_worker_context_t *context, unsigned generation) {
    return link_generation(context) != generation ||
           !interface_has_carrier(ctl, context->ifname);
}

/* Sleep up to seconds; -1 as soon as the link is lost. */
static int sleep_on_link(int ctl, dhcp_worker_context_t *context, unsigned generation,
                         uint32_t seconds) {
    for(uint32_t i = 0; i < seconds; i++) {
        if(link_lost(ctl, context, generation))
            return -1;
        sleep_seconds(1);
    }
    return link_lost(ctl, context, generation) ? -1 : 0;
}

static void release_lease(int ctl, const char *ifname, const dhcp_lease_t *lease) {
    struct rtentry route;
    memset(&route, 0, sizeof(route));
    sockaddr_ipv4(&route.rt_dst, (struct in_addr) {0});
    sockaddr_ipv4(&route.rt_genmask, (struct in_addr) {0});
    sockaddr_ipv4(&route.rt_gateway, lease->router);
    route.rt_flags = RTF_UP | (lease->router.s_addr ? RTF_GATEWAY : 0);
    route.rt_dev = (char *) ifname;
    (void) ioctl(ctl, SIOCDELRT, &route);
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
    sockaddr_ipv4(&request.ifr_addr, (struct in_addr) {0});
    (void) ioctl(ctl, SIOCSIFADDR, &request);
    printf("netd: %s link changed, DHCP lease dropped\n", ifname);
}

static void *dhcp_worker(void *opaque) {
    dhcp_worker_context_t *context = opaque;
    const char *ifname = context->ifname;
    int ctl = socket(AF_INET, SOCK_DGRAM, 0);
    if(ctl < 0)
        return NULL;
    struct ifreq request;
    memset(&request, 0, sizeof(request));
    snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
    if(ioctl(ctl, SIOCGIFHWADDR, &request) < 0) {
        close(ctl);
        return NULL;
    }
    uint8_t mac[6];
    memcpy(mac, request.ifr_hwaddr.sa_data, sizeof(mac));

    memset(&request, 0, sizeof(request));
    snprintf(request.ifr_name, IFNAMSIZ, "%s", ifname);
    if(ioctl(ctl, SIOCGIFFLAGS, &request) < 0) {
        close(ctl);
        return NULL;
    }
    request.ifr_flags |= IFF_UP;
    if(ioctl(ctl, SIOCSIFFLAGS, &request) < 0) {
        close(ctl);
        return NULL;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int enabled = 1;
    if(fd < 0 ||
       setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t) strlen(ifname)) < 0 ||
       setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enabled, sizeof(enabled)) < 0) {
        if(fd >= 0) close(fd);
        close(ctl);
        return NULL;
    }
    (void) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
    struct sockaddr_in local;
    sockaddr_ipv4((struct sockaddr *) &local, (struct in_addr) {0});
    local.sin_port = htons(68);
    if(bind(fd, (struct sockaddr *) &local, sizeof(local)) < 0) {
        close(fd);
        close(ctl);
        return NULL;
    }

    dhcp_lease_t lease, previous;
    int have_lease = 0;
    for(;;) {
        /*
         * Do not start DHCP on a disconnected Wi-Fi interface. The driver
         * raises IFF_RUNNING only after link authentication is complete.
         * Ethernet uses the same path, so DHCP behaviour is consistent.
         */
        if(have_lease) {
            release_lease(ctl, ifname, &previous);
            have_lease = 0;
        }
        wait_for_carrier(ctl, ifname);
        unsigned generation = link_generation(context);
        struct in_addr zero = {0};
        int acquired = 0;
        for(int attempt = 0; !acquired && !link_lost(ctl, context, generation); attempt++) {
            uint32_t xid = (uint32_t) monotonic_ms() * 2654435761U ^ (uint32_t) getpid();
            int wait = attempt < 2 ? 4000 << attempt : 16000;
            if(dhcp_send(fd, xid, mac, DHCP_DISCOVER, zero, zero, zero) < 0) {
                sleep_seconds(1);
                continue;
            }
            dhcp_lease_t offer;
            if(dhcp_wait(fd, xid, mac, wait, DHCP_OFFER, DHCP_OFFER, &offer) < 0)
                continue;
            if(dhcp_send(fd, xid, mac, DHCP_REQUEST, zero, offer.address, offer.server) < 0)
                continue;
            if(dhcp_wait(fd, xid, mac, 4000, DHCP_ACK, DHCP_NAK, &lease) == 0 &&
               lease.type == DHCP_ACK) {
                if(!lease.server.s_addr)
                    lease.server = offer.server;
                acquired = 1;
            }
        }
        if(!acquired)
            continue;

        if(apply_lease(ctl, ifname, &lease, NULL) < 0) {
            sleep_seconds(5);
            continue;
        }
        previous = lease;
        have_lease = 1;

        for(;;) {
            uint32_t lease_time = lease.lease_seconds ? lease.lease_seconds : 3600;
            uint64_t expires = monotonic_ms() + (uint64_t) lease_time * 1000;
            if(sleep_on_link(ctl, context, generation, lease_time / 2 ? lease_time / 2 : 1) < 0)
                break;
            int renewed = 0, lost = 0;
            while(!renewed && !lost && monotonic_ms() < expires) {
                uint32_t xid = (uint32_t) monotonic_ms() * 2654435761U;
                if(dhcp_send(fd, xid, mac, DHCP_REQUEST, previous.address, zero, zero) == 0 &&
                   dhcp_wait(fd, xid, mac, 4000, DHCP_ACK, DHCP_NAK, &lease) == 0) {
                    if(lease.type == DHCP_NAK)
                        break;
                    if(!lease.router.s_addr)
                        lease.router = previous.router;
                    if(!lease.netmask.s_addr)
                        lease.netmask = previous.netmask;
                    if(apply_lease(ctl, ifname, &lease, &previous) == 0) {
                        previous = lease;
                        renewed = 1;
                    }
                } else {
                    lost = sleep_on_link(ctl, context, generation,
                                         lease_time / 8 > 60 ? 60 : lease_time / 8 + 1) < 0;
                }
            }
            if(!renewed)
                break; /* expired, refused or link lost: discover again */
        }
    }
    return NULL;
}

int netd_dhcp_start_interface(const char *ifname) {
    if(ifname == NULL || ifname[0] == 0 || strlen(ifname) >= IFNAMSIZ) {
        errno = EINVAL;
        return -1;
    }

    pthread_mutex_lock(&dhcp_workers_lock);
    dhcp_worker_context_t *slot = NULL;
    for(uint32_t i = 0; i < DHCP_MAX_INTERFACES; i++) {
        if(dhcp_workers[i].started &&
           strcmp(dhcp_workers[i].ifname, ifname) == 0) {
            pthread_mutex_unlock(&dhcp_workers_lock);
            return 0;
        }
        if(!dhcp_workers[i].started && slot == NULL)
            slot = &dhcp_workers[i];
    }
    if(slot == NULL) {
        pthread_mutex_unlock(&dhcp_workers_lock);
        errno = ENOSPC;
        return -1;
    }

    memset(slot, 0, sizeof(*slot));
    memcpy(slot->ifname, ifname, strlen(ifname) + 1);
    slot->started = 1;
    int error = pthread_create(&slot->thread, NULL, dhcp_worker, slot);
    if(error) {
        memset(slot, 0, sizeof(*slot));
        pthread_mutex_unlock(&dhcp_workers_lock);
        errno = error;
        return -1;
    }
    (void) pthread_detach(slot->thread);
    pthread_mutex_unlock(&dhcp_workers_lock);
    return 0;
}

int netd_dhcp_link_changed(const char *ifname) {
    int found = 0;
    pthread_mutex_lock(&dhcp_workers_lock);
    for(uint32_t i = 0; i < DHCP_MAX_INTERFACES; i++) {
        if(dhcp_workers[i].started && strcmp(dhcp_workers[i].ifname, ifname) == 0) {
            __atomic_add_fetch(&dhcp_workers[i].link_generation, 1, __ATOMIC_RELEASE);
            found = 1;
        }
    }
    pthread_mutex_unlock(&dhcp_workers_lock);
    if(!found)
        errno = ENOENT;
    return found ? 0 : -1;
}

int netd_dhcp_start_default(void) {
    int ethernet = netd_dhcp_start_interface("eth0");
    int wireless = netd_dhcp_start_interface("wlan0");
    if(ethernet < 0 && wireless < 0)
        return -1;
    return 0;
}
