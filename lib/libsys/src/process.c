/*
 * libsys: processes and threads
 */

#include "sys.h"

mx_status_t mx_process_self(mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall0(MX_SYS_PROCESS_SELF), out);
}

mx_status_t mx_thread_self(mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall0(MX_SYS_THREAD_SELF), out);
}

mx_status_t mx_process_spawn(const char *path, char *const argv[], char *const envp[],
                             const mx_handle_t *handles, uint32_t num_handles, uint32_t options,
                             mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    if(path == 0 || (num_handles && handles == 0) ||
       num_handles > MX_SPAWN_MAX_HANDLES ||
       (options & ~(MX_SPAWN_NEW_PGROUP | MX_SPAWN_NEW_SESSION)))
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall6(MX_SYS_PROCESS_SPAWN, (long) path, (long) argv, (long) envp,
                                     (long) handles, num_handles, options), out);
}

mx_status_t mx_process_kill(mx_handle_t h) {
    return mx_st(mx_syscall1(MX_SYS_PROCESS_KILL, h));
}

mx_status_t mx_process_get_info(mx_handle_t h, mx_process_info_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    out->pid = 0; out->flags = 0; out->status = 0; out->reserved = 0;
    return mx_st(mx_syscall2(MX_SYS_PROCESS_INFO, h, out));
}

mx_status_t mx_thread_get_info(mx_handle_t h, mx_thread_info_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    out->tid = 0; out->pid = 0; out->flags = 0; out->reserved = 0;
    return mx_st(mx_syscall2(MX_SYS_THREAD_INFO, h, out));
}

mx_status_t mx_process_wait(mx_handle_t h, mx_duration_t timeout, int32_t *status) {
    if(status)
        *status = 0;
    mx_status_t st = mx_object_wait_one(h, MX_SIGNAL_TERMINATED, timeout, 0);
    if(st != MX_OK)
        return st;
    mx_process_info_t info;
    st = mx_process_get_info(h, &info);
    if(st == MX_OK && status)
        *status = info.status;
    return st;
}

mx_status_t mx_process_get_startup_handles(mx_handle_t *out, uint32_t max, uint32_t *count) {
    if(count == 0 || (max && out == 0) || max > MX_SPAWN_MAX_HANDLES)
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    long r = mx_syscall2(MX_SYS_STARTUP_HANDLES, out, max);
    if(r < 0)
        return (mx_status_t) r;
    *count = (uint32_t) r;
    return MX_OK;
}

mx_handle_t mx_startup_handle(uint32_t i) {
    mx_handle_t hv[MX_SPAWN_MAX_HANDLES];
    uint32_t n = 0;
    if(mx_process_get_startup_handles(hv, MX_SPAWN_MAX_HANDLES, &n) != MX_OK || i >= n ||
       i >= MX_SPAWN_MAX_HANDLES)
        return MX_HANDLE_INVALID;
    return hv[i];
}

/*
 * Private ABI for SYS_PROCESS_SPAWN_CWD. Keep this layout in sync with
 * h_process_spawn_cwd_args_t in kernel/arch/x86_64/syscall.c. The cwd field is deliberately
 * opaque to the public API: a future directory capability can replace this
 * path representation without changing mx_spawn_t.
 */
typedef struct mx_spawn_syscall_args {
    uint32_t size, version;
    uint64_t path, argv, envp, handles;
    uint32_t num_handles, options;
    uint64_t cwd;
    mx_handle_t subject;
    uint32_t reserved;
} mx_spawn_syscall_args_t;

mx_status_t mx_spawn(const mx_spawn_t *s, mx_handle_t *out) {
    return mx_spawn_as(s, MX_HANDLE_INVALID, out);
}

mx_status_t mx_spawn_as(const mx_spawn_t *s, mx_handle_t subject, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    if(s == 0 || s->path == 0 || (s->num_handles && s->handles == 0) ||
       s->num_handles > MX_SPAWN_MAX_HANDLES ||
       (s->options & ~(MX_SPAWN_NEW_PGROUP | MX_SPAWN_NEW_SESSION)))
        return MX_ERR_INVALID_ARGS;

    mx_spawn_syscall_args_t args = {
        sizeof(mx_spawn_syscall_args_t), 2,
        (uint64_t) s->path, (uint64_t) s->argv, (uint64_t) s->envp,
        (uint64_t) s->handles, s->num_handles, s->options, (uint64_t) s->cwd,
        subject, 0
    };
    return mx_out_handle(mx_syscall1(MX_SYS_PROCESS_SPAWN_CWD, (long) &args), out);
}

/* ---- Processes and threads made step by step ---- */

mx_status_t mx_process_create(const char *name, uint32_t options, mx_handle_t subject,
                              mx_handle_t *process, mx_handle_t *aspace) {
    if(process == 0 || aspace == 0 || name == 0 || options)
        return MX_ERR_INVALID_ARGS;
    *process = *aspace = MX_HANDLE_INVALID;
    mx_sys_process_create_args_t a = { .size = sizeof(a), .subject = subject };
    for(uint32_t i = 0; i < sizeof(a.name) - 1 && name[i]; i++)
        a.name[i] = name[i];
    mx_handle_t h[2];
    mx_status_t st = mx_st(mx_syscall2(MX_SYS_PROCESS_CREATE, &a, h));
    if(st == MX_OK) {
        *process = h[0];
        *aspace = h[1];
    }
    return st;
}

mx_status_t mx_process_start(mx_handle_t process, const mx_process_start_args_t *args) {
    if(args == 0)
        return MX_ERR_INVALID_ARGS;
    mx_sys_process_start_args_t a = {
        sizeof(a), 0, (uint64_t) args->handles, (uint64_t) args->fds, args->num_handles, args->num_fds, args->regs
    };
    return mx_st(mx_syscall2(MX_SYS_PROCESS_START, process, &a));
}

mx_status_t mx_aspace_map(mx_handle_t aspace, mx_handle_t vmo, uint64_t addr, uint64_t offset, uint64_t len,
                          uint32_t options, uint64_t *out) {
    if(out)
        *out = 0;
    // The kernel takes the same bits (MAP_FIXED = MX_VM_SPECIFIC)
    long r = mx_syscall6(MX_SYS_ASPACE_MAP, aspace, vmo, (long) addr, (long) len, options, (long) offset);
    if(r < 0)
        return (mx_status_t) r;
    if(out)
        *out = (uint64_t) r;
    return MX_OK;
}

mx_status_t mx_aspace_unmap(mx_handle_t aspace, uint64_t addr, uint64_t len) {
    return mx_st(mx_syscall3(MX_SYS_ASPACE_UNMAP, aspace, addr, len));
}

mx_status_t mx_aspace_protect(mx_handle_t aspace, uint64_t addr, uint64_t len, uint32_t options) {
    return mx_st(mx_syscall4(MX_SYS_ASPACE_PROTECT, aspace, addr, len, options));
}

mx_status_t mx_thread_create(mx_handle_t process, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall1(MX_SYS_THREAD_CREATE, process), out);
}

mx_status_t mx_thread_start(mx_handle_t thread, const mx_thread_regs_t *regs) {
    if(regs == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_st(mx_syscall2(MX_SYS_THREAD_START, thread, regs));
}
