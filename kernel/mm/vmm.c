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
        // Not touched yet, or copy-on-write and the kernel will write into it: now.
        // (Such a page is not checked again: another thread's fork may share it right
        // away, then the access faults and it is copied there)
        if(!arch_user_page_ok(pdir, page, write) && !mmap_fault(pdir, page, write))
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
