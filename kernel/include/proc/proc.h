/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */


#ifndef PROC_H
#define PROC_H

#include <proc/ksig.h>
#include <arch/x86_64/tss.h>
#include <arch/x86_64/idt.h>
#include <mm/memory.h>
#include <types.h>
#include <proc/thread.h>
#include <proc/waitq.h>
#include <proc/spinlock.h>
#include <proc/mutex.h>
#include <mm/aspace.h>

#define PROC_NULL       -1

#define PROC_STOPPED    0
#define PROC_ACTIVE     1
#define PROC_NEW        2

#define PROC_MAX_FILES  64
#define PROC_PATH_LEN   256
#define USER_STACK_MAX  (8 * 1024 * 1024)   // the main stack can grow up to 8MB (RLIMIT_STACK)
#define PROC_ENV_SIZE   4096    // environment of a program: the strings "NAME=value"
#define PROC_MAX_ENV    64      // at most this many

typedef struct proc {
    char name[16];
    int state;
    // Its memory, shared by its threads (one reference). NULL: a kernel process. exec
    // replaces it under sched_lock
    aspace_t *as;
    int threads;                    // threads in thread_list (exited ones too, until freed)
    int live_threads;               // threads that haven't exited (sched_lock)
    thread_t *thread_list;          // the main thread first (its id is the pid); kept until
                                    // the process is removed, even if it exited before the others
    struct proc *next;
    struct proc *prec;
    volatile int refs;              // proc_get/proc_put; the process list holds one, before
                                    // that whoever makes the process
    volatile int reaped;            // remove_proc has started (only one does the work)
    volatile int killed;            // kill requested (Ctrl+C, kill, exit_group): every thread
                                    // stops at its next safe point
    volatile int group_exit;        // killed by exit_group: exit_code is the code
    struct thread *exec_thread;     // exec waits for the other threads to exit (sched_lock)
    int ending;                     // its last thread is on its way out: no new ones (sched_lock)
    int background;                 // started with &: no keyboard input
    int exit_code;
    char cwd[PROC_PATH_LEN];        // current directory ("/hda/dir"), relative paths start here
    void *files[PROC_MAX_FILES];    // open files (vfile_t *), the program sees their index
    uint8_t fd_flags[PROC_MAX_FILES];   // FD_CLOEXEC: closed by exec (kernel/include/shared/fcntl.h)
    spinlock_t fd_lock;             // files[] and fd_flags[] (taken last: under sched_lock is fine)
    uint64_t cpu_ns;                // CPU time (ns), measured at every switch
    uint64_t user_ns, sys_ns;       // of it in the program, in the kernel (sampled)
    uint64_t child_user_ns, child_sys_ns;   // of the children it waited for
    uint64_t start_ticks;           // uptime when it started
    int parent_pid;                 // who waits for it: a shell, 1 (init), 0 (the kernel)
    int sid;                        // session (setsid): 0 = none (started by the kernel)
    int ctty;                       // controlling terminal: tty index + 1 (0: none, kernel/fs/tty.c)
    uint32_t ctty_gen;              // generation of that tty (a reused slot is another one)
    int pgid;                       // process group: a pipeline (Ctrl+C stops the whole group)
    waitq_t child_wq;               // waitpid sleeps here: woken when a child stops
    // The sleep state, the CPU and the signal mask are per thread (thread_t)
    int idle;                       // the idle process of a CPU
    // Signals (kernel/proc/signal.c)
    volatile uint64_t sig_pending;  // sent to the process, not handled yet (any thread may take it); bit sig - 1
    uint64_t sig_handler[KSIG_NSIG];       // SIG_DFL (0), SIG_IGN (1) or an address in the program
    // sigaction of each signal: where the handler returns (the C library's
    // restorer, it calls rt_sigreturn), SA_* flags, signals blocked while it runs
    uint64_t sig_restorer[KSIG_NSIG];
    uint32_t sig_flags[KSIG_NSIG];
    uint64_t sig_act_mask[KSIG_NSIG];
    int kill_sig;                   // the signal that ended it (with killed)
    uint32_t umask;                 // umask(): kept for programs (files have no permissions)
    volatile int vfork_pending;     // started by vfork: the parent waits until exec or exit
    uint64_t alarm_at;              // clock_ns() of SIGALRM (0: no alarm)
    uint64_t alarm_interval;        // setitimer: then every alarm_interval ns
    int alarm_cpu;                  // the CPU whose timer fires it (sched_alarm_set)
    // Handles (kernel/proc/handle.c): the table is made on first use; fork doesn't
    // copy it, exec and exit close it
    struct handle_table *handles;
    spinlock_t h_lock;              // handles (a leaf lock)
    int h_dead;                     // ending: no new table
    // Process handles (kernel/proc/task.c): its object (made on first use; one
    // reference, dropped when the process is removed), and the values of the
    // handles h_process_spawn gave it (h_startup_handles)
    struct kobject *hobj;
    int32_t *h_startup;
    int h_startup_n;
    // On whose behalf it runs (kernel/proc/subject.c), NULL: the system. Set before
    // the process can run, never changed; one reference
    struct subject *subject;
} process_t;

// The page tables p runs on
static inline page_dir_t *proc_pdir(process_t *p) {
    return p->as ? p->as->pdir : get_kern_directory();
}

// Standard files of a new process: stdin, stdout, stderr (vfile_t *, NULL: /dev/tty)
#define PROC_STDIO 3

int start_proc(char *name, char *arguments, int background, int parent_pid, char *cwd);
int start_proc_ex(char *name, char *arguments, int background, int parent_pid, char *cwd,
                  void **stdio, int pgid, int *err);
// env: the strings one after the other, an empty one at the end (NULL: the default one)
int start_proc_env(char *name, char *arguments, int background, int parent_pid, char *cwd,
                   void **stdio, int pgid, char *env, int *err);
int start_proc_full(char *name, char *arguments, int background, int parent_pid, char *cwd,
                    void **stdio, int pgid, char *env, void *ctty, int *err);
/*
 * start_proc_full with more: argv given as strings (args NULL: arguments is
 * split), and setup(p, ctx), the last step before the new process can run
 * (0, or -errno: it doesn't start)
 */
typedef struct proc_start_opts {
    char **args;
    int *lens;                      // without the 0
    int nargs;
    int (*setup)(process_t *p, void *ctx);
    void *ctx;
    int set_subject;                // run it as subject (NULL: the system) instead of the
    struct subject *subject;        // caller's (the caller keeps its reference)
} proc_start_opts_t;
int start_proc_opts(char *name, char *arguments, int background, int parent_pid, char *cwd,
                    void **stdio, int pgid, char *env, void *ctty, const proc_start_opts_t *o, int *err);
// fork: the child's pid, or -errno. The child on stack (0: the caller's address)
int proc_fork(const struct regs *r, uint64_t stack, int vfork);
void proc_vfork_wait(int pid);                          // vfork, the parent: until exec or exit
// exec: a new program in the current process (args, env in kernel memory)
int proc_exec(struct regs *r, char *path, char **args, int *lens, int n, char *env);
// pid 1 (a kernel process) becomes the user program init: only returns on error
int proc_exec_init(char *path, char **args, int *lens, int n, char *env);
void end_proc(int ret);         // exit_group: the whole process ends
// The calling thread ends (exit); the process too if it was the last thread
void proc_thread_exit(int code);
// clone: a new thread (CLONE_VM | CLONE_THREAD ...) or a new process (fork). r is
// the caller's frame. The new tid/pid, or -errno
int proc_clone(struct regs *r, uint64_t flags, uint64_t stack, uint64_t ptid, uint64_t ctid, uint64_t tls);
// The scheduler picked t, which must exit (killed, or exec in another thread)
// and was interrupted in user mode: its frame is changed to run proc_thread_exit
// in the kernel instead, so it ends in its own context like after a system call
void proc_exit_redirect(thread_t *t);
// Frees the exited threads of p (not the main one) that no CPU runs any more
void proc_reap_threads(process_t *p);
// A new process_t is set up (zeroed, locks, one reference)
void proc_init_struct(process_t *p);
/*
 * Making a process, whoever asks for it (spawn, fork, process_create, the kernel):
 *   process_new: with the address space as (its reference is taken, also on failure;
 *     NULL: a kernel process), on behalf of subject, and a main thread without
 *     registers. Nobody sees it yet: it is in no list. NULL without memory
 *   the caller gives it what it needs: files, session, the thread's frame...
 *   process_launch: listed, and it runs. Its pid (p may be gone already)
 *   or process_discard, if something failed
 */
struct subject;
process_t *process_new(const char *name, aspace_t *as, struct subject *subject);
int process_launch(process_t *p);
void process_discard(process_t *p);
// A new thread of p, not in its list yet: NULL without memory
thread_t *thread_new(process_t *p);
// The new process p belongs to the session of from, and starts in its directory
void proc_inherit_session(process_t *p, process_t *from);
// p stopped (state PROC_STOPPED, sched_lock held): wakes waitpid of its parent, and
// the "reaper" thread when nobody will wait for it (spawned, no handle left)
void proc_exit_notify(process_t *p);
// Starts the "reaper" kernel thread (main_proc, before init): frees spawned
// processes that ended with no handle left
void proc_reaper_start();
void remove_proc(int pid);
// The same for a process the caller holds a reference to (proc_get; consumed)
void proc_remove(process_t *p);
// An exit code of process_t (exit_code) as wait4 gives it (Linux encoding)
int proc_wait_status(int code);
int start_kernel_proc(char *name, void *addr);
int start_kernel_proc_ex(char *name, void *addr, int idle_cpu);    // idle_cpu >= 0: its idle process
int proc_state(int id);
int kill_proc(int pid);
int proc_is_kernel(process_t *proc);
void proc_check_killed();
int64_t proc_sbrk(int64_t increment);
int64_t proc_brk(uint64_t addr);     // brk(): the end after the call
int proc_stack_overflow(uint64_t addr);
uint64_t build_thread_frame(thread_t *thread, uint64_t rip, uint64_t rsp, int user, uint64_t arg1, uint64_t arg2);

// Records of kernel/include/proc/info.h (kernel/proc/process_info.c): every process, and what is
// asked about one (-EBADFD: it is gone)
struct info_buf;
void processes_list(struct info_buf *b);
int process_next_pid(int from);     // the smallest pid >= from of a process there is, -1
int process_status(process_t *p, struct info_buf *b);
int process_threads(process_t *p, struct info_buf *b);
int process_maps(process_t *p, struct info_buf *b);
int process_files(process_t *p, struct info_buf *b);

// kernel/arch/x86_64/isr.asm: jumps into a thread frame (first task switch)
extern void isr_enter_frame(uint64_t rsp);

#endif
