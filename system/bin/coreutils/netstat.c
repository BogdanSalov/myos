#include "util.h"
#include <net/if.h>
#include <net/netd_client.h>
#include <netinet/in.h>

/*
 * netstat [-i] [-r] [-n] [-t] [-u] [-s]   what the network stack is doing, from netd
 *   -i interfaces, -r routes, -n neighbours (ARP), -t TCP and -u UDP sockets,
 *   -s counters of the protocols. Without options: all but the counters
 */

static netd_client_t client = NETD_CLIENT_INITIALIZER;
static int titles;

static void check(const char *what, mx_status_t st) {
    if(st == MX_OK)
        return;
    fprintf(stderr, "netstat: %s: %s\n", what, strerror(-st));
    exit(1);
}

static void title(const char *text) {
    static int printed;
    if(titles)
        printf("%s=== %s ===\n", printed++ ? "\n" : "", text);
}

static void interfaces(void) {
    static netd_interface_t list[NETD_MAX_INTERFACES];
    uint32_t n;
    check("interfaces", netd_client_get_interfaces(&client, list, NETD_MAX_INTERFACES, &n));
    title("Interfaces");
    printf("Iface     MTU    RX packets       bytes  err drop    TX packets       bytes  err drop  Flags\n");
    for(uint32_t i = 0; i < n; i++) {
        const netd_if_stats_t *s = &list[i].stats;
        printf("%-6s %6u %13lu %11lu %4lu %4lu %13lu %11lu %4lu %4lu  %s%s\n", list[i].name, list[i].mtu, s->rx_packets,
               s->rx_bytes, s->rx_errors, s->rx_dropped, s->tx_packets, s->tx_bytes, s->tx_errors, s->tx_dropped,
               list[i].flags & IFF_UP ? "up" : "down", list[i].flags & IFF_RUNNING ? ",running" : "");
    }
}

static const char *address(const netd_addr_t *a, char *out, int len) {
    return netd_addr_format(a, a->family && a->prefix_len < 32, out, len);
}

static void routes(void) {
    static netd_route_t list[NETD_MAX_ROUTES];
    uint32_t n;
    check("routes", netd_client_get_routes(&client, list, NETD_MAX_ROUTES, &n));
    title("Routes");
    printf("Destination        Gateway            Metric Iface\n");
    for(uint32_t i = 0; i < n; i++) {
        char to[64], gateway[64];
        printf("%-18s %-18s %6u %s\n", list[i].destination.prefix_len ? address(&list[i].destination, to, sizeof(to)) : "default",
               netd_addr_format(&list[i].gateway, 0, gateway, sizeof(gateway)), list[i].metric, list[i].ifname);
    }
}

static void neighbors(void) {
    netd_neighbor_t list[NETD_RANGE_MAX];
    uint32_t first = 0, n, total;
    title("Neighbours");
    printf("Address            Hardware address   Iface  State\n");
    do {
        check("neighbours", netd_client_get_neighbors(&client, first, list, NETD_RANGE_MAX, &n, &total));
        for(uint32_t i = 0; i < n; i++) {
            char ip[64];
            const uint8_t *m = list[i].hardware_address;
            printf("%-18s %02x:%02x:%02x:%02x:%02x:%02x  %-6s %s\n", netd_addr_format(&list[i].address, 0, ip, sizeof(ip)),
                   m[0], m[1], m[2], m[3], m[4], m[5], list[i].ifname, netd_neighbor_state_text(list[i].state));
        }
        first += n;
    } while(n && first < total);
}

// "10.0.2.15:80", "*:80"
static const char *endpoint(const netd_addr_t *a, uint16_t port, char *out, int len) {
    static const uint8_t any[16];
    char ip[64];
    snprintf(out, len, "%s:%u", memcmp(a->bytes, any, sizeof(any)) ? netd_addr_format(a, 0, ip, sizeof(ip)) : "*", port);
    return out;
}

static void sockets(int protocol) {
    netd_socket_t list[NETD_RANGE_MAX];
    uint32_t first = 0, n, total;
    int tcp = protocol == IPPROTO_TCP;
    title(tcp ? "TCP sockets" : "UDP sockets");
    printf("Local address          Remote address         Recv-Q Send-Q %s\n", tcp ? "State" : "Dropped");
    do {
        check("sockets", netd_client_get_sockets(&client, first, list, NETD_RANGE_MAX, &n, &total));
        for(uint32_t i = 0; i < n; i++) {
            const netd_socket_t *s = &list[i];
            char local[80], remote[80];
            if(s->protocol != protocol)
                continue;
            printf("%-22s %-22s %6u %6u ", endpoint(&s->local, s->local_port, local, sizeof(local)),
                   endpoint(&s->remote, s->remote_port, remote, sizeof(remote)), s->receive_queue, s->send_queue);
            if(!tcp)
                printf("%lu\n", s->drops);
            else if(s->state == NETD_TCP_LISTEN)
                printf("LISTEN (%u waiting, %u half open)\n", s->accept_queue, s->syn_queue);
            else
                printf("%s (mss %u, cwnd %u, rtt %u ms, rto %u ms)%s\n", netd_tcp_state_text(s->state), s->mss,
                       s->congestion_window, s->srtt_ms, s->rto_ms, s->flags & NETD_SOCKET_ORPHAN ? " closed by its program" : "");
        }
        first += n;
    } while(n && first < total);
}

static void counters(void) {
    net_stats_t s;
    check("counters", netd_client_get_stats(&client, &s));
    title("Counters");
    printf("IP    received %lu, delivered %lu, sent %lu\n", s.ip.InReceives, s.ip.InDelivers, s.ip.OutRequests);
    printf("      dropped: bad header %lu, bad address %lu, unknown protocol %lu, fragments %lu, no memory %lu\n",
           s.ip.InHdrErrors, s.ip.InAddrErrors, s.ip.InUnknownProtos, s.ip.ReasmFails, s.ip.InDiscards);
    printf("      not sent: no route %lu, too long %lu, other %lu\n", s.ip.OutNoRoutes, s.ip.FragFails, s.ip.OutDiscards);
    printf("ICMP  received %lu (echo %lu, replies %lu, unreachable %lu, bad %lu), sent %lu (echo %lu, replies %lu, unreachable %lu)\n",
           s.icmp.InMsgs, s.icmp.InEchos, s.icmp.InEchoReps, s.icmp.InDestUnreachs, s.icmp.InErrors, s.icmp.OutMsgs,
           s.icmp.OutEchos, s.icmp.OutEchoReps, s.icmp.OutDestUnreachs);
    printf("UDP   received %lu, sent %lu, no such port %lu, bad %lu, queue full %lu\n", s.udp.InDatagrams,
           s.udp.OutDatagrams, s.udp.NoPorts, s.udp.InErrors, s.udp.RcvbufErrors);
    printf("TCP   opened %lu, accepted %lu, sent again %lu (fast %lu), resets sent %lu, out of order %lu\n",
           s.tcp.ActiveOpens, s.tcp.PassiveOpens, s.tcp.RetransSegs, s.tcp.FastRetrans, s.tcp.OutRsts, s.tcp.OfoQueued);
    printf("ARP   packets that got no answer %lu\n", s.neighbor_dropped);
}

int main(int argc, char **argv) {
    char what[16] = "";
    for(int i = 1; i < argc; i++) {
        for(char *o = argv[i] + 1; argv[i][0] == '-' && *o && strchr("irntus", *o); o++)
            if(!strchr(what, *o))
                what[strlen(what)] = *o;
        if(argv[i][0] != '-' || !argv[i][1] || strspn(argv[i] + 1, "irntus") != strlen(argv[i] + 1)) {
            fprintf(stderr, "usage: netstat [-i] [-r] [-n] [-t] [-u] [-s]\n");
            return 1;
        }
    }
    if(!what[0])
        strcpy(what, "irntu");
    titles = what[1] != 0;
    check("netd", netd_client_open(&client));
    for(char *o = what; *o; o++) {
        switch(*o) {
            case 'i': interfaces(); break;
            case 'r': routes(); break;
            case 'n': neighbors(); break;
            case 't': sockets(IPPROTO_TCP); break;
            case 'u': sockets(IPPROTO_UDP); break;
            case 's': counters(); break;
        }
    }
    netd_client_close(&client);
    return 0;
}
