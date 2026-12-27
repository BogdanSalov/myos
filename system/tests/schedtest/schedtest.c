/*
 * Time and the CPUs: clocks and timers, the run queue of each CPU, affinity, balancing
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <myos.h>
#include "../common/test.h"

static volatile int alarms = 0;
static void on_alarm(int sig) {
    (void) sig;
    alarms++;
}

static void test_time(void) {
    static char info[4096];
    read_text("/proc/timer", info, sizeof(info));
    int precise = !strstr(info, "Clock source:    pit");
    int tickless = strstr(info, "one-shot") || strstr(info, "TSC-deadline");
    printf("clock: %s", strstr(info, "Clock source:    tsc") ? "tsc" : precise ? "hpet/pmtimer" : "pit");
    printf(", timer: %s\n", tickless ? "tickless" : "periodic");

    struct timespec res;
    check("clock_getres", clock_getres(CLOCK_MONOTONIC, &res) == 0 && res.tv_sec == 0 &&
          (!precise || res.tv_nsec <= 1000));
    long a = now_ns(CLOCK_MONOTONIC), b = now_ns(CLOCK_MONOTONIC);
    check("CLOCK_MONOTONIC goes forward", b >= a && a > 0);
    check("CLOCK_REALTIME and time()", time(NULL) > 1700000000L && now_ns(CLOCK_REALTIME) / 1000000000L >= time(NULL) - 1);
    check("bad clock refused", clock_gettime(99, &res) == -1 && errno == EINVAL);

    struct timespec req = {0, 2000000};
    a = now_ns(CLOCK_MONOTONIC);
    int r = nanosleep(&req, NULL);
    b = now_ns(CLOCK_MONOTONIC);
    printf("nanosleep(2 ms): %ld us\n", (b - a) / 1000);
    check("nanosleep 2 ms", r == 0 && b - a >= 2000000 && b - a < 6000000);
    // Shorter than a millisecond: only with a one-shot timer (best of 5)
    long best = 1000000000L;
    for(int i = 0; i < 5; i++) {
        a = now_ns(CLOCK_MONOTONIC);
        usleep(300);
        b = now_ns(CLOCK_MONOTONIC);
        if(b - a < best)
            best = b - a;
    }
    printf("usleep(300): %ld us\n", best / 1000);
    check("usleep 300 us", best >= 300000 && (!tickless || best < 900000));
    req.tv_nsec = 1000000000L;
    check("nanosleep with a bad time refused", nanosleep(&req, NULL) == -1 && errno == EINVAL);

    // CPU time: a busy loop counts, a sleep doesn't
    long c0 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    a = now_ns(CLOCK_MONOTONIC);
    spin_ms(100);
    b = now_ns(CLOCK_MONOTONIC);
    long c1 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    msleep(50);
    long c2 = now_ns(CLOCK_PROCESS_CPUTIME_ID);
    printf("CPU time: busy %ld ms -> %ld ms, sleep 50 ms -> %ld ms\n", (b - a) / 1000000, (c1 - c0) / 1000000,
           (c2 - c1) / 1000000);
    check("CLOCK_PROCESS_CPUTIME_ID", c1 - c0 >= (b - a) / 2 && c1 - c0 <= b - a + 1000000 && c2 - c1 < 10000000L);
    check("clock()", clock() > 0);

    // A periodic timer: SIGALRM every 10 ms
    signal(SIGALRM, on_alarm);
    alarms = 0;
    struct itimerval it = {{0, 10000}, {0, 10000}}, cur;
    a = now_ns(CLOCK_MONOTONIC);
    setitimer(ITIMER_REAL, &it, NULL);
    while(alarms < 5 && now_ns(CLOCK_MONOTONIC) - a < 1000000000L)
        msleep(1);
    b = now_ns(CLOCK_MONOTONIC);
    getitimer(ITIMER_REAL, &cur);
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_REAL, &off, NULL);
    printf("setitimer 10 ms: 5 signals in %ld ms\n", (b - a) / 1000000);
    check("setitimer periodic", alarms >= 5 && b - a >= 45000000L && b - a < 200000000L &&
          cur.it_interval.tv_usec == 10000);
    // A signal ends a sleep early: EINTR and the time left
    struct itimerval once = {{0, 0}, {0, 20000}};
    setitimer(ITIMER_REAL, &once, NULL);
    struct timespec longsleep = {2, 0}, rem = {0, 0};
    r = nanosleep(&longsleep, &rem);
    check("nanosleep interrupted: EINTR and the rest", r == -1 && errno == EINTR && rem.tv_sec >= 1);
    signal(SIGALRM, SIG_DFL);
    check("sched_yield", sched_yield() == 0);

    // CPU time of a child (getrusage RUSAGE_CHILDREN)
    struct rusage before, after;
    getrusage(RUSAGE_CHILDREN, &before);
    int status = 0;
    int pid = spawn(test_self, "busy 100", SPAWN_BACKGROUND);
    waitpid(pid, &status, 0);
    getrusage(RUSAGE_CHILDREN, &after);
    long u = (after.ru_utime.tv_sec - before.ru_utime.tv_sec) * 1000000L + (after.ru_utime.tv_usec - before.ru_utime.tv_usec);
    printf("child busy 100 ms: user %ld ms\n", u / 1000);
    check("getrusage RUSAGE_CHILDREN", u >= 40000);

    // Tickless: an idle second costs few timer interrupts
    read_text("/proc/timer", info, sizeof(info));
    long irq0 = number_after(info, "APIC id 0, ");
    long nmi0 = number_after(info, "Watchdog:        on, ");
    msleep(1000);
    read_text("/proc/timer", info, sizeof(info));
    long irq1 = number_after(info, "APIC id 0, ");
    long nmi1 = number_after(info, "Watchdog:        on, ");
    printf("timer interrupts in an idle second: %ld\n", irq1 - irq0);
    check("tickless when idle", !tickless || (irq1 - irq0 > 0 && irq1 - irq0 < 400));
    if(nmi0 >= 0)
        check("watchdog NMIs", nmi1 > nmi0);
    // Per-CPU data: the CPU that runs this program knows it is running it
    read_text("/proc/timer", info, sizeof(info));
    char running[64];
    snprintf(running, sizeof(running), "running %s", test_name);
    check("/proc/timer: CPUs, per-CPU current process", strstr(info, "CPUs:") &&
          strstr(info, running));
    read_text("/proc/interrupts", info, sizeof(info));
    check("/proc/interrupts", strstr(info, "timer") && strstr(info, "system calls"));
}

/*
 * The CPUs: every CPU the firmware lists was started,
 * /proc/cpuinfo has an entry for each, their TSCs are in step
 */
static void test_cpus(void) {
    static char info[16384];
    long conf = sysconf(_SC_NPROCESSORS_CONF), onln = sysconf(_SC_NPROCESSORS_ONLN);
    printf("CPUs: %ld listed, %ld running\n", conf, onln);
    check("sysconf: CPU counts", conf >= 1 && onln >= 1 && onln <= conf);
    check("every CPU started", onln == conf);
    check("sysconf(_SC_PAGESIZE)", sysconf(_SC_PAGESIZE) == 4096);
    read_text("/proc/cpuinfo", info, sizeof(info));
    long entries = 0;
    for(char *p = info; *p; p++)
        if((p == info || p[-1] == '\n') && strncmp(p, "processor:", 10) == 0)
            entries++;
    check("/proc/cpuinfo: one entry per CPU", entries == onln && strstr(info, "core id:"));
    read_text("/proc/timer", info, sizeof(info));
    check("TSCs of the CPUs in step", strstr(info, "CPUs in step") && !strstr(info, "NOT in step"));
}

static long core_of(char *cpuinfo, int cpu) {
    char key[32];
    snprintf(key, sizeof(key), "processor:      %d\n", cpu);
    for(char *p = cpuinfo; *p; p++)
        if(strncmp(p, key, strlen(key)) == 0)
            return number_after(p, "physical id:") * 1000 + number_after(p, "core id:");
    return -1;
}

/*
 * Several CPUs: busy programs run at the same time. Each child spins until it
 * used 300 ms of CPU; on one CPU that takes n * 300 ms, on n CPUs about 300.
 * With hyper-threading and enough cores, they get one physical core each
 */
static void test_cpus_parallel(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if(n < 2) {
        printf("one CPU: no parallel run\n");
        return;
    }
    if(n > 4)
        n = 4;
    int pids[4];
    long t0 = now_ns(CLOCK_MONOTONIC);
    for(int i = 0; i < n; i++) {
        pids[i] = fork();
        if(pids[i] == 0) {
            volatile unsigned long x = 1;
            int cpu = -1;
            long elapsed;
            while((elapsed = now_ns(CLOCK_PROCESS_CPUTIME_ID)) < 300000000L) {
                // Measure placement while the workloads still overlap.
                if(cpu < 0 && elapsed >= 150000000L)
                    cpu = sched_getcpu();
                for(int k = 0; k < 100000; k++)
                    x = x * 6364136223846793005UL + 1442695040888963407UL;
            }
            exit(cpu >= 0 ? cpu : sched_getcpu());
        }
    }
    int ok = 1, cpus[4];
    for(int i = 0; i < n; i++) {
        cpus[i] = fork_wait(pids[i]);
        ok &= cpus[i] >= 0;
    }
    long wall = (now_ns(CLOCK_MONOTONIC) - t0) / 1000000;
    printf("%ld busy programs, 300 ms of CPU each: %ld ms, on CPUs", n, wall);
    for(int i = 0; i < n; i++)
        printf(" %d", cpus[i]);
    printf("\n");
    check("busy programs run on several CPUs at once", ok && wall < n * 300 * 8 / 10);
    // Hyper-threading: as many physical cores as programs -> one program per core
    static char info[16384];
    read_text("/proc/cpuinfo", info, sizeof(info));
    if(!strstr(info, "core threads:   2"))
        return;
    int cores = 0;
    long seen[64];
    for(int c = 0; c < 64; c++) {
        long k = core_of(info, c);
        if(k < 0)
            continue;
        int dup = 0;
        for(int j = 0; j < cores; j++)
            dup |= seen[j] == k;
        if(!dup && cores < 64)
            seen[cores++] = k;
    }
    if(cores < n)
        return;
    int distinct = 1;
    for(int i = 0; i < n; i++)
        for(int j = i + 1; j < n; j++)
            distinct &= core_of(info, cpus[i]) != core_of(info, cpus[j]);
    check("hyper-threading: one busy program per physical core", distinct);
}

// Spins (no system calls but the clock) until this process used ms of CPU
static void spin_cpu_ms(long ms) {
    volatile unsigned long x = 1;
    while(now_ns(CLOCK_PROCESS_CPUTIME_ID) < ms * 1000000L)
        for(int k = 0; k < 100000; k++)
            x = x * 6364136223846793005UL + 1442695040888963407UL;
}

// Sum of a column of /proc/sched ("Pulled": 6, "Switches": 4...)
static long sched_column_sum(int col) {
    static char text[160 * CPU_SETSIZE];
    read_text("/proc/sched", text, sizeof(text));
    long sum = 0;
    char *p = strchr(text, '\n');
    while(p && p[1] >= '0' && p[1] <= '9') {
        char *q = p + 1;
        for(int c = 0; c < col; c++) {
            while(*q && *q != ' ' && *q != '\n')
                q++;
            while(*q == ' ')
                q++;
        }
        sum += strtol(q, NULL, 10);
        p = strchr(p + 1, '\n');
    }
    return sum;
}

/*
 * Run queues of each CPU, CPU affinity (sched_setaffinity), balancing, and the
 * device interrupts spread over the CPUs
 */
static void test_sched(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    cpu_set_t set, all;
    CPU_ZERO(&all);
    int r = sched_getaffinity(0, sizeof(all), &all);
    check("sched_getaffinity: every running CPU", r == 0 && CPU_COUNT(&all) == n && CPU_ISSET(0, &all));
    if(r < 0 || !CPU_COUNT(&all))
        return;
    int last = CPU_SETSIZE - 1;
    while(!CPU_ISSET(last, &all))
        last--;
    int cpu = sched_getcpu();
    check("sched_getcpu", cpu >= 0 && cpu < n);
    CPU_ZERO(&set);
    errno = 0;
    check("sched_setaffinity: an empty set is EINVAL", sched_setaffinity(0, sizeof(set), &set) < 0 && errno == EINVAL);
    int absent = 0;
    while(absent < CPU_SETSIZE && CPU_ISSET(absent, &all))
        absent++;
    if(absent < CPU_SETSIZE) {
        CPU_SET(absent, &set);
        errno = 0;
        check("sched_setaffinity: no running CPU in the set is EINVAL",
              sched_setaffinity(0, sizeof(set), &set) < 0 && errno == EINVAL);
    }
    errno = 0;
    check("sched_setaffinity: a bad pointer is EFAULT",
          sched_setaffinity(0, sizeof(set), (cpu_set_t *) 0xFFFF800000001000UL) < 0 && errno == EFAULT);
    errno = 0;
    check("sched_setaffinity: no such thread is ESRCH", sched_setaffinity(999999, sizeof(all), &all) < 0 && errno == ESRCH);
    errno = 0;
    check("sched_getaffinity: a short set is EINVAL", sched_getaffinity(0, 4, &set) < 0 && errno == EINVAL &&
          (last < 64 || (sched_getaffinity(0, 8, &set) < 0 && errno == EINVAL)));
    static char text[160 * CPU_SETSIZE];
    read_text("/proc/sched", text, sizeof(text));
    check("/proc/sched: a run queue per CPU", strstr(text, "Queued") && strstr(text, "Threads:"));
    if(n < 2) {
        printf("one CPU: no affinity or balancing tests\n");
        return;
    }

    // Pinned to some CPUs in turn, on both sides of the end of a 64-bit mask too:
    // the call returns on that CPU, and it stays there
    int pinned = 1;
    for(int k = 0; k <= last; k++) {
        if((k >= 8 && k != 63 && k != 64 && k != last) || !CPU_ISSET(k, &all))
            continue;
        CPU_ZERO(&set);
        CPU_SET(k, &set);
        int a = sched_setaffinity(0, sizeof(set), &set) == 0 ? sched_getcpu() : -1;
        spin_ms(15);
        msleep(5);
        int b = sched_getcpu();
        if(a != k || b != k) {
            printf("pinned to CPU %d: ran on %d, then %d\n", k, a, b);
            pinned = 0;
        }
    }
    check("sched_setaffinity: the thread runs on its CPU only", pinned);
    // A child inherits the mask (fork)
    CPU_ZERO(&set);
    CPU_SET(last, &set);
    sched_setaffinity(0, sizeof(set), &set);
    int pid = fork();
    if(pid == 0) {
        cpu_set_t mine;
        int ok = sched_getaffinity(0, sizeof(mine), &mine) == 0 && CPU_COUNT(&mine) == 1 && CPU_ISSET(last, &mine);
        spin_ms(20);
        exit(ok && sched_getcpu() == last ? 0 : 1);
    }
    check("fork keeps the CPU affinity", fork_wait(pid) == 0);
    sched_setaffinity(0, sizeof(all), &all);
    // Another process moved while it runs: its CPU sends it away at once
    int fds[2];
    pipe(fds);
    pid = fork();
    if(pid == 0) {
        close(fds[1]);
        char c;
        read(fds[0], &c, 1);    // the parent moved us meanwhile
        long t0 = now_ns(CLOCK_MONOTONIC);
        int moved = 0;
        while(now_ns(CLOCK_MONOTONIC) - t0 < 2000000000L && !moved)
            for(volatile int k = 0; k < 100000; k++)
                moved = sched_getcpu() == last;
        spin_ms(30);
        exit(sched_getcpu() == last ? 0 : 1);
    }
    close(fds[0]);
    CPU_ZERO(&set);
    CPU_SET(last, &set);
    int setr = sched_setaffinity(pid, sizeof(set), &set);
    cpu_set_t got;
    int getr = sched_getaffinity(pid, sizeof(got), &got);
    write(fds[1], "x", 1);
    close(fds[1]);
    check("sched_setaffinity of another process", setr == 0 && getr == 0 && CPU_COUNT(&got) == 1 &&
          CPU_ISSET(last, &got) && fork_wait(pid) == 0);

    // Balancing: 2n busy programs all start in the queue of CPU 0 (the mask they
    // inherit), then allow every CPU without moving. The other CPUs must take
    // them from that queue: about 2 * 200 ms instead of 2n * 200 ms
    long pulled0 = sched_column_sum(6);
    int m = (int) (2 * (n > 4 ? 4 : n));
    int pids[8];
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    sched_setaffinity(0, sizeof(set), &set);
    long t0 = now_ns(CLOCK_MONOTONIC);
    for(int i = 0; i < m; i++) {
        pids[i] = fork();
        if(pids[i] == 0) {
            sched_setaffinity(0, sizeof(all), &all);
            spin_cpu_ms(200);
            exit(0);
        }
    }
    sched_setaffinity(0, sizeof(all), &all);
    int ok = 1;
    for(int i = 0; i < m; i++)
        ok &= fork_wait(pids[i]) == 0;
    long wall = (now_ns(CLOCK_MONOTONIC) - t0) / 1000000;
    long pulled = sched_column_sum(6) - pulled0;
    printf("%d busy programs queued on CPU 0, 200 ms each: %ld ms, %ld taken by other CPUs\n", m, wall, pulled);
    check("idle CPUs take work from a busy queue", ok && pulled >= m / 2 && wall < m * 200 * 3 / 4);

    // Device interrupts: not all on CPU 0 any more ("To" column of /proc/interrupts)
    read_text("/proc/interrupts", text, sizeof(text));
    check("/proc/interrupts: a column per CPU", strstr(text, "CPU1") != NULL);
    cpu_set_t destinations;
    CPU_ZERO(&destinations);
    int devices = 0;
    for(char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
        if(strncmp(p, "0x", 2) != 0)
            continue;
        // vector, total, one count per CPU, then "To"
        char *q = p;
        for(int col = 0; col < 2 + n; col++) {
            while(*q && *q != ' ' && *q != '\n')
                q++;
            while(*q == ' ')
                q++;
        }
        if(*q >= '0' && *q <= '9') {
            devices++;
            long to = strtol(q, NULL, 10);
            if(to >= 0 && to < CPU_SETSIZE)
                CPU_SET((size_t) to, &destinations);
        }
    }
    int dests = CPU_COUNT(&destinations);
    printf("device interrupts: %d, sent to %d CPUs\n", devices, dests);
    check("device interrupts spread over the CPUs", devices < 2 || dests >= 2);
}

static int mode_busy(int argc, char **argv) {
    spin_ms(argc > 2 ? atol(argv[2]) : 0);
    return 0;
}

const test_group_t test_groups[] = {
    { "time", test_time, 0 },
    { "cpus", test_cpus, 0 },
    { "parallel", test_cpus_parallel, 0 },
    { "sched", test_sched, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { "busy", mode_busy },
    { 0 }
};
