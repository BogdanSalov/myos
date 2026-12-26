#ifndef PROC_TASK_H
#define PROC_TASK_H

#include <types.h>
#include <proc/kobject.h>
#include <proc/info.h>

/*
 * Process and thread objects behind handles (kernel/proc/task.c,
 * kernel/include/shared/handle.h). A process_t / thread_t holds one reference to its
 * object (hobj, made on first use); the object points back to its process only
 * while that is in the process list (sched_lock), and owns one that hasn't
 * started, or a thread that hasn't.
 */

struct proc;
struct thread;

// Thread t stopped, and p with it if p->state is PROC_STOPPED: TERMINATED (sched_lock held)
void task_exited_locked(struct proc *p, struct thread *t);
// t got another id (exec: sched_take_main; sched_lock held)
void task_thread_renamed(struct thread *t);
// p leaves the process list (sched_lock held): its object, to kobj_put after unlocking
kobject_t *task_proc_detach(struct proc *p);
// The last reference of p / t goes: their objects (any context, only kfree)
void task_proc_free(struct proc *p);
void task_thread_free(struct thread *t);
// exec: the startup handle values mean nothing to the new program
void task_exec(struct proc *p);
// p ended and the kernel may reap it now (spawned by handle, no handle left; sched_lock held)
int task_reap_ready(struct proc *p);

// The process behind its object, referenced (proc_put); NULL: not started, or gone
struct proc *task_process(kobject_t *o);
// The object of process pid, referenced, made if it has none: 0, -ENOENT, -ENOMEM
int task_process_object(int pid, kobject_t **out);
// MX_INFO_PROCESS, MX_INFO_THREAD
int task_process_info(kobject_t *o, info_buf_t *b);
int task_thread_info(kobject_t *o, info_buf_t *b);

/*
 * h_process_spawn, in steps (kernel/arch/x86_64/syscall.c copies the arguments):
 *   task_spawn_begin: the object, the caller's handle to it (not with
 *     TASK_SPAWN_NO_HANDLE), the handles to pass checked
 *   start_proc_opts with setup = task_spawn_setup, ctx = the task_spawn_t: the program
 *     is loaded, the handles move to it
 *   on failure task_spawn_abort, else task_spawn_done: the handle is s->handle
 */
typedef struct task_spawn {
    kobject_t *obj;                 // the new process's object (our reference)
    int handle;                     // the caller's handle to it
    uint32_t n;
    int32_t hv[H_SPAWN_MAX_HANDLES];    // the handles to pass, in the caller's table
} task_spawn_t;

#define TASK_SPAWN_NO_HANDLE 1      // spawn (1000): no handle for the caller, no autoreap
int task_spawn_begin(task_spawn_t *s, const int32_t *hv, uint32_t n, int flags);
int task_spawn_setup(struct proc *child, void *ctx);
void task_spawn_abort(task_spawn_t *s);
void task_spawn_done(task_spawn_t *s);

// The system calls (kernel/arch/x86_64/syscall.c tables; process_spawn is there)
uint64_t sys_process_self(void);
uint64_t sys_thread_self(void);
uint64_t sys_process_kill(uint64_t h);
uint64_t sys_startup_handles(uint64_t out, uint64_t max);
uint64_t sys_process_create(uint64_t args, uint64_t out);
uint64_t sys_process_start(uint64_t h, uint64_t args);
uint64_t sys_thread_create(uint64_t process);
uint64_t sys_thread_start(uint64_t h, uint64_t regs);

#endif
