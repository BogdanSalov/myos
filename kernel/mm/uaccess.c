#include <mm/uaccess.h>
#include <mm/paging.h>
#include <arch/x86_64/percpu.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <shared/errno.h>

/*
 * Copy user memory only at this boundary. Preemption is disabled while the
 * per-CPU recovery address is installed, so a task cannot migrate with an
 * outstanding fixup. Page faults in the copy are redirected by exception.c.
 *
 * SMAP is intentionally not enabled yet: legacy syscall paths still pass user
 * pointers into VFS and networking. Once those paths are converted, VMM can
 * enable CR4.SMAP and these copies will bracket the access with STAC/CLAC.
 */
static int uaccess_copy(void *kernel, void *user, size_t len, int to_user) {
    if(len == 0)
        return 0;
    if(kernel == NULL || user == NULL)
        return -EFAULT;

    page_dir_t *pdir = get_cur_proc() ? get_cur_proc()->pdir : NULL;
    if(!vmm_user_ok(pdir, (uint64_t) user, len, to_user))
        return -EFAULT;

    preempt_disable();
    if(this_cpu_read(uaccess_fixup) != 0) {
        preempt_enable();
        return -EFAULT;             // nested user access is not supported
    }

    this_cpu_write(uaccess_fixup, (uintptr_t) &&fault);
    this_cpu_write(uaccess_start, (uintptr_t) &&copy_start);
    this_cpu_write(uaccess_end, (uintptr_t) &&copy_end);
    if(vmm_smap_active())
        asm volatile("stac" ::: "memory");

copy_start:
    if(to_user) {
        asm volatile("cld; rep movsb"
                     : "+D"(user), "+S"(kernel), "+c"(len)
                     : : "memory", "cc");
    } else {
        asm volatile("cld; rep movsb"
                     : "+D"(kernel), "+S"(user), "+c"(len)
                     : : "memory", "cc");
    }

copy_end:
    if(vmm_smap_active())
        asm volatile("clac" ::: "memory");
    this_cpu_write(uaccess_fixup, 0);
    this_cpu_write(uaccess_start, 0);
    this_cpu_write(uaccess_end, 0);
    preempt_enable();
    return 0;

fault:
    /* exception_handler cleared the recovery slot and AC before redirecting. */
    this_cpu_write(uaccess_start, 0);
    this_cpu_write(uaccess_end, 0);
    preempt_enable();
    return -EFAULT;
}

int copy_from_user(void *dst, const void *src, size_t len) {
    return uaccess_copy(dst, (void *) src, len, 0);
}

int copy_to_user(void *dst, const void *src, size_t len) {
    return uaccess_copy((void *) src, dst, len, 1);
}

int copy_from_user_u64(uint64_t *dst, const uint64_t *src) {
    return copy_from_user(dst, src, sizeof(*dst));
}

int copy_to_user_u64(uint64_t *dst, uint64_t value) {
    return copy_to_user(dst, &value, sizeof(value));
}

int copy_from_user_int(int *dst, const int *src) {
    return copy_from_user(dst, src, sizeof(*dst));
}

int copy_to_user_int(int *dst, int value) {
    return copy_to_user(dst, &value, sizeof(value));
}

/*
 * Copy a bounded NUL-terminated string. Small strings are copied bytewise so
 * the operation never probes memory beyond the first NUL terminator.
 */
size_t copy_from_user_string(char *dst, const char *src, size_t max) {
    if(dst == NULL || src == NULL || max == 0)
        return 0;
    for(size_t i = 0; i < max; i++) {
        if(copy_from_user(&dst[i], &src[i], 1) < 0)
            return 0;
        if(dst[i] == 0)
            return i + 1;
    }
    dst[0] = 0;
    return 0;
}
