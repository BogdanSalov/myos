#ifndef TIME_H
#define TIME_H

#include <types.h>

/*
 * Time for the programs (shared by the kernel, kernel/arch/x86_64/syscall.c, and the C library,
 * lib/time.c). The clocks have nanosecond resolution when the kernel has a TSC
 * or an HPET clock source (/proc/timer tells)
 */
#define CLOCK_REALTIME              0   // since 1970 (the date of the RTC at boot)
#define CLOCK_MONOTONIC             1   // since boot, never goes back
#define CLOCK_PROCESS_CPUTIME_ID    2   // CPU time of the program
#define CLOCK_THREAD_CPUTIME_ID     3   // the same (one thread per program)
#define CLOCK_MONOTONIC_RAW         4
#define CLOCK_REALTIME_COARSE       5   // = CLOCK_REALTIME
#define CLOCK_MONOTONIC_COARSE      6   // = CLOCK_MONOTONIC
#define CLOCK_BOOTTIME              7
#define CLOCK_TAI                   11  // = CLOCK_REALTIME (no leap seconds kept)

#define TIMER_ABSTIME   1               // clock_nanosleep: req is a time of the clock

#define ITIMER_REAL     0               // setitimer: SIGALRM

#define RUSAGE_SELF     0
#define RUSAGE_CHILDREN (-1)            // the children it waited for (waitpid)

#define CLOCKS_PER_SEC  1000000L

typedef long time_t;
typedef long clock_t;
typedef int clockid_t;

struct timespec {
    time_t tv_sec;
    long tv_nsec;
};

struct timeval {
    time_t tv_sec;
    long tv_usec;
};

struct itimerval {
    struct timeval it_interval;     // then every it_interval (0: once)
    struct timeval it_value;        // first SIGALRM after it_value (0: off)
};

// times(): CPU time in clock ticks (sysconf(_SC_CLK_TCK) = 100 a second)
struct tms {
    clock_t tms_utime;
    clock_t tms_stime;
    clock_t tms_cutime;
    clock_t tms_cstime;
};

struct rusage {
    struct timeval ru_utime;        // in the program
    struct timeval ru_stime;        // in the kernel for it
    long reserved[14];
};

// Broken-down time (UTC: there are no time zones)
struct tm {
    int tm_sec, tm_min, tm_hour;
    int tm_mday, tm_mon, tm_year;   // month 0-11, year - 1900
    int tm_wday, tm_yday, tm_isdst;
};

#ifndef __MYOS_KERNEL__
struct tm *gmtime_r(const time_t *t, struct tm *out);
struct tm *gmtime(const time_t *t);
time_t timegm(struct tm *tm);
int clock_gettime(clockid_t clock, struct timespec *ts);
int clock_getres(clockid_t clock, struct timespec *ts);
int nanosleep(const struct timespec *req, struct timespec *rem);    // -1 EINTR: rem is what is left
int clock_nanosleep(clockid_t clock, int flags, const struct timespec *req, struct timespec *rem);  // error number
int gettimeofday(struct timeval *tv, void *tz);
time_t time(time_t *t);
clock_t clock();                    // CPU time in CLOCKS_PER_SEC
int setitimer(int which, const struct itimerval *value, struct itimerval *old);
int getitimer(int which, struct itimerval *value);
int getrusage(int who, struct rusage *usage);
int usleep(unsigned long us);
int sched_yield();
double difftime(time_t end, time_t start);
#endif

#endif
