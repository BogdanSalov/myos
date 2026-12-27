/*
 * AF_INET over the loopback interface: TCP, UDP and ping sockets, the interface ioctls
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include "socktest.h"

// Reads what is there now (non-blocking) into buf, as a string
static struct sockaddr_in sin_of(const char *addr, int port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, addr, &a.sin_addr);
    return a;
}

// TCP over lo: non-blocking connect, a transfer bigger than the windows,
// half close, RST when unread data is closed, a refused connect
void test_tcp(void) {
    enum { N = 300 * 1024 };
    static char out[N], in[N];
    for(int i = 0; i < N; i++)
        out[i] = (char) (i * 7 + i / 251);
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in la = sin_of("127.0.0.1", 0), addr;
    socklen_t len = sizeof(addr);
    check("tcp: bind, listen", l >= 0 && bind(l, (struct sockaddr *) &la, sizeof(la)) == 0 &&
          listen(l, 4) == 0 && getsockname(l, (struct sockaddr *) &addr, &len) == 0 && addr.sin_port);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(c, F_SETFL, O_NONBLOCK);
    int r = connect(c, (struct sockaddr *) &addr, sizeof(addr));
    int err = -1;
    socklen_t elen = sizeof(err);
    check("tcp: non-blocking connect: EINPROGRESS, then POLLOUT and SO_ERROR 0",
          r == -1 && errno == EINPROGRESS && (poll1(c, POLLOUT, 3000) & POLLOUT) &&
          getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0);
    int a = (poll1(l, POLLIN, 3000) & POLLIN) ? accept(l, NULL, NULL) : -1;
    int mss = 0;
    socklen_t mlen = sizeof(mss);
    check("tcp: accept, TCP_NODELAY, TCP_MAXSEG", a >= 0 &&
          setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int)) == 0 &&
          getsockopt(a, IPPROTO_TCP, TCP_MAXSEG, &mss, &mlen) == 0 && mss > 0);
    // The reader waits: both rings fill up, the sender gets EAGAIN
    long sent = 0, got = 0;
    int eagain = 0;
    time_t until = time(NULL) + 5;
    while(eagain < 20 && time(NULL) < until) {
        long n = send(c, out + sent, N - sent, 0);
        if(n > 0)
            sent += n;
        else if(n < 0 && errno == EAGAIN && ++eagain)
            usleep(20000);
        else
            break;
    }
    check("tcp: a reader that waits: the sender gets EAGAIN once both rings are full",
          eagain >= 20 && sent > 64 * 1024 && sent < N);
    // Then all of it, reading as it comes (the window opens again)
    until = time(NULL) + 20;
    while(got < N && time(NULL) < until) {
        if(sent < N) {
            long n = send(c, out + sent, N - sent, 0);
            if(n > 0)
                sent += n;
        }
        if(poll1(a, POLLIN, 1000) & POLLIN) {
            long n = recv(a, in + got, N - got, 0);
            if(n > 0)
                got += n;
        }
    }
    check("tcp: 300 KB through lo, the same bytes", got == N && memcmp(in, out, N) == 0);
    char buf[16];
    check("tcp: shutdown(SHUT_WR): the reader gets the end",
          shutdown(c, SHUT_WR) == 0 && (poll1(a, POLLIN, 3000) & POLLIN) && recv(a, buf, sizeof(buf), 0) == 0);
    check("tcp: the other way after a half close, then the end",
          send(a, "bye", 3, 0) == 3 && close(a) == 0 && (poll1(c, POLLIN, 3000) & POLLIN) &&
          recv(c, buf, sizeof(buf), 0) == 3 && memcmp(buf, "bye", 3) == 0 &&
          (poll1(c, POLLIN, 3000) & POLLIN) && recv(c, buf, sizeof(buf), 0) == 0);
    close(c);
    // Closing with unread data resets the connection (RFC 2525)
    c = socket(AF_INET, SOCK_STREAM, 0);
    a = -1;
    if(connect(c, (struct sockaddr *) &addr, sizeof(addr)) == 0 && (poll1(l, POLLIN, 3000) & POLLIN))
        a = accept(l, NULL, NULL);
    send(c, "unread", 6, 0);
    poll1(a, POLLIN, 3000);
    close(a);
    check("tcp: close with unread data: the peer gets ECONNRESET",
          (poll1(c, POLLIN, 3000) & POLLIN) && recv(c, buf, sizeof(buf), 0) == -1 && errno == ECONNRESET);
    close(c);
    close(l);
    c = socket(AF_INET, SOCK_STREAM, 0);
    check("tcp: connect to a closed port: ECONNREFUSED",
          connect(c, (struct sockaddr *) &addr, sizeof(addr)) == -1 && errno == ECONNREFUSED);
    close(c);
}

void test_inet(void) {
    char buf[256];

    // Interfaces
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    strcpy(r.ifr_name, "lo");
    check("SIOCGIFFLAGS lo: up, loopback, running", s >= 0 && ioctl(s, SIOCGIFFLAGS, &r) == 0 &&
          (r.ifr_flags & (IFF_UP | IFF_LOOPBACK | IFF_RUNNING)) == (IFF_UP | IFF_LOOPBACK | IFF_RUNNING));
    check("SIOCGIFADDR lo: 127.0.0.1", ioctl(s, SIOCGIFADDR, &r) == 0 &&
          ((struct sockaddr_in *) &r.ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    // What if_nametoindex and if_indextoname are made of
    check("SIOCGIFINDEX / SIOCGIFNAME", ioctl(s, SIOCGIFINDEX, &r) == 0 && r.ifr_ifindex > 0 &&
          (r.ifr_name[0] = 0, ioctl(s, SIOCGIFNAME, &r)) == 0 && strcmp(r.ifr_name, "lo") == 0);
    strcpy(r.ifr_name, "nope0");
    check("ioctl on an unknown interface: ENODEV", ioctl(s, SIOCGIFFLAGS, &r) == -1 && errno == ENODEV);
    close(s);

    // UDP
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in la = sin_of("127.0.0.1", 0), got = {0};
    socklen_t len = sizeof(got);
    check("udp: bind port 0 picks a port", bind(a, (struct sockaddr *) &la, sizeof(la)) == 0 &&
          getsockname(a, (struct sockaddr *) &got, &len) == 0 && got.sin_port != 0 &&
          got.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    struct sockaddr_in aaddr = got;
    struct sockaddr_in taken = aaddr;
    check("udp: bind of a taken port: EADDRINUSE", bind(b, (struct sockaddr *) &taken, sizeof(taken)) == -1 &&
          errno == EADDRINUSE);
    check("udp: sendto over lo", sendto(b, "hello udp", 9, 0, (struct sockaddr *) &aaddr, sizeof(aaddr)) == 9);
    check("udp: poll wakes, FIONREAD = datagram size", (poll1(a, POLLIN, 2000) & POLLIN) &&
          ioctl(a, FIONREAD, &(int){0}) == 0);
    int avail = 0;
    ioctl(a, FIONREAD, &avail);
    check("udp: FIONREAD is 9", avail == 9);
    check("udp: MSG_PEEK leaves it", recv(a, buf, sizeof(buf), MSG_PEEK) == 9);
    struct sockaddr_in from;
    len = sizeof(from);
    memset(buf, 0, sizeof(buf));
    long n = recvfrom(a, buf, sizeof(buf), 0, (struct sockaddr *) &from, &len);
    struct sockaddr_in bname;
    socklen_t blen = sizeof(bname);
    getsockname(b, (struct sockaddr *) &bname, &blen);
    check("udp: recvfrom gets the data and the sender (autobound)", n == 9 && memcmp(buf, "hello udp", 9) == 0 &&
          from.sin_family == AF_INET && from.sin_port == bname.sin_port && bname.sin_port != 0 &&
          from.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    sendto(b, "0123456789", 10, 0, (struct sockaddr *) &aaddr, sizeof(aaddr));
    poll1(a, POLLIN, 2000);
    check("udp: short buffer truncates, MSG_TRUNC gives the real size", recv(a, buf, 4, MSG_TRUNC) == 10);
    check("udp: non-blocking recv with nothing: EAGAIN", recv(a, buf, sizeof(buf), MSG_DONTWAIT) == -1 &&
          errno == EAGAIN);
    struct timeval tv = {0, 100000};
    check("udp: SO_RCVTIMEO: EAGAIN after the timeout", setsockopt(a, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
          recv(a, buf, sizeof(buf), 0) == -1 && errno == EAGAIN);
    check("udp: connect, send, getpeername", connect(b, (struct sockaddr *) &aaddr, sizeof(aaddr)) == 0 &&
          send(b, "x", 1, 0) == 1 && (poll1(a, POLLIN, 2000) & POLLIN) && recv(a, buf, 1, 0) == 1 &&
          getpeername(b, (struct sockaddr *) &got, &(socklen_t){sizeof(got)}) == 0 && got.sin_port == aaddr.sin_port);
    struct sockaddr_in bcast = sin_of("255.255.255.255", 9);
    check("udp: broadcast without SO_BROADCAST: EACCES",
          sendto(a, "b", 1, 0, (struct sockaddr *) &bcast, sizeof(bcast)) == -1 && errno == EACCES);
    // A port nobody has: ICMP port unreachable comes back to the connected socket
    close(a);
    send(b, "y", 1, 0);
    check("udp: send to a closed port: ECONNREFUSED", (poll1(b, POLLIN, 2000) & POLLERR) &&
          recv(b, buf, 1, 0) == -1 && errno == ECONNREFUSED);
    close(b);

    // Ping socket: echo request to 127.0.0.1, the reply has our sequence number
    int p = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    struct icmphdr h;
    memset(&h, 0, sizeof(h));
    h.type = ICMP_ECHO;
    h.un.echo.sequence = htons(7);
    struct sockaddr_in lo = sin_of("127.0.0.1", 0);
    check("ping socket: echo to 127.0.0.1", p >= 0 &&
          sendto(p, &h, sizeof(h), 0, (struct sockaddr *) &lo, sizeof(lo)) == sizeof(h));
    struct icmphdr *rh = (struct icmphdr *) buf;
    check("ping socket: echo reply with our sequence", (poll1(p, POLLIN, 2000) & POLLIN) &&
          recv(p, buf, sizeof(buf), 0) == sizeof(h) && rh->type == ICMP_ECHOREPLY &&
          ntohs(rh->un.echo.sequence) == 7);
    h.type = ICMP_TIME_EXCEEDED;
    check("ping socket: only echo requests: EINVAL",
          sendto(p, &h, sizeof(h), 0, (struct sockaddr *) &lo, sizeof(lo)) == -1 && errno == EINVAL);
    close(p);
}
