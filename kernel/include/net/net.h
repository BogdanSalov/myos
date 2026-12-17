#ifndef NET_NET_H
#define NET_NET_H

/*
 * The network stack, from the outside (kernel/main.c, the scheduler, procfs).
 *
 *   kernel/net/socket.c, socket_syscalls.c  sockets: file descriptors, system calls
 *   kernel/net/unix.c                       AF_UNIX (stream)
 *   net/ipv4/                        AF_INET: UDP and ping sockets, ICMP,
 *                                    IPv4 in/out, routes, addresses, ARP
 *   kernel/net/ethernet/eth.c               link layer headers
 *   net/core/                        devices, the net thread, buffers, loopback
 *   drivers/net/                     the cards (e1000)
 */
#include <net/netdev.h>
#include <fs/textbuf.h>

// Boot (kernel/main.c, after the PCI drivers can probe): protocols, lo, the cards,
// eth0 from the command line
void net_init();
// net_start (netdev.h): the net thread, from main_proc

// The files of /proc/net: i = 0 .. net_proc_count() - 1
int net_proc_count();
const char *net_proc_name(int i);
void net_proc_text(textbuf_t *t, int i);

#endif
