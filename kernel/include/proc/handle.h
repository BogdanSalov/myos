#ifndef PROC_HANDLE_H
#define PROC_HANDLE_H

#include <types.h>
#include <proc/kobject.h>

/*
 * The handle table of a process (kernel/proc/handle.c). Allocated on first use
 * (process_t.handles, guarded by process_t.h_lock), HANDLE_MAX entries.
 * All functions return a handle value / 0, or a negative errno:
 *   -EBADF no such handle, -EACCES a right is missing, -EINVAL wrong type,
 *   -EMFILE the table is full, -ENOMEM no table.
 * Callbacks (destroy, on_zero_handles) run after the table lock is released.
 */

struct proc;

#define HANDLE_MAX      1024

// A new handle to o: takes its own reference and counts a handle (handles++)
int handle_create(struct proc *p, kobject_t *o, uint32_t rights);
/*
 * The object of handle h with a new reference (kobj_put when done). type 0:
 * any type. need: rights h must have (all of them). rights (may be NULL): the
 * handle's rights
 */
int handle_get(struct proc *p, int h, uint32_t type, uint32_t need, kobject_t **obj, uint32_t *rights);
int handle_close(struct proc *p, int h);
// h is open in p's table and names obj
int handle_is_open(struct proc *p, int h, kobject_t *obj);

/*
 * Moving a handle (channel messages): handle_take removes h from the table
 * (it must have H_RIGHT_TRANSFER); the caller owns its reference and the
 * handle count stays (the handle is in flight). Then exactly one of:
 *   handle_install: into a table (a process, or back on failure); consumes
 *     the reference on success, the caller keeps it on error
 *   handle_drop: the in-flight handle is closed (handles--, the reference put)
 */
int handle_take(struct proc *p, int h, kobject_t **obj, uint32_t *rights);
int handle_install(struct proc *p, kobject_t *obj, uint32_t rights);
void handle_drop(kobject_t *obj);
// A handle in no table (obj, counted and referenced), for a file that stands for the
// object (kernel/fs/objfile.c). Ended with handle_drop
kobject_t *handle_hold(kobject_t *obj);

// Makes p's table now if it has none (installs grow it: they fail when it is
// full, or without memory)
int handle_table_prepare(struct proc *p);

/*
 * Closes every handle of p (may sleep in callbacks). dead: the process ends,
 * no new table can be made (exit); 0: exec (the new program starts empty)
 */
void handle_table_release(struct proc *p, int dead);
// The same in two steps: detach under any lock (sched_lock too), free without
struct handle_table *handle_table_detach(struct proc *p, int dead);
// Open handles of p (h_lock is a leaf: fine under sched_lock)
int handle_count(struct proc *p);
void handle_table_free(struct handle_table *t);

/*
 * /proc/<pid>/handles: a header, then one line per handle: value, type,
 * koid, rights (letters rwmdtWsk, '-' for a missing one), signals now, the
 * object's handle count, the peer's koid ("-": none), the type's details.
 * -ENOENT: no such process
 */
int handle_text(int pid, textbuf_t *t);

// The system calls (kernel/arch/x86_64/syscall.c tables)
uint64_t sys_h_close(uint64_t h);
uint64_t sys_h_duplicate(uint64_t h, uint64_t rights);
uint64_t sys_h_replace(uint64_t h, uint64_t rights);
uint64_t sys_h_wait_one(uint64_t h, uint64_t signals, uint64_t timeout, uint64_t observed);
uint64_t sys_h_wait_many(uint64_t items, uint64_t count, uint64_t timeout);
uint64_t sys_h_signal(uint64_t h, uint64_t clear, uint64_t set);
uint64_t sys_h_signal_wait(uint64_t h, uint64_t clear, uint64_t set, uint64_t items, uint64_t count,
                           uint64_t timeout);
uint64_t sys_h_info(uint64_t h, uint64_t info);
uint64_t sys_event_create(uint64_t flags);

#endif
