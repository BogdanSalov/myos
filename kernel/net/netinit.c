/*
 * Bringing the stack up at boot, and the files of /proc/net
 */
#include <net/net.h>
#include <net/ip.h>
#include <net/icmp.h>
#include <net/arp.h>
#include <net/route.h>
#include <net/devinet.h>
#include <net/inet_sock.h>
#include <net/loopback.h>
#include <net/socket.h>
#include <net/netctl.h>
#include <drivers/net/e1000.h>
#include <drivers/net/r8168.h>
#include <drivers/net/mt7921e.h>
#include <drivers/net/wifisim.h>
#include <shared/string.h>

void net_init() {
    inet_init();
    unix_init();
    netctl_init();
    loopback_init();
    netdev_t *lo = loopback_dev();
    inet_set_addr(lo, htonl(INADDR_LOOPBACK), inet_make_mask(8));
    netdev_set_up(lo, 1);
    e1000_init();
    r8168_init();
    mt7921e_init();
    wifisim_init();
    ip_auto_config();
}

static void snmp_text(textbuf_t *t) {
    ip_text_snmp(t);
    icmp_text_snmp(t);
    udp_text_snmp(t);
}

static const struct {
    const char *name;
    void (*gen)(textbuf_t *t);
} files[] = {
    {"dev", netdev_text_dev},
    {"nic", netdev_text_nic},
    {"arp", arp_text},
    {"route", ip_route_text},
    {"udp", udp_text},
    {"tcp", tcp_text},
    {"snmp", snmp_text},
};

#define NFILES ((int) (sizeof(files) / sizeof(files[0])))

int net_proc_count() {
    return NFILES;
}

const char *net_proc_name(int i) {
    return i >= 0 && i < NFILES ? files[i].name : NULL;
}

void net_proc_text(textbuf_t *t, int i) {
    if(i >= 0 && i < NFILES)
        files[i].gen(t);
}
