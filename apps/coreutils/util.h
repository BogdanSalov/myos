/*
 * Small helpers shared by the MyOS commands
 */
#ifndef COREUTILS_UTIL_H
#define COREUTILS_UTIL_H

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <proctext.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>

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

/* ------------------------------------------------------------------------- */
/* /proc: the system information comes from text files                       */
/* ------------------------------------------------------------------------- */

// The text helpers (read_text, text_field, text_num, parse_dec...) and sysinfo,
// proclist, memmap are in the C library (proctext.h, unistd.h)
#define proc_sysinfo(s)     sysinfo(s)
#define proc_list(l, max)   proclist(l, max)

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

#endif
