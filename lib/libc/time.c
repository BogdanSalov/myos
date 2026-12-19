/*
 * Time functions of the C library (kernel/include/shared/time.h)
 */

#include <sched.h>
#include <time.h>
#include <system_calls.h>
#include <errno.h>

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
    // Clear any trailing bytes beyond the size reported by the kernel.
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

// Days since 1970-01-01 -> civil date (Howard Hinnant's algorithm)
struct tm *gmtime_r(const time_t *t, struct tm *out) {
    long s = (long) *t, days = s / 86400, rem = s % 86400;
    if(rem < 0) {
        rem += 86400;
        days--;
    }
    out->tm_hour = (int) (rem / 3600);
    out->tm_min = (int) (rem / 60 % 60);
    out->tm_sec = (int) (rem % 60);
    out->tm_wday = (int) ((days % 7 + 11) % 7);     // 1970-01-01 was a Thursday
    long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1;
    long m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    out->tm_year = (int) (y - 1900);
    out->tm_mon = (int) (m - 1);
    out->tm_mday = (int) d;
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    static const short before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    out->tm_yday = before[m - 1] + (int) d - 1 + (leap && m > 2);
    out->tm_isdst = 0;
    return out;
}

struct tm *gmtime(const time_t *t) {
    static struct tm tm;
    return gmtime_r(t, &tm);
}

time_t timegm(struct tm *tm) {
    long y = tm->tm_year + 1900L, m = tm->tm_mon + 1L;
    y += (m - 1) / 12;
    m = (m - 1) % 12 + 1;
    if(m <= 0) {
        m += 12;
        y--;
    }
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + tm->tm_mday - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097 + doe - 719468;
    return (time_t) (days * 86400 + tm->tm_hour * 3600L + tm->tm_min * 60L + tm->tm_sec);
}
