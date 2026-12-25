#include "util.h"
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/*
 * nc [-w secs] <address> <port>        TCP client; copy stdin and socket data
 * nc -l [-w secs] [-p] <port>          TCP server; accept one client
 * nc -u ...                            the same modes with UDP datagrams
 * -w: quit after so many seconds without traffic
 */
static void usage() {
    fprintf(stderr, "usage: nc [-u] [-w secs] address port\n"
                    "       nc [-u] -l [-w secs] [-p] port\n");
    exit(1);
}

static int port_arg(char *s) {
    char *end;
    long p = strtol(s, &end, 10);
    if(end == s || *end || p <= 0 || p > 65535)
        usage();
    return (int) p;
}

static char buf[65536];

int main(int argc, char **argv) {
    int udp = 0, listen_mode = 0;
    long wait_s = -1;
    char *args[2];
    int nargs = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-u") == 0)
            udp = 1;
        else if(strcmp(argv[i], "-l") == 0)
            listen_mode = 1;
        else if(strcmp(argv[i], "-p") == 0)
            ;                                   // "nc -l -p port" as well
        else if(strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            wait_s = strtol(argv[++i], NULL, 10);
        else if(argv[i][0] == '-' && argv[i][1])
            usage();
        else if(nargs < 2)
            args[nargs++] = argv[i];
        else
            usage();
    }
    if(nargs != (listen_mode ? 1 : 2))
        usage();

    int s = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    if(s < 0) {
        fail(argv[0], "socket");
        return 1;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    int have_peer = 0;
    if(listen_mode) {
        a.sin_port = htons(port_arg(args[0]));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if(!udp)        // a port left in TIME-WAIT by the last run doesn't stop us
            setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));
        if(bind(s, (struct sockaddr *) &a, sizeof(a)) < 0) {
            fail(argv[0], "bind");
            return 1;
        }
        if(!udp) {
            if(listen(s, 1) < 0) {
                fail(argv[0], "listen");
                return 1;
            }
            int client = accept(s, NULL, NULL);
            if(client < 0) {
                fail(argv[0], "accept");
                return 1;
            }
            close(s);
            s = client;
            have_peer = 1;
        }
    } else {
        if(inet_pton(AF_INET, args[0], &a.sin_addr) != 1) {
            fprintf(stderr, "nc: %s: not an IPv4 address\n", args[0]);
            return 1;
        }
        a.sin_port = htons(port_arg(args[1]));
        if(connect(s, (struct sockaddr *) &a, sizeof(a)) < 0) {
            fail(argv[0], "connect");
            return 1;
        }
        have_peer = 1;
    }

    int stdin_open = 1;
    while(1) {
        struct pollfd p[2] = {{s, POLLIN, 0}, {0, POLLIN, 0}};
        int timeout = wait_s >= 0 ? (int) (wait_s * 1000) : -1;
        if(!stdin_open && wait_s < 0)
            break;
        int r = poll(p, stdin_open ? 2 : 1, timeout);
        if(r < 0) {
            if(errno == EINTR)
                continue;
            fail(argv[0], "poll");
            return 1;
        }
        if(r == 0)
            break;                              // -w: nothing for so long
        if(p[0].revents) {
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            long n = udp ? recvfrom(s, buf, sizeof(buf), 0, (struct sockaddr *) &from, &flen) : recv(s, buf, sizeof(buf), 0);
            if(n < 0) {
                fail(argv[0], "recv");
                return 1;
            }
            if(n == 0 && !udp)
                break;                          // orderly TCP EOF
            if(!have_peer && udp) {
                // The first sender becomes the peer (like nc -l -u)
                if(connect(s, (struct sockaddr *) &from, sizeof(from)) == 0)
                    have_peer = 1;
            }
            write(1, buf, (size_t) n);
        }
        if(stdin_open && p[1].revents) {
            long n = read(0, buf, sizeof(buf));
            if(n <= 0) {
                stdin_open = 0;
                continue;
            }
            if(!have_peer) {
                fprintf(stderr, "nc: no peer yet: nobody has sent anything\n");
                continue;
            }
            if(send(s, buf, (size_t) n, 0) < 0) {
                fail(argv[0], "send");
                return 1;
            }
        }
    }
    close(s);
    return 0;
}
