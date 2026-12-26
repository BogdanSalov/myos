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

#include <arch/x86_64/timer.h>
#include <arch/x86_64/hal.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/syscall.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/thread.h>
#include <proc/mutex.h>
#include <drivers/rtc.h>
#include <fs/vfs.h>
#include <mm/memory.h>
#include <mm/uaccess.h>
#include <shared/string.h>
#include <shared/sysinfo.h>
#include <boot_info.h>
#include <drivers/video.h>
#include <proc/info.h>
#include <fs/pipe.h>
#include <fs/devfs.h>
#include <shared/errno.h>
#include <shared/syscall_nr.h>
#include <fs/fat.h>
#include <fs/ext4_vfs.h>
#include <drivers/random.h>
#include <fs/tmpfs.h>
#include <drivers/device.h>
#include <proc/signal.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <shared/time.h>
#include <shared/sys/mman.h>
#include <mm/mmap.h>
#include <proc/atomic.h>
#include <shared/fcntl.h>
#include <shared/poll.h>
#include <shared/sys/socket.h>
#include <net/socket_syscalls.h>
#include <net/netctl.h>
#include <fs/pty.h>
#include <fs/tty.h>
#include <drivers/cpu.h>
#include <drivers/input.h>
#include <proc/futex.h>
#include <proc/handle.h>
#include <proc/hobjects.h>
#include <proc/port.h>
#include <fs/epoll.h>
#include <proc/hwdev.h>
#include <proc/handle_fd.h>
#include <proc/task.h>
#include <proc/fd.h>
#include <proc/signal.h>
#include <fs/vfs_syscalls.h>
#include <shared/sys/utsname.h>
#include <shared/sys/resource.h>
#include <shared/sys/select.h>
#include <shared/sys/uio.h>
#include <proc/subject.h>

extern uint8_t kernel_start[];
extern uint8_t kernel_end[];

/*
 * System calls: the x86_64 Linux ABI (kernel/include/shared/syscall_nr.h). The syscall
 * instruction enters at syscall_entry (kernel/arch/x86_64/isr.asm), which builds the same frame
 * as an interrupt (vector 0x72) and calls syscall_disp through isr_dispatch.
 * rax = number (Linux numbers; MyOS own calls from 1000), arguments in rdi,
 * rsi, rdx, r10, r8, r9, result in rax; the instruction changes rcx and r11.
 * Errors are returned as -errno (kernel/include/shared/errno.h): the C library puts the
 * number in errno and returns -1.
 *
 * Every pointer from the program is checked (user part of the address space,
 * mapped for user mode) before the kernel uses it. The calls run with interrupts
 * enabled: other threads keep running, and a call that waits (keyboard, disk,
 * pipe, sleep) doesn't stop the system.
 */

#define E(code) ((uint64_t) (int64_t) -(code))     // error result
#define R(v)    ((uint64_t) (int64_t) (v))          // a result that may be a negative error

static void ns_to_tv(uint64_t ns, struct timeval *tv);

static process_t *cur() {
    return get_cur_proc();
}

static int buf_ok(uint64_t p, uint64_t len, int write) {
    return vmm_user_ok(proc_pdir(cur()), p, len, write);
}

static int str_ok(uint64_t p, size_t max) {
    return vmm_user_str_ok(proc_pdir(cur()), (char *) p, max) != 0;
}

/**
 * Absolute path of a path passed by the program (relative to its directory).
 * 0 or -errno
 */
static int user_path(uint64_t p, char *out) {
    if(!str_ok(p, VFS_PATH_LEN))
        return -EFAULT;
    if(!vfs_make_path(cur()->cwd, (char *) p, out))
        return -ENAMETOOLONG;
    return 0;
}

// The file of a descriptor for this call: a reference of its own until the call
// ends (kernel/proc/fd.c), so another thread's close can't free it meanwhile
static vfile_t *get_file(uint64_t fd) {
    if(fd >= PROC_MAX_FILES)
        return NULL;
    return fd_borrow((int) fd);
}

/**
 * Lowest free descriptor (from min), -1 if the table is full
 */
static int free_fd(process_t *p, int min) {
    for(int fd = min; fd < PROC_MAX_FILES; fd++)
        if(p->files[fd] == NULL)
            return fd;
    return -1;
}

/**
 * Puts an open file in the lowest free descriptor >= min of p (FD_CLOEXEC if
 * cloexec). Another thread may have taken the one free_fd saw: the descriptor
 * used, or -EMFILE (f is closed then)
 */
static int install_fd(process_t *p, int min, vfile_t *f, int cloexec) {
    int fd = fd_install(p, min, f, cloexec);
    if(fd < 0)
        vfs_close(f);
    return fd;
}

/* exit(code): the calling thread ends (the process with its last thread) */
static uint64_t sys_exit(uint64_t code) {
    fd_release_borrowed();
    proc_thread_exit((int) code);
    return 0;
}

/* exit_group(code): the process ends (all its threads) */
static uint64_t sys_exit_group(uint64_t code) {
    fd_release_borrowed();
    end_proc((int) code);
    return 0;
}

static uint64_t sys_close(uint64_t fd) {
    if(fd >= PROC_MAX_FILES)
        return E(EBADF);
    vfile_t *kf = fd_remove(cur(), (int) fd);
    if(kf == NULL)
        return E(EBADF);
    vfs_close(kf);
    return 0;
}

/* getcwd(buf, size) -> length with the final 0 (Linux), ERANGE if it doesn't fit */
static uint64_t sys_getcwd(uint64_t buf, uint64_t size) {
    char *cwd = cur()->cwd;
    const char *d = cwd[0] ? cwd : "/";
    uint64_t len = strlen(d);
    if(size < len + 1)
        return E(ERANGE);
    if(!buf_ok(buf, len + 1, 1))
        return E(EFAULT);
    memcpy((void *) buf, d, len + 1);
    return len + 1;
}

/*
 * brk(addr) -> the program break after the call. addr 0 (or one that can't be
 * reached) only returns the current one: the C library sees the failure that way
 */
static uint64_t sys_brk(uint64_t addr) {
    return (uint64_t) proc_brk(addr);
}

static uint64_t sys_getpid() {
    return cur()->thread_list->pid;
}

/* getppid(): the parent (0: started by the kernel) */
static uint64_t sys_getppid() {
    int pp = cur()->parent_pid;
    return pp > 0 ? (uint64_t) pp : 0;
}

static uint64_t sys_read(uint64_t fd, uint64_t buf, uint64_t n) {
    vfile_t *kf = get_file(fd);
    if(kf == NULL)
        return E(EBADF);
    if(n > 0x7FFFFFFF)
        return E(EINVAL);
    if(!buf_ok(buf, n, 1))
        return E(EFAULT);
    return R(vfs_read(kf, (char *) buf, n));
}

static uint64_t sys_write(uint64_t fd, uint64_t buf, uint64_t n) {
    vfile_t *kf = get_file(fd);
    if(kf == NULL)
        return E(EBADF);
    if(n > 0x7FFFFFFF)
        return E(EINVAL);
    if(!buf_ok(buf, n, 0))
        return E(EFAULT);
    return R(vfs_write(kf, (char *) buf, n));
}

static uint64_t sys_chdir(uint64_t path) {
    char abs[VFS_PATH_LEN];
    int r = user_path(path, abs);
    if(r == 0)
        r = vfs_resolve(abs, 1);        // ".." from there goes to its real parent
    if(r < 0)
        return R(r);
    vfs_stat_t st;
    r = vfs_stat(abs, &st);
    if(r < 0)
        return R(r);
    if(st.type != FS_DIR)
        return E(ENOTDIR);
    if(strlen(abs) >= PROC_PATH_LEN)
        return E(ENAMETOOLONG);
    strcpy(cur()->cwd, abs[0] ? abs : "/");
    return 0;
}

/* kill(pid, sig): pid < 0 is the process group -pid; sig 0 only checks */
static uint64_t sys_kill(uint64_t pid, uint64_t sig) {
    if(sig >= KSIG_NSIG)
        return E(EINVAL);
    if((int) pid > 0) {
        process_t *p = proc_get((int) pid);
        int r = (p == NULL || p->state == PROC_STOPPED) ? ESRCH :
                (proc_is_kernel(p) || !subject_controls(p)) ? EPERM : 0;
        proc_put(p);
        if(r)
            return E(r);
        return proc_signal_pid((int) pid, (int) sig) ? 0 : E(ESRCH);
    }
    return R(proc_signal_group((int) pid, (int) sig));
}

/*
 * 1000: spawn(path, args, flags, pgid, envp, handles) -> pid. The child starts in
 * the caller's directory with the caller's stdin, stdout and stderr (descriptors
 * 0, 1, 2). SPAWN_GROUP: join the process group pgid (the first program of a
 * pipeline), otherwise the child starts a new group. SPAWN_HANDLES: handles
 * points to a spawn_handles_t; those handles move to the child as its startup
 * handles, like process_spawn (on error none moves). The child is reaped by
 * waitpid as before: the caller gets no handle to it
 */
#define SPAWN_BACKGROUND    1
#define SPAWN_FOREGROUND    2
#define SPAWN_GROUP         4
#define SPAWN_HANDLES       8

typedef struct {
    uint64_t handles;           // int32_t[count]
    uint32_t count;
    uint32_t reserved;
} spawn_handles_t;
/*
 * The environment of a new program (NULL-terminated array of "NAME=value"):
 * copied into env, one string after the other with an empty one at the end.
 * 0 or -errno
 */
static int copy_env(uint64_t envp, char *env, int size) {
    int used = 0;
    for(int i = 0; ; i++) {
        if(i >= PROC_MAX_ENV)
            return -E2BIG;
        if(!buf_ok(envp + i * 8, 8, 0))
            return -EFAULT;
        uint64_t s = ((uint64_t *) envp)[i];
        if(s == 0)
            break;
        size_t len = vmm_user_str_ok(proc_pdir(cur()), (char *) s, size - used - 1);
        if(len == 0)
            return -E2BIG;  // too long, or not readable
        memcpy(env + used, (char *) s, len);
        used += len;
    }
    env[used] = 0;
    return 0;
}

// The loader is not reentrant (one program is loaded at a time)
static mutex_t spawn_lock = MUTEX_INIT;

static uint64_t sys_spawn(uint64_t path, uint64_t args, uint64_t flags, uint64_t pgid, uint64_t envp,
                          uint64_t uhandles) {
    char abs[VFS_PATH_LEN];
    static char arguments[VFS_PATH_LEN];
    static char env[PROC_ENV_SIZE];
    int32_t hv[H_SPAWN_MAX_HANDLES];
    uint32_t nh = 0;
    if(flags & SPAWN_HANDLES) {
        if(!buf_ok(uhandles, sizeof(spawn_handles_t), 0))
            return E(EFAULT);
        spawn_handles_t sh = *(spawn_handles_t *) uhandles;
        if(sh.count > H_SPAWN_MAX_HANDLES)
            return E(EINVAL);
        if(sh.count && !buf_ok(sh.handles, sh.count * sizeof(int32_t), 0))
            return E(EFAULT);
        nh = sh.count;
        memcpy(hv, (void *) sh.handles, nh * sizeof(int32_t));
    }
    int r = user_path(path, abs);
    if(r < 0)
        return R(r);
    if(args && !str_ok(args, VFS_PATH_LEN))
        return E(EFAULT);
    process_t *me = cur();
    vfs_stat_t st;
    r = vfs_stat(abs, &st);
    if(r < 0)
        return R(r);
    if(st.type != FS_FILE)
        return E(EISDIR);
    int group = 0;
    if(flags & SPAWN_GROUP) {
        // The leader may have ended already (but not been removed): its group lives on
        process_t *leader = proc_get((int) pgid);
        int ok = leader && (leader == me || leader->parent_pid == me->thread_list->pid);
        if(ok)
            group = leader->pgid;
        proc_put(leader);
        if(!ok)
            return E(ESRCH);
    }
    mutex_lock(&spawn_lock);
    strcpy(arguments, args ? (char *) args : "");
    if(envp && (r = copy_env(envp, env, sizeof(env))) < 0) {
        mutex_unlock(&spawn_lock);
        return R(r);
    }
    int err;
    int pid;
    if(flags & SPAWN_HANDLES) {
        task_spawn_t *s = kmalloc(sizeof(task_spawn_t));
        err = s ? task_spawn_begin(s, hv, nh, TASK_SPAWN_NO_HANDLE) : -ENOMEM;
        pid = PROC_STOPPED;
        if(err == 0) {
            proc_start_opts_t o = { .setup = task_spawn_setup, .ctx = s };
            pid = start_proc_opts(abs, arguments, (flags & SPAWN_BACKGROUND) ? 1 : 0, me->thread_list->pid,
                                  me->cwd, me->files, group, envp ? env : NULL, NULL, &o, &err);
            if(pid == PROC_STOPPED)
                task_spawn_abort(s);
            else
                task_spawn_done(s);
        }
        kfree(s);
    } else {
        pid = start_proc_env(abs, arguments, (flags & SPAWN_BACKGROUND) ? 1 : 0, me->thread_list->pid,
                             me->cwd, me->files, group, envp ? env : NULL, &err);
    }
    mutex_unlock(&spawn_lock);
    if(pid == PROC_STOPPED)
        return R(err);
    // The terminal's foreground group follows if the caller has it
    if(flags & SPAWN_FOREGROUND)
        tty_set_fg(me, group ? group : pid, 1);
    return pid;
}

/*
 * execve(path, argv, envp): runs the executable path in this process (same
 * pid, files, directory). argv and envp are NULL-terminated arrays of strings;
 * argv NULL: only the path, envp NULL: an empty environment. Doesn't return on
 * success (the frame starts the new program), -errno on error.
 * Everything is copied to the kernel first: the old address space goes away
 */
#define EXEC_MAX_ARGS   64
#define EXEC_ARGS_SIZE  8192    // the argument strings with their 0s

typedef struct {
    char path[VFS_PATH_LEN];
    char strs[EXEC_ARGS_SIZE];
    char env[PROC_ENV_SIZE];
    char *args[EXEC_MAX_ARGS];
    int lens[EXEC_MAX_ARGS];
} exec_args_t;

static int copy_argv(uint64_t uargv, uint64_t path, exec_args_t *a) {
    if(uargv == 0) {
        size_t len = strlen((char *) path);
        memcpy(a->strs, (char *) path, len + 1);
        a->args[0] = a->strs;
        a->lens[0] = (int) len;
        return 1;
    }
    int n = 0, used = 0;
    for(;; n++) {
        if(!buf_ok(uargv + n * 8, 8, 0))
            return -EFAULT;
        uint64_t s = ((uint64_t *) uargv)[n];
        if(s == 0)
            break;
        if(n >= EXEC_MAX_ARGS)
            return -E2BIG;
        int room = EXEC_ARGS_SIZE - used;
        size_t len = vmm_user_str_ok(proc_pdir(cur()), (char *) s, room);
        if(len == 0)    // unreadable, or longer than what is left
            return vmm_user_ok(proc_pdir(cur()), s, room, 0) ? -E2BIG : -EFAULT;
        memcpy(a->strs + used, (char *) s, len);
        a->args[n] = a->strs + used;
        a->lens[n] = (int) len - 1;
        used += len;
    }
    return n;
}

static uint64_t sys_execve(struct regs *r) {
    uint64_t path = r->rdi, uargv = r->rsi, uenvp = r->rdx;
    exec_args_t *a = (exec_args_t *) kmalloc(sizeof(exec_args_t));
    if(a == NULL)
        return E(ENOMEM);
    int n = user_path(path, a->path);
    vfs_stat_t st;
    memset(&st, 0, sizeof(st));
    if(n == 0)
        n = vfs_stat(a->path, &st);
    if(n == 0 && st.type != FS_FILE)
        n = -EACCES;
    if(n == 0)
        n = copy_argv(uargv, path, a);
    a->env[0] = 0;
    int err = (n < 0) ? n : 0;
    if(err == 0 && uenvp)
        err = copy_env(uenvp, a->env, sizeof(a->env));
    if(err == 0)
        err = proc_exec(r, a->path, a->args, a->lens, n, a->env);
    kfree(a);
    return (err == 0) ? 0 : R(err);
}

/*
 * 1042: process_spawn(path, argv, envp, handles, nhandles, flags) -> handle
 * (kernel/include/shared/handle.h): a new program, no fork; the handles listed move to
 * it (kernel/proc/task.c). argv like execve; envp NULL: the default environment
 */
// H_SPAWN_NEW_SESSION: the terminal on the caller's descriptor 0, or -errno
static int spawn_ctty(process_t *me, tty_t **out) {
    vfile_t *f = fd_get(me, 0);
    tty_t *t = tty_of_file(f);
    if(f)
        fd_put(f);
    if(t == NULL)
        return -ENOTTY;
    // Not the terminal of a session yet (the slots are never freed: t stays valid)
    if(t->sid != 0)
        return -EPERM;
    *out = t;
    return 0;
}

typedef struct h_process_spawn_cwd_args {
    uint32_t size, version;
    uint64_t path, argv, envp, handles;
    uint32_t nhandles, flags;
    uint64_t cwd;             // NULL: inherit; otherwise a path resolved for the child
    // version 2
    int32_t subject;          // H_INVALID: the caller's; else a subject with H_RIGHT_WRITE
    uint32_t reserved;
} h_process_spawn_cwd_args_t;
#define SPAWN_ARGS_SIZE_1     __builtin_offsetof(h_process_spawn_cwd_args_t, subject)

static uint64_t sys_process_spawn_impl(uint64_t path, uint64_t uargv, uint64_t uenvp, uint64_t uhandles,
                                       uint64_t nhandles, uint64_t flags, uint64_t ucwd, int subject) {
    if(flags & ~(uint64_t) (H_SPAWN_NEW_PGROUP | H_SPAWN_NEW_SESSION))
        return E(EINVAL);
    tty_t *ctty = NULL;
    if(flags & H_SPAWN_NEW_SESSION) {
        int cr = spawn_ctty(cur(), &ctty);
        if(cr < 0)
            return R(cr);
    }
    if(nhandles > H_SPAWN_MAX_HANDLES)
        return E(EINVAL);
    if(nhandles && !buf_ok(uhandles, nhandles * sizeof(int32_t), 0))
        return E(EFAULT);
    int32_t hv[H_SPAWN_MAX_HANDLES];
    memcpy(hv, (void *) uhandles, nhandles * sizeof(int32_t));
    exec_args_t *a = (exec_args_t *) kmalloc(sizeof(exec_args_t));
    task_spawn_t *s = kmalloc(sizeof(task_spawn_t));
    if(a == NULL || s == NULL) {
        kfree(a);
        kfree(s);
        return E(ENOMEM);
    }
    memset(s, 0, sizeof(*s));
    process_t *me = cur();
    char child_cwd[PROC_PATH_LEN];
    if(ucwd) {
        if(!str_ok(ucwd, VFS_PATH_LEN)) {
            kfree(a);
            kfree(s);
            return E(EFAULT);
        }
        if(((const char *) ucwd)[0] == '\0') {
            kfree(a);
            kfree(s);
            return E(ENOENT);
        }
        if(!vfs_make_path(me->cwd, (char *) ucwd, child_cwd)) {
            kfree(a);
            kfree(s);
            return E(ENAMETOOLONG);
        }
        vfs_stat_t cwd_st;
        int cr = vfs_stat(child_cwd, &cwd_st);
        if(cr < 0 || cwd_st.type != FS_DIR) {
            kfree(a);
            kfree(s);
            return R(cr < 0 ? cr : -ENOTDIR);
        }
    } else {
        strncpy(child_cwd, me->cwd, sizeof(child_cwd) - 1);
        child_cwd[sizeof(child_cwd) - 1] = 0;
    }
    subject_t *as = NULL;
    int n = user_path(path, a->path);
    if(n == 0 && subject != H_INVALID)
        n = subject_from_handle(subject, &as);
    vfs_stat_t st;
    memset(&st, 0, sizeof(st));
    if(n == 0)
        n = vfs_stat(a->path, &st);
    if(n == 0 && st.type != FS_FILE)
        n = -EACCES;
    if(n == 0)
        n = copy_argv(uargv, path, a);
    int err = (n < 0) ? n : 0;
    if(err == 0 && uenvp)
        err = copy_env(uenvp, a->env, sizeof(a->env));
    if(err == 0)
        err = task_spawn_begin(s, hv, (uint32_t) nhandles, 0);
    if(err == 0) {
        proc_start_opts_t o = { .args = a->args, .lens = a->lens, .nargs = n, .setup = task_spawn_setup, .ctx = s,
                                .set_subject = subject != H_INVALID, .subject = as };
        mutex_lock(&spawn_lock);
        // pgid 0: a new group led by the child (set before it runs)
        int pgid = (flags & H_SPAWN_NEW_PGROUP) ? 0 : me->pgid;
        // A new session (ctty): the child leads it and its own group
        int pid = start_proc_opts(a->path, NULL, 0, me->thread_list->pid, child_cwd, me->files, pgid,
                                  uenvp ? a->env : NULL, ctty, &o, &err);
        mutex_unlock(&spawn_lock);
        if(pid == PROC_STOPPED)
            task_spawn_abort(s);
        else
            task_spawn_done(s);
    }
    subject_put(as);
    int h = s->handle;
    kfree(a);
    kfree(s);
    return err < 0 ? R(err) : (uint64_t) h;
}

/* Preserve the original six-argument process_spawn ABI (cwd inherited). */
static uint64_t sys_process_spawn(uint64_t path, uint64_t uargv, uint64_t uenvp, uint64_t uhandles,
                                  uint64_t nhandles, uint64_t flags) {
    return sys_process_spawn_impl(path, uargv, uenvp, uhandles, nhandles, flags, 0, H_INVALID);
}

/* 1047: structured spawn arguments: optional working directory and (version 2)
 * subject of the child. */
static uint64_t sys_process_spawn_cwd(uint64_t uargs) {
    h_process_spawn_cwd_args_t args;
    memset(&args, 0, sizeof(args));
    if(copy_from_user(&args, (void *) uargs, 2 * sizeof(uint32_t)) < 0)
        return E(EFAULT);
    uint32_t size = args.size, version = args.version;
    if(!(version == 1 && size == SPAWN_ARGS_SIZE_1) && !(version == 2 && size == sizeof(args)))
        return E(EINVAL);
    if(copy_from_user(&args, (void *) uargs, size) < 0)
        return E(EFAULT);
    return sys_process_spawn_impl(args.path, args.argv, args.envp, args.handles,
                                  args.nhandles, args.flags, args.cwd, args.subject);
}

/*
 * wait4(pid, &status, options, rusage) -> pid of the child that ended, 0 if none
 * (WNOHANG). pid -1: any child. The child is removed. status in the Linux form:
 * exit code << 8, or the signal that ended it. rusage: the child's CPU time
 */
#define WNOHANG     1
#define WUNTRACED   2       // no stopped processes (no job control): accepted
#define WCONTINUED  8
#define __WALL      0x40000000
#define __WCLONE    0x80000000

static uint64_t sys_wait4(uint64_t pid, uint64_t status, uint64_t options, uint64_t ru) {
    if(options & ~(uint64_t) (WNOHANG | WUNTRACED | WCONTINUED | __WALL | __WCLONE))
        return E(EINVAL);
    if((int) pid == 0 || (int) pid < -1)
        pid = (uint64_t) -1;    // process groups: any child (they share the caller's)
    if(status && !buf_ok(status, sizeof(int), 1))
        return E(EFAULT);
    if(ru && !buf_ok(ru, sizeof(struct rusage), 1))
        return E(EFAULT);
    process_t *me = cur();
    int my = me->thread_list->pid;
    while(1) {
        // The wake count before looking: a child that stops after the look wakes us
        uint32_t seq = waitq_seq(&me->child_wq);
        int found = 0, done = 0;
        uint64_t cu = 0, cs = 0;
        uint64_t flags = sched_lock_irqsave();
        process_t *p = me;
        for(int i = 0; i < get_nproc(); i++, p = p->next) {
            if(p->parent_pid != my || p == me)
                continue;
            int cpid = p->thread_list->pid;
            if((int) pid != -1 && cpid != (int) pid)
                continue;
            found = 1;
            if(p->state == PROC_STOPPED) {
                done = cpid;
                // Its CPU time (and its children's) counts for getrusage(RUSAGE_CHILDREN)
                me->child_user_ns += p->user_ns + p->child_user_ns;
                me->child_sys_ns += p->sys_ns + p->child_sys_ns;
                if(status)
                    *(int *) status = proc_wait_status(p->exit_code);
                cu = p->user_ns + p->child_user_ns;
                cs = p->sys_ns + p->child_sys_ns;
                break;
            }
        }
        if(!done && found && !(options & WNOHANG) && !proc_interrupted(me)) {
            // Until one of our children stops (proc_exit_notify wakes child_wq)
            sched_unlock_irqrestore(flags);
            uint64_t f = irq_save();
            waitq_reason("waitpid");
            waitq_sleep_seq(&me->child_wq, seq, 0);
            irq_restore(f);
            continue;
        }
        sched_unlock_irqrestore(flags);
        if(done) {
            remove_proc(done);
            if(ru) {
                struct rusage *r = (struct rusage *) ru;
                memset(r, 0, sizeof(*r));
                ns_to_tv(cu, &r->ru_utime);
                ns_to_tv(cs, &r->ru_stime);
            }
            return done;
        }
        if(!found)
            return E(ECHILD);
        if(options & WNOHANG)
            return 0;
        return E(EINTR);
    }
}

/* reboot(LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, cmd, arg): RESTART, POWER_OFF, HALT */
static uint64_t sys_reboot(uint64_t magic1, uint64_t magic2, uint64_t cmd) {
    if((uint32_t) magic1 != LINUX_REBOOT_MAGIC1 || (uint32_t) magic2 != LINUX_REBOOT_MAGIC2)
        return E(EINVAL);
    if(!subject_privileged(H_SUBJECT_PRIV_POWER))
        return E(EPERM);
    vfs_sync_all(VFS_SYNC_CLEAN);
    if((uint32_t) cmd == LINUX_REBOOT_CMD_POWER_OFF || (uint32_t) cmd == LINUX_REBOOT_CMD_HALT)
        power_off();
    else if((uint32_t) cmd == LINUX_REBOOT_CMD_RESTART)
        reboot();
    return E(EINVAL);
}

/* dup(fd) -> the lowest free descriptor, sharing the open file */
static uint64_t sys_dup(uint64_t fd) {
    process_t *p = cur();
    vfile_t *f = get_file(fd);
    if(f == NULL)
        return E(EBADF);
    int nfd = install_fd(p, 0, vfs_dup(f), 0);
    return nfd < 0 ? E(EMFILE) : (uint64_t) nfd;
}

/* dup2(fd, newfd): newfd becomes a copy of fd (closed first if open) */
static uint64_t sys_dup2(uint64_t fd, uint64_t newfd) {
    process_t *p = cur();
    vfile_t *f = get_file(fd);
    if(f == NULL || newfd >= PROC_MAX_FILES)
        return E(EBADF);
    if(fd == newfd)
        return newfd;
    vfile_t *old = fd_replace(p, (int) newfd, vfs_dup(f), 0);
    if(old)
        vfs_close(old);
    return newfd;
}

/* dup3(fd, newfd, flags): dup2 with O_CLOEXEC; the same descriptor is EINVAL */
static uint64_t sys_dup3(uint64_t fd, uint64_t newfd, uint64_t flags) {
    if(flags & ~(uint64_t) O_CLOEXEC)
        return E(EINVAL);
    if(fd == newfd)
        return E(EINVAL);
    process_t *p = cur();
    vfile_t *f = get_file(fd);
    if(f == NULL || newfd >= PROC_MAX_FILES)
        return E(EBADF);
    vfile_t *old = fd_replace(p, (int) newfd, vfs_dup(f), (flags & O_CLOEXEC) != 0);
    if(old)
        vfs_close(old);
    return newfd;
}

static uint64_t do_pipe(uint64_t fds, uint64_t flags);

/* pipe(int fds[2]): fds[0] reads what is written to fds[1] */
static uint64_t sys_pipe(uint64_t fds) {
    return do_pipe(fds, 0);
}

/* pipe2(int fds[2], flags): O_CLOEXEC, O_NONBLOCK */
static uint64_t sys_pipe2(uint64_t fds, uint64_t flags) {
    if(flags & ~(uint64_t) (O_CLOEXEC | O_NONBLOCK))
        return E(EINVAL);
    return do_pipe(fds, flags);
}

static uint64_t do_pipe(uint64_t fds, uint64_t flags) {
    if(!buf_ok(fds, 2 * sizeof(int), 1))
        return E(EFAULT);
    process_t *p = cur();
    int rfd = free_fd(p, 0);
    int wfd = (rfd < 0) ? -1 : free_fd(p, rfd + 1);
    if(wfd < 0)
        return E(EMFILE);
    vfile_t *rd, *wr;
    int r = pipe_create(&rd, &wr);
    if(r < 0)
        return R(r);
    if(flags & O_NONBLOCK) {
        rd->mode |= VFS_NONBLOCK;
        wr->mode |= VFS_NONBLOCK;
    }
    int cloexec = (flags & O_CLOEXEC) != 0;
    rfd = install_fd(p, 0, rd, cloexec);
    wfd = install_fd(p, 0, wr, cloexec);
    if(rfd < 0 || wfd < 0) {
        if(rfd >= 0)
            vfs_close(fd_remove(p, rfd));
        if(wfd >= 0)
            vfs_close(fd_remove(p, wfd));
        return E(EMFILE);
    }
    ((int *) fds)[0] = rfd;
    ((int *) fds)[1] = wfd;
    return 0;
}

/* mount(source, target, fstype, flags, data): a disk ("sdb" or "/dev/sdb") or tmpfs
 * on a directory, or an ext4 partition ("sdb2"). fstype "fat", "vfat", "ext4", "tmpfs"
 * or NULL (what is there); flags and data are ignored */
static uint64_t sys_mount(uint64_t source, uint64_t target, uint64_t fstype) {
    if(!subject_privileged(H_SUBJECT_PRIV_MOUNT))
        return E(EPERM);
    char abs[VFS_PATH_LEN], type[16] = "";
    int r = user_path(target, abs);
    if(r == 0)
        r = vfs_resolve(abs, 1);
    if(r < 0)
        return R(r);
    if(fstype) {
        if(!str_ok(fstype, sizeof(type)))
            return E(EFAULT);
        strncpy(type, (char *) fstype, sizeof(type) - 1);
    }
    char *src = NULL;
    if(source) {
        if(!str_ok(source, 64))
            return E(EFAULT);
        src = (char *) source;
        if(strncmp(src, "/dev/", 5) == 0)
            src += 5;
    }
    if(strcmp(type, "tmpfs") == 0 || (type[0] == 0 && src && strcmp(src, "tmpfs") == 0))
        return R(vfs_mount(abs, &tmpfs_type, "tmpfs", NULL));
    int ext4 = strcmp(type, "ext4") == 0;
    if(type[0] && !ext4 && strncmp(type, "fat", 3) != 0 && strcmp(type, "vfat") != 0)
        return E(ENODEV);
    if(src == NULL)
        return E(EINVAL);
    volume_t vol;
    device_t *dev = get_dev_by_name(src);
    if(dev && strcmp(dev->mount, src) != 0)
        dev = NULL;
    if(!volume_by_name(src, &vol))      // (floppies have no volumes)
        vol.dev = NULL;
    if(dev == NULL && vol.dev == NULL)
        return E(ENODEV);
    // A target that is a file, or a path whose parent is missing, can't be used
    vfs_stat_t st;
    if(abs[0] && strncmp(abs, "/mnt/", 5) != 0) {
        if(vfs_stat(abs, &st) < 0)
            return E(ENOENT);
        if(st.type != FS_DIR)
            return E(ENOTDIR);
    }
    if(ext4 || (vol.dev && type[0] == 0 && ext4_volume_probe(&vol, NULL)))
        return R(vol.dev ? ext4_mount_volume(abs, &vol, 1) : -EINVAL);
    return R(dev ? fat_mount_device(abs, dev, NULL) : -EINVAL);     // FAT: by the disk
}

/* umount2(target, flags): no flags (MNT_FORCE, MNT_DETACH) */
static uint64_t sys_umount2(uint64_t target, uint64_t uflags) {
    if(!subject_privileged(H_SUBJECT_PRIV_MOUNT))
        return E(EPERM);
    if(uflags)
        return E(EINVAL);
    char abs[VFS_PATH_LEN];
    int r = user_path(target, abs);
    if(r == 0)
        r = vfs_resolve(abs, 1);
    if(r < 0)
        return R(r);
    // The current directory of a process holds no reference: refuse to pull it away
    process_t *p = cur();
    int n = get_nproc(), len = strlen(abs);
    for(int i = 0; i < n; i++, p = p->next) {
        if(p->state == PROC_STOPPED)
            continue;
        char *c = p->cwd;
        if(len == 0 ? 0 : (strncmp(c, abs, len) == 0 && (c[len] == 0 || c[len] == '/')))
            return E(EBUSY);
    }
    if(len == 0)
        return E(EBUSY);    // the root filesystem stays
    return R(vfs_unmount(abs));
}

typedef uint64_t (*syscall_call_func)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/*
 * rt_sigaction(sig, act, oldact, sigsetsize): struct k_sigaction (kernel/include/shared/signal.h).
 * A handler needs SA_RESTORER and its restorer (the C library's, it calls
 * rt_sigreturn). sigsetsize must be 8
 */
static uint64_t sys_rt_sigaction(uint64_t sig, uint64_t act, uint64_t oldact, uint64_t setsize) {
    process_t *me = cur();
    if(setsize != 8)
        return E(EINVAL);
    if(sig == 0 || sig >= KSIG_NSIG || (act && (sig == SIGKILL)))
        return E(EINVAL);
    if((act && !buf_ok(act, sizeof(struct k_sigaction), 0)) ||
       (oldact && !buf_ok(oldact, sizeof(struct k_sigaction), 1)))
        return E(EFAULT);
    struct k_sigaction k;
    if(act) {
        memcpy(&k, (void *) act, sizeof(k));
        uint64_t h = (uint64_t) k.handler;
        if(h > (uint64_t) SIG_IGN) {
            uint64_t rs = (uint64_t) k.restorer;
            if(!(k.flags & SA_RESTORER) || h < USER_SPACE_START || h >= USER_SPACE_END ||
               rs < USER_SPACE_START || rs >= USER_SPACE_END)
                return E(EFAULT);
        }
    }
    uint64_t flags = sched_lock_irqsave();
    struct k_sigaction old = {
        (void *) me->sig_handler[sig], me->sig_flags[sig],
        (void (*)(void)) me->sig_restorer[sig], me->sig_act_mask[sig]
    };
    if(act) {
        uint64_t handler = (uint64_t) k.handler;
        me->sig_handler[sig] = handler;
        me->sig_flags[sig] = (uint32_t) k.flags;
        me->sig_restorer[sig] = (uint64_t) k.restorer;
        me->sig_act_mask[sig] = k.mask & ~ksig(SIGKILL);
        // Ignored now: a waiting one is forgotten
        if(handler == (uint64_t) SIG_IGN || (handler == (uint64_t) SIG_DFL && sig == SIGCHLD)) {
            me->sig_pending &= ~ksig(sig);
            thread_t *t = me->thread_list;
            for(int i = 0; t && i < me->threads; i++, t = t->next)
                t->sig_pending &= ~ksig(sig);
        }
    }
    sched_unlock_irqrestore(flags);
    if(oldact)
        memcpy((void *) oldact, &old, sizeof(old));
    return 0;
}

/*
 * rt_sigprocmask(how, set, oldset, sigsetsize): the calling thread's mask (8 byte
 * Linux sets: bit sig - 1). SIGKILL can't be blocked
 */
static uint64_t sys_rt_sigprocmask(uint64_t how, uint64_t uset, uint64_t uold, uint64_t setsize) {
    if(setsize != 8)
        return E(EINVAL);
    if((uset && !buf_ok(uset, 8, 0)) || (uold && !buf_ok(uold, 8, 1)))
        return E(EFAULT);
    if(uset && how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK)
        return E(EINVAL);
    uint64_t set = uset ? *(uint64_t *) uset : 0;
    thread_t *me = get_cur_thread();
    uint64_t flags = sched_lock_irqsave();
    uint64_t old = me->sig_mask;
    if(uset) {
        if(how == SIG_BLOCK)
            me->sig_mask |= set;
        else if(how == SIG_UNBLOCK)
            me->sig_mask &= ~set;
        else
            me->sig_mask = set;
        me->sig_mask &= ~ksig(SIGKILL);
    }
    sched_unlock_irqrestore(flags);
    if(uold)
        *(uint64_t *) uold = old;
    return 0;
}

/*
 * The alarm timer of the program (alarm, setitimer): SIGALRM at value ns from
 * now (0: off), then every interval ns. Returns the old ones
 */
static void set_alarm(process_t *me, uint64_t value, uint64_t interval, uint64_t *old_value, uint64_t *old_interval) {
    uint64_t flags = sched_lock_irqsave();
    uint64_t now = clock_ns();
    if(old_value)
        *old_value = (me->alarm_at > now) ? me->alarm_at - now : (me->alarm_at ? 1 : 0);
    if(old_interval)
        *old_interval = me->alarm_interval;
    me->alarm_at = value ? now + value : 0;
    me->alarm_interval = value ? interval : 0;
    if(me->alarm_at)
        sched_alarm_set(me);        // this CPU's timer fires it
    sched_unlock_irqrestore(flags);
}

/* alarm(seconds) -> seconds left of the previous alarm (rounded up). SIGALRM
 * after that (0: cancel). setitimer(ITIMER_REAL) is the same timer, finer */
static uint64_t sys_alarm(uint64_t sec) {
    uint64_t left;
    if((uint32_t) sec > 1000000000U)
        sec = 1000000000U;
    set_alarm(cur(), (uint64_t) (uint32_t) sec * NSEC_PER_SEC, 0, &left, NULL);
    return (left + NSEC_PER_SEC - 1) / NSEC_PER_SEC;
}

static int ts_to_ns(struct timespec *ts, uint64_t *ns) {
    if(ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= (long) NSEC_PER_SEC || ts->tv_sec > 1000000000L)
        return 0;
    *ns = (uint64_t) ts->tv_sec * NSEC_PER_SEC + ts->tv_nsec;
    return 1;
}

static void ns_to_ts(uint64_t ns, struct timespec *ts) {
    ts->tv_sec = ns / NSEC_PER_SEC;
    ts->tv_nsec = ns % NSEC_PER_SEC;
}

static int tv_to_ns(struct timeval *tv, uint64_t *ns) {
    if(tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000 || tv->tv_sec > 1000000000L)
        return 0;
    *ns = (uint64_t) tv->tv_sec * NSEC_PER_SEC + (uint64_t) tv->tv_usec * 1000;
    return 1;
}

static void ns_to_tv(uint64_t ns, struct timeval *tv) {
    tv->tv_sec = ns / NSEC_PER_SEC;
    tv->tv_usec = (ns % NSEC_PER_SEC) / 1000;
}

// The time of a clock in ns: 0, or -EINVAL for an unknown clock
static int clock_read(uint64_t clock, uint64_t *ns) {
    switch(clock) {
        case CLOCK_REALTIME:
        case CLOCK_REALTIME_COARSE:
        case CLOCK_TAI:
            *ns = clock_realtime_ns();
            return 0;
        case CLOCK_MONOTONIC:
        case CLOCK_MONOTONIC_RAW:
        case CLOCK_MONOTONIC_COARSE:
        case CLOCK_BOOTTIME:
            *ns = clock_ns();
            return 0;
        case CLOCK_PROCESS_CPUTIME_ID:
        case CLOCK_THREAD_CPUTIME_ID: {
            // The time of this slice too (since the last accounting)
            uint64_t flags = sched_lock_irqsave();
            *ns = cur()->cpu_ns + (clock_ns() - this_cpu()->last_account);
            sched_unlock_irqrestore(flags);
            return 0;
        }
    }
    return -EINVAL;
}

/* clock_gettime(clock, ts) */
static uint64_t sys_clock_gettime(uint64_t clock, uint64_t ts) {
    if(!buf_ok(ts, sizeof(struct timespec), 1))
        return E(EFAULT);
    uint64_t ns;
    int r = clock_read(clock, &ns);
    if(r < 0)
        return R(r);
    ns_to_ts(ns, (struct timespec *) ts);
    return 0;
}

/* clock_getres(clock, ts) */
static uint64_t sys_clock_getres(uint64_t clock, uint64_t ts) {
    uint64_t ns;
    if(clock_read(clock, &ns) < 0)
        return E(EINVAL);
    if(ts) {
        if(!buf_ok(ts, sizeof(struct timespec), 1))
            return E(EFAULT);
        ns_to_ts(clock_resolution_ns(), (struct timespec *) ts);
    }
    return 0;
}

/* nanosleep(req, rem): EINTR if a signal came (rem: the time left) */
static uint64_t sys_nanosleep(uint64_t req, uint64_t rem) {
    struct timespec r;
    uint64_t ns;
    if(!buf_ok(req, sizeof(r), 0) || (rem && !buf_ok(rem, sizeof(struct timespec), 1)))
        return E(EFAULT);
    memcpy(&r, (void *) req, sizeof(r));
    if(!ts_to_ns(&r, &ns))
        return E(EINVAL);
    uint64_t end = clock_ns() + ns;
    if(sleep_ns(ns) < 0) {
        uint64_t now = clock_ns();
        if(rem)
            ns_to_ts(end > now ? end - now : 0, (struct timespec *) rem);
        return E(EINTR);
    }
    return 0;
}

/* setitimer(which, new, old) */
static uint64_t sys_setitimer(uint64_t which, uint64_t new, uint64_t old) {
    if(which != ITIMER_REAL)
        return E(EINVAL);
    if((new && !buf_ok(new, sizeof(struct itimerval), 0)) || (old && !buf_ok(old, sizeof(struct itimerval), 1)))
        return E(EFAULT);
    struct itimerval v;
    uint64_t value = 0, interval = 0, ov, oi;
    if(new) {
        memcpy(&v, (void *) new, sizeof(v));
        if(!tv_to_ns(&v.it_value, &value) || !tv_to_ns(&v.it_interval, &interval))
            return E(EINVAL);
        if(interval && interval < 100000)
            interval = 100000;      // at most 10000 signals a second
        set_alarm(cur(), value, interval, &ov, &oi);
    } else {
        process_t *me = cur();
        uint64_t now = clock_ns();
        ov = (me->alarm_at > now) ? me->alarm_at - now : 0;
        oi = me->alarm_interval;
    }
    if(old) {
        struct itimerval *o = (struct itimerval *) old;
        ns_to_tv(ov, &o->it_value);
        ns_to_tv(oi, &o->it_interval);
    }
    return 0;
}

/* getitimer(which, value) */
static uint64_t sys_getitimer(uint64_t which, uint64_t value) {
    if(!value)
        return E(EFAULT);
    return sys_setitimer(which, 0, value);
}

/* getrusage(who, usage): CPU time of the program or of its children */
static uint64_t sys_getrusage(uint64_t who, uint64_t ru) {
    if(!buf_ok(ru, sizeof(struct rusage), 1))
        return E(EFAULT);
    process_t *me = cur();
    uint64_t u, s;
    if((int64_t) who == RUSAGE_SELF) {
        u = me->user_ns;
        s = me->sys_ns;
    } else if((int64_t) who == RUSAGE_CHILDREN) {
        u = me->child_user_ns;
        s = me->child_sys_ns;
    } else {
        return E(EINVAL);
    }
    struct rusage *r = (struct rusage *) ru;
    memset(r, 0, sizeof(*r));
    ns_to_tv(u, &r->ru_utime);
    ns_to_tv(s, &r->ru_stime);
    return 0;
}

/* sched_yield() */
static uint64_t sys_sched_yield() {
    sched_yield();
    return 0;
}

/* ioctl(fd, request, arg): device control (the driver checks arg) */
#define FIONCLEX    0x5450
#define FIOCLEX     0x5451
#define FIONBIO     0x5421

static uint64_t sys_ioctl(uint64_t fd, uint64_t req, uint64_t arg) {
    vfile_t *kf = get_file(fd);
    if(kf == NULL)
        return E(EBADF);
    // Linux takes the request as unsigned int: musl passes an int, so codes
    // with bit 31 set (TIOCGPTN, _IOR) arrive sign-extended.
    req = (uint32_t) req;
    // The requests of every descriptor (Linux handles them before the driver)
    switch(req) {
        case FIOCLEX:
        case FIONCLEX: {
            process_t *p = cur();
            uint64_t f = spin_lock_irqsave(&p->fd_lock);
            p->fd_flags[fd] = (req == FIOCLEX) ? FD_CLOEXEC : 0;
            spin_unlock_irqrestore(&p->fd_lock, f);
            return 0;
        }
        case FIONBIO:
            if(!buf_ok(arg, sizeof(int), 0))
                return E(EFAULT);
            if(*(int *) arg)
                __atomic_or_fetch(&kf->mode, VFS_NONBLOCK, __ATOMIC_SEQ_CST);
            else
                __atomic_and_fetch(&kf->mode, ~VFS_NONBLOCK, __ATOMIC_SEQ_CST);
            return 0;
    }
    return R(vfs_ioctl(kf, req, (void *) arg));
}

/* mmap(addr, len, prot, flags, fd, offset) -> address (kernel/mm/mmap.c) */
static uint64_t sys_mmap(uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t fd,
                         uint64_t off) {
    vfile_t *kf = NULL;
    // Hints the kernel may ignore (like Linux does with most of them): no
    // overcommit accounting, stacks are ordinary memory, pages come on demand
    flags &= ~(uint64_t) (MAP_NORESERVE | MAP_STACK | MAP_POPULATE | MAP_NONBLOCK | MAP_DENYWRITE |
                          MAP_EXECUTABLE | MAP_GROWSDOWN | MAP_LOCKED | MAP_HUGETLB);
    int noreplace = (flags & MAP_FIXED_NOREPLACE) != 0;
    if(noreplace) {
        flags &= ~(uint64_t) MAP_FIXED_NOREPLACE;
        if(flags & MAP_FIXED)
            noreplace = 0;      // MAP_FIXED wins
        else if(addr & 0xFFF)
            return E(EINVAL);
    }
    if(!(flags & MAP_ANONYMOUS) && (kf = get_file(fd)) == NULL)
        return E(EBADF);
    int64_t r = mmap_map(cur()->as, addr, len, (int) prot, (int) flags, kf, off);
    if(noreplace && r >= 0 && (uint64_t) r != addr) {
        // The address was taken (or outside the mapping area): not elsewhere
        mmap_unmap(cur()->as, (uint64_t) r, len);
        return E(EEXIST);
    }
    return R(r);
}

/* munmap(addr, len) */
static uint64_t sys_munmap(uint64_t addr, uint64_t len) {
    return R(mmap_unmap(cur()->as, addr, len));
}

/* mprotect(addr, len, prot) */
static uint64_t sys_mprotect(uint64_t addr, uint64_t len, uint64_t prot) {
    return R(mmap_protect(cur()->as, addr, len, (int) prot));
}

/* msync(addr, len, flags): writes the dirty pages of shared file mappings */
static uint64_t sys_msync(uint64_t addr, uint64_t len, uint64_t flags) {
    if(flags & ~(uint64_t) (MS_ASYNC | MS_SYNC | MS_INVALIDATE))
        return E(EINVAL);
    return R(mmap_sync(cur()->as, addr, len));
}

/* fcntl(fd, cmd, arg): descriptor flags (FD_CLOEXEC), O_NONBLOCK, F_DUPFD */
static uint64_t sys_fcntl(uint64_t fd, uint64_t cmd, uint64_t arg) {
    process_t *p = cur();
    vfile_t *f = get_file(fd);
    if(f == NULL)
        return E(EBADF);
    switch(cmd) {
        case F_DUPFD:
        case F_DUPFD_CLOEXEC: {
            if(arg >= PROC_MAX_FILES)
                return E(EINVAL);
            int nfd = install_fd(p, (int) arg, vfs_dup(f), cmd == F_DUPFD_CLOEXEC);
            return nfd < 0 ? E(EMFILE) : (uint64_t) nfd;
        }
        case F_GETFD:
            return p->fd_flags[fd];
        case F_SETFD:
            p->fd_flags[fd] = arg & FD_CLOEXEC;
            return 0;
        case F_GETFL: {
            int rw = f->mode & (VFS_READ | VFS_WRITE);
            uint64_t fl = (rw == (VFS_READ | VFS_WRITE)) ? O_RDWR : (rw == VFS_WRITE) ? O_WRONLY : O_RDONLY;
            if(f->mode & VFS_APPEND)
                fl |= O_APPEND;
            if(f->mode & VFS_NONBLOCK)
                fl |= O_NONBLOCK;
            return fl;
        }
        case F_SETFL:
            // Only O_NONBLOCK and O_APPEND change (of the open file: shared with its dups)
            if(arg & O_NONBLOCK)
                __atomic_or_fetch(&f->mode, VFS_NONBLOCK, __ATOMIC_SEQ_CST);
            else
                __atomic_and_fetch(&f->mode, ~VFS_NONBLOCK, __ATOMIC_SEQ_CST);
            if((arg & O_APPEND) && (f->mode & VFS_WRITE))
                __atomic_or_fetch(&f->mode, VFS_APPEND, __ATOMIC_SEQ_CST);
            else if(!(arg & O_APPEND))
                __atomic_and_fetch(&f->mode, ~VFS_APPEND, __ATOMIC_SEQ_CST);
            return 0;
    }
    return E(EINVAL);
}

/*
 * The wait of poll, ppoll and select: kobj_wait on the objects of the files.
 * Fills in the revents of kp; timeout_ns < 0: no limit, 0: only checks. How many
 * entries have revents, or -EINTR
 */
static int64_t do_poll(struct pollfd *kp, uint64_t nfds, int64_t timeout_ns) {
    process_t *me = cur();
    kobj_wait_item_t small[4];
    kobj_wait_item_t *w = nfds <= 4 ? small : kmalloc(nfds * sizeof(kobj_wait_item_t));
    if(w == NULL)
        return -ENOMEM;
    int n = 0, bad = 0;
    for(uint64_t i = 0; i < nfds; i++) {
        kp[i].revents = 0;
        if(kp[i].fd < 0)
            continue;
        vfile_t *f = fd_get(me, kp[i].fd);
        if(f == NULL) {
            kp[i].revents = POLLNVAL;
            bad++;
            continue;
        }
        w[n++] = (kobj_wait_item_t) {
            .obj = &f->obj,
            .mask = poll_to_signals(kp[i].events) | H_SIGNAL_ERROR | H_SIGNAL_PEER_CLOSED,
        };
    }
    int64_t r = kobj_wait(w, n, bad ? 0 : timeout_ns, "poll");
    int ready = bad;
    for(uint64_t i = 0, k = 0; i < nfds; i++) {
        if(kp[i].fd < 0 || kp[i].revents)
            continue;
        kp[i].revents = (short) (signals_to_poll(w[k].pending) & (kp[i].events | POLLERR | POLLHUP));
        ready += kp[i].revents != 0;
        kobj_put(w[k++].obj);
    }
    if(w != small)
        kfree(w);
    return ready == 0 && r == -EINTR ? -EINTR : ready;
}

/* poll(fds, nfds, timeout_ms): timeout -1: no limit, 0: only checks.
 * Returns how many have revents */
static uint64_t sys_poll(uint64_t ufds, uint64_t nfds, uint64_t timeout) {
    struct pollfd kp[POLL_MAX];
    if(nfds > POLL_MAX)
        return E(EINVAL);
    if(nfds && !buf_ok(ufds, nfds * sizeof(struct pollfd), 1))
        return E(EFAULT);
    memcpy(kp, (void *) ufds, nfds * sizeof(struct pollfd));
    int tmo = (int) timeout;
    int64_t r = do_poll(kp, nfds, tmo < 0 ? -1 : (int64_t) tmo * 1000000LL);
    if(r < 0)
        return R(r);
    for(uint64_t i = 0; i < nfds; i++)
        ((struct pollfd *) ufds)[i].revents = kp[i].revents;
    return r;
}

/*
 * A temporary signal mask for one call (ppoll, pselect6; Linux sigmask arg):
 * set it, and after the call put the old one back, unless the call was
 * interrupted: then the handler's frame keeps the old mask (like sigsuspend)
 */
static int temp_mask_set(uint64_t umask, uint64_t size) {
    if(umask == 0)
        return 0;
    if(size != 8)
        return -EINVAL;
    if(!buf_ok(umask, 8, 0))
        return -EFAULT;
    thread_t *t = get_cur_thread();
    uint64_t f = sched_lock_irqsave();
    t->sig_saved_mask = t->sig_mask;
    t->sig_restore_mask = 1;
    t->sig_mask = *(uint64_t *) umask & ~ksig(SIGKILL);
    sched_unlock_irqrestore(f);
    return 0;
}

static void temp_mask_end(uint64_t umask, int64_t result) {
    thread_t *t = get_cur_thread();
    if(umask == 0 || result == -EINTR || !t->sig_restore_mask)
        return;
    uint64_t f = sched_lock_irqsave();
    t->sig_mask = t->sig_saved_mask;
    t->sig_restore_mask = 0;
    sched_unlock_irqrestore(f);
}

// A struct timespec of the program -> ns (*ns -1: no limit). 0 or -errno
static int user_timeout(uint64_t uts, int64_t *ns) {
    *ns = -1;
    if(uts == 0)
        return 0;
    if(!buf_ok(uts, sizeof(struct timespec), 0))
        return -EFAULT;
    uint64_t v;
    if(!ts_to_ns((struct timespec *) uts, &v))
        return -EINVAL;
    *ns = (int64_t) v;
    return 0;
}

/* ppoll(fds, nfds, timeout ts, sigmask, sigsetsize) */
static uint64_t sys_ppoll(uint64_t ufds, uint64_t nfds, uint64_t uts, uint64_t umask, uint64_t size) {
    struct pollfd kp[POLL_MAX];
    if(nfds > POLL_MAX)
        return E(EINVAL);
    if(nfds && !buf_ok(ufds, nfds * sizeof(struct pollfd), 1))
        return E(EFAULT);
    int64_t tmo;
    int r = user_timeout(uts, &tmo);
    if(r < 0)
        return R(r);
    if(uts && !buf_ok(uts, sizeof(struct timespec), 1))
        return E(EFAULT);
    memcpy(kp, (void *) ufds, nfds * sizeof(struct pollfd));
    if((r = temp_mask_set(umask, size)) < 0)
        return R(r);
    uint64_t start = clock_ns();
    int64_t res = do_poll(kp, nfds, tmo);
    temp_mask_end(umask, res);
    if(uts) {
        // Like Linux: the time that was left
        uint64_t used = clock_ns() - start;
        ns_to_ts(tmo > 0 && (uint64_t) tmo > used ? (uint64_t) tmo - used : 0, (struct timespec *) uts);
    }
    if(res < 0)
        return R(res);
    for(uint64_t i = 0; i < nfds; i++)
        ((struct pollfd *) ufds)[i].revents = kp[i].revents;
    return res;
}

/*
 * select on top of the poll loop: the fd_sets of the program (nfds bits each,
 * NULL allowed) become poll entries; timeout_ns as in do_poll. The ready count
 * (each bit counts) or -errno; the sets keep only the ready descriptors
 */
static int64_t do_select(uint64_t nfds, uint64_t urd, uint64_t uwr, uint64_t uex, int64_t timeout_ns) {
    if((int64_t) nfds < 0 || nfds > FD_SETSIZE)
        return -EINVAL;
    uint64_t bytes = ((nfds + 63) / 64) * 8;
    uint64_t sets[3] = { urd, uwr, uex };
    for(int k = 0; k < 3; k++)
        if(sets[k] && bytes && !buf_ok(sets[k], bytes, 1))
            return -EFAULT;
    struct pollfd kp[POLL_MAX];
    uint64_t n = 0;
    for(uint64_t fd = 0; fd < nfds; fd++) {
        short ev = 0;
        if(urd && FD_ISSET(fd, (fd_set *) urd))
            ev |= POLLIN;
        if(uwr && FD_ISSET(fd, (fd_set *) uwr))
            ev |= POLLOUT;
        if(uex && FD_ISSET(fd, (fd_set *) uex))
            ev |= POLLPRI;
        if(ev == 0)
            continue;
        if(fd >= PROC_MAX_FILES || n == POLL_MAX)
            return -EBADF;
        kp[n].fd = (int) fd;
        kp[n].events = ev;
        n++;
    }
    int64_t r = do_poll(kp, n, timeout_ns);
    if(r < 0)
        return r;
    for(uint64_t i = 0; i < n; i++)
        if(kp[i].revents & POLLNVAL)
            return -EBADF;
    for(int k = 0; k < 3; k++)
        if(sets[k] && bytes)
            memset((void *) sets[k], 0, bytes);
    int64_t count = 0;
    for(uint64_t i = 0; i < n; i++) {
        short re = kp[i].revents;
        if(urd && (kp[i].events & POLLIN) && (re & (POLLIN | POLLHUP | POLLERR))) {
            FD_SET(kp[i].fd, (fd_set *) urd);
            count++;
        }
        if(uwr && (kp[i].events & POLLOUT) && (re & (POLLOUT | POLLERR))) {
            FD_SET(kp[i].fd, (fd_set *) uwr);
            count++;
        }
        if(uex && (kp[i].events & POLLPRI) && (re & POLLPRI)) {
            FD_SET(kp[i].fd, (fd_set *) uex);
            count++;
        }
    }
    return count;
}

/* select(nfds, readfds, writefds, exceptfds, timeval): the timeval gets the time left */
static uint64_t sys_select(uint64_t nfds, uint64_t rd, uint64_t wr, uint64_t ex, uint64_t utv) {
    int64_t tmo = -1;
    if(utv) {
        if(!buf_ok(utv, sizeof(struct timeval), 1))
            return E(EFAULT);
        uint64_t v;
        if(!tv_to_ns((struct timeval *) utv, &v))
            return E(EINVAL);
        tmo = (int64_t) v;
    }
    uint64_t start = clock_ns();
    int64_t r = do_select(nfds, rd, wr, ex, tmo);
    if(utv) {
        uint64_t used = clock_ns() - start;
        ns_to_tv(tmo > 0 && (uint64_t) tmo > used ? (uint64_t) tmo - used : 0, (struct timeval *) utv);
    }
    return R(r);
}

/* epoll_pwait and epoll_pwait2 (kernel/fs/epoll.c does the rest) */
static uint64_t epoll_masked(uint64_t epfd, uint64_t events, uint64_t max, int64_t tmo, uint64_t umask,
                             uint64_t size) {
    int r = temp_mask_set(umask, size);
    if(r < 0)
        return R(r);
    int64_t res = epoll_wait_ns(epfd, events, max, tmo);
    temp_mask_end(umask, res);
    return R(res);
}

static uint64_t sys_epoll_pwait(uint64_t epfd, uint64_t events, uint64_t max, uint64_t timeout_ms, uint64_t umask,
                                uint64_t size) {
    int ms = (int) timeout_ms;
    return epoll_masked(epfd, events, max, ms < 0 ? -1 : (int64_t) ms * 1000000LL, umask, size);
}

static uint64_t sys_epoll_pwait2(uint64_t epfd, uint64_t events, uint64_t max, uint64_t uts, uint64_t umask,
                                 uint64_t size) {
    int64_t tmo;
    int r = user_timeout(uts, &tmo);
    return r < 0 ? R(r) : epoll_masked(epfd, events, max, tmo, umask, size);
}

/* pselect6(nfds, readfds, writefds, exceptfds, timespec, {sigmask *, size} *) */
static uint64_t sys_pselect6(uint64_t nfds, uint64_t rd, uint64_t wr, uint64_t ex, uint64_t uts, uint64_t usig) {
    int64_t tmo;
    int r = user_timeout(uts, &tmo);
    if(r < 0)
        return R(r);
    uint64_t umask = 0, size = 0;
    if(usig) {
        if(!buf_ok(usig, 2 * sizeof(uint64_t), 0))
            return E(EFAULT);
        umask = ((uint64_t *) usig)[0];
        size = ((uint64_t *) usig)[1];
    }
    if((r = temp_mask_set(umask, size)) < 0)
        return R(r);
    uint64_t start = clock_ns();
    int64_t res = do_select(nfds, rd, wr, ex, tmo);
    temp_mask_end(umask, res);
    if(uts && buf_ok(uts, sizeof(struct timespec), 1)) {
        uint64_t used = clock_ns() - start;
        ns_to_ts(tmo > 0 && (uint64_t) tmo > used ? (uint64_t) tmo - used : 0, (struct timespec *) uts);
    }
    return R(res);
}

/* ftruncate(fd, size) */
static uint64_t sys_ftruncate(uint64_t fd, uint64_t size) {
    vfile_t *f = get_file(fd);
    if(f == NULL)
        return E(EBADF);
    if((int64_t) size < 0)
        return E(EINVAL);
    return R(vfs_ftruncate(f, size));
}

static int my_pid() {
    return cur()->thread_list->pid;
}

/* setsid(): a new session and process group led by the caller, without a
 * controlling terminal (EPERM if it leads a process group already: fork first) */
static uint64_t sys_setsid() {
    process_t *me = cur();
    int pid = my_pid();
    uint64_t flags = sched_lock_irqsave();
    int r = pid;
    if(me->pgid == pid)
        r = -EPERM;
    else {
        me->sid = pid;
        me->pgid = pid;
        me->ctty = 0;
        me->ctty_gen = 0;
    }
    sched_unlock_irqrestore(flags);
    return R(r);
}

/* setpgid(pid, pgid): moves the caller or its child (0: the caller) to the
 * group pgid of its session (0: a new group with its own pid) */
static uint64_t sys_setpgid(uint64_t upid, uint64_t upgid) {
    int me_pid = my_pid();
    int pid = upid ? (int) upid : me_pid;
    int pgid = upgid ? (int) upgid : pid;
    if((int) upgid < 0 || (int) upid < 0)
        return E(EINVAL);
    int r = 0;
    uint64_t flags = sched_lock_irqsave();
    process_t *me = cur();
    process_t *t = get_proc_by_id(pid);
    if(t == NULL || (pid != me_pid && t->parent_pid != me_pid) || proc_is_kernel(t))
        r = -ESRCH;
    else if(t->sid == pid || t->sid != me->sid)
        r = -EPERM;     // a session leader, or another session
    else if(pgid != pid) {
        // The group must exist in the same session
        int found = 0;
        process_t *q = me;
        int n = get_nproc();
        for(int i = 0; i < n && !found; i++, q = q->next)
            if(q->pgid == pgid && q->sid == me->sid && q->state != PROC_STOPPED)
                found = 1;
        if(!found)
            r = -EPERM;
    }
    if(r == 0)
        t->pgid = pgid;
    sched_unlock_irqrestore(flags);
    return R(r);
}

/* getpgid(pid), getsid(pid) (0: the caller) */
static uint64_t get_ids(uint64_t pid, int sid) {
    int r;
    uint64_t flags = sched_lock_irqsave();
    process_t *t = pid ? get_proc_by_id((int) pid) : cur();
    if(t == NULL || proc_is_kernel(t))
        r = -ESRCH;
    else
        r = sid ? t->sid : t->pgid;
    sched_unlock_irqrestore(flags);
    return R(r);
}

static uint64_t sys_getpgid(uint64_t pid) {
    return get_ids(pid, 0);
}

static uint64_t sys_getsid(uint64_t pid) {
    return get_ids(pid, 1);
}

static uint64_t sys_getpgrp() {
    return get_ids(0, 0);
}

/*
 * arch_prctl(code, addr): the thread pointer of the calling thread (%fs base,
 * its TLS block). ARCH_SET_FS: addr must be a user address; ARCH_GET_FS: stored at *addr
 */
static uint64_t sys_arch_prctl(uint64_t code, uint64_t addr) {
    thread_t *t = get_cur_thread();
    if(code == ARCH_SET_FS) {
        if(addr >= USER_SPACE_END)
            return E(EPERM);
        // With interrupts off: the scheduler compares t->fs_base with the MSR's
        uint64_t f = irq_save();
        t->fs_base = addr;
        msr_write(MSR_FS_BASE, addr);
        irq_restore(f);
        return 0;
    }
    if(code == ARCH_GET_FS) {
        if(!buf_ok(addr, sizeof(uint64_t), 1))
            return E(EFAULT);
        *(uint64_t *) addr = t->fs_base;
        return 0;
    }
    return E(EINVAL);
}

/* futex(uaddr, op, val, timeout, uaddr2, val3) (kernel/proc/futex.c) */
static uint64_t sys_futex(uint64_t uaddr, uint64_t op, uint64_t val, uint64_t timeout, uint64_t uaddr2, uint64_t val3) {
    return R(futex_op(uaddr, (int) op, (uint32_t) val, timeout, uaddr2, (uint32_t) val3));
}

/* gettid() */
static uint64_t sys_gettid() {
    return get_cur_thread()->pid;
}

/* set_tid_address(ctid): cleared (+ futex wake) when the thread exits -> tid */
static uint64_t sys_set_tid_address(uint64_t ctid) {
    thread_t *t = get_cur_thread();
    t->clear_tid = ctid;
    return t->pid;
}

/* tgkill(tgid, tid, sig): a signal to thread tid of process tgid */
static uint64_t sys_tgkill(uint64_t tgid, uint64_t tid, uint64_t sig) {
    if((int) tgid <= 0 || (int) tid <= 0 || sig >= KSIG_NSIG)
        return E(EINVAL);
    return R(thread_signal_tid((int) tgid, (int) tid, (int) sig));
}

/* tkill(tid, sig) */
static uint64_t sys_tkill(uint64_t tid, uint64_t sig) {
    if((int) tid <= 0 || sig >= KSIG_NSIG)
        return E(EINVAL);
    return R(thread_signal_tid(0, (int) tid, (int) sig));
}

/*
 * The table, indexed by number. FRAME: the handler gets the frame (struct regs *)
 * instead of the arguments, to change the registers the program goes back with
 * (fork: the child's copy, execve: the new program, rt_sigreturn: all of them)
 */
typedef struct {
    void *fn;
    int frame;
} syscall_t;

#define CALL(f)     { (void *) &(f), 0 }
#define FRAME(f)    { (void *) &(f), 1 }

typedef uint64_t (*syscall_frame_func)(struct regs *);

static uint64_t sys_fork(struct regs *r) {
    return R(proc_fork(r));
}

/* clone(flags, stack, ptid, ctid, tls): the new thread or process starts from a
 * copy of this frame (kernel/proc/thread.c) */
static uint64_t sys_clone(struct regs *r) {
    return R(proc_clone(r, r->rdi, r->rsi, r->rdx, r->r10, r->r8));
}

/* ------------------------------------------------------------------------- */
/* Linux calls the C libraries expect (musl's startup, stdio, sysconf...)    */
/* ------------------------------------------------------------------------- */

/* uname(struct utsname *) */
static uint64_t sys_uname(uint64_t u) {
    if(!buf_ok(u, sizeof(struct utsname), 1))
        return E(EFAULT);
    struct utsname *n = (struct utsname *) u;
    memset(n, 0, sizeof(*n));
    strcpy(n->sysname, "MyOS");
    strcpy(n->nodename, "myos");
    strcpy(n->release, "1.0");
    strcpy(n->version, "#1 " __DATE__ " " __TIME__);
    strcpy(n->machine, "x86_64");
    strcpy(n->domainname, "(none)");
    return 0;
}

/* umask(mask) -> the old one (kept for programs; files have no permissions) */
static uint64_t sys_umask(uint64_t mask) {
    process_t *p = cur();
    return __atomic_exchange_n(&p->umask, (uint32_t) mask & 0777, __ATOMIC_SEQ_CST);
}

// The fixed limits of MyOS (struct rlimit, cur = max)
static int rlimit_of(uint64_t res, struct rlimit *rl) {
    if(res >= RLIM_NLIMITS)
        return -EINVAL;
    uint64_t v = RLIM_INFINITY;
    if(res == RLIMIT_NOFILE)
        v = PROC_MAX_FILES;
    else if(res == RLIMIT_STACK)
        v = USER_STACK_MAX;
    else if(res == RLIMIT_CORE)
        v = 0;
    rl->rlim_cur = rl->rlim_max = v;
    return 0;
}

/* prlimit64(pid, resource, new *, old *): pid 0 or the caller. The limits are
 * fixed: a new value must be the same as the current one (else EPERM) */
static uint64_t sys_prlimit64(uint64_t pid, uint64_t res, uint64_t unew, uint64_t uold) {
    if(pid != 0 && (int) pid != cur()->thread_list->pid) {
        process_t *p = proc_get((int) pid);
        int exists = p != NULL && p->state != PROC_STOPPED;
        proc_put(p);
        return E(exists ? EPERM : ESRCH);
    }
    struct rlimit rl;
    int r = rlimit_of(res, &rl);
    if(r < 0)
        return R(r);
    if((unew && !buf_ok(unew, sizeof(rl), 0)) || (uold && !buf_ok(uold, sizeof(rl), 1)))
        return E(EFAULT);
    if(unew) {
        struct rlimit *n = (struct rlimit *) unew;
        if(n->rlim_cur > n->rlim_max)
            return E(EINVAL);
        if(n->rlim_cur != rl.rlim_cur || n->rlim_max != rl.rlim_max)
            return E(EPERM);
    }
    if(uold)
        memcpy((void *) uold, &rl, sizeof(rl));
    return 0;
}

/* getrlimit(resource, rlim *) */
static uint64_t sys_getrlimit(uint64_t res, uint64_t rl) {
    if(rl == 0)
        return E(EFAULT);
    return sys_prlimit64(0, res, 0, rl);
}

/* setrlimit(resource, rlim *) */
static uint64_t sys_setrlimit(uint64_t res, uint64_t rl) {
    if(rl == 0)
        return E(EFAULT);
    return sys_prlimit64(0, res, rl, 0);
}

// Linux struct sysinfo (x86_64, 112 bytes); MyOS's own sysinfo_t is another thing
struct linux_sysinfo {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, pad;
    uint32_t pad2;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
    char reserved[4];
};
_Static_assert(sizeof(struct linux_sysinfo) == 112, "Linux struct sysinfo");

/* sysinfo(struct sysinfo *): uptime, memory (bytes, mem_unit 1), processes */
static uint64_t sys_sysinfo(uint64_t u) {
    if(!buf_ok(u, sizeof(struct linux_sysinfo), 1))
        return E(EFAULT);
    sysinfo_t si;
    sysinfo_fill(&si);
    struct linux_sysinfo *l = (struct linux_sysinfo *) u;
    memset(l, 0, sizeof(*l));
    l->uptime = (int64_t) (clock_ns() / NSEC_PER_SEC);
    l->totalram = si.mem_total_kb * 1024;
    l->freeram = si.mem_free_kb * 1024;
    l->procs = (uint16_t) get_nproc();
    l->mem_unit = 1;
    return 0;
}

#define NS_PER_CLK_TCK  (NSEC_PER_SEC / 100)    // times(): 100 ticks a second

/* times(struct tms *) -> clock ticks since boot */
static uint64_t sys_times(uint64_t u) {
    if(u) {
        if(!buf_ok(u, sizeof(struct tms), 1))
            return E(EFAULT);
        process_t *me = cur();
        struct tms *t = (struct tms *) u;
        t->tms_utime = me->user_ns / NS_PER_CLK_TCK;
        t->tms_stime = me->sys_ns / NS_PER_CLK_TCK;
        t->tms_cutime = me->child_user_ns / NS_PER_CLK_TCK;
        t->tms_cstime = me->child_sys_ns / NS_PER_CLK_TCK;
    }
    return clock_ns() / NS_PER_CLK_TCK;
}

/* gettimeofday(timeval *, timezone *): the timezone is UTC */
static uint64_t sys_gettimeofday(uint64_t tv, uint64_t tz) {
    if((tv && !buf_ok(tv, sizeof(struct timeval), 1)) || (tz && !buf_ok(tz, 2 * sizeof(int), 1)))
        return E(EFAULT);
    if(tv)
        ns_to_tv(clock_realtime_ns(), (struct timeval *) tv);
    if(tz)
        memset((void *) tz, 0, 2 * sizeof(int));
    return 0;
}

/* clock_nanosleep(clock, flags, req, rem): TIMER_ABSTIME = until the clock shows req */
static uint64_t sys_clock_nanosleep(uint64_t clock, uint64_t flags, uint64_t req, uint64_t rem) {
    if(clock == CLOCK_THREAD_CPUTIME_ID || clock == CLOCK_PROCESS_CPUTIME_ID)
        return E(EINVAL);       // CPU time clocks: not as sleep clocks
    uint64_t now;
    if(clock_read(clock, &now) < 0)
        return E(EINVAL);
    if(flags & ~(uint64_t) TIMER_ABSTIME)
        return E(EINVAL);
    if(!buf_ok(req, sizeof(struct timespec), 0) || (rem && !buf_ok(rem, sizeof(struct timespec), 1)))
        return E(EFAULT);
    uint64_t ns;
    if(!ts_to_ns((struct timespec *) req, &ns))
        return E(EINVAL);
    if(flags & TIMER_ABSTIME)
        ns = ns > now ? ns - now : 0;
    uint64_t end = clock_ns() + ns;
    if(ns && sleep_ns(ns) < 0) {
        uint64_t t = clock_ns();
        if(rem && !(flags & TIMER_ABSTIME))
            ns_to_ts(end > t ? end - t : 0, (struct timespec *) rem);
        return E(EINTR);
    }
    return 0;
}

#define MEMBARRIER_CMD_QUERY                        0
#define MEMBARRIER_CMD_PRIVATE_EXPEDITED            8
#define MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED   16

/*
 * membarrier(cmd, flags, cpu_id): every running thread of this process passes a
 * memory barrier before the call returns (musl's dlopen: the new TLS seen by
 * all threads). The CPUs running our address space take an interrupt (a TLB
 * shootdown of one page, waited for: iretq serializes them)
 */
static uint64_t sys_membarrier(uint64_t cmd, uint64_t flags) {
    if(flags)
        return E(EINVAL);
    switch(cmd) {
        case MEMBARRIER_CMD_QUERY:
            return MEMBARRIER_CMD_PRIVATE_EXPEDITED | MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED;
        case MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED:
            return 0;
        case MEMBARRIER_CMD_PRIVATE_EXPEDITED:
            smp_mb();
            tlb_flush_user(proc_pdir(cur()), USER_SPACE_START, USER_SPACE_START + PAGE_SIZE);
            return 0;
    }
    return E(EINVAL);
}

/* madvise(addr, len, advice): hints only; MADV_DONTNEED (the pages would have
 * to read as zeros afterwards) is not supported */
static uint64_t sys_madvise(uint64_t addr, uint64_t len, uint64_t advice) {
    if(addr & 0xFFF)
        return E(EINVAL);
    if(addr + len < addr || addr + len > USER_SPACE_END)
        return E(ENOMEM);
    switch(advice) {
        case MADV_NORMAL:
        case MADV_RANDOM:
        case MADV_SEQUENTIAL:
        case MADV_WILLNEED:
        case MADV_FREE:
            return 0;
    }
    return E(EINVAL);
}

/* mremap(old, old_len, new_len, flags, new_addr): shrinking unmaps the end, the
 * same size is a no-op; growing is not supported (ENOMEM: the C library copies) */
static uint64_t sys_mremap(uint64_t old, uint64_t old_len, uint64_t new_len, uint64_t flags) {
    if((old & 0xFFF) || new_len == 0 || (flags & ~(uint64_t) (MREMAP_MAYMOVE | MREMAP_FIXED)))
        return E(EINVAL);
    if((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE))
        return E(EINVAL);
    old_len = (old_len + 0xFFF) & ~0xFFFULL;
    new_len = (new_len + 0xFFF) & ~0xFFFULL;
    if(flags & MREMAP_FIXED)
        return E(ENOMEM);
    if(new_len == old_len)
        return old;
    if(new_len < old_len) {
        int64_t r = mmap_unmap(cur()->as, old + new_len, old_len - new_len);
        return r < 0 ? R(r) : old;
    }
    return E(ENOMEM);
}

/* set_robust_list(head, len): kept by the C library for robust mutexes; MyOS
 * doesn't walk the list when a thread dies (only the size is checked) */
static uint64_t sys_set_robust_list(uint64_t head, uint64_t len) {
    (void) head;
    return len == 24 ? 0 : E(EINVAL);
}

/* rt_sigpending(set *, size): the signals waiting that the thread blocks */
static uint64_t sys_rt_sigpending(uint64_t uset, uint64_t size) {
    if(size > 8)
        return E(EINVAL);
    if(!buf_ok(uset, size, 1))
        return E(EFAULT);
    uint64_t set = proc_sigpending();
    memcpy((void *) uset, &set, size);
    return 0;
}

/* rt_sigsuspend(mask *, 8): waits with that mask until a handler runs (EINTR) */
static uint64_t sys_rt_sigsuspend(uint64_t umask, uint64_t size) {
    if(size != 8)
        return E(EINVAL);
    if(!buf_ok(umask, 8, 0))
        return E(EFAULT);
    return R(proc_sigsuspend(*(uint64_t *) umask));
}

/* pause(): waits until a signal handler runs (EINTR) */
static uint64_t sys_pause() {
    return R(proc_pause());
}

/* rt_sigtimedwait(set *, siginfo *, timeout *, 8) -> the signal taken */
static uint64_t sys_rt_sigtimedwait(uint64_t uset, uint64_t uinfo, uint64_t uts, uint64_t size) {
    if(size != 8)
        return E(EINVAL);
    if(!buf_ok(uset, 8, 0) || (uinfo && !buf_ok(uinfo, sizeof(siginfo_t), 1)))
        return E(EFAULT);
    int64_t tmo = 0;
    if(uts) {
        int r = user_timeout(uts, &tmo);
        if(r < 0)
            return R(r);
        if(tmo == 0)
            tmo = -1;       // only checks
    }
    int sig = proc_sigtimedwait(*(uint64_t *) uset, tmo);
    if(sig > 0 && uinfo) {
        siginfo_t *si = (siginfo_t *) uinfo;
        memset(si, 0, sizeof(*si));
        si->si_signo = sig;
        si->si_code = SI_USER;
    }
    return R(sig);
}

/* sigaltstack(ss *, old *): the stack for handlers with SA_ONSTACK */
static uint64_t sys_sigaltstack(struct regs *r) {
    return R(proc_sigaltstack(r->rdi, r->rsi, r->rsp));
}

/* vfork(): fork, and the parent waits until the child runs exec or ends (the
 * memory is a copy-on-write one, not shared like on Linux) */
static uint64_t sys_vfork(struct regs *r) {
    int pid = proc_fork_vfork(r, r->rsp);
    if(pid > 0)
        proc_vfork_wait(pid);
    return R(pid);
}

/* rt_sigreturn(): the registers and the mask from the handler's frame */
static uint64_t sys_rt_sigreturn(struct regs *r) {
    disable_int();      // as before the call: the FPU state goes straight into the CPU
    proc_sigreturn(r);
    return r->rax;      // what the frame had
}

/* 203: accept a short mask, with missing bits considered clear. */
static uint64_t sys_sched_setaffinity(uint64_t tid, uint64_t len, uint64_t mask) {
    if(len == 0)
        return E(EINVAL);
    cpu_set_t requested = {0};
    size_t bytes = len < sched_affinity_size() ? len : sched_affinity_size();
    if(copy_from_user(&requested, (const void *) mask, bytes) < 0)
        return E(EFAULT);
    return (uint64_t) (int64_t) sched_setaffinity((int) tid, &requested);
}

/* 204: return the size of the kernel's mask, rounded to whole words. */
static uint64_t sys_sched_getaffinity(uint64_t tid, uint64_t len, uint64_t mask) {
    size_t bytes = sched_affinity_size();
    if(len < bytes || len % sizeof(unsigned long))
        return E(EINVAL);
    cpu_set_t result;
    int r = sched_getaffinity((int) tid, &result);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    if(copy_to_user((void *) mask, &result, bytes) < 0)
        return E(EFAULT);
    return bytes;
}

/* 309: getcpu(cpu *, node *, cache) -> 0: the CPU running the caller (node 0) */
static uint64_t sys_getcpu(uint64_t cpu, uint64_t node, uint64_t cache) {
    (void) cache;
    process_t *p = cur();
    if((cpu && !vmm_user_ok(proc_pdir(p), cpu, sizeof(unsigned), 1)) ||
       (node && !vmm_user_ok(proc_pdir(p), node, sizeof(unsigned), 1)))
        return E(EFAULT);
    unsigned c = (unsigned) this_cpu_read(id);
    if(cpu)
        *(unsigned *) cpu = c;
    if(node)
        *(unsigned *) node = 0;
    return 0;
}


static const syscall_t syscalls[] = {
    [SYS_READ] = CALL(sys_read),
    [SYS_WRITE] = CALL(sys_write),
    [SYS_CLOSE] = CALL(sys_close),
    [SYS_POLL] = CALL(sys_poll),
    [SYS_MMAP] = CALL(sys_mmap),
    [SYS_MPROTECT] = CALL(sys_mprotect),
    [SYS_MUNMAP] = CALL(sys_munmap),
    [SYS_BRK] = CALL(sys_brk),
    [SYS_RT_SIGACTION] = CALL(sys_rt_sigaction),
    [SYS_RT_SIGPROCMASK] = CALL(sys_rt_sigprocmask),
    [SYS_RT_SIGRETURN] = FRAME(sys_rt_sigreturn),
    [SYS_IOCTL] = CALL(sys_ioctl),
    [SYS_PIPE] = CALL(sys_pipe),
    [SYS_SCHED_YIELD] = CALL(sys_sched_yield),
    [SYS_MSYNC] = CALL(sys_msync),
    [SYS_DUP] = CALL(sys_dup),
    [SYS_DUP2] = CALL(sys_dup2),
    [SYS_NANOSLEEP] = CALL(sys_nanosleep),
    [SYS_GETITIMER] = CALL(sys_getitimer),
    [SYS_ALARM] = CALL(sys_alarm),
    [SYS_SETITIMER] = CALL(sys_setitimer),
    [SYS_GETPID] = CALL(sys_getpid),
    // Sockets (kernel/net/socket_syscalls.c)
    [SYS_SOCKET] = CALL(sys_socket),
    [SYS_CONNECT] = CALL(sys_connect),
    [SYS_ACCEPT] = CALL(sys_accept),
    [SYS_SENDTO] = CALL(sys_sendto),
    [SYS_RECVFROM] = CALL(sys_recvfrom),
    [SYS_SENDMSG] = CALL(sys_sendmsg),
    [SYS_RECVMSG] = CALL(sys_recvmsg),
    [SYS_SHUTDOWN] = CALL(sys_shutdown),
    [SYS_BIND] = CALL(sys_bind),
    [SYS_LISTEN] = CALL(sys_listen),
    [SYS_SOCKETPAIR] = CALL(sys_socketpair),
    [SYS_GETSOCKNAME] = CALL(sys_getsockname),
    [SYS_GETPEERNAME] = CALL(sys_getpeername),
    [SYS_SETSOCKOPT] = CALL(sys_setsockopt),
    [SYS_GETSOCKOPT] = CALL(sys_getsockopt),
    [SYS_FORK] = FRAME(sys_fork),
    [SYS_EXECVE] = FRAME(sys_execve),
    [SYS_CLONE] = FRAME(sys_clone),
    [SYS_EXIT] = CALL(sys_exit),            // one thread
    // Files and directories (kernel/fs/vfs_syscalls.c)
    [SYS_OPEN] = CALL(sys_open),
    [SYS_STAT] = CALL(sys_stat),
    [SYS_FSTAT] = CALL(sys_fstat),
    [SYS_LSTAT] = CALL(sys_lstat),
    [SYS_LSEEK] = CALL(sys_lseek),
    [SYS_ACCESS] = CALL(sys_access),
    [SYS_FSYNC] = CALL(sys_fsync),
    [SYS_SYNC] = CALL(sys_sync),
    [SYS_FDATASYNC] = CALL(sys_fsync),
    [SYS_TRUNCATE] = CALL(sys_truncate),
    [SYS_FCHDIR] = CALL(sys_fchdir),
    [SYS_RENAME] = CALL(sys_rename),
    [SYS_MKDIR] = CALL(sys_mkdir),
    [SYS_RMDIR] = CALL(sys_rmdir),
    [SYS_CREAT] = CALL(sys_creat),
    [SYS_UNLINK] = CALL(sys_unlink),
    [SYS_GETDENTS64] = CALL(sys_getdents64),
    [SYS_OPENAT] = CALL(sys_openat),
    [SYS_MKDIRAT] = CALL(sys_mkdirat),
    [SYS_NEWFSTATAT] = CALL(sys_newfstatat),
    [SYS_UNLINKAT] = CALL(sys_unlinkat),
    [SYS_RENAMEAT] = CALL(sys_renameat),
    [SYS_FACCESSAT] = CALL(sys_faccessat),
    [SYS_RENAMEAT2] = CALL(sys_renameat2),
    [SYS_WAIT4] = CALL(sys_wait4),
    [SYS_KILL] = CALL(sys_kill),
    [SYS_FCNTL] = CALL(sys_fcntl),
    [SYS_FTRUNCATE] = CALL(sys_ftruncate),
    [SYS_GETCWD] = CALL(sys_getcwd),
    [SYS_CHDIR] = CALL(sys_chdir),
    [SYS_GETRUSAGE] = CALL(sys_getrusage),
    [SYS_SETPGID] = CALL(sys_setpgid),
    [SYS_GETPPID] = CALL(sys_getppid),
    [SYS_GETPGRP] = CALL(sys_getpgrp),
    [SYS_SETSID] = CALL(sys_setsid),
    [SYS_GETPGID] = CALL(sys_getpgid),
    [SYS_GETSID] = CALL(sys_getsid),
    [SYS_ARCH_PRCTL] = CALL(sys_arch_prctl),
    [SYS_MOUNT] = CALL(sys_mount),
    [SYS_UMOUNT2] = CALL(sys_umount2),
    [SYS_REBOOT] = CALL(sys_reboot),
    [SYS_GETTID] = CALL(sys_gettid),
    [SYS_FUTEX] = CALL(sys_futex),
    [SYS_CLOCK_GETTIME] = CALL(sys_clock_gettime),
    [SYS_CLOCK_GETRES] = CALL(sys_clock_getres),
    [SYS_TKILL] = CALL(sys_tkill),
    [SYS_SET_TID_ADDRESS] = CALL(sys_set_tid_address),
    [SYS_EXIT_GROUP] = CALL(sys_exit_group),
    [SYS_TGKILL] = CALL(sys_tgkill),
    [SYS_SCHED_SETAFFINITY] = CALL(sys_sched_setaffinity),
    [SYS_SCHED_GETAFFINITY] = CALL(sys_sched_getaffinity),
    [SYS_GETCPU] = CALL(sys_getcpu),
    // What the C libraries (musl) need besides the above
    [SYS_PREAD64] = CALL(sys_pread64),
    [SYS_PWRITE64] = CALL(sys_pwrite64),
    [SYS_SENDFILE] = CALL(sys_sendfile),
    [SYS_READV] = CALL(sys_readv),
    [SYS_WRITEV] = CALL(sys_writev),
    [SYS_PREADV] = CALL(sys_preadv),
    [SYS_PWRITEV] = CALL(sys_pwritev),
    [SYS_PREADV2] = CALL(sys_preadv2),
    [SYS_PWRITEV2] = CALL(sys_pwritev2),
    [SYS_SELECT] = CALL(sys_select),
    [SYS_PSELECT6] = CALL(sys_pselect6),
    [SYS_PPOLL] = CALL(sys_ppoll),
    // Kernel objects as Linux descriptors (kernel/fs/epoll.c, eventfd.c)
    [SYS_EPOLL_CREATE] = CALL(sys_epoll_create),
    [SYS_EPOLL_CREATE1] = CALL(sys_epoll_create1),
    [SYS_EPOLL_CTL] = CALL(sys_epoll_ctl),
    [SYS_EPOLL_WAIT] = CALL(sys_epoll_wait),
    [SYS_EPOLL_PWAIT] = CALL(sys_epoll_pwait),
    [SYS_EPOLL_PWAIT2] = CALL(sys_epoll_pwait2),
    [SYS_EVENTFD] = CALL(sys_eventfd),
    [SYS_EVENTFD2] = CALL(sys_eventfd2),
    [SYS_TIMERFD_CREATE] = CALL(sys_timerfd_create),
    [SYS_TIMERFD_SETTIME] = CALL(sys_timerfd_settime),
    [SYS_TIMERFD_GETTIME] = CALL(sys_timerfd_gettime),
    [SYS_MREMAP] = CALL(sys_mremap),
    [SYS_MADVISE] = CALL(sys_madvise),
    [SYS_PAUSE] = CALL(sys_pause),
    [SYS_VFORK] = FRAME(sys_vfork),
    [SYS_UNAME] = CALL(sys_uname),
    [SYS_LINK] = CALL(sys_link),
    [SYS_LINKAT] = CALL(sys_linkat),
    [SYS_SYMLINK] = CALL(sys_symlink),
    [SYS_SYMLINKAT] = CALL(sys_symlinkat),
    [SYS_READLINK] = CALL(sys_readlink),
    [SYS_READLINKAT] = CALL(sys_readlinkat),
    [SYS_CHMOD] = CALL(sys_chmod),
    [SYS_FCHMOD] = CALL(sys_fchmod),
    [SYS_FCHMODAT] = CALL(sys_fchmodat),
    [SYS_CHOWN] = CALL(sys_chown),
    [SYS_FCHOWN] = CALL(sys_fchown),
    [SYS_LCHOWN] = CALL(sys_chown),
    [SYS_FCHOWNAT] = CALL(sys_fchownat),
    [SYS_UMASK] = CALL(sys_umask),
    [SYS_GETTIMEOFDAY] = CALL(sys_gettimeofday),
    [SYS_GETRLIMIT] = CALL(sys_getrlimit),
    [SYS_SETRLIMIT] = CALL(sys_setrlimit),
    [SYS_PRLIMIT64] = CALL(sys_prlimit64),
    [SYS_SYSINFO] = CALL(sys_sysinfo),
    [SYS_TIMES] = CALL(sys_times),
    [SYS_RT_SIGPENDING] = CALL(sys_rt_sigpending),
    [SYS_RT_SIGTIMEDWAIT] = CALL(sys_rt_sigtimedwait),
    [SYS_RT_SIGSUSPEND] = CALL(sys_rt_sigsuspend),
    [SYS_SIGALTSTACK] = FRAME(sys_sigaltstack),
    [SYS_CLOCK_NANOSLEEP] = CALL(sys_clock_nanosleep),
    [SYS_SET_ROBUST_LIST] = CALL(sys_set_robust_list),
    [SYS_DUP3] = CALL(sys_dup3),
    [SYS_PIPE2] = CALL(sys_pipe2),
    [SYS_GETRANDOM] = CALL(sys_getrandom),
    [SYS_MEMFD_CREATE] = CALL(sys_memfd_create),
    [SYS_MEMBARRIER] = CALL(sys_membarrier),
};

// MyOS's own calls, from SYS_MYOS_BASE
static const syscall_t myos_syscalls[] = {
    [SYS_SPAWN - SYS_MYOS_BASE] = CALL(sys_spawn),
    // Handles (kernel/proc/handle.c)
    [SYS_H_CLOSE - SYS_MYOS_BASE] = CALL(sys_h_close),
    [SYS_H_DUPLICATE - SYS_MYOS_BASE] = CALL(sys_h_duplicate),
    [SYS_H_REPLACE - SYS_MYOS_BASE] = CALL(sys_h_replace),
    [SYS_H_WAIT_ONE - SYS_MYOS_BASE] = CALL(sys_h_wait_one),
    [SYS_H_WAIT_MANY - SYS_MYOS_BASE] = CALL(sys_h_wait_many),
    [SYS_H_SIGNAL - SYS_MYOS_BASE] = CALL(sys_h_signal),
    [SYS_H_INFO - SYS_MYOS_BASE] = CALL(sys_h_info),
    [SYS_EVENT_CREATE - SYS_MYOS_BASE] = CALL(sys_event_create),
    [SYS_H_SIGNAL_WAIT - SYS_MYOS_BASE] = CALL(sys_h_signal_wait),
    // Timer, channel, memory object (kernel/proc/ktimer.c, channel.c, vmo.c)
    [SYS_TIMER_CREATE - SYS_MYOS_BASE] = CALL(sys_timer_create),
    [SYS_TIMER_SET - SYS_MYOS_BASE] = CALL(sys_timer_set),
    [SYS_TIMER_CANCEL - SYS_MYOS_BASE] = CALL(sys_timer_cancel),
    [SYS_TIMER_ACK - SYS_MYOS_BASE] = CALL(sys_timer_ack),
    // Port, counter (kernel/proc/port.c, counter.c)
    [SYS_PORT_CREATE - SYS_MYOS_BASE] = CALL(sys_port_create),
    [SYS_PORT_BIND - SYS_MYOS_BASE] = CALL(sys_port_bind),
    [SYS_PORT_UNBIND - SYS_MYOS_BASE] = CALL(sys_port_unbind),
    [SYS_PORT_WAIT - SYS_MYOS_BASE] = CALL(sys_port_wait),
    [SYS_PORT_QUEUE - SYS_MYOS_BASE] = CALL(sys_port_queue),
    [SYS_COUNTER_CREATE - SYS_MYOS_BASE] = CALL(sys_counter_create),
    [SYS_COUNTER_ADD - SYS_MYOS_BASE] = CALL(sys_counter_add),
    [SYS_COUNTER_TAKE - SYS_MYOS_BASE] = CALL(sys_counter_take),
    [SYS_CHANNEL_CREATE - SYS_MYOS_BASE] = CALL(sys_channel_create),
    [SYS_CHANNEL_WRITE - SYS_MYOS_BASE] = CALL(sys_channel_write),
    [SYS_CHANNEL_READ - SYS_MYOS_BASE] = CALL(sys_channel_read),
    [SYS_VMO_CREATE - SYS_MYOS_BASE] = CALL(sys_vmo_create),
    [SYS_VMO_READ - SYS_MYOS_BASE] = CALL(sys_vmo_read),
    [SYS_VMO_WRITE - SYS_MYOS_BASE] = CALL(sys_vmo_write),
    [SYS_VMO_GET_SIZE - SYS_MYOS_BASE] = CALL(sys_vmo_get_size),
    [SYS_VMO_MAP - SYS_MYOS_BASE] = CALL(sys_vmo_map),
    [SYS_SURFACE_CREATE - SYS_MYOS_BASE] = CALL(sys_surface_create),
    [SYS_SURFACE_GET_VMO - SYS_MYOS_BASE] = CALL(sys_surface_get_vmo),
    [SYS_SURFACE_INFO - SYS_MYOS_BASE] = CALL(sys_surface_info),
    [SYS_VMO_CREATE_CHILD - SYS_MYOS_BASE] = CALL(sys_vmo_create_child),
    [SYS_VMO_FROM_FD - SYS_MYOS_BASE] = CALL(sys_vmo_from_fd),
    // The fd <-> handle bridge (kernel/proc/handle_fd.c)
    [SYS_H_FROM_FD - SYS_MYOS_BASE] = CALL(sys_h_from_fd),
    [SYS_FD_FROM_H - SYS_MYOS_BASE] = CALL(sys_fd_from_h),
    // Processes and threads (kernel/proc/task.c)
    [SYS_PROCESS_SELF - SYS_MYOS_BASE] = CALL(sys_process_self),
    [SYS_THREAD_SELF - SYS_MYOS_BASE] = CALL(sys_thread_self),
    [SYS_PROCESS_SPAWN - SYS_MYOS_BASE] = CALL(sys_process_spawn),
    [SYS_PROCESS_KILL - SYS_MYOS_BASE] = CALL(sys_process_kill),
    [SYS_PROCESS_INFO - SYS_MYOS_BASE] = CALL(sys_process_info),
    [SYS_THREAD_INFO - SYS_MYOS_BASE] = CALL(sys_thread_info),
    [SYS_STARTUP_HANDLES - SYS_MYOS_BASE] = CALL(sys_startup_handles),
    [SYS_PROCESS_SPAWN_CWD - SYS_MYOS_BASE] = CALL(sys_process_spawn_cwd),
    [SYS_INPUT_CONNECT - SYS_MYOS_BASE] = CALL(sys_input_connect),
    [SYS_NET_CONNECT - SYS_MYOS_BASE] = CALL(sys_net_connect),
    [SYS_SUBJECT_SELF - SYS_MYOS_BASE] = CALL(sys_subject_self),
    [SYS_SUBJECT_CREATE - SYS_MYOS_BASE] = CALL(sys_subject_create),
    [SYS_SUBJECT_INFO - SYS_MYOS_BASE] = CALL(sys_subject_info),
    // Devices for drivers in user space (kernel/proc/hwdev.c, kernel/proc/interrupt.c)
    [SYS_DEVICE_ENUM - SYS_MYOS_BASE] = CALL(sys_device_enum),
    [SYS_DEVICE_OPEN - SYS_MYOS_BASE] = CALL(sys_device_open),
    [SYS_DEVICE_INFO - SYS_MYOS_BASE] = CALL(sys_device_info),
    [SYS_PCI_CONFIG_READ - SYS_MYOS_BASE] = CALL(sys_pci_config_read),
    [SYS_PCI_CONFIG_WRITE - SYS_MYOS_BASE] = CALL(sys_pci_config_write),
    [SYS_DEVICE_GET_MMIO - SYS_MYOS_BASE] = CALL(sys_device_get_mmio),
    [SYS_DEVICE_IO_READ - SYS_MYOS_BASE] = CALL(sys_device_io_read),
    [SYS_DEVICE_IO_WRITE - SYS_MYOS_BASE] = CALL(sys_device_io_write),
    [SYS_DEVICE_SET_DMA - SYS_MYOS_BASE] = CALL(sys_device_set_dma),
    [SYS_DEVICE_RESET - SYS_MYOS_BASE] = CALL(sys_device_reset),
    [SYS_DEVICE_GET_INTERRUPT - SYS_MYOS_BASE] = CALL(sys_device_get_interrupt),
    [SYS_INTERRUPT_SET_CPU - SYS_MYOS_BASE] = CALL(sys_interrupt_set_cpu),
    [SYS_VMO_CREATE_CONTIGUOUS - SYS_MYOS_BASE] = CALL(sys_vmo_create_contiguous),
    [SYS_DMA_PIN - SYS_MYOS_BASE] = CALL(sys_dma_pin),
    [SYS_DMA_UNPIN - SYS_MYOS_BASE] = CALL(sys_dma_unpin),
    // Processes made step by step (kernel/proc/task.c, kernel/mm/aspace.c)
    [SYS_PROCESS_CREATE - SYS_MYOS_BASE] = CALL(sys_process_create),
    [SYS_ASPACE_MAP - SYS_MYOS_BASE] = CALL(sys_aspace_map),
    [SYS_ASPACE_UNMAP - SYS_MYOS_BASE] = CALL(sys_aspace_unmap),
    [SYS_ASPACE_PROTECT - SYS_MYOS_BASE] = CALL(sys_aspace_protect),
    [SYS_THREAD_CREATE - SYS_MYOS_BASE] = CALL(sys_thread_create),
    [SYS_THREAD_START - SYS_MYOS_BASE] = CALL(sys_thread_start),
    [SYS_PROCESS_START - SYS_MYOS_BASE] = CALL(sys_process_start),
    // Random numbers (kernel/drivers/random/random.c)
    [SYS_CPRNG_DRAW - SYS_MYOS_BASE] = CALL(sys_cprng_draw),
    [SYS_CPRNG_ADD_ENTROPY - SYS_MYOS_BASE] = CALL(sys_cprng_add_entropy),
};

#define NR_LINUX    ((uint64_t) (sizeof(syscalls) / sizeof(syscalls[0])))
#define NR_MYOS     ((uint64_t) (sizeof(myos_syscalls) / sizeof(myos_syscalls[0])))

static const syscall_t *find_syscall(uint64_t n) {
    const syscall_t *e = NULL;
    if(n < NR_LINUX)
        e = &syscalls[n];
    else if(n >= SYS_MYOS_BASE && n - SYS_MYOS_BASE < NR_MYOS)
        e = &myos_syscalls[n - SYS_MYOS_BASE];
    return (e && e->fn) ? e : NULL;
}

// The calls that start again after a handler with SA_RESTART (Linux ERESTARTSYS)
static int restartable(uint64_t nr) {
    switch(nr) {
        case SYS_READ: case SYS_WRITE: case SYS_READV: case SYS_WRITEV:
        case SYS_PREAD64: case SYS_PWRITE64: case SYS_PREADV: case SYS_PWRITEV:
        case SYS_PREADV2: case SYS_PWRITEV2: case SYS_SENDFILE:
        case SYS_IOCTL: case SYS_WAIT4: case SYS_OPEN: case SYS_OPENAT:
        case SYS_ACCEPT: case SYS_RECVFROM: case SYS_RECVMSG: case SYS_SENDTO: case SYS_SENDMSG:
            return 1;
    }
    return 0;
}

// A call the kernel doesn't have: in the kernel log (dmesg) once per program
// and number in a row, so porting a C library shows what is missing
static void log_enosys(process_t *p, uint64_t nr) {
    static int last_pid;
    static uint64_t last_nr;
    if(p == NULL || proc_is_kernel(p))
        return;
    int pid = p->thread_list->pid;
    if(pid == last_pid && nr == last_nr)
        return;
    last_pid = pid;
    last_nr = nr;
    printk(KERN_DEBUG "%s (pid %d): system call %ld not implemented (ENOSYS)\n", p->name, pid, (long) nr);
}

static void syscall_disp(struct regs *r) {
    process_t *p = cur();
    uint64_t nr = r->rax;
    const syscall_t *e = find_syscall(nr);
    if(e == NULL || p == NULL || proc_is_kernel(p)) {
        log_enosys(p, nr);
        r->rax = E(ENOSYS);
        return;
    }
    enable_int();
    if(e->frame)
        r->rax = ((syscall_frame_func) e->fn)(r);
    else
        r->rax = ((syscall_call_func) e->fn)(r->rdi, r->rsi, r->rdx, r->r10, r->r8, r->r9);
    // The files the call used (get_file): their references go now
    fd_release_borrowed();
    disable_int();
    // Signals: a handler to run, or the default action (end). A wait cut by a
    // signal starts again after an SA_RESTART handler
    int restart = (r->rax == E(EINTR) && !e->frame && restartable(nr)) ? (int) nr : -1;
    proc_deliver_signals_restart(r, restart);
    // Ctrl+C / kill while the program was in the system call
    proc_check_killed();
}

extern void syscall_entry();

#define MSR_EFER    0xC0000080
#define MSR_STAR    0xC0000081
#define MSR_LSTAR   0xC0000082
#define MSR_FMASK   0xC0000084
#define EFER_SCE    1

/*
 * The syscall instruction on this CPU: kernel CS/SS from STAR[47:32] (0x08, 0x10),
 * entry LSTAR, flags cleared on entry FMASK (IF: the frame is built with the
 * interrupts off; TF, DF, AC, NT, IOPL). STAR[63:48] would be the sysret
 * selectors: unused, the way back is iretq (any frame change works)
 */
void syscall_init_cpu() {
    msr_write(MSR_STAR, (uint64_t) GDT_KERNEL_CODE << 32);
    msr_write(MSR_LSTAR, (uint64_t) &syscall_entry);
    msr_write(MSR_FMASK, 0x47700);      // AC, NT, IOPL, DF, IF, TF
    msr_write(MSR_EFER, msr_read(MSR_EFER) | EFER_SCE);
}

void syscall_init() {
    // Vector 0x72 is only the frame's mark (no gate for programs: int $0x72 faults)
    install_ir(0x72, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &syscall_disp);
    irq_set_name(0x72, "system calls");
    syscall_init_cpu();
}
