#ifndef PROC_KOBJECT_H
#define PROC_KOBJECT_H

#include <types.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <shared/handle.h>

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
 * Locks: the lock of kobject_t.src guards signals and the observer list only. It is
 * taken with interrupts off, so kobj_signal works in any context (interrupt
 * handlers too). Under it only the observers' own locks are taken: a waiting thread's
 * waitq, a port's queue (kernel/proc/port.c), an event that subscribed (kernel/proc/event.c). ops callbacks never run under it.
 */

struct kobject;
struct kobj_observer;

/*
 * A signal source: who watches one thing whose state changes (kobj_observer_t
 * below). Every object has its own; what is behind an open file (one direction
 * of a pipe, a terminal, a socket) has one too, and the file's object points to it
 * (ops->source), so a change wakes exactly those who watch that thing. Whoever
 * changes the state calls sigsrc_notify after the change. A zeroed one is valid.
 */
typedef struct sigsrc {
    spinlock_t lock;
    struct kobj_observer *observers;
} sigsrc_t;

#define SIGSRC_INIT(name)   {SPINLOCK_INIT(name), NULL}

/*
 * News (H_SIGNAL_NEWS): what happens to a thing and leaves no state to look at. For
 * programs to subscribe to it (kernel/proc/event.c), whoever changes the thing calls
 *     sigsrc_notify(&its_source, H_SIGNAL_CHANGED);
 * after the change, and ops->news of its objects says that this type has it. Without
 * a subscriber it costs one load. That is all of it: no call, no list, no memory
 * of its own. What is new about it is asked with object_query or by reading.
 */

#define SIG_ANY     (~H_SIGNAL_NEWS)

/*
 * Tells the observers of src that signals of may_set may have become set, or
 * came again (more data): those that wait for one of them look at the object
 * (kobj_signals). SIG_ANY when it can be any state. Any context, also under the
 * locks of the thing itself: nothing here takes them. The files' ops->poll
 * must see the change already
 */
void sigsrc_notify(sigsrc_t *src, uint32_t may_set);

// What describe() fills in for people to read (mx_handle_record_t, mx_object_record_t)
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
    // stored word. Called without locks, may take its own (and sleep). Whoever
    // changes what it returns calls sigsrc_notify on the object's source
    uint32_t (*get_signals)(struct kobject *o);
    // Optional: where its observers go instead of its own list (the same one
    // as long as the object lives)
    sigsrc_t *(*source)(struct kobject *o);
    // Optional: the news it can have (H_SIGNAL_NEWS); others can't be subscribed to
    uint32_t (*news)(struct kobject *o);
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
    sigsrc_t src;                   // its lock guards signals too
    volatile uint32_t signals;
    struct kobject *all_next, *all_prev;    // every live object (MX_INFO_OBJECTS)
} kobject_t;

// H_TYPE_* values are below this (the per-type counters)
#define KOBJ_TYPES      MX_OBJ_TYPE_COUNT

// refs = 1 (the caller's), handles = 0
void kobj_init(kobject_t *o, uint32_t type, const kobject_ops_t *ops, uint32_t signals);
kobject_t *kobj_get(kobject_t *o);      // o (NULL is fine)
// A reference unless the last one is already gone (NULL then). Only where
// something keeps the memory of o from being freed meanwhile
kobject_t *kobj_tryget(kobject_t *o);
void kobj_put(kobject_t *o);            // may call ops->destroy: thread context, no spinlocks
// signals = (signals & ~clear) | set, then tells the observers of the bits set
void kobj_signal(kobject_t *o, uint32_t clear, uint32_t set);
// Clears the signals of mask that are set and returns them (of several waiters one gets each)
uint32_t kobj_take_signals(kobject_t *o, uint32_t mask);
// The signals now: the stored word | ops->get_signals
uint32_t kobj_signals(kobject_t *o);

/*
 * Watching an object: an observer in the list of its source. Two kinds:
 *   - a waiting thread (kobj_wait): the thread holds a reference to the object
 *     and takes its observers out itself;
 *   - a binding of a port (kernel/proc/port.c): it stays while nobody waits and
 *     holds no reference, so watching a file or an object never keeps it alive.
 *     When the handle it was made through is closed, or the object dies, it is
 *     detached: ops->detached and then, without locks, ops->release;
 *   - a subscription of an event (kernel/proc/event.c): the same.
 */
typedef struct kobj_observer_ops {
    // Signals of may_set may be set (matched against the mask already).
    // Under the source's lock, any context
    void (*notify)(struct kobj_observer *obs, uint32_t may_set);
    // Its handle was closed: 1 to take it out of the list, 0 it stays (both under the lock)
    int (*closed)(struct kobj_observer *obs);
    // Just taken out of the list, under the source's lock; NULL: its owner holds
    // references and always takes it out before the object goes
    void (*detached)(struct kobj_observer *obs);
    void (*release)(struct kobj_observer *obs);     // after detached, no locks held
} kobj_observer_ops_t;

typedef struct kobj_observer {
    struct kobj_observer *next, *prev;
    const kobj_observer_ops_t *ops;
    kobject_t *obj;
    sigsrc_t *src;                  // the list it is in (NULL: none)
    uint32_t mask;                  // signals it waits for
    const void *owner;              // the handle watched through: table owner + value
    int handle;                     // (owner NULL: none, the number means nothing here)
} kobj_observer_t;

// Into the list of o's source; ops, mask, owner, handle are set. From then on it is told
void kobj_observe(kobject_t *o, kobj_observer_t *obs);
// Out of the list if it is still there: 1, and ops->detached ran (not
// release). The caller holds a reference to the object
int kobj_unobserve(kobj_observer_t *obs);
// Another mask, the observer being in the list or not
void kobj_observe_mask(kobj_observer_t *obs, uint32_t mask);
/*
 * Handle h of owner was closed (or moved, or replaced): the waits through it
 * end with ECANCELED and the port bindings made through it go away. The closer
 * calls it after removing the table entry, with a reference to o; who observes
 * checks its handle again after kobj_observe, so one of the two always sees the other
 */
void kobj_cancel_waits(kobject_t *o, const void *owner, int handle);

/*
 * Waits until one of n objects has a signal of its mask. The caller holds a
 * reference to each object; owner and handle: the handle it came from (owner NULL:
 * none). pending gets the signals of each. timeout_ns < 0: forever, 0: only a
 * check. what names the wait in MX_INFO_WAITS. Returns how many are
 * satisfied, -ETIMEDOUT, -EINTR (a signal, or killed), -ECANCELED (another thread
 * closed one of the handles: its pending has H_SIGNAL_HANDLE_CLOSED). n 0: sleeps
 */
struct kobj_waiter;
typedef struct kobj_wait_item {
    kobject_t *obj;
    uint32_t mask;
    uint32_t pending;               // out
    const void *owner;
    int handle;
    // Of kobj_wait
    volatile int cancelled;
    struct kobj_waiter *w;
    kobj_observer_t obs;
} kobj_wait_item_t;

int kobj_wait(kobj_wait_item_t *items, int n, int64_t timeout_ns, const char *what);
// One object without a handle: 0 when a signal of mask is there, else as above
int kobj_wait_signal(kobject_t *o, uint32_t mask, int64_t timeout_ns, const char *what);

// "event", "channel"... ("?" for an unknown type)
const char *kobj_type_name(uint32_t type);
// d for o: zeroed, then ops->describe (no locks held, o referenced)
void kobj_describe(kobject_t *o, kobj_desc_t *d);
// Every live object, the oldest first (MX_INFO_OBJECTS). The signals are the stored
// word only: the state of a file isn't asked for
struct info_buf;
void kobj_list(struct info_buf *b);
void kobj_stats(struct info_buf *b);        // MX_INFO_OBJECT_STATS

#endif
