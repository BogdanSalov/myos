#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/*
 * wget [-O file|-] http://host[:port]/path
 *
 * Deliberately small first implementation: HTTP/1.x over TCP, numeric IPv4
 * URLs, one response, no TLS, redirects, proxy, or chunked decoding.
 */
#define HEADER_MAX 8192

#include <poll.h>
#include <time.h>

#define DNS_CFG "/config/net/dns.cfg"

static int dns_server(struct in_addr *server) {
    char cfg[2048];
    long n = read_file((char *) DNS_CFG, (unsigned char *) cfg, sizeof(cfg) - 1);
    if(n <= 0) return -1;
    cfg[n] = 0;
    for(char *line = cfg; line && *line; ) {
        char *next = strchr(line, '\n');
        if(next) *next++ = 0;
        while(*line == ' ' || *line == '\t') line++;
        if(strncmp(line, "nameserver", 10) == 0 &&
           (line[10] == ' ' || line[10] == '\t')) {
            char *v = line + 10;
            while(*v == ' ' || *v == '\t') v++;
            char *e = v;
            while(*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '#') e++;
            char save = *e; *e = 0;
            int ok = inet_pton(AF_INET, v, server) == 1;
            *e = save;
            if(ok) return 0;
        }
        line = next;
    }
    return -1;
}

/* Minimal DNS A lookup, using the same nameserver configuration as host(1). */
static int resolve_ipv4(const char *name, struct in_addr *address) {
    if(inet_pton(AF_INET, name, address) == 1) return 0;
    size_t name_len = strlen(name);
    if(name_len == 0 || name_len > 253) return -1;

    uint8_t query[512], reply[1024];
    memset(query, 0, sizeof(query));
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint16_t id = (uint16_t) (ts.tv_nsec ^ getpid());
    query[0] = (uint8_t) (id >> 8);
    query[1] = (uint8_t) id;
    query[2] = 1;
    query[5] = 1;
    int qlen = 12;
    const char *p = name;
    while(*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t) (dot - p) : strlen(p);
        if(len == 0 || len > 63 || qlen + (int) len + 6 > (int) sizeof(query))
            return -1;
        query[qlen++] = (uint8_t) len;
        memcpy(query + qlen, p, len);
        qlen += (int) len;
        p += len + (dot ? 1 : 0);
        if(!dot) break;
    }
    query[qlen++] = 0;
    query[qlen++] = 0; query[qlen++] = 1;
    query[qlen++] = 0; query[qlen++] = 1;

    struct in_addr ns;
    if(dns_server(&ns) < 0) return -1;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0) return -1;
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(53);
    peer.sin_addr = ns;
    if(connect(fd, (struct sockaddr *) &peer, sizeof(peer)) < 0 ||
       send(fd, query, (size_t) qlen, 0) < 0) {
        close(fd);
        return -1;
    }
    struct pollfd wait = {fd, POLLIN, 0};
    int ready;
    do { ready = poll(&wait, 1, 2500); } while(ready < 0 && errno == EINTR);
    long n = ready > 0 ? recv(fd, reply, sizeof(reply), 0) : -1;
    close(fd);
    if(n < 12 || reply[0] != query[0] || reply[1] != query[1] ||
       !(reply[2] & 0x80) || (reply[3] & 0x0f) != 0)
        return -1;

    int qd = (reply[4] << 8) | reply[5];
    int an = (reply[6] << 8) | reply[7];
    int off = 12;
    for(int i = 0; i < qd; i++) {
        int jumped = 0;
        while(off < n && reply[off] != 0) {
            if((reply[off] & 0xc0) == 0xc0) {
                if(off + 1 >= n) return -1;
                off += 2; jumped = 1; break;
            }
            int l = reply[off++];
            if(l > 63 || off + l > n) return -1;
            off += l;
        }
        if(!jumped) off++;
        if(off + 4 > n) return -1;
        off += 4;
    }
    for(int i = 0; i < an && off < n; i++) {
        if((reply[off] & 0xc0) == 0xc0) {
            if(off + 1 >= n) return -1;
            off += 2;
        } else {
            while(off < n && reply[off]) {
                int l = reply[off++];
                if(l > 63 || off + l > n) return -1;
                off += l;
            }
            off++;
        }
        if(off + 10 > n) return -1;
        int type = (reply[off] << 8) | reply[off + 1];
        int cls = (reply[off + 2] << 8) | reply[off + 3];
        int rdlen = (reply[off + 8] << 8) | reply[off + 9];
        off += 10;
        if(off + rdlen > n) return -1;
        if(type == 1 && cls == 1 && rdlen == 4) {
            memcpy(address, reply + off, 4);
            return 0;
        }
        off += rdlen;
    }
    return -1;
}

#define IO_SIZE    4096

static void usage(void) {
    fprintf(stderr, "usage: wget [-O file|-] http://IPv4[:port]/path\n");
    exit(1);
}

static int write_all(int fd, const void *data, size_t len) {
    char *p = (char *) data;
    while(len) {
        long n = write(fd, p, len);
        if(n < 0) {
            if(errno == EINTR)
                continue;
            return -1;
        }
        if(n == 0) {
            errno = EIO;
            return -1;
        }
        p += n;
        len -= (size_t) n;
    }
    return 0;
}

static const char *find_url_delimiter(const char *s) {
    while(*s) {
        if(*s == '/' || *s == '?' || *s == '#')
            return s;
        s++;
    }
    return NULL;
}

static int parse_port(const char *s) {
    char *end;
    long p = strtol(s, &end, 10);
    if(end == s || *end || p < 1 || p > 65535)
        return -1;
    return (int) p;
}

int main(int argc, char **argv) {
    const char *out_name = NULL, *url = NULL;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-O") == 0) {
            if(++i >= argc || out_name)
                usage();
            out_name = argv[i];
        } else if(argv[i][0] == '-') {
            usage();
        } else if(url == NULL) {
            url = argv[i];
        } else {
            usage();
        }
    }
    if(url == NULL || strncmp(url, "http://", 7) != 0)
        usage();

    const char *authority = url + 7;
    const char *path = find_url_delimiter(authority);
    const char *end_auth = path ? path : authority + strlen(authority);
    if(authority == end_auth)
        usage();

    char host[256];
    size_t host_len = (size_t) (end_auth - authority);
    if(host_len >= sizeof(host))
        usage();
    memcpy(host, authority, host_len);
    host[host_len] = 0;

    int port = 80;
    char *colon = strrchr(host, ':');
    if(colon) {
        *colon++ = 0;
        port = parse_port(colon);
        if(port < 0)
            usage();
    }
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons((uint16_t) port);
    if(resolve_ipv4(host, &peer.sin_addr) < 0) {
        fprintf(stderr, "wget: cannot resolve host: %s\n", host);
        return 1;
    }

    const char *resource = path ? path : "/";
    char query_path[2050];
    if(*resource == '?') {
        snprintf(query_path, sizeof(query_path), "/%s", resource);
        resource = query_path;
    }
    const char *fragment = strchr(resource, '#');
    size_t resource_len = fragment ? (size_t) (fragment - resource) : strlen(resource);
    if(resource_len == 0 || resource_len > 2048)
        usage();
    char target[2049];
    memcpy(target, resource, resource_len);
    target[resource_len] = 0;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if(sock < 0) {
        fail(argv[0], "socket");
        return 1;
    }
    if(connect(sock, (struct sockaddr *) &peer, sizeof(peer)) < 0) {
        fail(argv[0], "connect");
        close(sock);
        return 1;
    }

    char request[2304], host_header[280];
    if(port == 80)
        snprintf(host_header, sizeof(host_header), "%s", host);
    else
        snprintf(host_header, sizeof(host_header), "%s:%d", host, port);
    int req_len = snprintf(request, sizeof(request),
                           "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: MyOS-wget/0.1\r\nConnection: close\r\n\r\n",
                           target, host_header);
    if(req_len < 0 || (size_t) req_len >= sizeof(request) ||
       write_all(sock, request, (size_t) req_len) < 0) {
        fail(argv[0], "send request");
        close(sock);
        return 1;
    }

    char header[HEADER_MAX + 1];
    size_t used = 0, body_off = 0;
    int header_done = 0, status = 0;
    unsigned char buf[IO_SIZE];
    int out = STDOUT_FILENO;
    char default_name[256];
    if(out_name == NULL) {
        const char *base = strrchr(target, '/');
        base = base ? base + 1 : target;
        if(*base == 0)
            base = "index.html";
        snprintf(default_name, sizeof(default_name), "%s", base);
        out_name = default_name;
    }
    if(strcmp(out_name, "-") != 0) {
        out = open(out_name, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if(out < 0) {
            fail(argv[0], "open output");
            close(sock);
            return 1;
        }
    }

    int result = 0;
    while(1) {
        long n = recv(sock, buf, sizeof(buf), 0);
        if(n < 0) {
            if(errno == EINTR)
                continue;
            fail(argv[0], "receive");
            result = 1;
            break;
        }
        if(n == 0)
            break;
        size_t pos = 0;
        if(!header_done) {
            while(pos < (size_t) n && !header_done) {
                if(used == HEADER_MAX) {
                    fprintf(stderr, "wget: response headers are too large\n");
                    result = 1;
                    goto done;
                }
                header[used++] = (char) buf[pos++];
                if(used >= 4 && memcmp(header + used - 4, "\r\n\r\n", 4) == 0) {
                    header[used] = 0;
                    header_done = 1;
                    char *space = strchr(header, ' ');
                    if(space)
                        status = (int) strtol(space + 1, NULL, 10);
                    if(status < 200 || status >= 300) {
                        fprintf(stderr, "wget: HTTP status %d\n", status);
                        result = 1;
                        goto done;
                    }
                    fprintf(stderr, "HTTP %d: %s\n", status, target);
                }
            }
        }
        if(header_done && pos < (size_t) n) {
            body_off += (size_t) n - pos;
            if(write_all(out, buf + pos, (size_t) n - pos) < 0) {
                fail(argv[0], "write");
                result = 1;
                break;
            }
        }
    }
    if(!header_done) {
        fprintf(stderr, "wget: incomplete HTTP response\n");
        result = 1;
    } else if(!result) {
        fprintf(stderr, "saved %lu bytes\n", (unsigned long) body_off);
    }

done:
    if(out != STDOUT_FILENO)
        close(out);
    close(sock);
    return result;
}
