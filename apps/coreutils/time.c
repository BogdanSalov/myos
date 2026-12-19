#include "util.h"
#include <sys/resource.h>

/*
 * time <program> [arguments]   runs a program and tells how long it took:
 *                              real (clock), user (in the program), sys (in the kernel)
 */
static void show(char *what, long ns) {
    fprintf(stderr, "%s %ld.%03lds\n", what, ns / 1000000000L, (ns / 1000000L) % 1000);
}

static long tv_ns(struct timeval *tv) {
    return tv->tv_sec * 1000000000L + tv->tv_usec * 1000L;
}

int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: time <program> [arguments]\n");
        return 1;
    }
    struct rusage before, after;
    struct timespec t0, t1;
    getrusage(RUSAGE_CHILDREN, &before);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int status = run_wait(argv + 1);
    if(status == -1) {
        fail(argv[0], argv[1]);
        return 127;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    getrusage(RUSAGE_CHILDREN, &after);

    long real = (t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec);
    fprintf(stderr, "\n");
    show("real", real);
    show("user", tv_ns(&after.ru_utime) - tv_ns(&before.ru_utime));
    show("sys ", tv_ns(&after.ru_stime) - tv_ns(&before.ru_stime));
    return exit_code(status);
}
