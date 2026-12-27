#include <mm/arch_memory.h>
#include <mm/paging.h>
#include <arch/x86_64/percpu.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <shared/errno.h>

/*
 * Copy user memory only at this boundary. Preemption is disabled while the
 * per-CPU recovery address is installed, so a task cannot migrate with an
 * outstanding fixup. Page faults in the copy are redirected by exception.c;
 * with SMAP it is the only code that may touch user pages (STAC/CLAC).
 */

// In one piece, the addresses too: the compiler knows of no way from the copy to the
// code after a fault, so of C code there (a label) it would keep nothing
#define COPY(instruction)                                               \
    asm volatile("lea 1f(%%rip), %q[failed]\n\t"                        \
                 "mov %q[failed], %%gs:%c[start]\n\t"                   \
                 "lea 2f(%%rip), %q[failed]\n\t"                        \
                 "mov %q[failed], %%gs:%c[end]\n\t"                     \
                 "lea 3f(%%rip), %q[failed]\n\t"                        \
                 "mov %q[failed], %%gs:%c[fixup]\n\t"                   \
                 "cld\n"                                                \
                 "1: " instruction "\n"                                 \
                 "2: xor %k[failed], %k[failed]\n\t"                    \
                 "jmp 4f\n"                                             \
                 "3: mov $1, %k[failed]\n"                              \
                 "4:"                                                   \
                 : [failed] "=&r"(failed), "+&D"(to), "+&S"(from), "+&c"(count) \
                 : [start] "i"(PERCPU_OFF(uaccess_start)), [end] "i"(PERCPU_OFF(uaccess_end)), \
                   [fixup] "i"(PERCPU_OFF(uaccess_fixup)), [tail] "r"(len & 7) \
                 : "memory", "cc")

int arch_uaccess_copy(void *kernel, void *user, size_t len, int to_user) {
    preempt_disable();
    if(this_cpu_read(uaccess_fixup) != 0) {
        preempt_enable();
        return -EFAULT;             // nested user access is not supported
    }

    void *to = to_user ? user : kernel, *from = to_user ? kernel : user;
    size_t count = len / 8;
    int failed;
    if(vmm_smap_active())
        asm volatile("stac" ::: "memory");
    // Numbers in one access: another thread never sees half of a new futex word.
    // Words, then the rest: under QEMU's TCG bytes are 8 times slower
    if(len == 4)
        COPY("movsl");
    else if(len == 8)
        COPY("movsq");
    else
        COPY("rep movsq; mov %[tail], %%rcx; rep movsb");
    // After a fault exception_handler did these already
    if(vmm_smap_active())
        asm volatile("clac" ::: "memory");
    this_cpu_write(uaccess_fixup, 0);
    this_cpu_write(uaccess_start, 0);
    this_cpu_write(uaccess_end, 0);
    preempt_enable();
    return failed ? -EFAULT : 0;
}
