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
#include <mm/mm.h>
#include <mm/paging.h>
#include <arch/x86_64/percpu.h>
#include <shared/string.h>

unsigned arch_memory_cpu(void) {
    return this_cpu_read(id);
}

void arch_clear_page(void *page) {
    memset(page, 0, PAGE_SIZE);
}

void arch_copy_page(void *to, const void *from) {
    memcpy(to, from, PAGE_SIZE);
}

/**
 * Loads CR3 with the physical address of a PML4
 */
void load_pdbr(mm_addr_t addr) {
    asm volatile("mov %0, %%cr3" : : "r" (addr) : "memory");
}

mm_addr_t get_pdbr() {
    mm_addr_t ret;
    asm volatile("mov %%cr3, %0" : "=r" (ret));
    return ret;
}

/**
 * Flushes a TLB entry
 */
void flush_tlb(vmm_addr_t addr) {
    asm volatile("invlpg (%0)" : : "r" (addr) : "memory");
}

uint64_t get_cr0() {
    uint64_t ret;
    asm volatile("mov %%cr0, %0" : "=r" (ret));
    return ret;
}

uint64_t get_cr2() {
    uint64_t ret;
    asm volatile("mov %%cr2, %0" : "=r" (ret));
    return ret;
}
