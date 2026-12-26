/*
 * Futexes (kernel/include/shared/futex.h): threads that wait on a word of user memory.
 *
 * A sleeper is in one of FUTEX_BUCKETS wait queues (chosen by a hash of its key)
 * with its key in thread_t (futex_space, futex_addr):
 *   - private (FUTEX_PRIVATE_FLAG, or private memory): the address space and the
 *     user address. Right also when a copy-on-write page is copied after the
 *     wait started (fork): the address doesn't change, the physical page does
 *   - shared (a MAP_SHARED page, PAGE_SHARED in its page table entry): space 0
 *     and the physical address, the same in every process that maps the page
 *   - in a memory object (PAGE_OBJECT): the object and the offset in it. Not the
 *     physical address: a clone of the object may change it
 * FUTEX_WAIT reads the word (through its physical page: no page fault with a
 * lock held) under sched_lock (the page tables stay) and its queue's lock, and
 * goes into the queue under them, so a FUTEX_WAKE (which takes the queue's lock)
 * after the program's store can't be missed.
 */

#include <proc/futex.h>
#include <proc/sched.h>
#include <proc/waitq.h>
#include <proc/mutex.h>
#include <mm/mm.h>
#include <mm/paging.h>
#include <mm/mmap.h>
#include <mm/memobj.h>
#include <arch/x86_64/clock.h>
#include <shared/errno.h>
#include <shared/time.h>
#include <fs/vfs.h>

#define FUTEX_BUCKETS 64
static waitq_t buckets[FUTEX_BUCKETS];

typedef struct {
    uint64_t space, addr;
} fkey_t;

static waitq_t *bucket(fkey_t *k) {
    uint64_t h = (k->space ^ k->addr) * 0x9E3779B97F4A7C15ULL;
    return &buckets[(h >> 32) % FUTEX_BUCKETS];
}

/**
 * The key of uaddr and a pointer to the word through the direct map (NULL if the
 * page is not present). With sched_lock held: only reads the page tables
 */
static uint32_t *key_of(page_dir_t *pdir, uint64_t uaddr, int private, fkey_t *k) {
    uint64_t *pte = vmm_pte(pdir, uaddr & ~(uint64_t) (PAGE_SIZE - 1));
    if(pte == NULL || !(*pte & PAGE_PRESENT) || !(*pte & PAGE_USER))
        return NULL;
    uint64_t phys = (*pte & PAGE_FRAME_MASK) + (uaddr & (PAGE_SIZE - 1));
    if(!private && (*pte & PAGE_SHARED)) {
        k->space = 0;
        k->addr = phys;
    } else if(!private && (*pte & PAGE_OBJECT)) {
        memobj_t *obj;
        if(!mmap_object_at(get_cur_proc(), uaddr, &obj, &k->addr))
            return NULL;
        k->space = (uint64_t) obj;
    } else {
        k->space = (uint64_t) pdir;
        k->addr = uaddr;
    }
    return (uint32_t *) PHYS_TO_VIRT(phys);
}

static int key_match(thread_t *t, void *arg) {
    fkey_t *k = arg;
    return t->futex_space == k->space && t->futex_addr == k->addr;
}

static void key_set(thread_t *t, void *arg) {
    fkey_t *k = arg;
    t->futex_space = k->space;
    t->futex_addr = k->addr;
}

typedef struct {
    page_dir_t *pdir;
    uint64_t uaddr;
    int private;
    uint32_t val;
    fkey_t key;         // computed by key_of before choosing the bucket
} wait_arg_t;

// Under sched_lock and the queue's lock, just before going into the queue
static int wait_check(void *arg) {
    wait_arg_t *w = arg;
    fkey_t k;
    uint32_t *word = key_of(w->pdir, w->uaddr, w->private, &k);
    // Unmapped or remapped meanwhile, or the value changed: the program looks again
    if(word == NULL || k.space != w->key.space || k.addr != w->key.addr)
        return -EAGAIN;
    if(__atomic_load_n(word, __ATOMIC_SEQ_CST) != w->val)
        return -EAGAIN;
    key_set(get_cur_thread(), &w->key);
    return 0;
}

static int64_t futex_wait(page_dir_t *pdir, uint64_t uaddr, int private, uint32_t val, uint64_t timeout) {
    uint64_t ns = 0;
    if(timeout) {
        if(!vmm_user_ok(pdir, timeout, sizeof(struct timespec), 0))
            return -EFAULT;
        struct timespec *ts = (struct timespec *) timeout;
        if(ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L)
            return -EINVAL;
        ns = (uint64_t) ts->tv_sec * NSEC_PER_SEC + (uint64_t) ts->tv_nsec;
        if(ns == 0)
            ns = 1;     // 0 means "no timeout" to waitq: the shortest one instead
    }
    wait_arg_t w = { pdir, uaddr, private, val, {0, 0} };
    uint64_t f = sched_lock_irqsave();
    uint32_t *word = key_of(pdir, uaddr, private, &w.key);
    if(word == NULL) {
        sched_unlock_irqrestore(f);
        return -EAGAIN;
    }
    // sched_lock is let go once the thread is in the queue (taken again after)
    waitq_reason("futex");
    int r = waitq_sleep_check_lock(bucket(&w.key), ns, &sched_lock, wait_check, &w);
    sched_unlock_irqrestore(f);
    if(r == 1)
        return -ETIMEDOUT;
    if(r == VFS_EINTR)
        return -EINTR;
    return r;           // 0 (woken) or -EAGAIN
}

int64_t futex_op(uint64_t uaddr, int op, uint32_t val, uint64_t timeout, uint64_t uaddr2, uint32_t val3) {
    process_t *p = get_cur_proc();
    if(p == NULL || proc_is_kernel(p))
        return -EPERM;
    int private = (op & FUTEX_PRIVATE_FLAG) != 0;
    int cmd = op & ~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
    if(uaddr & 3)
        return -EINVAL;
    // Readable (a lazily mapped page is mapped now: the reads under the lock don't fault)
    if(!vmm_user_ok(p->pdir, uaddr, sizeof(uint32_t), 0))
        return -EFAULT;
    if(cmd == FUTEX_WAIT)
        return futex_wait(p->pdir, uaddr, private, val, timeout);
    if(cmd == FUTEX_WAKE) {
        fkey_t k;
        uint64_t f = sched_lock_irqsave();
        uint32_t *word = key_of(p->pdir, uaddr, private, &k);
        int n = word ? waitq_wake_match(bucket(&k), (int) (val > 0x7FFFFFFF ? 0x7FFFFFFF : val), key_match, &k) : 0;
        sched_unlock_irqrestore(f);
        return n;
    }
    if(cmd == FUTEX_REQUEUE || cmd == FUTEX_CMP_REQUEUE) {
        if((uaddr2 & 3) || !vmm_user_ok(p->pdir, uaddr2, sizeof(uint32_t), 0))
            return uaddr2 & 3 ? -EINVAL : -EFAULT;
        int nreq = (int) (timeout > 0x7FFFFFFF ? 0x7FFFFFFF : timeout);
        int nwake = (int) (val > 0x7FFFFFFF ? 0x7FFFFFFF : val);
        fkey_t k1, k2;
        int64_t r;
        uint64_t f = sched_lock_irqsave();
        uint32_t *w1 = key_of(p->pdir, uaddr, private, &k1);
        uint32_t *w2 = key_of(p->pdir, uaddr2, private, &k2);
        if(w1 == NULL || w2 == NULL) {
            r = -EAGAIN;
        } else if(cmd == FUTEX_CMP_REQUEUE && __atomic_load_n(w1, __ATOMIC_SEQ_CST) != val3) {
            r = -EAGAIN;
        } else {
            r = waitq_wake_match(bucket(&k1), nwake, key_match, &k1);
            r += waitq_requeue(bucket(&k1), bucket(&k2), nreq, key_match, &k1, key_set, &k2);
        }
        sched_unlock_irqrestore(f);
        return r;
    }
    return -ENOSYS;
}
