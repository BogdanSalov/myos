#ifndef NETINET_TCP_H
#define NETINET_TCP_H

// setsockopt / getsockopt, level IPPROTO_TCP (Linux values)
#define TCP_NODELAY     1       // accepted; segments are never delayed (no Nagle)
#define TCP_MAXSEG      2       // getsockopt: the MSS of the connection
#define TCP_KEEPIDLE    4       // seconds idle before the first keepalive probe
#define TCP_KEEPINTVL   5       // seconds between probes
#define TCP_KEEPCNT     6       // unanswered probes before the connection is dropped

#endif
