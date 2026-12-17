/*
 * Kernel stacks with guard pages (kernel/include/mm/kstack.h)
 */

#include <proc/spinlock.h>
#include <mm/kstack.h>
#include <mm/paging.h>
#include <mm/mm.h>
#include <arch/x86_64/hal.h>
#include <proc/mutex.h>
#include <shared/string.h>

static uint8_t used[KSTACK_MAX / 8];

/**
 * Creates the top table of the region now, in the kernel address space: every
 * process copies the kernel half (PML4 entries) when it starts, so the stacks
 * mapped later below that table are seen by all of them
 */
void kstack_init() {
    page_dir_t *k = get_kern_directory();
    if(vmm_map(k, KSTACK_BASE, PAGE_PRESENT | PAGE_RW))
        vmm_unmap(k, KSTACK_BASE);
    flush_tlb(KSTACK_BASE);
}

static spinlock_t kstack_lock = SPINLOCK_INIT("kstack");

void *kstack_alloc() {
    uint64_t flags = spin_lock_irqsave(&kstack_lock);
    int slot = -1;
    // The lowest free slot: the page tables of the region (made when first used,
    // kept afterwards) stay few
    for(int i = 0; i < KSTACK_MAX; i++) {
        if(used[i / 8] == 0xFF) {
            i += 7;
            continue;
        }
        if(!(used[i / 8] & (1 << (i % 8)))) {
            slot = i;
            used[i / 8] |= 1 << (i % 8);
            break;
        }
    }
    spin_unlock_irqrestore(&kstack_lock, flags);
    if(slot < 0)
        return NULL;
    
    uint64_t stack = KSTACK_BASE + slot * KSTACK_SLOT + KSTACK_GUARD_PAGES * PAGE_SIZE;
    for(int p = 0; p < KSTACK_PAGES; p++) {
        if(!vmm_map(get_kern_directory(), stack + p * PAGE_SIZE, PAGE_PRESENT | PAGE_RW)) {
            for(int q = 0; q < p; q++) {
                vmm_unmap(get_kern_directory(), stack + q * PAGE_SIZE);
                flush_tlb(stack + q * PAGE_SIZE);
            }
            flags = spin_lock_irqsave(&kstack_lock);
            used[slot / 8] &= ~(1 << (slot % 8));
            spin_unlock_irqrestore(&kstack_lock, flags);
            return NULL;
        }
    }
    return (void *) stack;
}

void kstack_free(void *stack) {
    if(stack == NULL)
        return;
    uint64_t s = (uint64_t) stack;
    int slot = (s - KSTACK_BASE) / KSTACK_SLOT;
    for(int p = 0; p < KSTACK_PAGES; p++) {
        vmm_unmap(get_kern_directory(), s + p * PAGE_SIZE);
        // The region is shared by every address space: flush in any case
        flush_tlb(s + p * PAGE_SIZE);
    }
    uint64_t flags = spin_lock_irqsave(&kstack_lock);
    used[slot / 8] &= ~(1 << (slot % 8));
    spin_unlock_irqrestore(&kstack_lock, flags);
}

int kstack_is_guard(uint64_t addr) {
    if(addr < KSTACK_BASE || addr >= KSTACK_END)
        return 0;
    return ((addr - KSTACK_BASE) % KSTACK_SLOT) < KSTACK_GUARD_PAGES * PAGE_SIZE;
}
