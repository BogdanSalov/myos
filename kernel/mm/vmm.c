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
        // A buffer on the stack in pages not used yet: the stack grows now.
        // A copy-on-write page the kernel will write into: copied now
        if(!arch_user_page_ok(pdir, page, write) &&
           !(proc_stack_fault(pdir, page) && arch_user_page_ok(pdir, page, write)) &&
           // (a page copied here or below is not checked again: another thread's fork
           // may share it right away, then the access faults and it is copied there)
           !(mmap_fault(pdir, page, write) && (page >= MMAP_BASE || arch_user_page_ok(pdir, page, write))) &&
           !(write && vmm_cow_fault(pdir, page)))
            return 0;
    }
    return 1;
}

/**
 * Checks a string passed by a program: returns its length + 1, or 0 if it is not
 * readable or longer than max - 1 characters
 */
size_t vmm_user_str_ok(page_dir_t *pdir, char *str, size_t max) {
    vmm_addr_t a = (vmm_addr_t) str;
    if(pdir == NULL || a < USER_SPACE_START || a >= USER_SPACE_END)
        return 0;
    for(size_t i = 0; i < max; i++) {
        vmm_addr_t cur = a + i;
        if(cur >= USER_SPACE_END)
            return 0;
        if(i == 0 || (cur & (PAGE_SIZE - 1)) == 0) {
            if(!vmm_user_ok(pdir, cur, 1, 0))
                return 0;
        }
        if(str[i] == 0)
            return i + 1;
    }
    return 0;
}

// Install fresh anonymous pages. Caller owns the unmapped range. A failed
// partial batch returns every unpublished frame before undoing the prefix.
int vmm_map_zero_range(page_dir_t *pdir, vmm_addr_t start, size_t pages, uint64_t flags) {
    void *batch[PMM_BATCH];
    vmm_addr_t v = start;
    while(pages) {
        size_t n = pages > PMM_BATCH ? PMM_BATCH : pages;
        size_t got = pmm_alloc_batch(batch, n);
        size_t i = 0;
        if(got == n) {
            for(; i < n; i++) {
                arch_clear_page(PHYS_TO_VIRT(batch[i]));
                if(!vmm_map_phys(pdir, v, (mm_addr_t)batch[i], flags))
                    break;
                v += PAGE_SIZE;
            }
        }
        if(i < n) {
            pmm_free_batch(batch + i, got - i);
            if(v > start)
                vmm_unmap_range(pdir, start, v);
            return 0;
        }
        pages -= n;
    }
    return 1;
}
