/*
 * IPv4 addresses as text, and interface names (include/lib/arpa/inet.h,
 * net/if.h). Dotted decimal only: there is no resolver
 */
#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/stdio.h>
#include <lib/unistd.h>
#include <lib/sys/socket.h>
#include <lib/arpa/inet.h>
#include <lib/net/if.h>

// Strict "a.b.c.d", each part 0..255 in decimal. 1 ok
static int parse4(const char *s, uint32_t *host) {
    uint32_t v = 0;
    for(int part = 0; part < 4; part++) {
        if(*s < '0' || *s > '9')
            return 0;
        uint32_t n = 0;
        for(int digits = 0; *s >= '0' && *s <= '9'; s++, digits++) {
            n = n * 10 + (uint32_t) (*s - '0');
            if(digits >= 3 || n > 255)
                return 0;
        }
        v = (v << 8) | n;
        if(part < 3 && *s++ != '.')
            return 0;
    }
    if(*s)
        return 0;
    *host = v;
    return 1;
}

int inet_pton(int af, const char *src, void *dst) {
    if(af != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    uint32_t h;
    if(!parse4(src, &h))
        return 0;
    ((struct in_addr *) dst)->s_addr = htonl(h);
    return 1;
}

const char *inet_ntop(int af, const void *src, char *dst, socklen_t size) {
    if(af != AF_INET) {
        errno = EAFNOSUPPORT;
        return NULL;
    }
    uint32_t h = ntohl(((const struct in_addr *) src)->s_addr);
    char buf[16];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", h >> 24, (h >> 16) & 0xFF, (h >> 8) & 0xFF, h & 0xFF);
    if((socklen_t) strlen(buf) + 1 > size) {
        errno = ENOSPC;
        return NULL;
    }
    strcpy(dst, buf);
    return dst;
}

int inet_aton(const char *s, struct in_addr *out) {
    return inet_pton(AF_INET, s, out) == 1;
}

in_addr_t inet_addr(const char *s) {
    struct in_addr a;
    return inet_aton(s, &a) ? a.s_addr : INADDR_NONE;
}

char *inet_ntoa(struct in_addr a) {
    static char buf[16];
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return buf;
}

// The interface ioctls work on any socket
static int ifreq_ioctl(unsigned long req, struct ifreq *r) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0)
        return -1;
    int res = ioctl(fd, req, r);
    int e = errno;
    close(fd);
    errno = e;
    return res;
}

unsigned int if_nametoindex(const char *name) {
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    snprintf(r.ifr_name, IFNAMSIZ, "%s", name);
    return ifreq_ioctl(SIOCGIFINDEX, &r) < 0 ? 0 : (unsigned int) r.ifr_ifindex;
}

char *if_indextoname(unsigned int index, char *name) {
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    r.ifr_ifindex = (int) index;
    if(ifreq_ioctl(SIOCGIFNAME, &r) < 0)
        return NULL;
    snprintf(name, IFNAMSIZ, "%s", r.ifr_name);
    return name;
}
