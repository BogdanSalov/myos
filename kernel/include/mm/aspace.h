#ifndef ASPACE_H
#define ASPACE_H

#include <types.h>
#include <mm/paging.h>
#include <proc/kobject.h>
#include <proc/mutex.h>

/*
 * An address space: the areas of a program's memory (vm_area_t, mm/mmap.h) and
 * the page tables that map them. A process has one (process_t.as; the kernel's
 * have none) and exec gives it another. It is a kernel object: whoever holds a
 * handle to it (H_TYPE_ASPACE) can map memory into the process.
 *
 * It ends (aspace_clear) with its process or program: a handle left keeps only
 * the empty object.
 */

struct vm_area;

// Where the parts of a program the kernel loaded are (all 0: one built through
// its handles, that has no brk)
typedef struct proc_image {
    uintptr_t image_base;           // the ELF image (>= 8 MB)
    uintptr_t image_size;
    uintptr_t stack_top;            // of the main thread's stack: USER_STACK_MAX below it
    uintptr_t heap;                 // sbrk heap: start
    uintptr_t heap_limit;           // and end
    uintptr_t entry;                // entry point (load bias added)
    uintptr_t phdr;                 // the program headers in the image (AT_PHDR), 0: not loaded
    uintptr_t load_bias;            // added to every address of a static-pie (ET_DYN), else 0
    uintptr_t interp_base;          // the dynamic linker (AT_BASE), 0: static program
} proc_image_t;

// How the kernel started the program: for people, never changes
typedef struct proc_start {
    volatile int refs;              // the address spaces of it and its forks
    uint32_t path_len, args_len;    // in text: the path, then the arguments, a 0 after each
    char text[];
} proc_start_t;

typedef struct aspace {
    kobject_t obj;                  // first: the handle code sees a kobject_t
    page_dir_t *pdir;
    mutex_t lock;                   // one change of the mappings at a time: mmap, brk, fork...
    int dead;                       // ended: nothing can be mapped any more
    proc_image_t mem;
    proc_start_t *start;            // may be NULL
    // Changed with lock and mmap_lock held (the page fault handler and /proc only take
    // mmap_lock)
    struct vm_area *areas;          // sorted by address
    struct vm_area *recent, *prefix;    // kernel/mm/vma_index.c
    unsigned count;
} aspace_t;

// An empty one with one reference, or NULL without memory
aspace_t *aspace_new(void);
void aspace_put(aspace_t *as);          // may sleep (NULL is fine)
// A copy for fork: copy-on-write clones of the private memory, the same shared
// memory. NULL without memory
aspace_t *aspace_clone(aspace_t *as);
// The end of its program: unmaps everything (shared file pages are written back, files closed)
void aspace_clear(aspace_t *as);

// The system calls (kernel/mm/aspace.c)
uint64_t sys_aspace_map(uint64_t h, uint64_t vmo, uint64_t addr, uint64_t len, uint64_t options, uint64_t off);
uint64_t sys_aspace_unmap(uint64_t h, uint64_t addr, uint64_t len);
uint64_t sys_aspace_protect(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot);

#endif
