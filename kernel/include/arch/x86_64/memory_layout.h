#ifndef X86_MEMORY_LAYOUT_H
#define X86_MEMORY_LAYOUT_H
#include <types.h>

#define BLOCKS_PER_BYTE 8
#define BLOCKS_LEN 4096
#define BYTE_SET 0xFFFFFFFF
// One bit per 4KB block: 0x80000 * 32 bits covers 64GB of physical memory
#define BITMAP_LEN 0x80000

/*
 * Memory layout (x86_64)
 *
 * 0x0000000000000000 - 0x00000000007FFFFF  kernel: identity mapped, never given out by the pmm
 *     0x100000 -  kernel image, then the kernel heap up to 0x800000
 * 0x0000000000800000 - 0x00007FFFFFFFFFFF  user programs (one address space per process)
 * 0xFFFF800000000000 - 0xFFFF800FFFFFFFFF  direct map of the first 64GB of physical memory
 *                                          (page tables, frames, framebuffer)
 *
 * The kernel's own page tables identity map the first 4GB (see kernel/arch/x86_64/boot/init.asm).
 */
#define KERNEL_SPACE_END    0x800000
#define USER_SPACE_START    KERNEL_SPACE_END
#define USER_SPACE_END      0x0000800000000000ULL
#define HHDM_BASE           0xFFFF800000000000ULL
#define HHDM_SIZE           0x1000000000ULL

typedef uint64_t mm_addr_t;     // physical address
typedef uint64_t vmm_addr_t;    // virtual address

// Physical address -> pointer through the direct map
#define PHYS_TO_VIRT(p) ((void *) ((uint64_t) (p) + HHDM_BASE))

// Kernel pointer (identity map or direct map) -> physical address
static inline mm_addr_t virt_to_phys(void *v) {
    uint64_t a = (uint64_t) v;
    return (a >= HHDM_BASE) ? a - HHDM_BASE : a;
}

#define PAGE_SIZE           4096
#define PAGE_PRESENT        0x1
#define PAGE_RW             0x2
#define PAGE_USER           0x4
#define PAGE_PWT            0x8     // with the PAT set by vmm_init: write combining
#define PAGE_PCD            0x10    // (PWT + PCD: uncached)
#define PAGE_ACCESSED       0x20
#define PAGE_HUGE           0x80    // 2MB page (in a page directory entry)
#define PAGE_DIRTY          0x40    // written since mapped (or since the last msync)
#define PAGE_COW            0x200   // available bit: read only until written (fork)
#define PAGE_DEVICE         0x400   // available bit: device memory (mmap of /dev/fb): never
                                    // freed or counted, fork maps the same page
#define PAGE_SHARED         0x800   // available bit: MAP_SHARED memory: fork maps the
                                    // same page writable (one more reference, no copy)
#define PAGE_OBJECT         (1ULL << 52)    // available bit: a page of a memory object
                                    // (mm/memobj.h), which owns it: never freed or
                                    // counted here, fork leaves it to a page fault
#define PAGE_NX             (1ULL << 63) // no instruction fetch when EFER.NXE is enabled
#define PAGE_FRAME_MASK     0x000FFFFFFFFFF000ULL

// A page_dir_t * is a PML4 (512 64 bit entries), reached through the direct map
typedef uint64_t page_dir_t;
#define PAGEDIR_SIZE        512

#endif
