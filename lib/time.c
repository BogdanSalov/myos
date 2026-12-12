/*
 * Time functions of the C library (include/lib/time.h)
 */

#include <lib/sched.h>
#include <lib/time.h>
#include <lib/system_calls.h>
#include <lib/errno.h>

int clock_gettime(clockid_t clock, struct timespec *ts) {
    return (int) syscall(SYS_CLOCK_GETTIME, clock, (long) ts, 0, 0, 0);
}

int clock_getres(clockid_t clock, struct timespec *ts) {
    return (int) syscall(SYS_CLOCK_GETRES, clock, (long) ts, 0, 0, 0);
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
    return (int) syscall(SYS_NANOSLEEP, (long) req, (long) rem, 0, 0, 0);
}

int usleep(unsigned long us) {
    struct timespec ts = { (time_t) (us / 1000000), (long) (us % 1000000) * 1000 };
    return nanosleep(&ts, NULL);
}

int gettimeofday(struct timeval *tv, void *tz) {
    (void) tz;
    struct timespec ts;
    if(clock_gettime(CLOCK_REALTIME, &ts) < 0)
        return -1;
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
    return 0;
}

time_t time(time_t *t) {
    struct timespec ts;
    if(clock_gettime(CLOCK_REALTIME, &ts) < 0)
        return (time_t) -1;
    if(t)
        *t = ts.tv_sec;
    return ts.tv_sec;
}

clock_t clock() {
    struct timespec ts;
    if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) < 0)
        return (clock_t) -1;
    return ts.tv_sec * CLOCKS_PER_SEC + ts.tv_nsec / (1000000000L / CLOCKS_PER_SEC);
}

int setitimer(int which, const struct itimerval *value, struct itimerval *old) {
    return (int) syscall(SYS_SETITIMER, which, (long) value, (long) old, 0, 0);
}

int getitimer(int which, struct itimerval *value) {
    return (int) syscall(SYS_GETITIMER, which, (long) value, 0, 0, 0);
}

int getrusage(int who, struct rusage *usage) {
    return (int) syscall(SYS_GETRUSAGE, who, (long) usage, 0, 0, 0);
}

int sched_yield() {
    return (int) syscall(SYS_SCHED_YIELD, 0, 0, 0, 0, 0);
}

int __cpu_count(const cpu_set_t *s) {
    int n = 0;
    for(int i = 0; i < CPU_SETSIZE / 64; i++)
        for(unsigned long b = s->bits[i]; b; b &= b - 1)
            n++;
    return n;
}

int sched_setaffinity(int pid, size_t size, const cpu_set_t *set) {
    return (int) syscall(SYS_SCHED_SETAFFINITY, pid, (long) size, (long) set, 0, 0);
}

int sched_getaffinity(int pid, size_t size, cpu_set_t *set) {
    // The kernel writes its 8 bytes: the rest of the set is empty (like glibc)
    long n = syscall(SYS_SCHED_GETAFFINITY, pid, (long) (size & ~7UL), (long) set, 0, 0);
    if(n < 0)
        return -1;
    for(size_t i = (size_t) n; i < size; i++)
        ((unsigned char *) set)[i] = 0;
    return 0;
}

int getcpu(unsigned *cpu, unsigned *node) {
    return (int) syscall(SYS_GETCPU, (long) cpu, (long) node, 0, 0, 0);
}

int sched_getcpu() {
    unsigned c;
    return getcpu(&c, NULL) < 0 ? -1 : (int) c;
}

double difftime(time_t end, time_t start) {
    return (double) (end - start);
}
