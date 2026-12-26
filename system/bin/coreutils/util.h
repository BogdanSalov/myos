/*
 * Small helpers shared by the MyOS commands
 */
#ifndef COREUTILS_UTIL_H
#define COREUTILS_UTIL_H

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <time.h>
#include <myos.h>
#include <libsys.h>
#include <handle.h>
#include <sys/stat.h>
#include <sys/wait.h>

// Program name without the directories (argv[0] is the full path)
static inline char *prog_name(char *argv0) {
    char *s = strrchr(argv0, '/');
    return s ? s + 1 : argv0;
}

// "prog: what: reason of errno" on stderr
static inline void fail(char *argv0, char *what) {
    fprintf(stderr, "%s: %s: %s\n", prog_name(argv0), what, strerror(errno));
}

// "1.5 MB", "640 KB", "12 B" (size in bytes)
static inline void fmt_size(char *out, int len, uint64_t bytes) {
    if(bytes >= 10ULL * 1024 * 1024 * 1024)
        snprintf(out, len, "%lu GB", (unsigned long) (bytes >> 30));
    else if(bytes >= 10ULL * 1024 * 1024)
        snprintf(out, len, "%lu MB", (unsigned long) (bytes >> 20));
    else if(bytes >= 10 * 1024)
        snprintf(out, len, "%lu KB", (unsigned long) (bytes >> 10));
    else
        snprintf(out, len, "%lu B", (unsigned long) bytes);
}

// h:mm:ss
static inline void fmt_duration(char *out, int len, uint64_t ms) {
    uint64_t s = ms / 1000;
    snprintf(out, len, "%lu:%02lu:%02lu", (unsigned long) (s / 3600), (unsigned long) ((s / 60) % 60), (unsigned long) (s % 60));
}

// A bar of width characters filled at percent %
static inline void fmt_bar(char *out, int width, int percent) {
    int fill = percent * width / 100;
    out[0] = '[';
    for(int i = 0; i < width; i++)
        out[1 + i] = (i < fill) ? '#' : '.';
    out[width + 1] = ']';
    out[width + 2] = 0;
}

/*
 * What the kernel tells about the whole system (topics of object_info.h), for the
 * commands linked with libsys and libmyos. They fail with errno: EPERM without
 * the right to look (MX_PRIV_INSPECT)
 */
static inline mx_handle_t system_handle(void) {
    static mx_handle_t system;
    if(system == MX_HANDLE_INVALID)
        errno = mx_status_to_errno(mx_system_open(&system));
    return system;
}

// One record: 0, or -1
static inline int system_info(uint32_t topic, void *record) {
    mx_handle_t system = system_handle();
    if(system == MX_HANDLE_INVALID)
        return -1;
    mx_status_t st = mx_object_query(system, topic, record, MX_INFO_RECORD_SIZE(topic), NULL, NULL);
    if(st != MX_OK)
        errno = mx_status_to_errno(st);
    return st == MX_OK ? 0 : -1;
}

// A whole list (malloc'ed), NULL on error
static inline void *system_list(uint32_t topic, uint32_t *count) {
    mx_handle_t system = system_handle();
    *count = 0;
    return system == MX_HANDLE_INVALID ? NULL : h_query_list(system, topic, count);
}

// Canonical hex dump: "00000010  01 02 ... |text|". base: offset printed for buf[0]
static inline void hex_dump(unsigned char *buf, long len, long base) {
    for(long i = 0; i < len; i += 16) {
        printf("%08lx  ", (unsigned long) (base + i));
        for(int k = 0; k < 16; k++) {
            if(i + k < len)
                printf("%02x ", buf[i + k]);
            else
                printf("   ");
            if(k == 7)
                printf(" ");
        }
        printf(" |");
        for(int k = 0; k < 16 && i + k < len; k++) {
            unsigned char c = buf[i + k];
            putchar((c >= 32 && c < 127) ? c : '.');
        }
        printf("|\n");
    }
}

// Reads at most max bytes of a file into buf: the count, -1 on error
static inline long read_file(char *path, unsigned char *buf, long max) {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -1;
    long n = 0, r;
    while(n < max && (r = read(fd, buf + n, max - n)) > 0)
        n += r;
    close(fd);
    return n;
}

// 1 if path is a regular file (a program to run)
static inline int is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// Milliseconds of the monotonic clock
static inline uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static inline void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while(nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

/*
 * Runs argv[0] (a name alone is looked for in PATH) with argv and the environment
 * in the foreground of the terminal, with a registry channel of its own (spawnvp
 * of libmyos: services such as netd work in it), and waits for it: its wait
 * status, -1 if it could not start (errno). The terminal comes back after it
 */
static inline int run_wait(char **argv) {
    int pid = spawnvp(argv[0], argv, SPAWN_FOREGROUND);
    if(pid < 0)
        return -1;
    int status = -1;
    while(waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    tcsetpgrp(0, getpgrp());    // the terminal comes back (if it is one)
    return status;
}

// The exit code of a shell for a wait status: the code, or 128 + the signal
static inline int exit_code(int status) {
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

#endif
