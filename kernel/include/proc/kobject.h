#ifndef PROC_KOBJECT_H
#define PROC_KOBJECT_H

#include <types.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <shared/handle.h>
#include <fs/textbuf.h>

/*
 * Kernel objects behind handles (kernel/include/shared/handle.h for the user side).
 *
 * Every object type embeds a kobject_t as its FIRST member and has a static
 * kobject_ops_t. Life:
 *   - refs: kernel references (kobj_get/kobj_put). Every handle holds one, and
 *     so does any code using the object; the last kobj_put calls ops->destroy.
 *   - handles: handles to it in all tables, plus taken handles in flight
 *     (handle_take: a handle sitting in a channel message still counts). When
 *     it reaches 0, ops->on_zero_handles runs (a channel tells its peer).
 *   - signals: a 32-bit state word (H_SIGNAL_*). kobj_signal() changes it and
 *     wakes the h_wait_one/h_wait_many callers waiting on matching bits.
 *
 * Creating one:
 *     my_t *m = kmalloc(sizeof(my_t));
 *     kobj_init(&m->obj, H_TYPE_X, &my_ops, initial_signals);   // refs = 1
 *     int h = handle_create(p, &m->obj, rights);                 // + 1 ref
 *     kobj_put(&m->obj);                                         // the creator's
 *     return h;           // < 0: the put above already destroyed it
 *
 * Locks: kobject_t.lock guards signals and the observer list only. It is
 * taken with interrupts off, so kobj_signal works in any context (interrupt
 * handlers too); it is a leaf lock except for the waiters' waitq locks taken
 * under it. ops callbacks never run under it.
 */

struct kobject;
struct kobj_observer;

// What describe() fills in for /proc/<pid>/handles
typedef struct kobj_desc {
    uint64_t peer;                  // a related object's koid (channel: the other end), 0: none
    char info[48];                  // the type's details ("queued=2", "pid=12"...), "" for none
} kobj_desc_t;

typedef struct kobject_ops {
    const char *name;
    // Last reference gone: free the object (thread context, no spinlocks held)
    void (*destroy)(struct kobject *o);
    // Optional: the last handle was closed (thread context, no spinlocks held)
    void (*on_zero_handles)(struct kobject *o);
    // Optional: signals computed now (e.g. vfs_poll of a file), ORed with the
    // stored word. Called without locks, may take its own. Waiters on such an
    // object are also woken by poll_notify() (kernel/fs/poll.c), and kobj_signal(o, 0, 0)
    // wakes them too
    uint32_t (*get_signals)(struct kobject *o);
    // Bits besides H_SIGNAL_USER_ALL that h_signal may change (event: SIGNALED)
    uint32_t user_signals;
    // Optional: details for /proc (d is zeroed). Called with a reference held
    // and no locks, may take its own
    void (*describe)(struct kobject *o, kobj_desc_t *d);
} kobject_ops_t;

typedef struct kobject {
    const kobject_ops_t *ops;
    uint32_t type;                  // H_TYPE_*
    uint64_t koid;                  // unique id, never reused
    volatile int refs;
    volatile int handles;
    spinlock_t lock;                // signals, observers
    volatile uint32_t signals;
    struct kobj_observer *observers;
    struct kobject *all_next, *all_prev;    // every live object (/proc/kobjects)
} kobject_t;

// H_TYPE_* values are below this (the per-type counters)
#define KOBJ_TYPES      14

// refs = 1 (the caller's), handles = 0
void kobj_init(kobject_t *o, uint32_t type, const kobject_ops_t *ops, uint32_t signals);
kobject_t *kobj_get(kobject_t *o);      // o (NULL is fine)
void kobj_put(kobject_t *o);            // may call ops->destroy: thread context, no spinlocks
// signals = (signals & ~clear) | set, then wakes the waiters it satisfies.
// clear = set = 0 wakes every waiter of o (a get_signals object changed)
void kobj_signal(kobject_t *o, uint32_t clear, uint32_t set);
// Clears the signals of mask that are set and returns them (of several waiters one gets each)
uint32_t kobj_take_signals(kobject_t *o, uint32_t mask);
// The signals now: the stored word | ops->get_signals
uint32_t kobj_signals(kobject_t *o);

/*
 * Waiting on several objects (h_wait_many): one kobj_waiter_t per waiting
 * thread with its own wait queue, and one observer per object, in the
 * object's list. kobj_signal wakes the waiter of each observer whose mask
 * matches the new signals. Use:
 *     kobj_waiter_init(&w);
 *     kobj_observe(o, &obs[i], mask, &w, p, h); // for each object
 *     check each handle is still open, else cancelled
 *     while(1) {
 *         uint32_t seq = waitq_seq(&w.wq);
 *         if(w.cancelled) break;                  // obs[i].cancelled says which
 *         if(any kobj_signals(o) & mask) break;
 *         sleep: waitq_sleep_seq(&w.wq, seq, timeout) with interrupts off
 *     }
 *     kobj_unobserve(&obs[i]);                   // for each, before w goes
 *     kobj_waiter_done(&w);
 */
typedef struct kobj_waiter {
    waitq_t wq;
    volatile int cancelled;         // the handle of one of its observers was closed
    int on_poll;                    // in the list woken by poll_notify
    struct kobj_waiter *poll_next, *poll_prev;
} kobj_waiter_t;

typedef struct kobj_observer {
    struct kobj_observer *next, *prev;
    kobject_t *obj;
    uint32_t mask;
    kobj_waiter_t *w;
    const void *owner;              // the handle waited through: table owner + value
    int handle;
    volatile int cancelled;         // that handle was closed (kobj_cancel_waits)
} kobj_observer_t;

void kobj_waiter_init(kobj_waiter_t *w);
void kobj_waiter_done(kobj_waiter_t *w);
// owner + handle: the handle the waiter reached o through (NULL: none)
void kobj_observe(kobject_t *o, kobj_observer_t *obs, uint32_t mask, kobj_waiter_t *w,
                  const void *owner, int handle);
void kobj_unobserve(kobj_observer_t *obs);
/*
 * Handle h of owner was closed (or moved, or replaced): the waits through it
 * end with ECANCELED. The closer calls it after removing the table entry; a
 * waiter checks its handles again after kobj_observe, so one of the two
 * always sees the other
 */
void kobj_cancel_waits(kobject_t *o, const void *owner, int handle);

// From poll_notify(): wakes the waiters on objects with get_signals
void kobj_poll_notify(void);

// "event", "channel"... ("?" for an unknown type)
const char *kobj_type_name(uint32_t type);
// d for o: zeroed, then ops->describe (no locks held, o referenced)
void kobj_describe(kobject_t *o, kobj_desc_t *d);
/*
 * /proc/kobjects: live and created objects per type, then one line per live
 * object (koid type refs handles signals peer info; peer and info from
 * describe, like /proc/<pid>/handles). The signals are the stored word only
 * (the list lock is held while copying: get_signals can't run there)
 */
void kobj_text(textbuf_t *t);

#endif
