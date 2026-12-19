#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <tls.h>
#include <net/netd_client.h>

/*
 * wget [-q] [-O file|-] [--ca-certificate file] [--no-check-certificate] URL
 *
 * HTTP/1.1 GET over TCP, or TLS (lib/libtls) for https:// with the server
 * certificate checked against /config/ssl/ca-certificates.pem. A URL without
 * a scheme is http:// (as GNU wget). Host names are resolved by netd (the
 * system resolver), or directly from /config/net/dns.cfg when netd can't be
 * reached. Follows up to 10 redirects, decodes chunked bodies, checks
 * Content-Length. No proxy, no IPv6, no resuming
 */
#define HEADER_MAX 16384

#include <poll.h>
#include <time.h>

#define DNS_CFG "/config/net/dns.cfg"

#define DNS_DEFAULT "1.1.1.1"

// First nameserver of dns.cfg, else DNS_DEFAULT (as netd without a config)
static void dns_server(struct in_addr *server) {
    inet_pton(AF_INET, DNS_DEFAULT, server);
    char cfg[2048];
    long n = read_file((char *) DNS_CFG, (unsigned char *) cfg, sizeof(cfg) - 1);
    if(n <= 0) return;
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
            if(ok) return;
        }
        line = next;
    }
}

// Minimal DNS A lookup over UDP: only when netd can't be reached
static int resolve_direct(const char *name, struct in_addr *address) {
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
    dns_server(&ns);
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
    // Two tries: one lost datagram on Wi-Fi is not a failure
    long n = -1;
    for(int attempt = 0; attempt < 2 && n < 12; attempt++) {
        if(attempt && send(fd, query, (size_t) qlen, 0) < 0)
            break;
        struct pollfd wait = {fd, POLLIN, 0};
        int ready;
        do { ready = poll(&wait, 1, 2500); } while(ready < 0 && errno == EINTR);
        n = ready > 0 ? recv(fd, reply, sizeof(reply), 0) : -1;
        if(n >= 2 && (reply[0] != query[0] || reply[1] != query[1]))
            n = -1;         // a late answer to something else
    }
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

// netd (the system resolver: every nameserver, retries), else directly
static int resolve_ipv4(const char *name, struct in_addr *address) {
    if(inet_pton(AF_INET, name, address) == 1)
        return 0;
    netd_client_t client = NETD_CLIENT_INITIALIZER;
    if(netd_client_open(&client) == MX_OK) {
        netd_dns_result_t result;
        mx_status_t status = netd_client_resolve_a(&client, name, 0, &result);
        netd_client_close(&client);
        if(status == MX_OK && result.count > 0) {
            address->s_addr = result.addresses[0];
            return 0;
        }
        if(status == MX_ERR_NOT_FOUND)     // netd has no dns.cfg: try DNS_DEFAULT
            return resolve_direct(name, address);
        if(status != MX_OK)
            fprintf(stderr, "wget: %s: %s\n", name, strerror(-status));
        return -1;
    }
    return resolve_direct(name, address);
}

#define IO_SIZE         16384
#define MAX_REDIRECTS   10

static int quiet;

static void usage(void) {
    fprintf(stderr, "usage: wget [-q] [-O file|-] [--ca-certificate file] [--no-check-certificate] [http[s]://]host[:port][/path]\n"
            "  wget https://example.com/      saves index.html\n"
            "  wget -O - http://10.0.2.2:8000/a.txt   prints it\n");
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

static int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int prefix_nocase(const char *s, const char *prefix) {
    for(; *prefix; s++, prefix++)
        if(lower((unsigned char) *s) != lower((unsigned char) *prefix))
            return 0;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* URLs                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    int https;
    char host[256];
    int port;
    char path[2049];        // "/..." with the query, without the fragment
} url_t;

static int parse_url(const char *s, url_t *u) {
    memset(u, 0, sizeof(*u));
    if(prefix_nocase(s, "http://")) {
        s += 7;
        u->port = 80;
    } else if(prefix_nocase(s, "https://")) {
        s += 8;
        u->https = 1;
        u->port = 443;
    } else if(strstr(s, "://") != NULL) {
        return -1;          // ftp:// and the like
    } else {
        u->port = 80;       // "example.com/x" = http://example.com/x
    }
    const char *end = s;
    while(*end && *end != '/' && *end != '?' && *end != '#')
        end++;
    size_t len = (size_t) (end - s);
    if(len == 0 || len >= sizeof(u->host))
        return -1;
    memcpy(u->host, s, len);
    u->host[len] = 0;
    char *at = strrchr(u->host, '@');       // user:password@ is not sent
    if(at)
        memmove(u->host, at + 1, strlen(at + 1) + 1);
    char *colon = strrchr(u->host, ':');
    if(colon) {
        *colon++ = 0;
        char *e;
        long p = strtol(colon, &e, 10);
        if(e == colon || *e || p < 1 || p > 65535)
            return -1;
        u->port = (int) p;
    }
    if(u->host[0] == 0)
        return -1;
    const char *frag = strchr(end, '#');
    size_t plen = frag ? (size_t) (frag - end) : strlen(end);
    if(plen + 2 > sizeof(u->path))
        return -1;
    if(plen == 0 || *end != '/')
        u->path[0] = '/';
    memcpy(u->path + strlen(u->path), end, plen);
    return 0;
}

// Location: an absolute URL, "//host/path", "/path" or a path relative to base
static int resolve_location(const url_t *base, const char *loc, url_t *out) {
    if(prefix_nocase(loc, "http://") || prefix_nocase(loc, "https://"))
        return parse_url(loc, out);
    char full[2400];
    const char *scheme = base->https ? "https" : "http";
    if(loc[0] == '/' && loc[1] == '/') {
        snprintf(full, sizeof(full), "%s:%s", scheme, loc);
    } else if(loc[0] == '/') {
        snprintf(full, sizeof(full), "%s://%s:%d%s", scheme, base->host, base->port, loc);
    } else {
        char dir[2049];
        snprintf(dir, sizeof(dir), "%s", base->path);
        char *q = strchr(dir, '?');
        if(q)
            *q = 0;
        char *slash = strrchr(dir, '/');
        if(slash)
            slash[1] = 0;
        snprintf(full, sizeof(full), "%s://%s:%d%s%s", scheme, base->host, base->port, dir, loc);
    }
    return parse_url(full, out);
}

/* ------------------------------------------------------------------------- */
/* Connection: a socket, with TLS for https                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    int fd;
    tls_t *tls;
} conn_t;

static tls_options_t tls_opt = { NULL, 0, "http/1.1" };

static int conn_open(conn_t *c, const url_t *u) {
    c->fd = -1;
    c->tls = NULL;
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons((uint16_t) u->port);
    if(resolve_ipv4(u->host, &peer.sin_addr) < 0) {
        fprintf(stderr, "wget: cannot resolve host: %s\n", u->host);
        return -1;
    }
    if(!quiet) {
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        fprintf(stderr, "connecting to %s (%s):%d\n", u->host, ip, u->port);
    }
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if(c->fd < 0) {
        fail("wget", "socket");
        return -1;
    }
    if(connect(c->fd, (struct sockaddr *) &peer, sizeof(peer)) < 0) {
        fprintf(stderr, "wget: connect to %s:%d: %s\n", u->host, u->port, strerror(errno));
        close(c->fd);
        return -1;
    }
    if(u->https) {
        char err[256];
        c->tls = tls_connect(c->fd, u->host, &tls_opt, err, sizeof(err));
        if(c->tls == NULL) {
            fprintf(stderr, "wget: TLS with %s: %s\n", u->host, err);
            close(c->fd);
            return -1;
        }
        if(!quiet)
            fprintf(stderr, "%s, %s\n", tls_version(c->tls), tls_cipher(c->tls));
    }
    return 0;
}

static long conn_read(conn_t *c, void *buf, size_t len) {
    if(c->tls) {
        long n = tls_read(c->tls, buf, len);
        if(n < 0)
            fprintf(stderr, "wget: TLS %s\n", tls_error(c->tls));
        return n;
    }
    while(1) {
        long n = recv(c->fd, buf, len, 0);
        if(n >= 0 || errno != EINTR) {
            if(n < 0)
                fail("wget", "receive");
            return n;
        }
    }
}

static int conn_write(conn_t *c, const void *buf, size_t len) {
    if(c->tls)
        return tls_write(c->tls, buf, len) < 0 ? -1 : 0;
    return write_all(c->fd, buf, len);
}

static void conn_close(conn_t *c) {
    tls_close(c->tls);
    if(c->fd >= 0)
        close(c->fd);
    c->tls = NULL;
    c->fd = -1;
}

/* ------------------------------------------------------------------------- */
/* HTTP                                                                      */
/* ------------------------------------------------------------------------- */

// Bytes read from the connection but not used yet
typedef struct {
    conn_t *c;
    unsigned char buf[IO_SIZE];
    size_t pos, len;
    int eof;
} reader_t;

static int fill(reader_t *r) {
    if(r->pos < r->len)
        return 1;
    if(r->eof)
        return 0;
    long n = conn_read(r->c, r->buf, sizeof(r->buf));
    if(n <= 0) {
        r->eof = 1;
        return n < 0 ? -1 : 0;
    }
    r->pos = 0;
    r->len = (size_t) n;
    return 1;
}

// One line (CRLF or LF dropped) into out; -1 at the end or when too long
static int read_line(reader_t *r, char *out, size_t max) {
    size_t n = 0;
    while(1) {
        int f = fill(r);
        if(f <= 0)
            return -1;
        char ch = (char) r->buf[r->pos++];
        if(ch == '\n')
            break;
        if(n + 1 >= max)
            return -1;
        out[n++] = ch;
    }
    if(n && out[n - 1] == '\r')
        n--;
    out[n] = 0;
    return (int) n;
}

typedef struct {
    int status;
    int chunked;
    long long length;       // -1: until the connection closes
    char location[2400];
} response_t;

static int read_headers(reader_t *r, response_t *resp) {
    char line[HEADER_MAX];
    memset(resp, 0, sizeof(*resp));
    resp->length = -1;
    if(read_line(r, line, sizeof(line)) < 0 || !prefix_nocase(line, "HTTP/"))
        return -1;
    char *sp = strchr(line, ' ');
    if(sp == NULL)
        return -1;
    resp->status = (int) strtol(sp + 1, NULL, 10);
    while(1) {
        int n = read_line(r, line, sizeof(line));
        if(n < 0)
            return -1;
        if(n == 0)
            break;
        char *v = strchr(line, ':');
        if(v == NULL)
            continue;
        v++;
        while(*v == ' ' || *v == '\t')
            v++;
        if(prefix_nocase(line, "Content-Length:"))
            resp->length = strtol(v, NULL, 10);
        else if(prefix_nocase(line, "Transfer-Encoding:") && prefix_nocase(v, "chunked"))
            resp->chunked = 1;
        else if(prefix_nocase(line, "Location:"))
            snprintf(resp->location, sizeof(resp->location), "%s", v);
    }
    if(resp->chunked)
        resp->length = -1;
    return 0;
}

// Body bytes to out: plain (Content-Length or until close) or chunked
static int copy_body(reader_t *r, const response_t *resp, int out, unsigned long long *total) {
    long long left = resp->length;
    int chunked = resp->chunked;
    while(1) {
        if(chunked) {
            char line[256];
            if(read_line(r, line, sizeof(line)) < 0) {
                fprintf(stderr, "wget: truncated chunked body\n");
                return -1;
            }
            char *e;
            left = strtol(line, &e, 16);
            if(e == line || left < 0) {
                fprintf(stderr, "wget: bad chunk size\n");
                return -1;
            }
            if(left == 0) {
                while(read_line(r, line, sizeof(line)) > 0)
                    ;       // trailer fields
                return 0;
            }
        }
        while(left != 0) {
            int f = fill(r);
            if(f < 0)
                return -1;
            if(f == 0) {
                if(left > 0) {
                    fprintf(stderr, "wget: connection closed %lld bytes early\n", left);
                    return -1;
                }
                return 0;   // no length: the end of the connection is the end
            }
            size_t n = r->len - r->pos;
            if(left > 0 && (long long) n > left)
                n = (size_t) left;
            if(write_all(out, r->buf + r->pos, n) < 0) {
                fail("wget", "write");
                return -1;
            }
            r->pos += n;
            *total += n;
            if(left > 0)
                left -= (long long) n;
        }
        if(!chunked)
            return 0;
        char crlf[8];
        if(read_line(r, crlf, sizeof(crlf)) != 0) {
            fprintf(stderr, "wget: bad chunk end\n");
            return -1;
        }
    }
}

int main(int argc, char **argv) {
    const char *out_name = NULL, *url_text = NULL;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-O") == 0) {
            if(++i >= argc || out_name)
                usage();
            out_name = argv[i];
        } else if(strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
        } else if(strcmp(argv[i], "-q") == 0) {
            quiet = 1;
        } else if(strcmp(argv[i], "--no-check-certificate") == 0) {
            tls_opt.insecure = 1;
        } else if(strcmp(argv[i], "--ca-certificate") == 0) {
            if(++i >= argc)
                usage();
            tls_opt.ca_file = argv[i];
        } else if(strncmp(argv[i], "--ca-certificate=", 17) == 0) {
            tls_opt.ca_file = argv[i] + 17;
        } else if(argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "wget: unknown option %s\n", argv[i]);
            usage();
        } else if(url_text == NULL) {
            url_text = argv[i];
        } else {
            usage();
        }
    }
    url_t url;
    if(url_text == NULL)
        usage();
    if(parse_url(url_text, &url) < 0) {
        fprintf(stderr, "wget: bad or unsupported URL: %s (http:// or https:// only)\n", url_text);
        return 1;
    }

    // The file is named after the URL given (as GNU wget does), not a redirect
    char default_name[256];
    if(out_name == NULL) {
        char p[2049];
        snprintf(p, sizeof(p), "%s", url.path);
        char *q = strchr(p, '?');
        if(q)
            *q = 0;
        const char *base = strrchr(p, '/');
        base = base ? base + 1 : p;
        snprintf(default_name, sizeof(default_name), "%s", *base ? base : "index.html");
        out_name = default_name;
    }

    static reader_t rd;
    conn_t conn;
    response_t resp;
    for(int redirects = 0; ; redirects++) {
        if(conn_open(&conn, &url) < 0)
            return 1;
        char request[2600], host_header[280];
        if((url.https && url.port == 443) || (!url.https && url.port == 80))
            snprintf(host_header, sizeof(host_header), "%s", url.host);
        else
            snprintf(host_header, sizeof(host_header), "%s:%d", url.host, url.port);
        int req_len = snprintf(request, sizeof(request),
                               "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: MyOS-wget/0.2\r\n"
                               "Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",
                               url.path, host_header);
        if(req_len < 0 || (size_t) req_len >= sizeof(request) || conn_write(&conn, request, (size_t) req_len) < 0) {
            fprintf(stderr, "wget: cannot send the request\n");
            conn_close(&conn);
            return 1;
        }
        memset(&rd, 0, sizeof(rd));
        rd.c = &conn;
        if(read_headers(&rd, &resp) < 0) {
            fprintf(stderr, "wget: bad or incomplete HTTP response\n");
            conn_close(&conn);
            return 1;
        }
        if(!quiet)
            fprintf(stderr, "HTTP %d: %s://%s%s%s\n", resp.status, url.https ? "https" : "http", url.host,
                    host_header + strlen(url.host), url.path);
        int redirect = resp.status == 301 || resp.status == 302 || resp.status == 303 ||
                       resp.status == 307 || resp.status == 308;
        if(!redirect)
            break;
        conn_close(&conn);
        url_t next;
        if(resp.location[0] == 0 || resolve_location(&url, resp.location, &next) < 0) {
            fprintf(stderr, "wget: bad redirect: %s\n", resp.location);
            return 1;
        }
        if(redirects + 1 >= MAX_REDIRECTS) {
            fprintf(stderr, "wget: too many redirects\n");
            return 1;
        }
        url = next;
    }
    if(resp.status < 200 || resp.status >= 300) {
        fprintf(stderr, "wget: HTTP status %d\n", resp.status);
        conn_close(&conn);
        return 1;
    }

    int out = STDOUT_FILENO;
    if(strcmp(out_name, "-") != 0) {
        out = open(out_name, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if(out < 0) {
            fail(argv[0], "open output");
            conn_close(&conn);
            return 1;
        }
    }
    unsigned long long total = 0;
    int result = copy_body(&rd, &resp, out, &total) < 0;
    if(out != STDOUT_FILENO)
        close(out);
    conn_close(&conn);
    if(!result && !quiet)
        fprintf(stderr, "saved %llu bytes%s%s\n", total, out == STDOUT_FILENO ? "" : " to ",
                out == STDOUT_FILENO ? "" : out_name);
    return result;
}
