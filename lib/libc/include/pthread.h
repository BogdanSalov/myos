#ifndef LIB_PTHREAD_H
#define LIB_PTHREAD_H

/*
 * POSIX threads (lib/libc/pthread.c) on clone + futex. A thread runs on its own
 * stack (mmap, with a guard page below) and has its own TLS block (errno and
 * other __thread variables), its id (gettid) and signal mask; memory, files,
 * the directory and signal handlers belong to the whole program. exit() ends
 * every thread, pthread_exit() only the calling one (the program ends with its
 * last thread).
 *
 * Mutexes, condition variables, once, barriers and rwlocks are futex words: no
 * system call when nobody waits. Not supported: cancellation, scheduling
 * policies and priorities, process-shared objects (PTHREAD_PROCESS_SHARED is
 * refused), robust mutexes.
 */

#include <types.h>
#include <time.h>
#include <signal.h>

typedef struct __pthread *pthread_t;

typedef struct {
    size_t stacksize;           // 0: the default (PTHREAD_STACK_DEFAULT)
    int detachstate;            // PTHREAD_CREATE_JOINABLE / DETACHED
    int guardsize;
} pthread_attr_t;

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_STACK_MIN       16384
#define PTHREAD_STACK_DEFAULT   (256 * 1024)
#define PTHREAD_KEYS_MAX        64
#define PTHREAD_DESTRUCTOR_ITERATIONS 4
#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED  1

// Mutex: lock 0 free, 1 taken, 2 taken and someone may wait
typedef struct {
    volatile int lock;
    int type;
    volatile int owner;         // tid (recursive / error checking)
    int count;                  // recursive: how many times
} pthread_mutex_t;

typedef struct {
    int type;
} pthread_mutexattr_t;

#define PTHREAD_MUTEX_NORMAL     0
#define PTHREAD_MUTEX_RECURSIVE  1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT    PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_INITIALIZER           { 0, PTHREAD_MUTEX_NORMAL, 0, 0 }
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER { 0, PTHREAD_MUTEX_RECURSIVE, 0, 0 }

// Condition variable: a sequence number the waiters sleep on
typedef struct {
    volatile unsigned seq;
    int clock;                  // CLOCK_REALTIME (default) or CLOCK_MONOTONIC for timedwait
} pthread_cond_t;

typedef struct {
    int clock;
} pthread_condattr_t;

#define PTHREAD_COND_INITIALIZER { 0, CLOCK_REALTIME }

typedef volatile int pthread_once_t;
#define PTHREAD_ONCE_INIT 0

typedef unsigned pthread_key_t;

typedef struct {
    volatile int lock;          // internal mutex word
    unsigned count;             // threads that must arrive
    unsigned waiting;
    volatile unsigned gen;      // the futex word: changes when the barrier opens
} pthread_barrier_t;

typedef struct {
    int dummy;
} pthread_barrierattr_t;

#define PTHREAD_BARRIER_SERIAL_THREAD (-1)

// Readers-writer lock: state > 0 readers, -1 a writer; seq is the futex word
typedef struct {
    volatile int lock;          // internal mutex word
    int state;
    int writers_waiting;
    volatile unsigned seq;
} pthread_rwlock_t;

typedef struct {
    int dummy;
} pthread_rwlockattr_t;

#define PTHREAD_RWLOCK_INITIALIZER { 0, 0, 0, 0 }

typedef volatile int pthread_spinlock_t;

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg);
int pthread_join(pthread_t thread, void **result);
int pthread_detach(pthread_t thread);
void pthread_exit(void *result) __attribute__((noreturn));
pthread_t pthread_self();
int pthread_equal(pthread_t a, pthread_t b);
int pthread_kill(pthread_t thread, int sig);
int pthread_sigmask(int how, const sigset_t *set, sigset_t *old);
int pthread_yield();
pid_t pthread_gettid_np(pthread_t thread);  // its kernel thread id (gettid)

int pthread_attr_init(pthread_attr_t *a);
int pthread_attr_destroy(pthread_attr_t *a);
int pthread_attr_setdetachstate(pthread_attr_t *a, int state);
int pthread_attr_getdetachstate(const pthread_attr_t *a, int *state);
int pthread_attr_setstacksize(pthread_attr_t *a, size_t size);
int pthread_attr_getstacksize(const pthread_attr_t *a, size_t *size);

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr);
int pthread_mutex_destroy(pthread_mutex_t *m);
int pthread_mutex_lock(pthread_mutex_t *m);
int pthread_mutex_trylock(pthread_mutex_t *m);
int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abstime);
int pthread_mutex_unlock(pthread_mutex_t *m);
int pthread_mutexattr_init(pthread_mutexattr_t *a);
int pthread_mutexattr_destroy(pthread_mutexattr_t *a);
int pthread_mutexattr_settype(pthread_mutexattr_t *a, int type);
int pthread_mutexattr_gettype(const pthread_mutexattr_t *a, int *type);
int pthread_mutexattr_setpshared(pthread_mutexattr_t *a, int pshared);

int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *attr);
int pthread_cond_destroy(pthread_cond_t *c);
int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime);
int pthread_cond_signal(pthread_cond_t *c);
int pthread_cond_broadcast(pthread_cond_t *c);
int pthread_condattr_init(pthread_condattr_t *a);
int pthread_condattr_destroy(pthread_condattr_t *a);
int pthread_condattr_setclock(pthread_condattr_t *a, int clock);
int pthread_condattr_setpshared(pthread_condattr_t *a, int pshared);

int pthread_once(pthread_once_t *once, void (*fn)());

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *));
int pthread_key_delete(pthread_key_t key);
void *pthread_getspecific(pthread_key_t key);
int pthread_setspecific(pthread_key_t key, const void *value);

int pthread_barrier_init(pthread_barrier_t *b, const pthread_barrierattr_t *attr, unsigned count);
int pthread_barrier_destroy(pthread_barrier_t *b);
int pthread_barrier_wait(pthread_barrier_t *b);

int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *attr);
int pthread_rwlock_destroy(pthread_rwlock_t *l);
int pthread_rwlock_rdlock(pthread_rwlock_t *l);
int pthread_rwlock_tryrdlock(pthread_rwlock_t *l);
int pthread_rwlock_wrlock(pthread_rwlock_t *l);
int pthread_rwlock_trywrlock(pthread_rwlock_t *l);
int pthread_rwlock_unlock(pthread_rwlock_t *l);

int pthread_spin_init(pthread_spinlock_t *s, int pshared);
int pthread_spin_destroy(pthread_spinlock_t *s);
int pthread_spin_lock(pthread_spinlock_t *s);
int pthread_spin_trylock(pthread_spinlock_t *s);
int pthread_spin_unlock(pthread_spinlock_t *s);

// clone() itself: fn(arg) runs in the new thread or process on stack (its top);
// returns the new tid/pid, or -1 with errno. Flags: kernel/include/shared/sched.h
int clone(int (*fn)(void *), void *stack, int flags, void *arg, int *ptid, void *tls, int *ctid);

// Internal locks of the C library (malloc): a futex word, 0 = free
void __myos_lock(volatile int *l);
void __myos_unlock(volatile int *l);

#endif
