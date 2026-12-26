/*
 * Handle tables and the handle system calls (include/proc/handle.h,
 * kernel/include/shared/handle.h); the event object
 */

#include <proc/handle.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/mutex.h>
#include <mm/kheap.h>
#include <mm/paging.h>
#include <arch/x86_64/clock.h>
#include <drivers/pit.h>
#include <arch/x86_64/percpu.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

typedef struct handle_entry {
    kobject_t *obj;                 // NULL: free
    uint32_t rights;
    uint32_t gen;                   // 1..GEN_MAX, part of the value; bumped when freed
} handle_entry_t;

// Starts small (most programs have a few handles) and grows up to HANDLE_MAX:
// a table that is full is replaced by a bigger copy, so entries have no fixed
// address outside p->h_lock
#define TABLE_START     32

typedef struct handle_table {
    int used;
    int hint;                       // where the search for a free entry starts
    int size;                       // entries, a power of two
    handle_entry_t e[];
} handle_table_t;

/*
 * The value: gen << 11 | index << 1 | 1. Odd and >= 2049 (never a small fd),
 * positive (gen < 2^20), and a closed handle's value comes back only after
 * 2^20 - 1 more closes of that entry
 */
#define IDX_BITS    10
#define GEN_MAX     ((1u << 20) - 1)

static int value_of(int idx, uint32_t gen) {
    return (int) ((gen << (IDX_BITS + 1)) | ((uint32_t) idx << 1) | 1);
}

// The entry of h (p->h_lock held), NULL if h is no open handle
static handle_entry_t *lookup(handle_table_t *t, int h) {
    if(t == NULL || h <= 0 || !(h & 1))
        return NULL;
    int idx = (h >> 1) & (HANDLE_MAX - 1);
    uint32_t gen = (uint32_t) h >> (IDX_BITS + 1);
    if(idx >= t->size)
        return NULL;
    handle_entry_t *e = &t->e[idx];
    return (e->obj && e->gen == gen) ? e : NULL;
}

// A free entry (p->h_lock held): its index, -1 if full
static int find_free(handle_table_t *t) {
    for(int n = 0; n < t->size && t->used < t->size; n++) {
        int i = (t->hint + n) & (t->size - 1);
        if(t->e[i].obj == NULL) {
            t->hint = (i + 1) & (t->size - 1);
            return i;
        }
    }
    return -1;
}

static void free_entry(handle_table_t *t, handle_entry_t *e) {
    e->obj = NULL;
    e->rights = 0;
    e->gen = e->gen >= GEN_MAX ? 1 : e->gen + 1;
    t->used--;
}

static handle_table_t *new_table(int size) {
    size_t bytes = sizeof(handle_table_t) + size * sizeof(handle_entry_t);
    handle_table_t *t = kmalloc(bytes);
    if(t == NULL)
        return NULL;
    memset(t, 0, bytes);
    t->size = size;
    for(int i = 0; i < size; i++)
        t->e[i].gen = 1;
    return t;
}

/**
 * The table of p, made on first use (allocated outside the lock): returns it
 * with p->h_lock held (*f), or NULL without the lock (no memory, or the
 * process is ending)
 */
static handle_table_t *table_lock(process_t *p, uint64_t *f) {
    handle_table_t *spare = NULL;
    while(1) {
        *f = spin_lock_irqsave(&p->h_lock);
        if(p->handles == NULL && !p->h_dead && spare) {
            p->handles = spare;
            spare = NULL;
        }
        handle_table_t *t = p->handles;
        if(spare == NULL && (t || p->h_dead)) {
            if(t)
                return t;
            spin_unlock_irqrestore(&p->h_lock, *f);
            return NULL;
        }
        spin_unlock_irqrestore(&p->h_lock, *f);
        if(spare) {
            kfree(spare);       // another thread made one meanwhile
            spare = NULL;
            continue;
        }
        if((spare = new_table(TABLE_START)) == NULL)
            return NULL;
    }
}

/**
 * A free entry of p's table (made or grown when needed): its index with
 * p->h_lock held (*f) and the table in *tab; -ENOMEM or -EMFILE without the lock
 */
static int free_entry_lock(process_t *p, handle_table_t **tab, uint64_t *f) {
    handle_table_t *bigger = NULL;
    while(1) {
        handle_table_t *t = table_lock(p, f);
        if(t == NULL) {
            kfree(bigger);
            return -ENOMEM;
        }
        handle_table_t *old = NULL;
        int i = find_free(t);
        if(i < 0 && bigger && bigger->size > t->size) {
            memcpy(bigger->e, t->e, t->size * sizeof(handle_entry_t));
            bigger->used = t->used;
            bigger->hint = t->size;
            p->handles = bigger;
            old = t;
            t = bigger;
            bigger = NULL;
            i = find_free(t);
        }
        if(i >= 0) {
            *tab = t;
            if(old || bigger) {
                // Freed without the lock; the entry is ours only with it
                spin_unlock_irqrestore(&p->h_lock, *f);
                kfree(old);
                kfree(bigger);
                bigger = NULL;
                continue;
            }
            return i;
        }
        int size = t->size;
        spin_unlock_irqrestore(&p->h_lock, *f);
        kfree(bigger);
        if(size >= HANDLE_MAX)
            return -EMFILE;
        if((bigger = new_table(size * 4 > HANDLE_MAX ? HANDLE_MAX : size * 4)) == NULL)
            return -ENOMEM;
    }
}

int handle_table_prepare(process_t *p) {
    uint64_t f;
    if(table_lock(p, &f) == NULL)
        return -ENOMEM;
    spin_unlock_irqrestore(&p->h_lock, f);
    return 0;
}

void handle_drop(kobject_t *obj) {
    if(obj == NULL)
        return;
    int left = __atomic_sub_fetch(&obj->handles, 1, __ATOMIC_ACQ_REL);
    ASSERT(left >= 0);
    if(left == 0 && obj->ops && obj->ops->on_zero_handles)
        obj->ops->on_zero_handles(obj);
    kobj_put(obj);
}

int handle_create(process_t *p, kobject_t *o, uint32_t rights) {
    uint64_t f;
    handle_table_t *t;
    int i = free_entry_lock(p, &t, &f);
    if(i < 0)
        return i;
    __atomic_add_fetch(&o->handles, 1, __ATOMIC_ACQ_REL);
    t->e[i].obj = kobj_get(o);
    t->e[i].rights = rights & H_RIGHTS_ALL;
    t->used++;
    int h = value_of(i, t->e[i].gen);
    spin_unlock_irqrestore(&p->h_lock, f);
    return h;
}

int handle_install(process_t *p, kobject_t *obj, uint32_t rights) {
    uint64_t f;
    handle_table_t *t;
    int i = free_entry_lock(p, &t, &f);
    if(i < 0)
        return i;
    t->e[i].obj = obj;
    t->e[i].rights = rights & H_RIGHTS_ALL;
    t->used++;
    int h = value_of(i, t->e[i].gen);
    spin_unlock_irqrestore(&p->h_lock, f);
    return h;
}

int handle_get(process_t *p, int h, uint32_t type, uint32_t need, kobject_t **obj, uint32_t *rights) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_entry_t *e = lookup(p->handles, h);
    int r = 0;
    if(e == NULL)
        r = -EBADF;
    else if(type && e->obj->type != type)
        r = -EINVAL;
    else if((e->rights & need) != need)
        r = -EACCES;
    else {
        *obj = kobj_get(e->obj);
        if(rights)
            *rights = e->rights;
    }
    spin_unlock_irqrestore(&p->h_lock, f);
    return r;
}

int handle_close(process_t *p, int h) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_entry_t *e = lookup(p->handles, h);
    kobject_t *obj = e ? e->obj : NULL;
    if(e)
        free_entry(p->handles, e);
    spin_unlock_irqrestore(&p->h_lock, f);
    if(obj == NULL)
        return -EBADF;
    kobj_cancel_waits(obj, p, h);
    handle_drop(obj);
    return 0;
}

int handle_is_open(process_t *p, int h, kobject_t *obj) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_entry_t *e = lookup(p->handles, h);
    int r = e && e->obj == obj;
    spin_unlock_irqrestore(&p->h_lock, f);
    return r;
}

int handle_take(process_t *p, int h, kobject_t **obj, uint32_t *rights) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_entry_t *e = lookup(p->handles, h);
    int r = 0;
    if(e == NULL)
        r = -EBADF;
    else if(!(e->rights & H_RIGHT_TRANSFER))
        r = -EACCES;
    else {
        *obj = e->obj;          // its reference and handle count go to the caller
        if(rights)
            *rights = e->rights;
        free_entry(p->handles, e);
    }
    spin_unlock_irqrestore(&p->h_lock, f);
    if(r == 0)
        kobj_cancel_waits(*obj, p, h);      // the handle left this table
    return r;
}

handle_table_t *handle_table_detach(process_t *p, int dead) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_table_t *t = p->handles;
    p->handles = NULL;
    if(dead)
        p->h_dead = 1;
    spin_unlock_irqrestore(&p->h_lock, f);
    return t;
}

void handle_table_free(handle_table_t *t) {
    if(t == NULL)
        return;
    for(int i = 0; i < t->size; i++)
        if(t->e[i].obj)
            handle_drop(t->e[i].obj);
    kfree(t);
}

int handle_count(process_t *p) {
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    int n = p->handles ? p->handles->used : 0;
    spin_unlock_irqrestore(&p->h_lock, f);
    return n;
}

void handle_table_release(process_t *p, int dead) {
    handle_table_free(handle_table_detach(p, dead));
}

/* ---- /proc/<pid>/handles ---- */

typedef struct {
    kobject_t *obj;             // a reference of ours
    uint32_t rights;
    int value;
} handle_copy_t;

static void rights_str(uint32_t r, char *out) {
    static const char letters[] = "rwmdtWsk";   // READ WRITE MAP DUPLICATE TRANSFER WAIT SIGNAL DESTROY
    for(int i = 0; i < 8; i++)
        out[i] = (r & (1u << i)) ? letters[i] : '-';
    out[8] = 0;
}

int handle_text(int pid, textbuf_t *t) {
    process_t *p = proc_get(pid);
    if(p == NULL)
        return -ENOENT;
    // Copied with a reference each under the table lock, printed without it
    // (get_signals and describe may take other locks)
    handle_copy_t *list = kmalloc(HANDLE_MAX * sizeof(handle_copy_t));
    if(list == NULL) {
        proc_put(p);
        return -ENOMEM;
    }
    int n = 0;
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_table_t *tab = p->handles;
    for(int i = 0; tab && i < tab->size; i++) {
        handle_entry_t *e = &tab->e[i];
        if(e->obj == NULL)
            continue;
        list[n].obj = kobj_get(e->obj);
        list[n].rights = e->rights;
        list[n].value = value_of(i, e->gen);
        n++;
    }
    spin_unlock_irqrestore(&p->h_lock, f);
    proc_put(p);

    tb_printf(t, "Handle   Type     Koid     Rights   Signals    Handles Peer     Info\n");
    for(int i = 0; i < n; i++) {
        kobject_t *o = list[i].obj;
        kobj_desc_t d;
        kobj_describe(o, &d);
        char r[9], peer[24];
        rights_str(list[i].rights, r);
        if(d.peer)
            snprintf(peer, sizeof(peer), "%lu", (unsigned long) d.peer);
        else
            strcpy(peer, "-");
        tb_printf(t, "%-8d %-8s %-8lu %s 0x%08x %-7d %-8s %s\n", list[i].value, kobj_type_name(o->type),
                  (unsigned long) o->koid, r, kobj_signals(o), __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE),
                  peer, d.info);
    }
    // The last reference may go here (the owner closed it meanwhile): no locks held
    for(int i = 0; i < n; i++)
        kobj_put(list[i].obj);
    kfree(list);
    return 0;
}

/* ---- System calls ---- */

static int user_ok(uint64_t addr, size_t len, int write) {
    return vmm_user_ok(proc_pdir(get_cur_proc()), addr, len, write);
}

// The rights of a duplicate: a subset of old, or the same
static int new_rights(uint32_t old, uint32_t want, uint32_t *out) {
    if(want == H_RIGHT_SAME_RIGHTS) {
        *out = old;
        return 0;
    }
    if(want & ~old)
        return -EINVAL;
    *out = want;
    return 0;
}

uint64_t sys_h_close(uint64_t h) {
    return (uint64_t) (int64_t) handle_close(get_cur_proc(), (int) h);
}

uint64_t sys_h_duplicate(uint64_t h, uint64_t rights) {
    process_t *p = get_cur_proc();
    kobject_t *o;
    uint32_t old, r;
    int err = handle_get(p, (int) h, 0, H_RIGHT_DUPLICATE, &o, &old);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    err = new_rights(old, (uint32_t) rights, &r);
    if(err == 0)
        err = handle_create(p, o, r);
    kobj_put(o);
    return (uint64_t) (int64_t) err;
}

// The same entry with other rights and a new value: can't fail for lack of room
uint64_t sys_h_replace(uint64_t h, uint64_t rights) {
    process_t *p = get_cur_proc();
    uint64_t f = spin_lock_irqsave(&p->h_lock);
    handle_entry_t *e = lookup(p->handles, (int) h);
    kobject_t *obj = NULL;
    int r;
    uint32_t nr;
    if(e == NULL)
        r = -EBADF;
    else if((r = new_rights(e->rights, (uint32_t) rights, &nr)) == 0) {
        e->rights = nr;
        e->gen = e->gen >= GEN_MAX ? 1 : e->gen + 1;
        r = value_of((int) (e - p->handles->e), e->gen);
        obj = kobj_get(e->obj);
    }
    spin_unlock_irqrestore(&p->h_lock, f);
    if(obj) {
        // The old value is closed: waits through it end
        kobj_cancel_waits(obj, p, (int) h);
        kobj_put(obj);
    }
    return (uint64_t) (int64_t) r;
}

/**
 * Waits until one of objs[i] (reached through handle hv[i] of p) has a signal
 * of masks[i]. pending[i] gets the signals of each. timeout < 0: forever, 0:
 * only a check. Returns how many are satisfied, -ETIMEDOUT, -EINTR (a signal,
 * or killed), -ECANCELED (another thread closed one of the handles: its
 * pending has H_SIGNAL_HANDLE_CLOSED)
 */
static int wait_objects(process_t *p, int n, const int *hv, kobject_t **objs, uint32_t *masks,
                        uint32_t *pending, kobj_observer_t *obs, int64_t timeout_ns) {
    uint64_t deadline = timeout_ns > 0 ? clock_ns() + (uint64_t) timeout_ns : 0;
    kobj_waiter_t w;
    kobj_waiter_init(&w);
    int observing = 0;
    int ret;
    while(1) {
        uint32_t seq = waitq_seq(&w.wq);
        if(__atomic_load_n(&w.cancelled, __ATOMIC_ACQUIRE)) {
            for(int i = 0; i < n; i++) {
                pending[i] = kobj_signals(objs[i]);
                if(__atomic_load_n(&obs[i].cancelled, __ATOMIC_ACQUIRE))
                    pending[i] |= H_SIGNAL_HANDLE_CLOSED;
            }
            ret = -ECANCELED;
            break;
        }
        int count = 0;
        for(int i = 0; i < n; i++) {
            pending[i] = kobj_signals(objs[i]);
            if(pending[i] & masks[i])
                count++;
        }
        if(count) {
            ret = count;
            break;
        }
        if(timeout_ns == 0) {
            ret = -ETIMEDOUT;
            break;
        }
        // Listed before the next check, so no signal after it is missed
        if(!observing) {
            for(int i = 0; i < n; i++)
                kobj_observe(objs[i], &obs[i], masks[i], &w, p, hv[i]);
            observing = 1;
            // A handle closed before its observer was listed: the closer
            // found nobody to cancel, so cancel here
            for(int i = 0; i < n; i++)
                if(!handle_is_open(p, hv[i], objs[i])) {
                    obs[i].cancelled = 1;
                    w.cancelled = 1;
                }
            continue;
        }
        uint64_t left = 0;
        if(deadline) {
            uint64_t now = clock_ns();
            if(now >= deadline) {
                ret = -ETIMEDOUT;
                break;
            }
            left = deadline - now;
        }
        uint64_t f = irq_save();
        waitq_reason("handles");
        int r = waitq_sleep_seq(&w.wq, seq, left);
        irq_restore(f);
        if(r < 0) {
            ret = -EINTR;
            break;
        }
    }
    if(observing)
        for(int i = 0; i < n; i++)
            kobj_unobserve(&obs[i]);
    kobj_waiter_done(&w);
    return ret;
}

uint64_t sys_h_wait_one(uint64_t h, uint64_t signals, uint64_t timeout, uint64_t observed) {
    process_t *p = get_cur_proc();
    if(observed && !user_ok(observed, sizeof(uint32_t), 1))
        return (uint64_t) -EFAULT;
    kobject_t *o;
    int err = handle_get(p, (int) h, 0, H_RIGHT_WAIT, &o, NULL);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    uint32_t mask = (uint32_t) signals, pending = 0;
    kobj_observer_t obs;
    int hv = (int) h;
    int r = wait_objects(p, 1, &hv, &o, &mask, &pending, &obs, (int64_t) timeout);
    kobj_put(o);
    if(observed && user_ok(observed, sizeof(uint32_t), 1))
        *(uint32_t *) observed = pending;
    return (uint64_t) (int64_t) (r > 0 ? 0 : r);
}

#define WAIT_ON_STACK   8       // items: more need an allocation

/**
 * h_wait_many; with sig not NULL also h_signal_wait: signals it first (clear,
 * set) and honours the flags of the items
 */
static uint64_t wait_many(uint64_t items, uint64_t count, uint64_t timeout, kobject_t *sig,
                          uint32_t clear, uint32_t set, int use_flags) {
    process_t *p = get_cur_proc();
    int n = (int) count;
    if(count == 0 || count > H_WAIT_MANY_MAX)
        return (uint64_t) -EINVAL;
    if(!user_ok(items, n * sizeof(h_wait_item_t), 1))
        return (uint64_t) -EFAULT;
    // The arrays wait_objects wants, in one piece
    size_t size = n * (sizeof(kobject_t *) + 3 * sizeof(uint32_t) + sizeof(int) + sizeof(kobj_observer_t));
    uint64_t small[WAIT_ON_STACK * (sizeof(kobject_t *) + 3 * sizeof(uint32_t) + sizeof(int) +
                                    sizeof(kobj_observer_t)) / sizeof(uint64_t)];
    uint8_t *mem = n <= WAIT_ON_STACK ? (uint8_t *) small : kmalloc(size);
    if(mem == NULL)
        return (uint64_t) -ENOMEM;
    kobj_observer_t *obs = (kobj_observer_t *) mem;
    kobject_t **objs = (kobject_t **) (obs + n);
    uint32_t *masks = (uint32_t *) (objs + n);
    uint32_t *pending = masks + n;
    uint32_t *take = pending + n;       // the signals to clear (H_WAIT_CLEAR)
    int *hv = (int *) (take + n);
    h_wait_item_t *it = (h_wait_item_t *) items;
    int r = 0, got = 0;
    for(; got < n; got++) {
        uint32_t flags = use_flags ? it[got].flags : 0;
        masks[got] = it[got].waitfor;
        hv[got] = it[got].handle;
        take[got] = 0;
        if(flags & ~H_WAIT_CLEAR) {
            r = -EINVAL;
            break;
        }
        if((r = handle_get(p, hv[got], 0, H_RIGHT_WAIT | (flags ? H_RIGHT_SIGNAL : 0), &objs[got], NULL)) < 0)
            break;
        if(flags)
            take[got] = masks[got] & (H_SIGNAL_USER_ALL | objs[got]->ops->user_signals);
    }
    if(r == 0 && sig) {
        // Going to sleep: who this wakes takes over the CPU (sched.c select_cpu)
        thread_t *t = get_cur_thread();
        int ready = 0;
        for(int i = 0; i < n && !ready; i++)
            ready = (kobj_signals(objs[i]) & masks[i]) != 0;
        t->wake_here = !ready && timeout != 0;
        kobj_signal(sig, clear, set);
        t->wake_here = 0;
    }
    if(r == 0)
        r = wait_objects(p, n, hv, objs, masks, pending, obs, (int64_t) timeout);
    for(int i = 0; i < got; i++) {
        if(r > 0 && (pending[i] & take[i]))
            kobj_take_signals(objs[i], pending[i] & take[i]);
        kobj_put(objs[i]);
    }
    // The caller's memory may have changed meanwhile (another thread): check again
    if(got == n && user_ok(items, n * sizeof(h_wait_item_t), 1))
        for(int i = 0; i < n; i++)
            it[i].pending = pending[i];
    if(mem != (uint8_t *) small)
        kfree(mem);
    // It didn't have to sleep after all: the thread it woke waits on this CPU
    if(sig) {
        preempt_disable();
        int yield = sched_need_resched();
        preempt_enable();
        if(yield)
            sched_yield();
    }
    return (uint64_t) (int64_t) r;
}

uint64_t sys_h_wait_many(uint64_t items, uint64_t count, uint64_t timeout) {
    return wait_many(items, count, timeout, NULL, 0, 0, 0);
}

// The object of h, whose signals clear and set h_signal may change, referenced
static int get_to_signal(uint64_t h, uint64_t clear, uint64_t set, kobject_t **o) {
    int err = handle_get(get_cur_proc(), (int) h, 0, H_RIGHT_SIGNAL, o, NULL);
    if(err < 0)
        return err;
    uint32_t allowed = H_SIGNAL_USER_ALL | ((*o)->ops ? (*o)->ops->user_signals : 0);
    if((clear | set) & ~(uint64_t) allowed) {
        kobj_put(*o);
        return -EINVAL;
    }
    return 0;
}

uint64_t sys_h_signal_wait(uint64_t h, uint64_t clear, uint64_t set, uint64_t items, uint64_t count,
                           uint64_t timeout) {
    kobject_t *o = NULL;
    int err = h == H_INVALID ? 0 : get_to_signal(h, clear, set, &o);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    uint64_t r = wait_many(items, count, timeout, o, (uint32_t) clear, (uint32_t) set, 1);
    kobj_put(o);
    return r;
}

uint64_t sys_h_signal(uint64_t h, uint64_t clear, uint64_t set) {
    kobject_t *o;
    int err = get_to_signal(h, clear, set, &o);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    kobj_signal(o, (uint32_t) clear, (uint32_t) set);
    kobj_put(o);
    return 0;
}

uint64_t sys_h_info(uint64_t h, uint64_t info) {
    if(!user_ok(info, sizeof(h_info_t), 1))
        return (uint64_t) -EFAULT;
    kobject_t *o;
    uint32_t rights;
    int err = handle_get(get_cur_proc(), (int) h, 0, 0, &o, &rights);
    if(err < 0)
        return (uint64_t) (int64_t) err;
    h_info_t i;
    memset(&i, 0, sizeof(i));
    i.type = o->type;
    i.rights = rights;
    i.koid = o->koid;
    i.signals = kobj_signals(o);
    i.handles = (uint32_t) __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE);
    kobj_put(o);
    if(!user_ok(info, sizeof(h_info_t), 1))
        return (uint64_t) -EFAULT;
    memcpy((void *) info, &i, sizeof(i));
    return 0;
}

/* ---- Event: only signals (SIGNALED and the user bits) ---- */

typedef struct event {
    kobject_t obj;
} event_t;

static void event_destroy(kobject_t *o) {
    kfree(o);
}

static const kobject_ops_t event_ops = {
    .name = "event",
    .destroy = event_destroy,
    .user_signals = H_SIGNAL_SIGNALED,
};

uint64_t sys_event_create(uint64_t flags) {
    if(flags)
        return (uint64_t) -EINVAL;
    event_t *e = kmalloc(sizeof(event_t));
    if(e == NULL)
        return (uint64_t) -ENOMEM;
    kobj_init(&e->obj, H_TYPE_EVENT, &event_ops, 0);
    int h = handle_create(get_cur_proc(), &e->obj, H_RIGHTS_EVENT);
    kobj_put(&e->obj);
    return (uint64_t) (int64_t) h;
}
