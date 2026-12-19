#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/netd_client.h>

/*
 * wget [-O file|-] http://host[:port]/path
 *
 * Deliberately small first implementation: HTTP/1.x over TCP, IPv4 hosts
 * (names resolved by netd), one response, no TLS, redirects, proxy, or
 * chunked decoding.
 */
#define HEADER_MAX 8192

#include <poll.h>
#include <time.h>

/* Names are resolved by netd (its servers, cache and DHCP-supplied DNS). */
static int resolve_ipv4(const char *name, struct in_addr *address) {
    netd_client_t client = NETD_CLIENT_INITIALIZER;
    if(inet_pton(AF_INET, name, address) == 1)
        return 0;
    if(netd_client_open(&client) != MX_OK)
        return -1;
    mx_status_t status = netd_client_resolve_ipv4(&client, name, &address->s_addr);
    netd_client_close(&client);
    return status == MX_OK ? 0 : -1;
}

#define IO_SIZE    4096

static void usage(void) {
    fprintf(stderr, "usage: wget [-O file|-] http://host[:port]/path\n");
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
