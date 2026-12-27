/*
 * Control registers, TLB entries and page copies: the part of kernel/mm that needs the CPU
 *
 * Based on code Copyright 2016 Davide Pianca (Apache 2.0)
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
