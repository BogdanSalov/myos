/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <system_calls.h>
#include <handle.h>
#include <time.h>

#include <errno.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <stdlib.h>
#include <string.h>

// A copy of the program (memory copy-on-write, the same open files): the
// child's pid in the parent, 0 in the child
void __pthread_fork_child();

pid_t fork() {
    pid_t r = (pid_t) syscall(SYS_FORK, 0, 0, 0, 0, 0);
    if(r == 0)
        __pthread_fork_child();     // its thread has another id now
    return r;
}

// The whole process (exit_group: SYS_EXIT ends only the calling thread)
void exit(int code) {
    syscall(SYS_EXIT_GROUP, code, 0, 0, 0, 0);
    while(1);
}

pid_t getpid() {
    return (pid_t) syscall(SYS_GETPID, 0, 0, 0, 0, 0);
}

pid_t gettid() {
    return (pid_t) syscall(SYS_GETTID, 0, 0, 0, 0, 0);
}

long futex(int *uaddr, int op, int val, const struct timespec *timeout, int *uaddr2, int val3) {
    return syscall6(SYS_FUTEX, (long) uaddr, op, val, (long) timeout, (long) uaddr2, val3);
}

int arch_prctl(int code, unsigned long addr) {
    return (int) syscall(SYS_ARCH_PRCTL, code, (long) addr, 0, 0, 0);
}

int chdir(char *path) {
    return (int) syscall(SYS_CHDIR, (long) path, 0, 0, 0, 0);
}

char *getcwd(char *buf, size_t size) {
    if(syscall(SYS_GETCWD, (long) buf, (long) size, 0, 0, 0) < 0)
        return NULL;
    return buf;
}

void msleep(unsigned long ms) {
    struct timespec ts = { (time_t) (ms / 1000), (long) (ms % 1000) * 1000000 };
    nanosleep(&ts, NULL);
}

void sleep(unsigned long seconds) {
    msleep(seconds * 1000);
}

// Milliseconds since boot (CLOCK_MONOTONIC)
unsigned long ticks() {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return 0;
    return (unsigned long) ts.tv_sec * 1000 + (unsigned long) ts.tv_nsec / 1000000;
}

// The date and time (UTC, CLOCK_REALTIME): days since 1970 to the civil date
int gettime(time_info_t *t) {
    struct timespec ts;
    if(clock_gettime(CLOCK_REALTIME, &ts) < 0)
        return -1;
    long secs = ts.tv_sec;
    long days = secs / 86400, rem = secs % 86400;
    t->hour = (int) (rem / 3600);
    t->minute = (int) (rem % 3600 / 60);
    t->second = (int) (rem % 60);
    // H. Hinnant's civil_from_days
    days += 719468;
    long era = days / 146097;
    long doe = days - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1;
    long m = mp < 10 ? mp + 3 : mp - 9;
    t->year = (int) (yoe + era * 400 + (m <= 2));
    t->month = (int) m;
    t->day = (int) d;
    return 0;
}

/*
 * The heap through brk: the kernel returns the break it has (the old one when
 * it can't move it). The first call asks for the current one
 */
static char *cur_brk;

void *sbrk(long increment) {
    if(cur_brk == NULL)
        cur_brk = (char *) syscall(SYS_BRK, 0, 0, 0, 0, 0);
    char *old = cur_brk;
    if(increment == 0)
        return old;
    char *want = old + increment;
    char *got = (char *) syscall(SYS_BRK, (long) want, 0, 0, 0, 0);
    if(got != want) {
        cur_brk = got;
        errno = ENOMEM;
        return (void *) -1;
    }
    cur_brk = got;
    return old;
}

int mount(char *source, char *target, char *fstype) {
    return (int) syscall(SYS_MOUNT, (long) source, (long) target, (long) fstype, 0, 0);
}

int umount(char *target) {
    return (int) syscall(SYS_UMOUNT2, (long) target, 0, 0, 0, 0);
}

// The child gets the environment of the program (environ)
int spawn(char *path, char *args, int flags) {
    return (int) syscall(SYS_SPAWN, (long) path, (long) args, flags & ~SPAWN_GROUP, 0, (long) environ);
}

int spawn_group(char *path, char *args, int flags, int pgid) {
    return (int) syscall(SYS_SPAWN, (long) path, (long) args, flags | SPAWN_GROUP, pgid, (long) environ);
}

int spawn_handles(char *path, char *args, int flags, int pgid, const int32_t *handles, int count) {
    struct {
        uint64_t handles;
        uint32_t count;
        uint32_t reserved;
    } h = { (uint64_t) (uintptr_t) handles, (uint32_t) count, 0 };
    flags = (flags & ~(SPAWN_GROUP | SPAWN_HANDLES)) | (pgid > 0 ? SPAWN_GROUP : 0) | SPAWN_HANDLES;
    return (int) syscall6(SYS_SPAWN, (long) path, (long) args, flags, pgid, (long) environ, (long) &h);
}

// Replaces the program of this process; returns only on error (-1, errno)
int execve(char *path, char **argv, char **envp) {
    return (int) syscall(SYS_EXECVE, (long) path, (long) argv, (long) envp, 0, 0);
}

int execv(char *path, char **argv) {
    return execve(path, argv, environ);
}

// A name without '/' is looked for in the directories of PATH (/apps if unset)
int execvp(char *file, char **argv) {
    if(file == NULL || *file == 0) {
        errno = ENOENT;
        return -1;
    }
    if(strchr(file, '/'))
        return execv(file, argv);
    char *path = getenv("PATH");
    if(path == NULL)
        path = "/apps/core:/apps";
    char buf[256];
    int flen = strlen(file);
    int err = ENOENT;
    while(*path) {
        char *end = strchr(path, ':');
        int len = end ? (int) (end - path) : (int) strlen(path);
        if(len > 0 && len + 1 + flen < (int) sizeof(buf)) {
            memcpy(buf, path, len);
            buf[len] = '/';
            memcpy(buf + len + 1, file, flen + 1);
            execv(buf, argv);
            // Not there: the next directory. Another error is remembered
            if(errno != ENOENT && errno != EACCES)
                err = errno;
            else if(errno == EACCES && err == ENOENT)
                err = EACCES;
        }
        if(end == NULL)
            break;
        path = end + 1;
    }
    errno = err;
    return -1;
}

// execl(path, arg0, arg1, ..., NULL)
#define EXECL_MAX_ARGS 64
int execl(char *path, char *arg, ...) {
    char *argv[EXECL_MAX_ARGS + 1];
    int n = 0;
    va_list ap;
    va_start(ap, arg);
    for(char *a = arg; a != NULL; a = va_arg(ap, char *)) {
        if(n == EXECL_MAX_ARGS) {
            va_end(ap);
            errno = E2BIG;
            return -1;
        }
        argv[n++] = a;
    }
    va_end(ap);
    argv[n] = NULL;
    return execv(path, argv);
}

int close(int fd) {
    return (int) syscall(SYS_CLOSE, fd, 0, 0, 0, 0);
}

long read(int fd, void *buf, long n) {
    return syscall(SYS_READ, fd, (long) buf, n, 0, 0);
}

long write(int fd, void *buf, long n) {
    return syscall(SYS_WRITE, fd, (long) buf, n, 0, 0);
}

int dup(int fd) {
    return (int) syscall(SYS_DUP, fd, 0, 0, 0, 0);
}

int dup2(int fd, int newfd) {
    return (int) syscall(SYS_DUP2, fd, newfd, 0, 0, 0);
}

int pipe(int fds[2]) {
    return (int) syscall(SYS_PIPE, (long) fds, 0, 0, 0, 0);
}

int isatty(int fd) {
    struct winsize ws;
    return ioctl(fd, TIOCGWINSZ, &ws) == 0;
}

int waitpid(int pid, int *status, int options) {
    return (int) syscall(SYS_WAIT4, pid, (long) status, options, 0, 0);
}

pid_t getppid() {
    return (pid_t) syscall(SYS_GETPPID, 0, 0, 0, 0, 0);
}

void poweroff() {
    syscall(SYS_REBOOT, (long) LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, (long) LINUX_REBOOT_CMD_POWER_OFF, 0, 0);
}

void reboot() {
    syscall(SYS_REBOOT, (long) LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, (long) LINUX_REBOOT_CMD_RESTART, 0, 0);
}

// "CPUs:            4 known, 4 running" in /proc/timer: which = 0 known, 1 running
static long cpu_counts(int which) {
    int fd = open("/proc/timer", O_RDONLY | O_CLOEXEC);
    if(fd < 0)
        return -1;
    long n, total = 0;
    long res = -1;
    // The line is near the top: the first 4 KB are enough
    char text[4096];
    while(total < (long) sizeof(text) - 1 && (n = read(fd, text + total, sizeof(text) - 1 - total)) > 0)
        total += n;
    close(fd);
    text[total] = 0;
    for(char *p = text; *p; p++) {
        if(strncmp(p, "CPUs:", 5) != 0)
            continue;
        p += 5;
        long v[2] = {-1, -1};
        for(int i = 0; i < 2 && *p && *p != '\n'; i++) {
            while(*p && *p != '\n' && (*p < '0' || *p > '9'))
                p++;
            if(*p < '0' || *p > '9')
                break;
            v[i] = 0;
            while(*p >= '0' && *p <= '9')
                v[i] = v[i] * 10 + (*p++ - '0');
        }
        res = v[which];
        break;
    }
    return res;
}

long sysconf(int name) {
    long v = -1;
    switch(name) {
        case _SC_PAGESIZE:
            return 4096;
        case _SC_NPROCESSORS_CONF:
            v = cpu_counts(0);
            break;
        case _SC_NPROCESSORS_ONLN:
            v = cpu_counts(1);
            break;
    }
    if(v < 0) {
        if(name == _SC_NPROCESSORS_CONF || name == _SC_NPROCESSORS_ONLN)
            return 1;       // no /proc: at least the CPU this runs on
        errno = EINVAL;
    }
    return v;
}

/* Scatter/gather I/O (sys/uio.h) */
long readv(int fd, const struct iovec *iov, int iovcnt) {
    return syscall(SYS_READV, fd, (long) iov, iovcnt, 0, 0);
}

long writev(int fd, const struct iovec *iov, int iovcnt) {
    return syscall(SYS_WRITEV, fd, (long) iov, iovcnt, 0, 0);
}

long preadv(int fd, const struct iovec *iov, int iovcnt, long off) {
    return syscall(SYS_PREADV, fd, (long) iov, iovcnt, off, 0);
}

long pwritev(int fd, const struct iovec *iov, int iovcnt, long off) {
    return syscall(SYS_PWRITEV, fd, (long) iov, iovcnt, off, 0);
}

long pread(int fd, void *buf, long n, long off) {
    return syscall(SYS_PREAD64, fd, (long) buf, n, off, 0);
}

long pwrite(int fd, const void *buf, long n, long off) {
    return syscall(SYS_PWRITE64, fd, (long) buf, n, off, 0);
}

/* System identity and limits (sys/utsname.h, sys/resource.h) */
int uname(struct utsname *u) {
    return (int) syscall(SYS_UNAME, (long) u, 0, 0, 0, 0);
}

// The kernel has no users: the ids are in the badge of the program's subject,
// uid in the low half, gid in the high one (lib/musl/overlay does the same)
static uint64_t subject_ids() {
    h_subject_info_t info;
    return syscall(SYS_SUBJECT_INFO, H_INVALID, (long) &info, 0, 0, 0) < 0 ? (uint64_t) -1 : info.badge;
}

int getuid() {
    return (int) (uint32_t) subject_ids();
}

int geteuid() {
    return getuid();
}

int getgid() {
    return (int) (subject_ids() >> 32);
}

int getegid() {
    return getgid();
}

int getrlimit(int resource, struct rlimit *rl) {
    return (int) syscall(SYS_GETRLIMIT, resource, (long) rl, 0, 0, 0);
}

int setrlimit(int resource, const struct rlimit *rl) {
    return (int) syscall(SYS_SETRLIMIT, resource, (long) rl, 0, 0, 0);
}

int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *timeout) {
    return (int) syscall(SYS_SELECT, nfds, (long) rd, (long) wr, (long) ex, (long) timeout);
}

int pipe2(int fds[2], int flags) {
    return (int) syscall(SYS_PIPE2, (long) fds, flags, 0, 0, 0);
}

int dup3(int fd, int newfd, int flags) {
    return (int) syscall(SYS_DUP3, fd, newfd, flags, 0, 0);
}

long getrandom(void *buf, unsigned long len, unsigned int flags) {
    return syscall(SYS_GETRANDOM, (long) buf, (long) len, flags, 0, 0);
}

int getentropy(void *buf, unsigned long len) {
    if(len > 256) {
        errno = EIO;
        return -1;
    }
    unsigned char *p = buf;
    while(len) {
        long n = getrandom(p, len, 0);
        if(n < 0) {
            if(errno == EINTR)
                continue;
            return -1;
        }
        p += n;
        len -= n;
    }
    return 0;
}

// sysinfo, proclist, memmap of unistd.h: read from /proc by lib/libproctext
#include <proctext.h>
int sysinfo(sysinfo_t *info) {
    return proc_sysinfo(info);
}
int proclist(procinfo_t *list, int max) {
    return proc_list(list, max);
}
int memmap(memregion_t *list, int max) {
    return proc_memmap(list, max);
}
