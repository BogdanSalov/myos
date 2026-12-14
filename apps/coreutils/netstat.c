#include "util.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/*
 * netstat [-r|-i|-u|-t]
 *
 * The network stack exports stable diagnostic snapshots through /proc/net.
 * TCP sockets are not listed yet: the initial TCP implementation does not
 * expose a proc table, so this command does not guess their state.
 */
static int dump(const char *path) {
    char buf[16384];
    long n = read_file((char *) path, (unsigned char *) buf, sizeof(buf) - 1);
    if(n < 0) {
        fprintf(stderr, "netstat: %s: %s\n", path, strerror(errno));
        return 1;
    }
    buf[n] = 0;
    fputs(buf, stdout);
    if(n && buf[n - 1] != '\n')
        putchar('\n');
    return 0;
}

static void usage(void) {
    fprintf(stderr, "usage: netstat [-r|-i|-u|-t]\n");
    exit(1);
}

int main(int argc, char **argv) {
    if(argc == 1) {
        int r = 0;
        puts("=== Interfaces ===");
        r |= dump("/proc/net/dev");
        puts("\n=== IPv4 routes ===");
        r |= dump("/proc/net/route");
        puts("\n=== UDP sockets ===");
        r |= dump("/proc/net/udp");
        puts("\nTCP sockets: not exported by this kernel yet.");
        return r;
    }
    if(argc != 2)
        usage();
    if(strcmp(argv[1], "-r") == 0)
        return dump("/proc/net/route");
    if(strcmp(argv[1], "-i") == 0)
        return dump("/proc/net/dev");
    if(strcmp(argv[1], "-u") == 0)
        return dump("/proc/net/udp");
    usage();
    return 1;
}
