#include <mm/arch_memory.h>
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
int arch_uaccess_copy(void *kernel, void *user, size_t len, int to_user) {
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
