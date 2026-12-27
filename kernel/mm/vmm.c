/*
 * Checks of the memory a program passes to the kernel
 */

#include <mm/arch_memory.h>
#include <mm/mmap.h>
#include <proc/proc.h>

/**
 * Checks a buffer passed by a program to a system call: it must be in the user
 * part of the address space and mapped for user mode
 */
int vmm_user_ok(page_dir_t *pdir, vmm_addr_t addr, size_t len, int write) {
    if(len == 0)
        return 1;
    if(pdir == NULL || addr < USER_SPACE_START || addr + len < addr || addr + len > USER_SPACE_END)
        return 0;
    for(vmm_addr_t page = addr & ~(vmm_addr_t) (PAGE_SIZE - 1); page < addr + len; page += PAGE_SIZE) {
        // Not touched yet, or copy-on-write and the kernel will write into it: now.
        // (Such a page is not checked again: another thread's fork may share it right
        // away, then the access faults and it is copied there)
        if(!arch_user_page_ok(pdir, page, write) && !mmap_fault(pdir, page, write))
            return 0;
    }
    return 1;
}
