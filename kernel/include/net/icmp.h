#ifndef NET_ICMP_H
#define NET_ICMP_H

#include <types.h>
#include <net/netbuf.h>
#include <shared/netinet/ip_icmp.h>
#include <fs/textbuf.h>

/*
 * ICMP (kernel/net/ipv4/icmp.c): answers echo requests, hands echo replies to ping
 * sockets and errors to the sockets they are about, sends errors.
 */
void icmp_init();
// An error about the received packet nb (its IP header must be at
// nb->network_header). nb stays the caller's
void icmp_send(netbuf_t *nb, uint8_t type, uint8_t code);

typedef struct icmp_mib {
    uint64_t InMsgs, InErrors, InEchos, InEchoReps, InDestUnreachs;
    uint64_t OutMsgs, OutEchos, OutEchoReps, OutDestUnreachs, OutRateLimited;
} icmp_mib_t;
extern icmp_mib_t icmp_mib;
#define ICMP_INC(field) __atomic_add_fetch(&icmp_mib.field, 1, __ATOMIC_RELAXED)
void icmp_text_snmp(textbuf_t *t);     // /proc/net/snmp

#endif
