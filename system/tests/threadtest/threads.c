/*
 * pthread and clone on one or more CPUs
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/random.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <pthread.h>
#include <sched.h>
#include <sys/wait.h>
#include <myos.h>
#include <system_calls.h>
#include "../common/test.h"

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------------- */

static __thread int tls_value = 5;
static volatile int start_flag;

static void *basic_thread(void *arg) {
    long *out = arg;
    out[0] = gettid();
    out[1] = getpid();
    out[2] = tls_value;         // the initial value, not main's
    tls_value = 99;
    errno = 77;
    out[3] = (long) pthread_self();
    return (void *) 1234;
}

static void test_basic(void) {
    long info[4] = {0, 0, 0, 0};
    pthread_t t;
    tls_value = 11;
    errno = 0;
    void *ret = NULL;
    int r = pthread_create(&t, NULL, basic_thread, info);
    check("pthread_create", r == 0);
    if(r)
        return;
    check("pthread_join returns the result", pthread_join(t, &ret) == 0 && ret == (void *) 1234);
    check("thread: own tid, same pid", info[0] > 0 && info[0] != getpid() && info[1] == getpid());
    check("thread: own TLS (__thread, errno)", info[2] == 5 && tls_value == 11 && errno == 0);
    check("pthread_self in the thread", info[3] == (long) t && pthread_self() != t);
}

/* ------------------------------------------------------------------------- */

#define NT 8
#define ADDS 20000
static pthread_mutex_t count_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile long counter;

static void *adder(void *arg) {
    (void) arg;
    while(!start_flag)
        ;
    for(int i = 0; i < ADDS; i++) {
        pthread_mutex_lock(&count_lock);
        long v = counter;
        counter = v + 1;            // not atomic: only the mutex keeps it right
        pthread_mutex_unlock(&count_lock);
    }
    return NULL;
}

static void test_mutex(void) {
    pthread_t t[NT];
    counter = 0;
    start_flag = 0;
    int ok = 1;
    for(int i = 0; i < NT; i++)
        ok &= pthread_create(&t[i], NULL, adder, NULL) == 0;
    start_flag = 1;
    for(int i = 0; i < NT; i++)
        ok &= pthread_join(t[i], NULL) == 0;
    check("8 threads x 20000 increments under a mutex", ok && counter == (long) NT * ADDS);

    pthread_mutexattr_t a;
    pthread_mutex_t m;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m, &a);
    ok = pthread_mutex_lock(&m) == 0 && pthread_mutex_lock(&m) == 0 && pthread_mutex_trylock(&m) == 0;
    ok &= pthread_mutex_unlock(&m) == 0 && pthread_mutex_unlock(&m) == 0 && pthread_mutex_unlock(&m) == 0;
    ok &= pthread_mutex_unlock(&m) == EPERM;
    check("recursive mutex", ok);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&m, &a);
    check("error checking mutex", pthread_mutex_lock(&m) == 0 && pthread_mutex_lock(&m) == EDEADLK &&
          pthread_mutex_unlock(&m) == 0 && pthread_mutex_unlock(&m) == EPERM);
    pthread_mutex_t n = PTHREAD_MUTEX_INITIALIZER;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 50000000;
    if(ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec++;
    }
    long t0 = now_ms();
    pthread_mutex_lock(&n);
    check("trylock of a taken mutex: EBUSY", pthread_mutex_trylock(&n) == EBUSY);
    int r = pthread_mutex_timedlock(&n, &ts);
    long dt = now_ms() - t0;
    check("mutex timedlock times out", r == ETIMEDOUT && dt >= 40 && dt < 1000);
}

/* ------------------------------------------------------------------------- */

#define QSIZE 16
#define ITEMS 2000
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t q_not_full = PTHREAD_COND_INITIALIZER;
static int queue[QSIZE], q_head, q_count;
static long consumed_sum;

static void *producer(void *arg) {
    long base = (long) arg;
    for(int i = 1; i <= ITEMS; i++) {
        pthread_mutex_lock(&q_lock);
        while(q_count == QSIZE)
            pthread_cond_wait(&q_not_full, &q_lock);
        queue[(q_head + q_count++) % QSIZE] = (int) (base + i);
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_lock);
    }
    return NULL;
}

static void *consumer(void *arg) {
    long n = (long) arg, sum = 0;
    for(long i = 0; i < n; i++) {
        pthread_mutex_lock(&q_lock);
        while(q_count == 0)
            pthread_cond_wait(&q_not_empty, &q_lock);
        sum += queue[q_head];
        q_head = (q_head + 1) % QSIZE;
        q_count--;
        pthread_cond_signal(&q_not_full);
        pthread_mutex_unlock(&q_lock);
    }
    pthread_mutex_lock(&q_lock);
    consumed_sum += sum;
    pthread_mutex_unlock(&q_lock);
    return NULL;
}

static void test_cond(void) {
    pthread_t p[2], c[2];
    consumed_sum = 0;
    q_head = q_count = 0;
    int ok = 1;
    for(int i = 0; i < 2; i++)
        ok &= pthread_create(&c[i], NULL, consumer, (void *) (long) ITEMS) == 0;
    for(int i = 0; i < 2; i++)
        ok &= pthread_create(&p[i], NULL, producer, (void *) (long) (i * 100000)) == 0;
    for(int i = 0; i < 2; i++)
        ok &= pthread_join(p[i], NULL) == 0 && pthread_join(c[i], NULL) == 0;
    long want = 2L * ITEMS * (ITEMS + 1) / 2 + 100000L * ITEMS;
    check("condition variables: 2 producers, 2 consumers", ok && consumed_sum == want);

    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 30000000;
    if(ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec++;
    }
    long t0 = now_ms();
    pthread_mutex_lock(&m);
    int r = pthread_cond_timedwait(&cv, &m, &ts);
    int relocked = pthread_mutex_trylock(&m) == EBUSY;
    pthread_mutex_unlock(&m);
    long dt = now_ms() - t0;
    check("cond timedwait: ETIMEDOUT, mutex held again", r == ETIMEDOUT && relocked && dt >= 20 && dt < 1000);
}

/* ------------------------------------------------------------------------- */

static pthread_once_t once = PTHREAD_ONCE_INIT;
static volatile int once_runs;
static pthread_key_t key;
static volatile int dtor_calls;
static volatile long dtor_sum;
static pthread_barrier_t barrier;
static volatile int phase_done[3];
static volatile int barrier_bad;

static void once_fn(void) {
    __atomic_add_fetch(&once_runs, 1, __ATOMIC_SEQ_CST);
    msleep(20);     // the others must wait for it
}

static void dtor(void *v) {
    __atomic_add_fetch(&dtor_calls, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&dtor_sum, (long) v, __ATOMIC_SEQ_CST);
}

static void *misc_thread(void *arg) {
    long id = (long) arg;
    pthread_once(&once, once_fn);
    int once_ok = once_runs == 1;
    pthread_setspecific(key, (void *) (id + 1));
    sched_yield();
    int key_ok = pthread_getspecific(key) == (void *) (id + 1);
    for(int ph = 0; ph < 3; ph++) {
        __atomic_add_fetch(&phase_done[ph], 1, __ATOMIC_SEQ_CST);
        pthread_barrier_wait(&barrier);
        if(phase_done[ph] != 4)
            barrier_bad = 1;        // somebody passed before all arrived
    }
    return (void *) (long) (once_ok && key_ok);
}

static void test_once_keys_barrier(void) {
    once_runs = 0;
    dtor_calls = 0;
    dtor_sum = 0;
    barrier_bad = 0;
    pthread_key_create(&key, dtor);
    pthread_barrier_init(&barrier, NULL, 4);
    pthread_t t[4];
    int ok = 1;
    for(int i = 0; i < 4; i++)
        ok &= pthread_create(&t[i], NULL, misc_thread, (void *) (long) i) == 0;
    for(int i = 0; i < 4; i++) {
        void *r = NULL;
        ok &= pthread_join(t[i], &r) == 0 && r == (void *) 1;
    }
    check("pthread_once runs once, the others wait; keys per thread", ok && once_runs == 1);
    check("key destructors at thread exit", dtor_calls == 4 && dtor_sum == 1 + 2 + 3 + 4);
    check("barrier: 3 phases x 4 threads", !barrier_bad);
    pthread_key_delete(key);
}

/* ------------------------------------------------------------------------- */

static volatile int detached_done;

static void *detached_thread(void *arg) {
    (void) arg;
    __atomic_add_fetch(&detached_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *exiting_thread(void *arg) {
    pthread_exit(arg);
}

static void test_lifetimes(void) {
    // Detached threads free their own stack
    detached_done = 0;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int ok = 1;
    for(int i = 0; i < 20; i++) {
        pthread_t t;
        ok &= pthread_create(&t, &a, detached_thread, NULL) == 0;
    }
    for(int i = 0; i < 20; i++) {
        pthread_t t;
        if(pthread_create(&t, NULL, detached_thread, NULL) != 0 || pthread_detach(t) != 0)
            ok = 0;
    }
    long t0 = now_ms();
    while(detached_done < 40 && now_ms() - t0 < 3000)
        msleep(5);
    check("40 detached threads ran and ended", ok && detached_done == 40);

    void *r = NULL;
    pthread_t t;
    check("pthread_exit value reaches pthread_join",
          pthread_create(&t, NULL, exiting_thread, (void *) 77) == 0 && pthread_join(t, &r) == 0 && r == (void *) 77);

    // Many threads one after the other: the kernel frees the ones that ended
    ok = 1;
    for(int i = 0; i < 300 && ok; i++) {
        ok &= pthread_create(&t, NULL, exiting_thread, (void *) (long) i) == 0;
        ok &= pthread_join(t, &r) == 0 && r == (void *) (long) i;
    }
    check("300 threads created and joined one after another", ok);

    // Stacks: an attribute size, and a thread using most of it
    pthread_attr_init(&a);
    size_t sz = 0;
    check("stack size attribute", pthread_attr_setstacksize(&a, 1024 * 1024) == 0 &&
          pthread_attr_getstacksize(&a, &sz) == 0 && sz == 1024 * 1024 &&
          pthread_attr_setstacksize(&a, 100) == EINVAL);
}

/* ------------------------------------------------------------------------- */

// Aligned: QEMU without KVM runs a loop that crosses a page several times slower.
// Not inlined: the calibration must time the code the threads run
__attribute__((noinline, aligned(256)))
static void *spin_work(void *arg) {
    long loops = (long) arg;
    volatile unsigned long x = 1;
    while(!start_flag)
        ;
    for(long i = 0; i < loops; i++)
        x = x * 6364136223846793005UL + 1442695040888963407UL;
    return NULL;
}

static void test_parallel(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if(n < 2) {
        printf("one CPU: threads don't run in parallel\n");
        return;
    }
    if(n > 4)
        n = 4;
    // Calibrate: one thread's work of about 150 ms
    long loops = 1000000, ms = 0;
    while(1) {
        start_flag = 1;
        long t0 = now_ms();
        spin_work((void *) loops);
        ms = now_ms() - t0;
        if(ms >= 60 || loops > (1L << 34))
            break;
        loops *= 2;
    }
    loops = loops * 150 / (ms ? ms : 1);
    start_flag = 0;
    pthread_t t[4];
    int ok = 1;
    for(int i = 0; i < n; i++)
        ok &= pthread_create(&t[i], NULL, spin_work, (void *) loops) == 0;
    long t0 = now_ms();
    start_flag = 1;
    for(int i = 0; i < n; i++)
        ok &= pthread_join(t[i], NULL) == 0;
    long wall = now_ms() - t0;
    printf("%ld threads, ~150 ms of work each: %ld ms\n", n, wall);
    check("threads of one program run on several CPUs at once", ok && wall < n * 150 * 8 / 10);
}

/* ------------------------------------------------------------------------- */

static volatile int sig_tid;

static void on_usr1(int sig) {
    (void) sig;
    sig_tid = gettid();
}

static volatile int waiter_ready;

static void *sig_waiter(void *arg) {
    *(int *) arg = gettid();
    waiter_ready = 1;
    long t0 = now_ms();
    while(sig_tid == 0 && now_ms() - t0 < 2000)
        msleep(5);
    return NULL;
}

static void test_signals_threads(void) {
    signal(SIGUSR1, on_usr1);
    sig_tid = 0;
    waiter_ready = 0;
    pthread_t t;
    int tid = 0;
    int ok = pthread_create(&t, NULL, sig_waiter, &tid) == 0;
    while(!waiter_ready)
        sched_yield();
    ok &= pthread_kill(t, SIGUSR1) == 0;
    pthread_join(t, NULL);
    check("pthread_kill: the handler runs in that thread", ok && sig_tid == tid);
    signal(SIGUSR1, SIG_DFL);
    check("tgkill of a wrong thread: ESRCH",
          syscall(SYS_TGKILL, getpid(), 999999, SIGUSR1, 0, 0) == -1 && errno == ESRCH);
}

/* ------------------------------------------------------------------------- */

// For the processes below (fork, then threads in the child)
static int pipe_fd[2];

static void *exit_in_thread(void *arg) {
    msleep(30);
    exit((int) (long) arg);     // the whole program: main sleeps meanwhile
    return NULL;
}

static void *sleeper(void *arg) {
    (void) arg;
    while(1)
        msleep(1000);
    return NULL;
}

static void *late_writer(void *arg) {
    (void) arg;
    msleep(50);
    write(pipe_fd[1], "late", 4);
    return NULL;
}

static char *exec_self;
static volatile int hold_flag;

static void *holder(void *arg) {
    (void) arg;
    while(!hold_flag)
        msleep(5);
    return NULL;
}

static void *exec_thread(void *arg) {
    char pid[16];
    snprintf(pid, sizeof(pid), "%d", (int) (long) arg);
    char *argv[] = {exec_self, "execpid", pid, NULL};
    msleep(20);
    execve(exec_self, argv, environ);
    exit(99);
    return NULL;
}

static volatile int *shared_page;

static void *page_writer(void *arg) {
    (void) arg;
    while(1)
        shared_page[0]++;       // no system call: only a fault stops it
    return NULL;
}

/*
 * Address space changes while the other threads of the program run on other
 * CPUs. Each part runs in a child of its own and returns 0 if all went well
 */
#define MM_PAGES 16
static volatile int *mm_page;
static volatile int mm_stop, mm_phase, mm_acks, mm_failed;
static __thread sigjmp_buf mm_env;

static void mm_fault(int sig) {
    (void) sig;
    siglongjmp(mm_env, 1);
}

// Reads or writes a word of page p: 0 if that faults
static int mm_touch(int p, int write) {
    if(sigsetjmp(mm_env, 1))
        return 0;
    if(write)
        mm_page[p * 1024] = 7;
    else
        (void) mm_page[p * 1024];
    return 1;
}

static void mm_pin(int tid, int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(tid, sizeof(set), &set);
}

// Owns one word of every page: only this thread changes it. Also through a
// system call: a page shared by fork meanwhile is no reason for EFAULT
static void *mm_owner(void *arg) {
    int id = (int) (long) arg, mine = 0;
    while(!mm_stop) {
        mine++;
        for(int p = 0; p < MM_PAGES; p++) {
            volatile int *w = &mm_page[p * 1024 + id * 16];
            if(*w != mine - 1)
                mm_failed = 1;
            *w = mine;
            if(getrandom((void *) (w + 1), 4, 0) != 4)
                mm_failed = 1;
        }
    }
    return NULL;
}

static int mm_fork(void) {
    pthread_t t[3];
    size_t size = 8 << 20;      // the longer fork walks, the more can go wrong
    mm_page = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for(size_t i = 0; i < size / 4; i += 1024)
        mm_page[i] = 0;
    for(int i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, mm_owner, (void *) (long) i);
    for(long end = now_ms() + 1500; now_ms() < end; ) {
        int pid = fork();
        if(pid == 0)
            _exit(0);
        fork_wait(pid);
    }
    mm_stop = 1;
    for(int i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    return mm_failed;
}

// Odd phases: loads the pages into the TLB. Even: they are unmapped, must fault
static void *mm_reader(void *arg) {
    mm_pin(0, (int) (long) arg);
    for(int seen = 0; ; ) {
        while(mm_phase == seen)
            if(mm_stop)
                return NULL;
            else
                sched_yield();
        seen = mm_phase;
        for(int p = 0; p < MM_PAGES; p++)
            if(mm_touch(p, 0) != (seen & 1))
                mm_failed = 1;
        __atomic_add_fetch(&mm_acks, 1, __ATOMIC_SEQ_CST);
    }
}

// Moves the unmapping thread between the CPUs of the readers
static void *mm_mover(void *arg) {
    (void) arg;
    mm_pin(0, 2);
    for(int i = 0; !mm_stop; i++) {
        mm_pin(getpid(), i & 1);
        for(volatile int n = 0; n < 20000; n++)
            ;
    }
    return NULL;
}

static void mm_next_phase(void) {
    mm_acks = 0;
    mm_phase++;
    while(mm_acks < 2)
        sched_yield();
}

static int mm_unmap(void) {
    pthread_t t[3];
    size_t size = 30 << 20;     // mostly holes: a long walk between two flushes
    for(long i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, i < 2 ? mm_reader : mm_mover, (void *) i);
    for(long end = now_ms() + 1500; now_ms() < end; ) {
        mm_page = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for(int p = 0; p < MM_PAGES; p++)
            mm_page[p * 1024] = 1;
        for(size_t i = 2 << 20; i < size; i += 2 << 20)
            mm_page[i / 4] = 1;
        mm_next_phase();
        munmap((void *) mm_page, size);
        mm_next_phase();
    }
    mm_stop = 1;
    for(int i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    return mm_failed;
}

#define COW_PAGES 256
static void *mm_cow_writer(void *arg) {
    (void) arg;
    for(int seen = 0; ; ) {
        while(mm_phase == seen)
            if(mm_stop)
                return NULL;
        seen = mm_phase;
        for(int p = 0; p < 2 * COW_PAGES; p++)
            mm_touch(p % COW_PAGES, 1);
        mm_acks = seen;
    }
}

static int mm_cow(void) {
    pthread_t t;
    pthread_create(&t, NULL, mm_cow_writer, NULL);
    for(long end = now_ms() + 1500, n = 0; now_ms() < end; n++) {
        mm_page = mmap(NULL, COW_PAGES * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for(int p = 0; p < COW_PAGES; p++)
            mm_page[p * 1024] = 1;
        int fds[2];
        char c;
        pipe(fds);
        int pid = fork();       // the child keeps the pages shared
        if(pid == 0) {
            close(fds[1]);
            read(fds[0], &c, 1);
            _exit(0);
        }
        mm_phase++;
        for(volatile int i = 0; i < n % 40 * 500; i++)
            ;
        munmap((void *) mm_page, COW_PAGES * 4096);
        while(mm_acks != mm_phase)
            sched_yield();
        for(int p = 0; p < COW_PAGES; p++)
            mm_failed |= mm_touch(p, 0);
        close(fds[0]);
        close(fds[1]);
        fork_wait(pid);
    }
    mm_stop = 1;
    pthread_join(t, NULL);
    return mm_failed;
}

// Unmaps and maps again the buffer that the system calls of the other thread use
static void *mm_remapper(void *arg) {
    for(int round = 0; !mm_stop; round++) {
        munmap(arg, 8 * 4096);
        if(mmap(arg, 8 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
            mm_failed = 1;
        for(volatile int i = 0; i < round % 40 * 2000; i++)
            ;
    }
    return NULL;
}

static int mm_syscalls(void) {
    size_t n = 8 * 4096;
    char *buf = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int zero = open("/dev/zero", O_RDONLY), p[2], s[2];
    int file = open("/tmp/mm-syscalls", O_RDWR | O_CREAT | O_TRUNC, 0600);
    pipe2(p, O_NONBLOCK);
    socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, s);
    pthread_t t;
    pthread_create(&t, NULL, mm_remapper, buf);
    for(long end = now_ms() + 1500, i = 0; now_ms() < end; i++) {
        long r[] = {
            read(zero, buf, n), pwrite(file, buf, n, 0), pread(file, buf, n, 0),
            write(p[1], buf, n), read(p[0], buf, n), send(s[0], buf, n, 0), recv(s[1], buf, n, 0),
            poll((struct pollfd *) (buf + i % 8 * 4096), 4, 0),
        };
        // The data, or an error: any but a hang or a panic of the kernel
        for(unsigned k = 0; k < sizeof(r) / sizeof(r[0]); k++)
            mm_failed |= r[k] < -1 || r[k] > (long) n;
    }
    mm_stop = 1;
    pthread_join(t, NULL);
    unlink("/tmp/mm-syscalls");
    return mm_failed;
}

static int mm_child(int (*part)()) {
    int pid = fork();
    if(pid == 0) {
        signal(SIGSEGV, mm_fault);
        exit(part());
    }
    return fork_wait(pid);
}

static void test_mm_races(void) {
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if(cpus < 2)
        return;
    check("fork while other threads write: no write is lost, no EFAULT", mm_child(mm_fork) == 0);
    check("munmap during copy-on-write faults: no page comes back", mm_child(mm_cow) == 0);
    check("munmap of the buffer of a system call that runs: at most EFAULT", mm_child(mm_syscalls) == 0);
    if(cpus > 2)
        check("munmap by a thread that changes CPUs: no stale TLB entry", mm_child(mm_unmap) == 0);
}

static void test_processes(void) {
    // exit() in one thread ends every thread
    int pid = fork();
    if(pid == 0) {
        pthread_t t;
        pthread_create(&t, NULL, exit_in_thread, (void *) 7);
        pthread_create(&t, NULL, sleeper, NULL);
        while(1)
            msleep(1000);
    }
    check("exit() in a thread ends the whole program", fork_wait(pid) == 7);

    // kill ends every thread (some sleeping, some running)
    pid = fork();
    if(pid == 0) {
        pthread_t t;
        pthread_create(&t, NULL, sleeper, NULL);
        start_flag = 1;
        pthread_create(&t, NULL, spin_work, (void *) (1L << 40));
        pthread_create(&t, NULL, sleeper, NULL);
        while(1)
            msleep(1000);
    }
    msleep(100);
    kill(pid, SIGKILL);
    int st = fork_wait(pid);
    check("SIGKILL ends a program with running and sleeping threads", st == -1000 - SIGKILL);

    // The main thread can end first: the program lives on with the others
    pipe(pipe_fd);
    pid = fork();
    if(pid == 0) {
        pthread_t t;
        pthread_create(&t, NULL, late_writer, NULL);
        pthread_exit(NULL);
    }
    char buf[8] = {0};
    int n = read(pipe_fd[0], buf, 4);
    st = fork_wait(pid);
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    check("pthread_exit in main: the other thread goes on, then the program ends",
          n == 4 && strcmp(buf, "late") == 0 && st == 0);

    // execve in a thread: the other threads go, the pid stays
    exec_self = test_self;
    pid = fork();
    if(pid == 0) {
        pthread_t t;
        pthread_create(&t, NULL, sleeper, NULL);
        pthread_create(&t, NULL, exec_thread, (void *) (long) getpid());
        while(1)
            msleep(1000);
    }
    check("execve in a thread: one thread, same pid", fork_wait(pid) == 0);

    // fork in a threaded program: the child has the calling thread only
    pthread_t t;
    hold_flag = 0;
    pthread_create(&t, NULL, holder, NULL);
    pid = fork();
    if(pid == 0) {
        char *p = malloc(1000);
        exit(p != NULL && gettid() == getpid() ? 5 : 6);
    }
    check("fork from a threaded program", fork_wait(pid) == 5);
    hold_flag = 1;
    pthread_join(t, NULL);

    // TLB shootdown: a thread writes a page on another CPU without system
    // calls; after mprotect(PROT_READ) its next write must fault (SIGSEGV)
    // instead of going on through a stale TLB entry
    if(sysconf(_SC_NPROCESSORS_ONLN) > 1) {
        pid = fork();
        if(pid == 0) {
            shared_page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            shared_page[0] = 0;
            pthread_create(&t, NULL, page_writer, NULL);
            while(shared_page[0] < 1000000)
                ;
            mprotect((void *) shared_page, 4096, PROT_READ);
            msleep(500);
            exit(3);        // the writer didn't fault
        }
        st = fork_wait(pid);
        check("mprotect reaches a thread running on another CPU (TLB shootdown)",
              st == -1000 - SIGSEGV);
    }
}

/* ------------------------------------------------------------------------- */

/*
 * The bare clone call: musl's clone() refuses the flags of a thread. The child
 * writes 42 to *ctid from its new stack and ends
 */
static long raw_thread(unsigned long flags, void *stack, volatile int *ctid) {
    long ret;
    register volatile int *r10 asm("r10") = ctid;
    register long r8 asm("r8") = 0;
    asm volatile("syscall\n\t"
                 "test %%rax, %%rax\n\t"
                 "jnz 1f\n\t"
                 "movl $42, (%%r10)\n\t"
                 "xor %%edi, %%edi\n\t"
                 "mov %[nr_exit], %%eax\n\t"
                 "syscall\n\t"
                 "1:"
                 : "=a" (ret)
                 : "a" ((long) SYS_CLONE), "D" (flags), "S" (stack), "d" (0L), "r" (r10), "r" (r8),
                   [nr_exit] "i" (SYS_EXIT)
                 : "rcx", "r11", "memory");
    return ret;
}

// Threads on several CPUs meet at the first touch of the same new pages
#define TOUCH_PAGES 512
static volatile char *touch_mem;
static pthread_barrier_t touch_barrier;
static void *toucher(void *arg) {
    pthread_barrier_wait(&touch_barrier);
    for(int i = 0; i < TOUCH_PAGES; i++)
        touch_mem[i * 4096L + (long) arg] = 1;
    return NULL;
}

static int touch_together(void) {
    long len = TOUCH_PAGES * 4096L;
    int ok = 1;
    pthread_barrier_init(&touch_barrier, NULL, 4);
    for(int round = 0; round < 10 && ok; round++) {
        touch_mem = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if(touch_mem == MAP_FAILED)
            return 0;
        pthread_t t[4];
        for(long i = 0; i < 4; i++)
            ok &= pthread_create(&t[i], NULL, toucher, (void *) i) == 0;
        for(int i = 0; i < 4; i++)
            ok &= pthread_join(t[i], NULL) == 0;
        for(long i = 0; i < TOUCH_PAGES; i++)
            ok &= *(volatile int *) (touch_mem + i * 4096) == 0x01010101;
        munmap((void *) touch_mem, len);
    }
    return ok;
}

static void *heap_user(void *arg) {
    unsigned seed = (unsigned) (long) arg;
    void *ptrs[64];
    int sizes[64];
    for(int i = 0; i < 64; i++)
        ptrs[i] = NULL;
    for(int round = 0; round < 2000; round++) {
        seed = seed * 1103515245 + 12345;
        int k = (seed >> 16) % 64;
        if(ptrs[k]) {
            unsigned char *p = ptrs[k];
            for(int j = 0; j < sizes[k]; j++)
                if(p[j] != (unsigned char) (k + (long) arg))
                    return (void *) 0;
            free(ptrs[k]);
            ptrs[k] = NULL;
        } else {
            sizes[k] = 16 + (seed >> 8) % 2000;
            ptrs[k] = malloc(sizes[k]);
            if(ptrs[k] == NULL)
                return (void *) 0;
            memset(ptrs[k], k + (long) arg, sizes[k]);
        }
    }
    for(int i = 0; i < 64; i++)
        free(ptrs[i]);
    return (void *) 1;
}

static void test_clone_heap(void) {
    // The clone call itself, with the flags of a thread
    static char stack[16384] __attribute__((aligned(16)));
    static volatile int done = -1;
    unsigned long thread = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD;
    long tid = raw_thread(thread | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID, stack + sizeof(stack), &done);
    long t0 = now_ms();
    while(done != 0 && now_ms() - t0 < 2000)
        msleep(1);
    check("clone(): a raw thread, CHILD_SETTID then CHILD_CLEARTID", tid > 0 && done == 0);
    check("clone: CLONE_VM without the rest of a thread is EINVAL",
          raw_thread(CLONE_VM, stack + sizeof(stack), &done) == -EINVAL);

    int pid = fork();       // a page fault that fails would end this program
    if(pid == 0)
        exit(touch_together() ? 0 : 1);
    check("mmap: 4 threads touch the same new pages at once", fork_wait(pid) == 0);

    // malloc from 4 threads at once
    pthread_t t[4];
    int ok = 1;
    for(int i = 0; i < 4; i++)
        ok &= pthread_create(&t[i], NULL, heap_user, (void *) (long) (i + 1)) == 0;
    for(int i = 0; i < 4; i++) {
        void *r = NULL;
        ok &= pthread_join(t[i], &r) == 0 && r == (void *) 1;
    }
    check("malloc/free from 4 threads at once", ok);
}

/* ------------------------------------------------------------------------- */

static void *closer(void *arg) {
    close((int) (long) arg);
    return NULL;
}

static void test_files_threads(void) {
    int fds[2];
    pipe(fds);
    pthread_t t;
    pthread_create(&t, NULL, closer, (void *) (long) fds[1]);
    pthread_join(t, NULL);
    char c;
    // The write end was closed by the other thread: the table is shared
    check("threads share the descriptor table", read(fds[0], &c, 1) == 0);
    close(fds[0]);
}

static void test_initial_stack_attributes(void) {
    /* musl probes mremap() on the initial thread, unlike created pthreads. */
    errno=0;
    long result=syscall(SYS_MREMAP,4096UL,4096UL,8192UL,0UL);
    check("mremap: unmapped source returns EFAULT",result==-1 && errno==EFAULT);
    pthread_attr_t attr;
    int rc=pthread_getattr_np(pthread_self(),&attr);
    check("pthread_getattr_np returns on initial thread",rc==0);
    if(!rc)pthread_attr_destroy(&attr);
}

void test_threads(void) {
    test_initial_stack_attributes();
    test_basic();
    test_mutex();
    test_cond();
    test_once_keys_barrier();
    test_lifetimes();
    test_parallel();
    test_signals_threads();
    test_files_threads();
    test_clone_heap();
    test_processes();
    test_mm_races();
}
