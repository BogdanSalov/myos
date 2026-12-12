#include "util.h"
#include <termios.h>
#include <time.h>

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
    // The program: a name alone is looked for in PATH
    char path[256], args[256];
    snprintf(path, sizeof(path), "%s", argv[1]);
    if(!strchr(argv[1], '/') && !is_file(path)) {
        char *p = getenv("PATH");
        while(p && *p) {
            int len = 0;
            while(p[len] && p[len] != ':')
                len++;
            snprintf(path, sizeof(path), "%.*s/%s", len, p, argv[1]);
            if(is_file(path))
                break;
            p += len;
            if(*p == ':')
                p++;
        }
    }
    args[0] = 0;
    for(int k = 2; k < argc; k++) {
        int quote = strchr(argv[k], ' ') != NULL;
        if((int) (strlen(args) + strlen(argv[k]) + 4) >= (int) sizeof(args))
            break;
        if(args[0])
            strcat(args, " ");
        if(quote)
            strcat(args, "\"");
        strcat(args, argv[k]);
        if(quote)
            strcat(args, "\"");
    }

    struct rusage before, after;
    struct timespec t0, t1;
    getrusage(RUSAGE_CHILDREN, &before);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int pid = spawn(path, args, SPAWN_FOREGROUND);
    if(pid < 0) {
        fail(argv[0], argv[1]);
        return 127;
    }
    int status = 0;
    waitpid(pid, &status, 0);
    tcsetpgrp(0, getpgrp());    // the terminal comes back (if it is one)
    clock_gettime(CLOCK_MONOTONIC, &t1);
    getrusage(RUSAGE_CHILDREN, &after);

    long real = (t1.tv_sec - t0.tv_sec) * 1000000000L + (t1.tv_nsec - t0.tv_nsec);
    fprintf(stderr, "\n");
    show("real", real);
    show("user", tv_ns(&after.ru_utime) - tv_ns(&before.ru_utime));
    show("sys ", tv_ns(&after.ru_stime) - tv_ns(&before.ru_stime));
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}
