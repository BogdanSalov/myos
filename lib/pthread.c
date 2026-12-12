/*
 * POSIX threads on clone + futex (include/lib/pthread.h).
 *
 * A new thread gets one anonymous mapping: a guard page, its stack, its TLS
 * block (crt0's __tls_init: errno and the other __thread variables) and its
 * struct __pthread at the top. %fs:0 is the TLS thread pointer (crt0) and
 * %fs:8 points to the struct __pthread (NULL in the main thread until it asks).
 * The kernel writes the thread id into pt->tid (CLONE_PARENT_SETTID) before
 * clone returns, and clears it with a futex wake when the thread exits
 * (CLONE_CHILD_CLEARTID): pthread_join waits for that, then unmaps the stack.
 * A detached thread unmaps its own stack and exits without touching it again.
 */

#include <lib/pthread.h>
#include <lib/sched.h>
#include <lib/futex.h>
#include <lib/errno.h>
#include <lib/unistd.h>
#include <lib/stdlib.h>
#include <lib/string.h>
#include <lib/sys/mman.h>
#include <lib/syscall_nr.h>

#define DETACH_JOINABLE 0
#define DETACH_DETACHED 1
#define DETACH_EXITING  2       // exited (or exiting) while joinable: pthread_join frees it

struct __pthread {
    struct __pthread *self;
    volatile int tid;           // 0 once the thread has exited (kernel, CLONE_CHILD_CLEARTID)
    volatile int detach;        // DETACH_*
    void *(*start)(void *);
    void *arg;
    void *result;
    void *map;                  // the mapping: guard + stack + TLS + this
    size_t map_size;
    void *tsd[PTHREAD_KEYS_MAX];
};

/* ------------------------------------------------------------------------- */
/* System calls without errno (pthread functions return the error)           */
/* ------------------------------------------------------------------------- */

static long sys6(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
    long ret;
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    register long r9 asm("r9") = a6;
    asm volatile("syscall"
                 : "=a" (ret)
                 : "a" (n), "D" (a1), "S" (a2), "d" (a3), "r" (r10), "r" (r8), "r" (r9)
                 : "memory", "rcx", "r11");
    return ret;
}

static int futex_wait(volatile void *addr, int val, const struct timespec *rel) {
    return (int) sys6(SYS_FUTEX, (long) addr, FUTEX_WAIT_PRIVATE, val, (long) rel, 0, 0);
}

static int futex_wake(volatile void *addr, int n) {
    return (int) sys6(SYS_FUTEX, (long) addr, FUTEX_WAKE_PRIVATE, n, 0, 0, 0);
}

static int raw_gettid() {
    return (int) sys6(SYS_GETTID, 0, 0, 0, 0, 0, 0);
}

static inline int cas(volatile int *p, int old, int new) {
    return __atomic_compare_exchange_n(p, &old, new, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/*
 * abstime (on clock) -> a relative timeout for futex. 0, or ETIMEDOUT if the
 * time has passed, EINVAL if abstime is not valid
 */
static int rel_timeout(int clock, const struct timespec *abs, struct timespec *rel) {
    if(abs->tv_nsec < 0 || abs->tv_nsec >= 1000000000L)
        return EINVAL;
    struct timespec now;
    clock_gettime(clock, &now);
    rel->tv_sec = abs->tv_sec - now.tv_sec;
    rel->tv_nsec = abs->tv_nsec - now.tv_nsec;
    if(rel->tv_nsec < 0) {
        rel->tv_nsec += 1000000000L;
        rel->tv_sec--;
    }
    if(rel->tv_sec < 0)
        return ETIMEDOUT;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Internal lock (malloc...): the same futex protocol as a normal mutex     */
/* ------------------------------------------------------------------------- */

static void lock_word(volatile int *l) {
    if(cas(l, 0, 1))
        return;
    // Contended: 2 says "someone sleeps", so the unlock wakes
    while(__atomic_exchange_n(l, 2, __ATOMIC_ACQUIRE) != 0)
        futex_wait(l, 2, NULL);
}

static int lock_word_timed(volatile int *l, int clock, const struct timespec *abs) {
    if(cas(l, 0, 1))
        return 0;
    while(__atomic_exchange_n(l, 2, __ATOMIC_ACQUIRE) != 0) {
        struct timespec rel;
        int r = rel_timeout(clock, abs, &rel);
        if(r)
            return r;
        futex_wait(l, 2, &rel);
    }
    return 0;
}

static void unlock_word(volatile int *l) {
    if(__atomic_exchange_n(l, 0, __ATOMIC_RELEASE) == 2)
        futex_wake(l, 1);
}

void __myos_lock(volatile int *l) {
    lock_word(l);
}

void __myos_unlock(volatile int *l) {
    unlock_word(l);
}

/* ------------------------------------------------------------------------- */
/* Threads                                                                   */
/* ------------------------------------------------------------------------- */

#define STR(x)  #x
#define XSTR(x) STR(x)

static struct __pthread main_thread;
static volatile int keys_lock;
static void (*key_dtor[PTHREAD_KEYS_MAX])(void *);
static volatile int key_used[PTHREAD_KEYS_MAX];

static inline struct __pthread *tcb_self() {
    struct __pthread *pt;
    asm volatile("mov %%fs:8, %0" : "=r" (pt));
    return pt;
}

pthread_t pthread_self() {
    struct __pthread *pt = tcb_self();
    if(pt == NULL) {
        // The main thread (crt0 zeroed its control block): set up on first use
        pt = &main_thread;
        pt->self = pt;
        pt->tid = raw_gettid();
        asm volatile("mov %0, %%fs:8" : : "r" (pt) : "memory");
    }
    return pt;
}

int pthread_equal(pthread_t a, pthread_t b) {
    return a == b;
}

pid_t pthread_gettid_np(pthread_t t) {
    return t->tid;
}

// fork: the child is a new process with one thread, the caller's
void __pthread_fork_child() {
    struct __pthread *pt = tcb_self();
    if(pt)
        pt->tid = raw_gettid();
}

/*
 * The child side of clone(): the new thread starts here with rsp at the top of
 * its stack, where clone() left fn and arg. Its own exit if fn returns
 */
asm(".text\n"
    ".global clone\n"
    // int clone(fn, stack, flags, arg, ptid, tls, ctid)
    //           rdi  rsi    edx    rcx  r8    r9   8(%rsp)
    "clone:\n"
    "    test %rdi, %rdi\n"
    "    jz 2f\n"
    "    test %rsi, %rsi\n"
    "    jz 2f\n"
    "    and $-16, %rsi\n"
    "    sub $16, %rsi\n"
    "    mov %rdi, 0(%rsi)\n"           // fn
    "    mov %rcx, 8(%rsi)\n"           // arg
    "    mov 8(%rsp), %r10\n"           // ctid
    "    mov %edx, %edi\n"              // flags (zero-extended)
    "    mov %r8, %rdx\n"               // ptid
    "    mov %r9, %r8\n"                // tls
    "    mov $" XSTR(SYS_CLONE) ", %eax\n"
    "    syscall\n"
    "    test %rax, %rax\n"
    "    jnz 1f\n"
    // The child: fn(arg), then exit(its result) for this thread only
    "    xor %ebp, %ebp\n"
    "    pop %rax\n"
    "    pop %rdi\n"
    "    call *%rax\n"
    "    mov %eax, %edi\n"
    "    mov $" XSTR(SYS_EXIT) ", %eax\n"   // only this thread
    "    syscall\n"
    "    ud2\n"
    "1:  cmp $-4095, %rax\n"
    "    jae 3f\n"
    "    ret\n"
    "2:  mov $-22, %rax\n"              // -EINVAL
    "3:  neg %eax\n"
    "    mov %eax, %edi\n"
    "    sub $8, %rsp\n"                // 16 bytes aligned at the call
    "    call __clone_errno\n"
    "    add $8, %rsp\n"
    "    mov $-1, %eax\n"
    "    ret\n");

void __clone_errno(int e) {
    errno = e;
}

/*
 * Unmaps the stack it runs on and exits: no stack is used between the two
 * system calls (a detached thread)
 */
static void __attribute__((noreturn)) unmap_and_exit(void *map, size_t size) {
    asm volatile("mov %2, %%eax\n"
                 "syscall\n"
                 "xor %%edi, %%edi\n"
                 "mov %3, %%eax\n"
                 "syscall\n"
                 "ud2\n"
                 : : "D" (map), "S" (size), "i" (SYS_MUNMAP), "i" (SYS_EXIT)
                 : "memory", "rax", "rcx", "r11");
    __builtin_unreachable();
}

static void run_tsd_destructors(struct __pthread *pt) {
    for(int round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
        int any = 0;
        for(int k = 0; k < PTHREAD_KEYS_MAX; k++) {
            void *v = pt->tsd[k];
            void (*d)(void *) = key_dtor[k];
            if(v && d && key_used[k]) {
                pt->tsd[k] = NULL;
                d(v);
                any = 1;
            }
        }
        if(!any)
            break;
    }
}

void pthread_exit(void *result) {
    struct __pthread *pt = pthread_self();
    pt->result = result;
    run_tsd_destructors(pt);
    if(pt == &main_thread) {
        // The main thread: the program goes on with the others (exit only for it)
        sys6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
        __builtin_unreachable();
    }
    if(!cas(&pt->detach, DETACH_JOINABLE, DETACH_EXITING)) {
        // Detached: nobody joins, the thread frees its own stack. No signal
        // handler may run on it any more, and the kernel must not write the
        // tid into memory that may belong to someone else by then
        sigset_t all = ~0u;
        sigprocmask(SIG_BLOCK, &all, NULL);
        sys6(SYS_SET_TID_ADDRESS, 0, 0, 0, 0, 0, 0);
        unmap_and_exit(pt->map, pt->map_size);
    }
    sys6(SYS_EXIT, 0, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

static int thread_start(void *arg) {
    struct __pthread *pt = arg;
    pthread_exit(pt->start(pt->arg));
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg) {
    pthread_self();         // the main thread's struct exists before others ask
    size_t stack = (attr && attr->stacksize) ? attr->stacksize : PTHREAD_STACK_DEFAULT;
    if(stack < PTHREAD_STACK_MIN)
        stack = PTHREAD_STACK_MIN;
    stack = (stack + 4095) & ~(size_t) 4095;
    size_t tls = __tls_size();
    size_t top = (tls + sizeof(struct __pthread) + 64 + 4095) & ~(size_t) 4095;
    size_t size = 4096 + stack + top;
    char *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(map == MAP_FAILED)
        return EAGAIN;
    mprotect(map, 4096, PROT_NONE);     // guard page: a stack overflow faults

    // From the top: the struct, the TLS block, then the stack grows down
    struct __pthread *pt = (struct __pthread *) ((unsigned long) (map + size - sizeof(struct __pthread)) & ~63UL);
    memset(pt, 0, sizeof(*pt));
    pt->self = pt;
    pt->start = start;
    pt->arg = arg;
    pt->map = map;
    pt->map_size = size;
    pt->detach = (attr && attr->detachstate == PTHREAD_CREATE_DETACHED) ? DETACH_DETACHED : DETACH_JOINABLE;
    char *block = (char *) (((unsigned long) pt - tls) & ~63UL);
    void *tp = __tls_init(block);
    ((void **) tp)[1] = pt;             // %fs:8
    char *sp = (char *) ((unsigned long) block & ~15UL);

    int flags = CLONE_THREAD_FLAGS | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    int saved = errno;
    int r = clone(thread_start, sp, flags, pt, (int *) &pt->tid, tp, (int *) &pt->tid);
    if(r < 0) {
        int e = errno;
        errno = saved;
        munmap(map, size);
        return e == ENOMEM ? EAGAIN : e;
    }
    *thread = pt;
    return 0;
}

// Waits until the kernel cleared the tid (the thread has exited), frees it
static void reap(struct __pthread *pt) {
    int tid;
    while((tid = pt->tid) != 0)
        futex_wait(&pt->tid, tid, NULL);
    munmap(pt->map, pt->map_size);
}

int pthread_join(pthread_t t, void **result) {
    if(t == NULL)
        return ESRCH;
    if(t == pthread_self())
        return EDEADLK;
    if(t == &main_thread || t->detach == DETACH_DETACHED)
        return EINVAL;
    int tid;
    while((tid = t->tid) != 0)
        futex_wait(&t->tid, tid, NULL);
    if(result)
        *result = t->result;
    munmap(t->map, t->map_size);
    return 0;
}

int pthread_detach(pthread_t t) {
    if(t == NULL)
        return ESRCH;
    if(t == &main_thread)
        return 0;       // nothing to free
    if(cas(&t->detach, DETACH_JOINABLE, DETACH_DETACHED))
        return 0;
    if(t->detach == DETACH_DETACHED)
        return EINVAL;
    // It is exiting as joinable: free it as a join would
    reap(t);
    return 0;
}

int pthread_kill(pthread_t t, int sig) {
    int tid = t->tid;
    if(tid == 0)
        return ESRCH;
    long r = sys6(SYS_TGKILL, getpid(), tid, sig, 0, 0, 0);
    return r < 0 ? (int) -r : 0;
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *old) {
    int saved = errno;
    int r = sigprocmask(how, set, old);
    int e = errno;
    errno = saved;
    return r < 0 ? e : 0;
}

int pthread_yield() {
    sys6(SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
    return 0;
}

int pthread_attr_init(pthread_attr_t *a) {
    memset(a, 0, sizeof(*a));
    a->stacksize = PTHREAD_STACK_DEFAULT;
    a->guardsize = 4096;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *a) {
    (void) a;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *a, int state) {
    if(state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    a->detachstate = state;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *a, int *state) {
    *state = a->detachstate;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *a, size_t size) {
    if(size < PTHREAD_STACK_MIN)
        return EINVAL;
    a->stacksize = size;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *a, size_t *size) {
    *size = a->stacksize ? a->stacksize : PTHREAD_STACK_DEFAULT;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Mutexes                                                                   */
/* ------------------------------------------------------------------------- */

static int my_tid() {
    return pthread_self()->tid;
}

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr) {
    m->lock = 0;
    m->type = attr ? attr->type : PTHREAD_MUTEX_DEFAULT;
    m->owner = 0;
    m->count = 0;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *m) {
    return m->lock ? EBUSY : 0;
}

// Recursive / error checking: 1 if the caller already holds it (r: the result)
static int owned(pthread_mutex_t *m, int *r) {
    if(m->type == PTHREAD_MUTEX_NORMAL || m->owner != my_tid())
        return 0;
    if(m->type == PTHREAD_MUTEX_RECURSIVE) {
        m->count++;
        *r = 0;
    } else {
        *r = EDEADLK;
    }
    return 1;
}

static void got_it(pthread_mutex_t *m) {
    if(m->type != PTHREAD_MUTEX_NORMAL) {
        m->owner = my_tid();
        m->count = 1;
    }
}

int pthread_mutex_lock(pthread_mutex_t *m) {
    int r;
    if(owned(m, &r))
        return r;
    lock_word(&m->lock);
    got_it(m);
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *m) {
    int r;
    if(m->type == PTHREAD_MUTEX_RECURSIVE && owned(m, &r))
        return r;
    if(!cas(&m->lock, 0, 1))
        return EBUSY;
    got_it(m);
    return 0;
}

int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abstime) {
    int r;
    if(owned(m, &r))
        return r;
    r = lock_word_timed(&m->lock, CLOCK_REALTIME, abstime);
    if(r == 0)
        got_it(m);
    return r;
}

int pthread_mutex_unlock(pthread_mutex_t *m) {
    if(m->type != PTHREAD_MUTEX_NORMAL) {
        if(m->owner != my_tid())
            return EPERM;
        if(--m->count > 0)
            return 0;
        m->owner = 0;
    }
    unlock_word(&m->lock);
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *a) {
    a->type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *a) {
    (void) a;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *a, int type) {
    if(type < PTHREAD_MUTEX_NORMAL || type > PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    a->type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *a, int *type) {
    *type = a->type;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t *a, int pshared) {
    (void) a;
    return pshared == PTHREAD_PROCESS_PRIVATE ? 0 : ENOTSUP;
}

/* ------------------------------------------------------------------------- */
/* Condition variables                                                       */
/* ------------------------------------------------------------------------- */

int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *attr) {
    c->seq = 0;
    c->clock = attr ? attr->clock : CLOCK_REALTIME;
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *c) {
    (void) c;
    return 0;
}

/*
 * The waiter reads the sequence before it unlocks the mutex: a signal after
 * that changes it, so the futex wait returns at once instead of missing it
 */
static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime) {
    unsigned seq = c->seq;
    int type = m->type, count = m->count;
    if(type != PTHREAD_MUTEX_NORMAL) {
        if(m->owner != my_tid())
            return EPERM;
        m->owner = 0;
        m->count = 0;
    }
    unlock_word(&m->lock);
    int r = 0;
    if(abstime) {
        struct timespec rel;
        r = rel_timeout(c->clock, abstime, &rel);
        if(r == 0 && futex_wait(&c->seq, (int) seq, &rel) == -ETIMEDOUT)
            r = ETIMEDOUT;
    } else {
        futex_wait(&c->seq, (int) seq, NULL);
    }
    // Back with the mutex; as "contended" (2): other waiters woken by a
    // broadcast may sleep on it, the unlock must wake them
    while(__atomic_exchange_n(&m->lock, 2, __ATOMIC_ACQUIRE) != 0)
        futex_wait(&m->lock, 2, NULL);
    if(type != PTHREAD_MUTEX_NORMAL) {
        m->owner = my_tid();
        m->count = count;
    }
    return r;
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    return cond_wait(c, m, NULL);
}

int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime) {
    return cond_wait(c, m, abstime);
}

int pthread_cond_signal(pthread_cond_t *c) {
    __atomic_add_fetch(&c->seq, 1, __ATOMIC_SEQ_CST);
    futex_wake(&c->seq, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *c) {
    __atomic_add_fetch(&c->seq, 1, __ATOMIC_SEQ_CST);
    futex_wake(&c->seq, 0x7FFFFFFF);
    return 0;
}

int pthread_condattr_init(pthread_condattr_t *a) {
    a->clock = CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *a) {
    (void) a;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *a, int clock) {
    if(clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
        return EINVAL;
    a->clock = clock;
    return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t *a, int pshared) {
    (void) a;
    return pshared == PTHREAD_PROCESS_PRIVATE ? 0 : ENOTSUP;
}

/* ------------------------------------------------------------------------- */
/* Once, keys                                                                */
/* ------------------------------------------------------------------------- */

#define ONCE_RUNNING    1
#define ONCE_DONE       2
#define ONCE_WAITERS    3

int pthread_once(pthread_once_t *once, void (*fn)()) {
    if(__atomic_load_n(once, __ATOMIC_ACQUIRE) == ONCE_DONE)
        return 0;
    if(cas(once, 0, ONCE_RUNNING)) {
        fn();
        if(__atomic_exchange_n(once, ONCE_DONE, __ATOMIC_RELEASE) == ONCE_WAITERS)
            futex_wake(once, 0x7FFFFFFF);
        return 0;
    }
    // Another thread runs fn: wait until it is done
    while(1) {
        int s = __atomic_load_n(once, __ATOMIC_ACQUIRE);
        if(s == ONCE_DONE)
            return 0;
        if(s == ONCE_RUNNING && !cas(once, ONCE_RUNNING, ONCE_WAITERS))
            continue;
        futex_wait(once, ONCE_WAITERS, NULL);
    }
}

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
    lock_word(&keys_lock);
    for(unsigned k = 0; k < PTHREAD_KEYS_MAX; k++) {
        if(!key_used[k]) {
            key_used[k] = 1;
            key_dtor[k] = destructor;
            unlock_word(&keys_lock);
            *key = k;
            return 0;
        }
    }
    unlock_word(&keys_lock);
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key) {
    if(key >= PTHREAD_KEYS_MAX || !key_used[key])
        return EINVAL;
    lock_word(&keys_lock);
    key_used[key] = 0;
    key_dtor[key] = NULL;
    unlock_word(&keys_lock);
    return 0;
}

void *pthread_getspecific(pthread_key_t key) {
    if(key >= PTHREAD_KEYS_MAX)
        return NULL;
    return pthread_self()->tsd[key];
}

int pthread_setspecific(pthread_key_t key, const void *value) {
    if(key >= PTHREAD_KEYS_MAX || !key_used[key])
        return EINVAL;
    pthread_self()->tsd[key] = (void *) value;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Barriers, readers-writer locks, spinlocks                                 */
/* ------------------------------------------------------------------------- */

int pthread_barrier_init(pthread_barrier_t *b, const pthread_barrierattr_t *attr, unsigned count) {
    (void) attr;
    if(count == 0)
        return EINVAL;
    b->lock = 0;
    b->count = count;
    b->waiting = 0;
    b->gen = 0;
    return 0;
}

int pthread_barrier_destroy(pthread_barrier_t *b) {
    return b->waiting ? EBUSY : 0;
}

int pthread_barrier_wait(pthread_barrier_t *b) {
    lock_word(&b->lock);
    unsigned gen = b->gen;
    if(++b->waiting == b->count) {
        // The last one opens it for everybody
        b->waiting = 0;
        __atomic_add_fetch(&b->gen, 1, __ATOMIC_SEQ_CST);
        unlock_word(&b->lock);
        futex_wake(&b->gen, 0x7FFFFFFF);
        return PTHREAD_BARRIER_SERIAL_THREAD;
    }
    unlock_word(&b->lock);
    while(__atomic_load_n(&b->gen, __ATOMIC_ACQUIRE) == gen)
        futex_wait(&b->gen, (int) gen, NULL);
    return 0;
}

int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *attr) {
    (void) attr;
    memset((void *) l, 0, sizeof(*l));
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *l) {
    return l->state ? EBUSY : 0;
}

// Waits for a change of seq (read under the lock, which is released here)
static void rw_sleep(pthread_rwlock_t *l) {
    unsigned seq = l->seq;
    unlock_word(&l->lock);
    futex_wait(&l->seq, (int) seq, NULL);
    lock_word(&l->lock);
}

static void rw_wake(pthread_rwlock_t *l) {
    __atomic_add_fetch(&l->seq, 1, __ATOMIC_SEQ_CST);
    futex_wake(&l->seq, 0x7FFFFFFF);
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l) {
    lock_word(&l->lock);
    // Writers first: a stream of readers can't starve them
    while(l->state < 0 || l->writers_waiting)
        rw_sleep(l);
    l->state++;
    unlock_word(&l->lock);
    return 0;
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *l) {
    lock_word(&l->lock);
    int r = (l->state < 0 || l->writers_waiting) ? EBUSY : 0;
    if(r == 0)
        l->state++;
    unlock_word(&l->lock);
    return r;
}

int pthread_rwlock_wrlock(pthread_rwlock_t *l) {
    lock_word(&l->lock);
    l->writers_waiting++;
    while(l->state != 0)
        rw_sleep(l);
    l->writers_waiting--;
    l->state = -1;
    unlock_word(&l->lock);
    return 0;
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *l) {
    lock_word(&l->lock);
    int r = l->state ? EBUSY : 0;
    if(r == 0)
        l->state = -1;
    unlock_word(&l->lock);
    return r;
}

int pthread_rwlock_unlock(pthread_rwlock_t *l) {
    lock_word(&l->lock);
    if(l->state > 0)
        l->state--;
    else
        l->state = 0;
    int wake = l->state == 0;
    unlock_word(&l->lock);
    if(wake)
        rw_wake(l);
    return 0;
}

int pthread_spin_init(pthread_spinlock_t *s, int pshared) {
    (void) pshared;
    *s = 0;
    return 0;
}

int pthread_spin_destroy(pthread_spinlock_t *s) {
    (void) s;
    return 0;
}

int pthread_spin_lock(pthread_spinlock_t *s) {
    while(__atomic_exchange_n(s, 1, __ATOMIC_ACQUIRE))
        while(__atomic_load_n(s, __ATOMIC_RELAXED))
            asm volatile("pause");
    return 0;
}

int pthread_spin_trylock(pthread_spinlock_t *s) {
    return __atomic_exchange_n(s, 1, __ATOMIC_ACQUIRE) ? EBUSY : 0;
}

int pthread_spin_unlock(pthread_spinlock_t *s) {
    __atomic_store_n(s, 0, __ATOMIC_RELEASE);
    return 0;
}
