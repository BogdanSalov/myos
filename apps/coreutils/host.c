#include "util.h"
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/*
 * host [-s server] name        the IPv4 addresses of a name (DNS, type A)
 *
 * Asks the servers of /config/net/dns.cfg ("nameserver a.b.c.d" lines) in
 * order, or -s server, over UDP port 53: 2 s per try, 2 tries per server.
 * Prints aliases (CNAME) and addresses like Linux's host
 */
#define DNS_CFG     "/config/net/dns.cfg"
#define MAX_SERVERS 4

static uint8_t pkt[512], ans[1500];

static int read_servers(struct in_addr *out) {
    static char text[2048];
    int fd = open(DNS_CFG, O_RDONLY), n = 0;
    if(fd < 0)
        return 0;
    long len = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[len > 0 ? len : 0] = 0;
    for(char *line = text; line && *line && n < MAX_SERVERS; ) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        while(*line == ' ' || *line == '\t')
            line++;
        if(strncmp(line, "nameserver", 10) == 0) {
            char *v = line + 10;
            while(*v == ' ' || *v == '\t')
                v++;
            char *e = v;
            while(*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '#')
                e++;
            *e = 0;
            if(inet_pton(AF_INET, v, &out[n]) == 1)
                n++;
        }
        line = next;
    }
    return n;
}

// The question: id, recursion desired, name as labels, type A, class IN
static int build_query(const char *name, uint16_t id) {
    memset(pkt, 0, 12);
    pkt[0] = (uint8_t) (id >> 8);
    pkt[1] = (uint8_t) id;
    pkt[2] = 0x01;                                  // RD
    pkt[5] = 1;                                     // QDCOUNT
    int p = 12;
    const char *s = name;
    while(*s) {
        const char *dot = strchr(s, '.');
        int len = dot ? (int) (dot - s) : (int) strlen(s);
        if(len == 0 || len > 63 || p + len + 6 > (int) sizeof(pkt))
            return -1;
        pkt[p++] = (uint8_t) len;
        memcpy(pkt + p, s, (size_t) len);
        p += len;
        s += len + (dot ? 1 : 0);
        if(!dot)
            break;
    }
    pkt[p++] = 0;
    pkt[p++] = 0; pkt[p++] = 1;                     // A
    pkt[p++] = 0; pkt[p++] = 1;                     // IN
    return p;
}

// A name at off (labels and compression pointers) into out; returns the offset after it, -1 bad
static int read_name(const uint8_t *m, int len, int off, char *out, int room) {
    int end = -1, o = 0, jumps = 0;
    out[0] = 0;
    while(off < len) {
        int l = m[off];
        if(l == 0) {
            if(end < 0)
                end = off + 1;
            if(o == 0 && room > 1) {
                out[0] = '.';
                out[1] = 0;
            }
            return end;
        }
        if((l & 0xC0) == 0xC0) {
            if(off + 1 >= len || ++jumps > 16)
                return -1;
            if(end < 0)
                end = off + 2;
            off = ((l & 0x3F) << 8) | m[off + 1];
            continue;
        }
        if(off + 1 + l > len)
            return -1;
        if(o + l + 2 < room) {
            if(o)
                out[o++] = '.';
            memcpy(out + o, m + off + 1, (size_t) l);
            o += l;
            out[o] = 0;
        }
        off += 1 + l;
    }
    return -1;
}

static long ask(struct in_addr server, int qlen, uint16_t id) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr = server;
    if(s < 0 || connect(s, (struct sockaddr *) &to, sizeof(to)) < 0) {
        if(s >= 0)
            close(s);
        return -1;
    }
    long n = -1;
    for(int try = 0; try < 2 && n < 0; try++) {
        if(send(s, pkt, (size_t) qlen, 0) < 0)
            break;
        struct pollfd p = {s, POLLIN, 0};
        while(poll(&p, 1, 2000) > 0) {
            long r = recv(s, ans, sizeof(ans), 0);
            if(r < 0)
                break;                              // ECONNREFUSED: no server there
            if(r >= 12 && ((ans[0] << 8) | ans[1]) == id && (ans[2] & 0x80)) {
                n = r;
                break;
            }
        }
    }
    close(s);
    return n;
}

int main(int argc, char **argv) {
    struct in_addr servers[MAX_SERVERS];
    int nservers = 0;
    char *name = NULL;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            if(inet_pton(AF_INET, argv[++i], &servers[0]) != 1) {
                fprintf(stderr, "host: %s: not an IPv4 address\n", argv[i]);
                return 1;
            }
            nservers = 1;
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
    struct in_addr a;
    if(inet_pton(AF_INET, name, &a) == 1) {
        printf("%s has address %s\n", name, name);
        return 0;
    }
    if(nservers == 0 && (nservers = read_servers(servers)) == 0) {
        fprintf(stderr, "host: no nameserver in %s\n", DNS_CFG);
        return 1;
    }
    size_t nl = strlen(name);
    char qname[256];
    snprintf(qname, sizeof(qname), "%s", name);
    if(nl && qname[nl - 1] == '.')
        qname[nl - 1] = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint16_t id = (uint16_t) (ts.tv_nsec ^ getpid());
    int qlen = build_query(qname, id);
    if(qlen < 0) {
        fprintf(stderr, "host: %s: not a valid name\n", name);
        return 1;
    }
    long n = -1;
    char srv[16];
    for(int i = 0; i < nservers && n < 0; i++) {
        n = ask(servers[i], qlen, id);
        inet_ntop(AF_INET, &servers[i], srv, sizeof(srv));
    }
    if(n < 0) {
        fprintf(stderr, "host: no answer from the name servers (%s)\n", DNS_CFG);
        return 1;
    }
    int rcode = ans[3] & 0x0F;
    if(rcode) {
        const char *why = rcode == 3 ? "NXDOMAIN" : rcode == 2 ? "SERVFAIL" : rcode == 5 ? "REFUSED" : "error";
        printf("Host %s not found: %d(%s)\n", qname, rcode, why);
        return 1;
    }
    int qd = (ans[4] << 8) | ans[5], an = (ans[6] << 8) | ans[7];
    int off = 12, found = 0;
    char rname[256], target[256];
    for(int i = 0; i < qd && off >= 0; i++) {
        off = read_name(ans, (int) n, off, rname, sizeof(rname));
        off = off < 0 ? -1 : off + 4;
    }
    for(int i = 0; i < an && off >= 0 && off + 10 <= n; i++) {
        off = read_name(ans, (int) n, off, rname, sizeof(rname));
        if(off < 0 || off + 10 > n)
            break;
        int type = (ans[off] << 8) | ans[off + 1];
        int rdlen = (ans[off + 8] << 8) | ans[off + 9];
        off += 10;
        if(off + rdlen > n)
            break;
        if(type == 1 && rdlen == 4) {
            memcpy(&a, ans + off, 4);
            printf("%s has address %s\n", rname, inet_ntoa(a));
            found++;
        } else if(type == 5 && read_name(ans, (int) n, off, target, sizeof(target)) > 0) {
            printf("%s is an alias for %s.\n", rname, target);
        }
        off += rdlen;
    }
    if(!found)
        printf("%s has no IPv4 address\n", qname);
    return found ? 0 : 1;
}
