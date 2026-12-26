#ifndef MMAP_H
#define MMAP_H

#include <types.h>
#include <mm/paging.h>

/*
 * Memory mappings of a process (kernel/mm/mmap.c): mmap, munmap, mprotect, msync.
 * A process keeps a sorted list of areas (vm_area_t); their pages are in its page
 * tables (PAGE_SHARED: MAP_SHARED memory, PAGE_DEVICE: device memory)
 */

#define MMAP_BASE       0x0000100000000000ULL   // 16 TB: far above image, stack and heap
#define MMAP_END        0x00007F0000000000ULL
// Per process. malloc makes one of every big block: a video decoder with a few
// threads has several hundred
#define MMAP_MAX_AREAS  4096
#define MMAP_MAX_LEN    (1ULL << 32)            // one mapping: at most 4 GB

// vm_area_t flags: MAP_SHARED, MAP_PRIVATE, MAP_ANONYMOUS (sys/mman.h) and
#define VMA_DEVICE      0x10000                 // device memory (file_ops_t mmap)
#define VMA_PAGES       0x20000                 // the file's own pages (tmpfs, file_ops_t mmap_page)

struct proc;
struct vfile;

typedef struct vm_area {
    uint64_t start, end;        // page aligned, end excluded
    int prot;                   // PROT_*
    int flags;
    struct vfile *file;         // NULL: anonymous (one reference per area)
    uint64_t off;               // offset in the file of start
    struct vm_area *next;       // sorted by address
} vm_area_t;

// What /proc/<pid>/maps shows of an area
typedef struct {
    uint64_t start, end, off;
    int prot, flags;
    char fs[16];                // filesystem of the file ("" anonymous)
    uint64_t ino;
} vm_area_info_t;

// System calls of the current process: an address / 0, or -errno
int64_t mmap_map(uint64_t addr, uint64_t len, int prot, int flags, struct vfile *file, uint64_t off);
int mmap_unmap(uint64_t addr, uint64_t len);
int mmap_protect(uint64_t addr, uint64_t len, int prot);
int mmap_sync(uint64_t addr, uint64_t len);
// Page fault of the current process in an anonymous private area not touched yet:
// 1 if a page was mapped (the access can be retried)
int mmap_fault(page_dir_t *pdir, uint64_t addr, int write);
// fork: the child gets a copy of the list (the pages come with vmm_fork_address_space)
int mmap_fork(struct proc *parent, struct proc *child);
// exit, exec: takes the list away from the process, then writes the dirty pages of
// shared file mappings back (pdir: the page tables that still map them), closes the
// files and frees the list. The pages go with the address space
vm_area_t *mmap_detach(struct proc *p);
void mmap_release(vm_area_t *list, page_dir_t *pdir);
// For /proc/<pid>/maps (call with the scheduler lock held: p stays)
int mmap_info(struct proc *p, vm_area_info_t *out, int max);
// KB of pages present in p's mmap areas (device memory not counted)
uint64_t mmap_resident_kb(struct proc *p);

#endif
