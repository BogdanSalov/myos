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
#include <drivers/io.h>
#include <mm/memory.h>
#include <shared/string.h>
#include <proc/proc.h>
#include <drivers/video.h>
#include <proc/spinlock.h>
#include <mm/mmap.h>
#include <arch/x86_64/percpu.h>
#include <shared/sys/mman.h>

/*
 * Virtual memory, 4 level paging (PML4 -> PDPT -> PD -> PT)
 *
 * Kernel address space (boot_pml4, built by kernel/arch/x86_64/boot/init.asm):
 *   PML4[0]   identity map of the first 4GB with 2MB pages
 *   PML4[256] the first 64GB at HHDM_BASE (direct map)
 *
 * Process address space (create_address_space):
 *   PML4[0]       private: first 8MB identity mapped for the kernel (2MB pages,
 *                 supervisor only), user program from 0x800000
 *   PML4[256-511] shared with the kernel
 */

extern uint64_t boot_pml4[];

static page_dir_t *kern_dir;
// The page directory in CR3 of this CPU (one instruction: right on any CPU)
#define current_dir ((page_dir_t *) this_cpu_read(pdir))

#define PML4_INDEX(v)   (((v) >> 39) & 0x1FF)
#define PDPT_INDEX(v)   (((v) >> 30) & 0x1FF)
#define PD_INDEX(v)     (((v) >> 21) & 0x1FF)
#define PT_INDEX(v)     (((v) >> 12) & 0x1FF)

/*
 * Device memory (framebuffer) is mapped in the kernel half at MMIO_BASE (shared by
 * every address space): it may be anywhere in the physical address space, also
 * above the 64GB of the direct map (UEFI GOP framebuffers of real graphics cards)
 */
#define MMIO_BASE   0xFFFF900000000000ULL
static vmm_addr_t mmio_next = MMIO_BASE;
static spinlock_t mmio_lock = SPINLOCK_INIT("mmio space");
static int pat_wc = 0;      // PAT entry 1 is write combining
static int nx_enabled = 0;  // EFER.NXE was enabled after checking CPUID
static int smap_enabled = 0; // kept off until all syscall user pointers use uaccess

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    asm volatile("cpuid" : "=a" (*a), "=b" (*b), "=c" (*c), "=d" (*d) : "a" (leaf), "c" (0));
}

/**
 * Page attribute table: entry 1 (pages with PWT) becomes write combining, the
 * fast mode for framebuffers (writes are grouped, like on Linux and Windows).
 * Nothing else in the kernel uses PWT
 */
static void pat_init() {
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if(!(d & (1 << 16)))
        return;     // no PAT
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0x277));
    lo = (lo & ~0x0000FF00) | (0x01 << 8);      // PA1 = WC
    asm volatile("wrmsr" : : "a" (lo), "d" (hi), "c" (0x277));
    // Flush the TLB (reload CR3)
    uint64_t cr3;
    asm volatile("mov %%cr3, %0; mov %0, %%cr3" : "=r" (cr3) : : "memory");
    pat_wc = 1;
}

/**
 * Page bits for device memory: write combining (PAT entry 1) or uncached
 */
uint64_t vmm_cache_flags(int write_combining) {
    return (write_combining && pat_wc) ? PAGE_PWT : (PAGE_PWT | PAGE_PCD);
}

/**
 * Maps device memory for the kernel; write_combining for framebuffers, otherwise
 * uncached. Returns the virtual address, NULL on error
 */
void *vmm_map_mmio(mm_addr_t phys, uint64_t size, int write_combining) {
    if(size == 0)
        return NULL;
    uint64_t start = phys & ~(uint64_t) (PAGE_SIZE - 1);
    uint64_t end = (phys + size + PAGE_SIZE - 1) & ~(uint64_t) (PAGE_SIZE - 1);
    uint64_t flags = PAGE_PRESENT | PAGE_RW | vmm_cache_flags(write_combining);
    // The addresses first (drivers map registers on any CPU), the next ones after a 2MB gap
    uint64_t f = spin_lock_irqsave(&mmio_lock);
    vmm_addr_t virt = mmio_next;
    mmio_next = (virt + (end - start) + 0x400000) & ~(uint64_t) 0x1FFFFF;
    spin_unlock_irqrestore(&mmio_lock, f);
    for(uint64_t p = start; p < end; p += PAGE_SIZE) {
        if(!vmm_map_phys(kern_dir, virt + (p - start), p, flags))
            return NULL;
    }
    return (void *) (virt + (phys - start));
}

/**
 * A page was unmapped: the kernel half is shared by every address space and
 * cached by every CPU (TLB shootdown); a program's page by the CPUs that run
 * its threads (those with its page directory in CR3)
 */
static void flush_unmapped(page_dir_t *pdir, vmm_addr_t virt) {
    if(virt >= HHDM_BASE)
        tlb_flush_kernel(virt);
    else
        tlb_flush_user(pdir, virt, virt + PAGE_SIZE);
}

/** Returns the NX bit only when the processor has NX and EFER.NXE is active. */
uint64_t vmm_nx_flag() {
    return nx_enabled ? PAGE_NX : 0;
}

int vmm_smap_active() {
    return smap_enabled;
}

/**
 * Initializes the Virtual Memory Manager: the boot page tables are the kernel's ones
 */
void vmm_init() {
    kern_dir = (page_dir_t *) boot_pml4;
    this_cpu_write(pdir, (void *) kern_dir);
    pat_init();

    // NX is a reserved page-table bit until EFER.NXE is enabled. Check CPUID
    // before setting it; on older CPUs user mappings remain executable.
    uint32_t a, b, c, d;
    cpuid(0x80000000, &a, &b, &c, &d);
    if(a >= 0x80000001) {
        cpuid(0x80000001, &a, &b, &c, &d);
        if(d & (1U << 20)) {
            uint32_t lo, hi;
            asm volatile("rdmsr" : "=a" (lo), "=d" (hi) : "c" (0xC0000080));
            lo |= 1U << 11;             // EFER.NXE
            asm volatile("wrmsr" : : "a" (lo), "d" (hi), "c" (0xC0000080));
            nx_enabled = 1;
        }
    }

    // SMEP: supervisor code must not execute pages marked as user. APs inherit
    // this CR4 value in smp_boot; CPUs without SMEP keep the feature disabled.
    cpuid(0, &a, &b, &c, &d);
    if(a >= 7) {
        cpuid(7, &a, &b, &c, &d);
        if(b & (1U << 7)) {
            uint64_t cr4;
            asm volatile("mov %%cr4, %0" : "=r" (cr4));
            cr4 |= 1ULL << 20;          // CR4.SMEP
            asm volatile("mov %0, %%cr4" : : "r" (cr4) : "memory");
        }
    }

    // CR0.WP: the kernel too faults on read only pages, so a copy-on-write page
    // written by a system call for the program is copied first (vmm_cow_fault)
    uint64_t cr0;
    asm volatile("mov %%cr0, %0" : "=r" (cr0));
    asm volatile("mov %0, %%cr0" : : "r" (cr0 | (1UL << 16)));
}

/**
 * Switches address space
 */
void change_page_directory(page_dir_t *p) {
    this_cpu_write(pdir, (void *) p);
    load_pdbr(virt_to_phys(p));
}

page_dir_t *get_page_directory() {
    return current_dir;
}

page_dir_t *get_kern_directory() {
    return kern_dir;
}

/**
 * Returns the next level table of an entry, creating it if asked
 * NULL if missing, or if the entry is a 2MB page (kernel area: can't be split)
 */
static uint64_t *next_table(uint64_t *table, int index, int create, uint64_t flags) {
    uint64_t entry = table[index];
    if(entry & PAGE_PRESENT) {
        if(entry & PAGE_HUGE)
            return NULL;
        // User pages need the user bit at every level
        if((flags & PAGE_USER) && !(entry & PAGE_USER))
            table[index] |= PAGE_USER;
        return (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    }
    if(!create)
        return NULL;
    uint64_t *new_table = (uint64_t *) page_table_malloc();
    if(new_table == NULL)
        return NULL;
    // Two threads of a process may fault in the same empty range at once: the
    // first table installed wins, the other one is given back
    uint64_t expected = 0;
    uint64_t e = virt_to_phys(new_table) | PAGE_PRESENT | PAGE_RW | (flags & PAGE_USER);
    if(!__atomic_compare_exchange_n(&table[index], &expected, e, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        page_table_free(new_table);
        if((flags & PAGE_USER) && !(expected & PAGE_USER))
            __atomic_fetch_or(&table[index], PAGE_USER, __ATOMIC_SEQ_CST);
        return (expected & PAGE_HUGE) ? NULL : (uint64_t *) PHYS_TO_VIRT(expected & PAGE_FRAME_MASK);
    }
    return new_table;
}

/**
 * Returns the page table entry of a virtual address
 */
static uint64_t *get_pte(page_dir_t *pml4, vmm_addr_t virt, int create, uint64_t flags) {
    uint64_t *pdpt = next_table(pml4, PML4_INDEX(virt), create, flags);
    if(pdpt == NULL)
        return NULL;
    uint64_t *pd = next_table(pdpt, PDPT_INDEX(virt), create, flags);
    if(pd == NULL)
        return NULL;
    uint64_t *pt = next_table(pd, PD_INDEX(virt), create, flags);
    if(pt == NULL)
        return NULL;
    return &pt[PT_INDEX(virt)];
}

/**
 * Allocates a zeroed block of memory and maps it to the virtual address
 */
int vmm_map(page_dir_t *pdir, vmm_addr_t virt, uint64_t flags) {
    void *phys = pmm_malloc();
    if(phys == NULL) {
        printk(KERN_ERR "VMM: Failed allocating memory\n");
        return 0;
    }
    arch_clear_page(PHYS_TO_VIRT(phys));
    if(!vmm_map_phys(pdir, virt, (mm_addr_t) phys, flags)) {
        pmm_free(phys);
        return 0;
    }
    return 1;
}

/**
 * Maps the physical address to the virtual one
 */
int vmm_map_phys(page_dir_t *pdir, vmm_addr_t virt, mm_addr_t phys, uint64_t flags) {
    uint64_t *pte = get_pte(pdir, virt, 1, flags);
    if(pte == NULL)
        return 0;
    *pte = (phys & PAGE_FRAME_MASK) | flags | PAGE_PRESENT;
    if(pdir == current_dir)
        flush_tlb(virt);
    return 1;
}

/**
 * Gets the physical address of the page that contains the virtual address
 */
void *get_phys_addr(page_dir_t *pdir, vmm_addr_t virt) {
    uint64_t entry = pdir[PML4_INDEX(virt)];
    if(!(entry & PAGE_PRESENT))
        return NULL;
    uint64_t *pdpt = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pdpt[PDPT_INDEX(virt)];
    if(!(entry & PAGE_PRESENT))
        return NULL;
    uint64_t *pd = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pd[PD_INDEX(virt)];
    if(!(entry & PAGE_PRESENT))
        return NULL;
    if(entry & PAGE_HUGE)
        return (void *) ((entry & 0x000FFFFFFFE00000ULL) + (virt & 0x1FF000));
    uint64_t *pt = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pt[PT_INDEX(virt)];
    if(!(entry & PAGE_PRESENT))
        return NULL;
    return (void *) (entry & PAGE_FRAME_MASK);
}

/**
 * Creates the address space of a process
 */
page_dir_t *create_address_space() {
    page_dir_t *pml4 = (page_dir_t *) page_table_malloc();
    if(pml4 == NULL)
        return NULL;

    // Kernel half: shared with the kernel address space
    for(int i = 256; i < PAGEDIR_SIZE; i++)
        pml4[i] = kern_dir[i];

    // First 8MB: the kernel (code, heap, kernel stacks) with 2MB supervisor pages
    uint64_t *pdpt = (uint64_t *) page_table_malloc();
    uint64_t *pd = (uint64_t *) page_table_malloc();
    if(pdpt == NULL || pd == NULL) {
        page_table_free(pdpt);
        page_table_free(pd);
        page_table_free(pml4);
        return NULL;
    }
    for(uint64_t i = 0; i < KERNEL_SPACE_END / 0x200000; i++)
        pd[i] = (i * 0x200000) | PAGE_PRESENT | PAGE_RW | PAGE_HUGE;
    pdpt[0] = virt_to_phys(pd) | PAGE_PRESENT | PAGE_RW | PAGE_USER;
    pml4[0] = virt_to_phys(pdpt) | PAGE_PRESENT | PAGE_RW | PAGE_USER;

    return pml4;
}

/**
 * Deletes an address space: frees the user pages and all the private page tables
 */
void delete_address_space(page_dir_t *pml4) {
    if(pml4 == NULL || pml4 == kern_dir)
        return;

    // Only the lower half belongs to the process
    for(int i = 0; i < 256; i++) {
        if(!(pml4[i] & PAGE_PRESENT))
            continue;
        uint64_t *pdpt = (uint64_t *) PHYS_TO_VIRT(pml4[i] & PAGE_FRAME_MASK);
        for(int j = 0; j < 512; j++) {
            if(!(pdpt[j] & PAGE_PRESENT) || (pdpt[j] & PAGE_HUGE))
                continue;
            uint64_t *pd = (uint64_t *) PHYS_TO_VIRT(pdpt[j] & PAGE_FRAME_MASK);
            for(int k = 0; k < 512; k++) {
                // 2MB pages are the kernel area
                if(!(pd[k] & PAGE_PRESENT) || (pd[k] & PAGE_HUGE))
                    continue;
                uint64_t *pt = (uint64_t *) PHYS_TO_VIRT(pd[k] & PAGE_FRAME_MASK);
                void *batch[PMM_BATCH];
                unsigned n = 0;
                for(int l = 0; l < 512; l++) {
                    // Device memory (mmap of /dev/fb) is not the pmm's,
                    // an object's page is the object's
                    if((pt[l] & PAGE_PRESENT) && !(pt[l] & (PAGE_DEVICE | PAGE_OBJECT)))
                        batch[n++] = (void *)(pt[l] & PAGE_FRAME_MASK);
                    if(n == PMM_BATCH) {
                        pmm_free_batch(batch, n);
                        n = 0;
                    }
                }
                pmm_free_batch(batch, n);
                page_table_free(pt);
            }
            page_table_free(pd);
        }
        page_table_free(pdpt);
    }
    page_table_free(pml4);
}

/*
 * The rights and the frame of a mapped private page change under this lock
 * (fork, copy-on-write, mprotect), and a page that became read only is flushed
 * from the TLBs before the lock is let go. So whoever copies a page under it
 * knows that no CPU still writes to the page through an old TLB entry.
 * munmap doesn't take it: the entries change with cmpxchg, so an entry munmap
 * cleared meanwhile stays empty. Lock order: cow_lock, then the pmm's
 */
static spinlock_t cow_lock = SPINLOCK_INIT("cow");

/**
 * fork: a copy of the user part of an address space. The pages are not copied:
 * both address spaces map them read only (PAGE_COW) and the first write copies
 * the page (vmm_cow_fault). A page with too many owners is copied now.
 * The parent's other threads go on running: each page table is done in one step
 * for them (cow_lock).
 * Returns the new address space, NULL if there is no memory
 */
page_dir_t *vmm_fork_address_space(page_dir_t *parent) {
    page_dir_t *child = create_address_space();
    if(child == NULL)
        return NULL;
    int ok = 1;
    for(int i = 0; i < 256 && ok; i++) {
        if(!(parent[i] & PAGE_PRESENT))
            continue;
        uint64_t *pdpt = (uint64_t *) PHYS_TO_VIRT(parent[i] & PAGE_FRAME_MASK);
        for(int j = 0; j < 512 && ok; j++) {
            if(!(pdpt[j] & PAGE_PRESENT) || (pdpt[j] & PAGE_HUGE))
                continue;
            uint64_t *pd = (uint64_t *) PHYS_TO_VIRT(pdpt[j] & PAGE_FRAME_MASK);
            for(int k = 0; k < 512 && ok; k++) {
                // 2MB pages are the kernel area (create_address_space made them)
                if(!(pd[k] & PAGE_PRESENT) || (pd[k] & PAGE_HUGE))
                    continue;
                uint64_t *pt = (uint64_t *) PHYS_TO_VIRT(pd[k] & PAGE_FRAME_MASK);
                vmm_addr_t base = ((uint64_t) i << 39) | ((uint64_t) j << 30) | ((uint64_t) k << 21);
                int protected = 0;
                uint64_t irq = spin_lock_irqsave(&cow_lock);
                for(int l = 0; l < 512; l++) {
                    uint64_t e = pt[l];
                    // An object's page: the child's area finds it on the first touch
                    if(!(e & PAGE_PRESENT) || (e & PAGE_OBJECT))
                        continue;
                    vmm_addr_t virt = base | ((uint64_t) l << 12);
                    uint64_t frame = e & PAGE_FRAME_MASK;
                    uint64_t flags = e & ~PAGE_FRAME_MASK & ~PAGE_ACCESSED & ~PAGE_DIRTY;
                    if(flags & PAGE_DEVICE) {
                        // Device memory (mmap): the same page, not counted
                        if(!vmm_map_phys(child, virt, frame, flags)) {
                            ok = 0;
                            break;
                        }
                    } else if(flags & PAGE_SHARED) {
                        // MAP_SHARED: the same page stays writable in both
                        if(!pmm_ref((void *) frame)) {
                            ok = 0;
                            break;
                        }
                        if(!vmm_map_phys(child, virt, frame, flags)) {
                            pmm_free((void *) frame);
                            ok = 0;
                            break;
                        }
                    } else if(pmm_ref((void *) frame)) {
                        // Shared: read only in both until one writes
                        if(flags & (PAGE_RW | PAGE_COW)) {
                            protected |= (flags & PAGE_RW) != 0;
                            flags = (flags & ~PAGE_RW) | PAGE_COW;
                            pt[l] = frame | flags;
                        }
                        if(!vmm_map_phys(child, virt, frame, flags)) {
                            pmm_free((void *) frame);
                            ok = 0;
                            break;
                        }
                    } else {
                        // Can't be shared: a copy for the child
                        void *copy = pmm_malloc();
                        if(copy == NULL) {
                            ok = 0;
                            break;
                        }
                        arch_copy_page(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(frame));
                        if(flags & PAGE_COW)
                            flags = (flags & ~PAGE_COW) | PAGE_RW;
                        if(!vmm_map_phys(child, virt, (mm_addr_t) copy, flags)) {
                            pmm_free(copy);
                            ok = 0;
                            break;
                        }
                    }
                }
                // The parent's pages that became read only
                if(protected)
                    tlb_flush_user(parent, base, base + 0x200000);
                spin_unlock_irqrestore(&cow_lock, irq);
            }
        }
    }
    if(!ok) {
        // The pages shared so far stay copy-on-write in the parent (it copies them,
        // or takes them back once the child's references are gone)
        delete_address_space(child);
        return NULL;
    }
    return child;
}

/**
 * A write to a copy-on-write page (by the program, or by the kernel for it):
 * the page gets its own copy, or becomes writable if no one else uses it.
 * Returns 1 if the write can be retried, 0 if it is not such a page (or no memory)
 */
int vmm_cow_fault(page_dir_t *pdir, vmm_addr_t virt) {
    if(pdir == NULL || pdir == kern_dir || virt < USER_SPACE_START || virt >= USER_SPACE_END)
        return 0;
    virt &= ~(vmm_addr_t) (PAGE_SIZE - 1);
    uint64_t flags = spin_lock_irqsave(&cow_lock);
    uint64_t *pte = get_pte(pdir, virt, 0, 0);
    int ok = 0;
    while(pte != NULL) {
        uint64_t old = __atomic_load_n(pte, __ATOMIC_ACQUIRE);
        if((old & (PAGE_PRESENT | PAGE_USER | PAGE_COW)) != (PAGE_PRESENT | PAGE_USER | PAGE_COW)) {
            // Made writable already (an old TLB entry): try again. Or unmapped
            ok = (old & (PAGE_PRESENT | PAGE_RW | PAGE_USER)) == (PAGE_PRESENT | PAGE_RW | PAGE_USER);
            break;
        }
        uint64_t frame = old & PAGE_FRAME_MASK;
        uint64_t e = (old & ~PAGE_COW) | PAGE_RW;
        void *copy = NULL;
        if(pmm_shared((void *) frame)) {
            copy = pmm_malloc();
            if(copy == NULL) {
                spin_unlock_irqrestore(&cow_lock, flags);
                printk(KERN_ERR "VMM: out of memory for a copy-on-write page\n");
                return 0;
            }
            arch_copy_page(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(frame));
            e = (uint64_t) copy | (e & ~PAGE_FRAME_MASK);
        }
        // else the last owner: it keeps the page
        if(!__atomic_compare_exchange_n(pte, &old, e, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            // munmap took the page away, or a CPU set the accessed bit: look again
            if(copy)
                pmm_free(copy);
            continue;
        }
        if(copy) {
            // Other threads may still read the old frame: not after this
            tlb_flush_user(pdir, virt, virt + PAGE_SIZE);
            pmm_free((void *) frame);   // one owner less
        }
        ok = 1;
        break;
    }
    if(ok && pdir == current_dir)
        flush_tlb(virt);
    spin_unlock_irqrestore(&cow_lock, flags);
    return ok;
}

/**
 * The page table entry of a user address, NULL if its page table is missing
 */
uint64_t *vmm_pte(page_dir_t *pdir, vmm_addr_t virt) {
    return get_pte(pdir, virt, 0, 0);
}

/**
 * munmap: removes the user pages of [start, end) (page aligned). Memory pages lose
 * a reference (freed by the last owner), device and object pages are only unmapped. Page
 * tables stay: another thread of the process may be filling one of them right
 * now (a page fault next to the range). See vmm_take_empty_tables
 */
#define UNMAP_BATCH PMM_BATCH
void vmm_unmap_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end) {
    if(pdir == NULL || pdir == kern_dir)
        return;
    // The frames are freed only once no CPU can reach them through its TLB
    // (other threads of the process): in batches, one shootdown each
    void *batch[UNMAP_BATCH];
    int nb = 0;
    int stale = 0;      // pages unmapped since the last flush
    vmm_addr_t batch_start = start;
    for(vmm_addr_t v = start; v < end; ) {
        uint64_t *pdpt = next_table(pdir, PML4_INDEX(v), 0, 0);
        uint64_t *pd = pdpt ? next_table(pdpt, PDPT_INDEX(v), 0, 0) : NULL;
        uint64_t *pt = pd ? next_table(pd, PD_INDEX(v), 0, 0) : NULL;
        if(pt == NULL) {
            // No page table here: skip to the next 2MB
            v = (v + 0x200000) & ~(vmm_addr_t) 0x1FFFFF;
            continue;
        }
        vmm_addr_t pt_end = (v + 0x200000) & ~(vmm_addr_t) 0x1FFFFF;
        for(; v < end && v < pt_end; v += PAGE_SIZE) {
            uint64_t *pte = &pt[PT_INDEX(v)];
            if(!(*pte & PAGE_PRESENT))
                continue;
            // Flushed first: this page must be in the range of the next flush
            if(nb == UNMAP_BATCH) {
                tlb_flush_user(pdir, batch_start, v);
                pmm_free_batch(batch, nb);
                nb = 0;
                batch_start = v;
            }
            // In one step: a copy-on-write fault of another thread may be
            // replacing the frame (vmm_cow_fault)
            uint64_t old = __atomic_exchange_n(pte, 0, __ATOMIC_ACQ_REL);
            stale = 1;
            if(!(old & (PAGE_DEVICE | PAGE_OBJECT)))
                batch[nb++] = (void *) (old & PAGE_FRAME_MASK);
        }
    }
    // The device and object pages too: one flush for the range
    if(stale)
        tlb_flush_user(pdir, batch_start, end);
    pmm_free_batch(batch, nb);
}

// A table with no entry used
static int table_empty(uint64_t *t) {
    for(int i = 0; i < 512; i++)
        if(t[i])
            return 0;
    return 1;
}

// Takes the table of parent[index] out if it is empty: into out[*n]
static int table_take_if_empty(uint64_t *parent, int index, void **out, int *n) {
    uint64_t *t = (uint64_t *) PHYS_TO_VIRT(parent[index] & PAGE_FRAME_MASK);
    if(!table_empty(t))
        return 0;
    parent[index] = 0;
    out[(*n)++] = t;
    return 1;
}

/**
 * After a munmap: the page tables of [start, end) that became empty leave the
 * address space, up to max of them (each 2MB step may give 3), into out. The
 * caller holds the lock of the page faults that could fill them (mmap_lock),
 * then flushes the TLBs (tlb_flush_user) and frees them with
 * page_table_free. Returns how many were taken (max: call again)
 */
int vmm_take_empty_tables(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, void **out, int max) {
    int n = 0;
    if(pdir == NULL || pdir == kern_dir)
        return 0;
    for(vmm_addr_t v = start & ~(vmm_addr_t) 0x1FFFFF; v < end && n + 3 <= max; v += 0x200000) {
        uint64_t *pdpt = next_table(pdir, PML4_INDEX(v), 0, 0);
        uint64_t *pd = pdpt ? next_table(pdpt, PDPT_INDEX(v), 0, 0) : NULL;
        if(pd == NULL || next_table(pd, PD_INDEX(v), 0, 0) == NULL)
            continue;
        // The kernel's 2MB pages are never reached: next_table returns NULL for them
        if(table_take_if_empty(pd, PD_INDEX(v), out, &n) &&
           table_take_if_empty(pdpt, PDPT_INDEX(v), out, &n) && PML4_INDEX(v) != 0)
            table_take_if_empty(pdir, PML4_INDEX(v), out, &n);
    }
    return n;
}

/**
 * mprotect: new rights for the mapped user pages of [start, end) (PROT_* bits:
 * 1 read, 2 write). PROT_NONE keeps the page but takes it away from user mode.
 * A private page shared copy-on-write becomes copy-on-write again, not writable;
 * a page of an object is made writable by the next write to it (mmap_fault)
 */
void vmm_protect_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, int prot) {
    uint64_t flags = spin_lock_irqsave(&cow_lock);
    // Walk the upper levels once per 2 MiB, skipping absent page tables.
    uint64_t *pt = NULL;
    for(vmm_addr_t v = start; v < end; v += PAGE_SIZE) {
        if(v == start || !PT_INDEX(v)) {
            pt = get_pte(pdir, v & ~(vmm_addr_t)0x1fffff, 0, 0);
            if(!pt) {
                v = (v | 0x1fffff) + 1 - PAGE_SIZE;
                continue;
            }
        }
        uint64_t *pte = &pt[PT_INDEX(v)];
        uint64_t old = __atomic_load_n(pte, __ATOMIC_ACQUIRE), e;
        if(!(old & PAGE_PRESENT))
            continue;
        // cmpxchg: another CPU may set the dirty bit now, and msync and munmap
        // write only dirty pages of a shared file back
        do {
            e = old & ~(PAGE_RW | PAGE_COW | PAGE_USER | PAGE_NX);
            if(!(prot & PROT_EXEC))
                e |= vmm_nx_flag();
            if(prot & 7)
                e |= PAGE_USER;
            if((prot & 2) && !(e & PAGE_OBJECT)) {
                if((e & (PAGE_DEVICE | PAGE_SHARED)) || !pmm_shared((void *) (e & PAGE_FRAME_MASK)))
                    e |= PAGE_RW;
                else
                    e |= PAGE_COW;
            }
        } while(!__atomic_compare_exchange_n(pte, &old, e, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    }
    tlb_flush_user(pdir, start, end);
    spin_unlock_irqrestore(&cow_lock, flags);
}

void vmm_unmap_object_page(page_dir_t *pdir, vmm_addr_t virt) {
    uint64_t *pte = get_pte(pdir, virt, 0, 0);
    if(pte && (__atomic_exchange_n(pte, 0, __ATOMIC_ACQ_REL) & PAGE_PRESENT))
        tlb_flush_user(pdir, virt, virt + PAGE_SIZE);
}

void vmm_protect_object_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end) {
    int changed = 0;
    uint64_t *pt = NULL;
    for(vmm_addr_t v = start; v < end; v += PAGE_SIZE) {
        if(v == start || !PT_INDEX(v)) {
            pt = get_pte(pdir, v & ~(vmm_addr_t) 0x1fffff, 0, 0);
            if(!pt) {
                v = (v | 0x1fffff) + 1 - PAGE_SIZE;
                continue;
            }
        }
        uint64_t *pte = &pt[PT_INDEX(v)];
        if((*pte & (PAGE_PRESENT | PAGE_RW)) == (PAGE_PRESENT | PAGE_RW)) {
            __atomic_fetch_and(pte, ~(uint64_t) PAGE_RW, __ATOMIC_ACQ_REL);
            changed = 1;
        }
    }
    if(changed)
        tlb_flush_user(pdir, start, end);
}

/**
 * Unmaps the virtual address and frees the memory block
 */
void vmm_unmap(page_dir_t *pdir, vmm_addr_t virt) {
    uint64_t *pte = get_pte(pdir, virt, 0, 0);
    if(pte == NULL || !(*pte & PAGE_PRESENT))
        return;
    uint64_t old = *pte;
    *pte = 0;
    flush_unmapped(pdir, virt);
    pmm_free((void *) (old & PAGE_FRAME_MASK));     // no CPU reaches it any more
}

/**
 * Unmaps the virtual address without freeing the memory block
 */
void vmm_unmap_phys(page_dir_t *pdir, vmm_addr_t virt) {
    uint64_t *pte = get_pte(pdir, virt, 0, 0);
    if(pte == NULL)
        return;
    *pte = 0;
    flush_unmapped(pdir, virt);
}

/**
 * Checks that a page is mapped for user mode (and writable if write is set)
 */
static int user_page_ok(page_dir_t *pml4, vmm_addr_t virt, int write) {
    uint64_t need = PAGE_PRESENT | PAGE_USER | (write ? PAGE_RW : 0);
    uint64_t entry = pml4[PML4_INDEX(virt)];
    if((entry & need) != need)
        return 0;
    uint64_t *pdpt = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pdpt[PDPT_INDEX(virt)];
    if((entry & need) != need || (entry & PAGE_HUGE))
        return 0;
    uint64_t *pd = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pd[PD_INDEX(virt)];
    if((entry & need) != need || (entry & PAGE_HUGE))
        return 0;
    uint64_t *pt = (uint64_t *) PHYS_TO_VIRT(entry & PAGE_FRAME_MASK);
    entry = pt[PT_INDEX(virt)];
    return (entry & need) == need;
}

/**
 * With the interrupts off for the walk: a page table that munmap takes out in
 * another thread is freed only after this CPU answered the TLB shootdown
 */
int arch_user_page_ok(page_dir_t *pml4, vmm_addr_t virt, int write) {
    uint64_t f = irq_save();
    int ok = user_page_ok(pml4, virt, write);
    irq_restore(f);
    return ok;
}
