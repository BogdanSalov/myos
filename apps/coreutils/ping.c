#include "util.h"
#include <time.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <arpa/inet.h>
#include <net/netd_client.h>

/*
 * ping [-c count] [-i interval] [-s size] [-W timeout] [-q] address
 *
 * ICMP echo through a ping socket (socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)):
 * the kernel fills in the identifier and the checksum. Each request carries
 * the time it was sent, so the round trip comes from the reply itself.
 * Ctrl-C (or the count) ends it with the statistics. Exit status: 0 if any
 * reply came, 1 if none, 2 on errors
 */
#define MAX_SIZE    65000

static volatile int stop;

static void on_sigint(int sig) {
    (void) sig;
    stop = 1;
}

static uint64_t now_us() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000ULL + (uint64_t) ts.tv_nsec / 1000;
}

static void usage() {
    fprintf(stderr, "usage: ping [-c count] [-i interval] [-s size] [-W timeout] [-q] address\n");
    exit(2);
}

static double num_arg(char *s) {
    char *end;
    double v = strtod(s, &end);
    if(end == s || *end || v < 0)
        usage();
    return v;
}

static const char *unreach_text(int err) {
    switch(err) {
    case EHOSTUNREACH: return "Destination Host Unreachable";
    case ENETUNREACH: return "Destination Net Unreachable";
    case ECONNREFUSED: return "Destination Port Unreachable";
    case EMSGSIZE: return "Frag needed";
    default: return strerror(err);
    }
}

static uint8_t seen[65536 / 8];
static uint8_t pkt[sizeof(struct icmphdr) + MAX_SIZE];
static uint8_t rbuf[sizeof(struct icmphdr) + MAX_SIZE];

int main(int argc, char **argv) {
    long count = -1;
    double interval = 1.0, timeout = 10.0;
    int size = 56, quiet = 0;
    char *host = NULL;
    for(int i = 1; i < argc; i++) {
        char *a = argv[i];
        if(a[0] != '-' || a[1] == 0) {
            if(host)
                usage();
            host = a;
            continue;
        }
        if(strcmp(a, "-q") == 0) {
            quiet = 1;
            continue;
        }
        if(i + 1 >= argc || a[2])
            usage();
        char *v = argv[++i];
        switch(a[1]) {
        case 'c': count = (long) num_arg(v); if(count <= 0) usage(); break;
        case 'i': interval = num_arg(v); break;
        case 's': size = (int) num_arg(v); if(size > MAX_SIZE) usage(); break;
        case 'W': timeout = num_arg(v); break;
        default: usage();
        }
    }
    if(host == NULL)
        usage();
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    if(inet_pton(AF_INET, host, &to.sin_addr) != 1) {
        netd_client_t client = NETD_CLIENT_INITIALIZER;
        mx_status_t st = netd_client_open(&client);
        if(st != MX_OK) {
            fprintf(stderr, "ping: cannot connect to netd for DNS lookup: %s\n",
                    strerror(st < 0 ? -st : st));
            return 2;
        }
        netd_dns_result_t result;
        st = netd_client_resolve_a(&client, host, 0, &result);
        netd_client_close(&client);
        if(st != MX_OK || result.count == 0 ||
           result.count > NETD_DNS_MAX_ADDRESSES) {
            fprintf(stderr, "ping: cannot resolve %s: %s\n", host,
                    strerror(st < 0 ? -st : EHOSTUNREACH));
            return 2;
        }
        to.sin_addr.s_addr = result.addresses[0];
    }
    char destination[INET_ADDRSTRLEN];
    if(inet_ntop(AF_INET, &to.sin_addr, destination, sizeof(destination)) == NULL) {
        fprintf(stderr, "ping: invalid destination address\n");
        return 2;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if(fd < 0) {
        fail(argv[0], "socket");
        return 2;
    }
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
    signal(SIGINT, on_sigint);

    printf("PING %s (%s) %d(%d) bytes of data.\n", host, host, size, size + 28);
    long sent = 0, received = 0, errors = 0, dups = 0;
    uint64_t start = now_us(), next_send = start, last_send = start;
    uint64_t interval_us = (uint64_t) (interval * 1e6), timeout_us = (uint64_t) (timeout * 1e6);
    double rtt_min = 0, rtt_max = 0, rtt_sum = 0, rtt_sum2 = 0;
    uint16_t seq = 0;
    int status = 0;

    while(!stop) {
        uint64_t t = now_us();
        int all_sent = count > 0 && sent >= count;
        if(!all_sent && t >= next_send) {
            struct icmphdr *h = (struct icmphdr *) pkt;
            memset(pkt, 0, sizeof(struct icmphdr) + (size_t) size);
            h->type = ICMP_ECHO;
            h->un.echo.sequence = htons(++seq);
            for(int k = 0; k < size; k++)
                pkt[sizeof(*h) + k] = (uint8_t) k;
            if(size >= (int) sizeof(uint64_t))
                memcpy(pkt + sizeof(*h), &t, sizeof(t));
            if(sendto(fd, pkt, sizeof(*h) + (size_t) size, 0, (struct sockaddr *) &to, sizeof(to)) < 0) {
                if(errno == EINTR)
                    continue;
                printf("ping: sendmsg: %s\n", strerror(errno));
                errors++;
            }
            seen[seq / 8] &= (uint8_t) ~(1 << (seq % 8));
            sent++;
            last_send = t;
            next_send = t + interval_us;
            continue;
        }
        // Done: all sent and all answered, or the last one timed out
        if(all_sent && (received + errors >= count || t >= last_send + timeout_us))
            break;
        uint64_t until = all_sent ? last_send + timeout_us : next_send;
        int wait_ms = until > t ? (int) ((until - t + 999) / 1000) : 0;
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, wait_ms);
        if(r <= 0)
            continue;
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        long n = recvfrom(fd, rbuf, sizeof(rbuf), 0, (struct sockaddr *) &from, &flen);
        uint64_t got = now_us();
        if(n < 0) {
            if(errno == EINTR)
                continue;
            // An ICMP error about one of ours (unreachable, time exceeded)
            printf("From %s icmp_seq=%u %s\n", host, seq, unreach_text(errno));
            errors++;
            continue;
        }
        struct icmphdr *h = (struct icmphdr *) rbuf;
        if(n < (long) sizeof(*h) || h->type != ICMP_ECHOREPLY)
            continue;
        uint16_t rseq = ntohs(h->un.echo.sequence);
        int dup = (seen[rseq / 8] >> (rseq % 8)) & 1;
        seen[rseq / 8] |= (uint8_t) (1 << (rseq % 8));
        double ms = -1;
        if(n >= (long) (sizeof(*h) + sizeof(uint64_t))) {
            uint64_t t0;
            memcpy(&t0, rbuf + sizeof(*h), sizeof(t0));
            if(t0 <= got)
                ms = (double) (got - t0) / 1000.0;
        }
        if(dup) {
            dups++;
        } else {
            received++;
            if(ms >= 0) {
                if(received == 1 || ms < rtt_min)
                    rtt_min = ms;
                if(ms > rtt_max)
                    rtt_max = ms;
                rtt_sum += ms;
                rtt_sum2 += ms * ms;
            }
        }
        if(!quiet) {
            printf("%ld bytes from %s: icmp_seq=%u", n, inet_ntoa(from.sin_addr), rseq);
            if(ms >= 0)
                printf(" time=%.3f ms", ms);
            printf("%s\n", dup ? " (DUP!)" : "");
        }
    }

    uint64_t total_ms = (now_us() - start) / 1000;
    printf("\n--- %s ping statistics ---\n", host);
    long loss = sent ? (sent - received) * 100 / sent : 0;
    printf("%ld packets transmitted, %ld received, ", sent, received);
    if(dups)
        printf("+%ld duplicates, ", dups);
    if(errors)
        printf("+%ld errors, ", errors);
    printf("%ld%% packet loss, time %lums\n", loss, (unsigned long) total_ms);
    if(received) {
        double avg = rtt_sum / (double) received;
        double var = rtt_sum2 / (double) received - avg * avg;
        printf("rtt min/avg/max/mdev = %.3f/%.3f/%.3f/%.3f ms\n", rtt_min, avg, rtt_max,
               var > 0 ? sqrt(var) : 0.0);
    } else {
        status = 1;
    }
    close(fd);
    return status;
}
