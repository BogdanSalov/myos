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
#define VMA_READONLY    0x40000                 // an object that may never be mapped writable here

struct proc;
struct vfile;
struct memobj;

typedef struct vm_area {
    uint64_t start, end;        // page aligned, end excluded
    int prot;                   // PROT_*
    int flags;
    struct vfile *file;         // NULL: anonymous (one reference per area)
    // Its memory (mm/memobj.h; one reference), or NULL: a VMO other areas may map
    // too, or private memory: then only areas split from the same one have it,
    // each a part of its own, and an anonymous area gets it on the first touch
    struct memobj *obj;
    uint64_t off;               // offset in the file or VMO of start
    uint64_t obj_off;           // offset in obj of start
    // In the object's list of areas, and the page tables that map it (mmap_lock)
    struct vm_area *obj_next, **obj_link;
    page_dir_t *pdir;
    struct vm_area *next;       // sorted by address
} vm_area_t;

// What /proc/<pid>/maps shows of an area
typedef struct {
    uint64_t start, end, off;
    int prot, flags;
    char fs[16];                // filesystem of the file, "vmo" ("" anonymous)
    uint64_t ino;
} vm_area_info_t;

// System calls of the current process: an address / 0, or -errno
int64_t mmap_map(uint64_t addr, uint64_t len, int prot, int flags, struct vfile *file, uint64_t off);
// Maps [off, off + len) of an object shared. flags: 0 or MAP_FIXED, and VMA_READONLY
int64_t mmap_map_object(uint64_t addr, uint64_t len, int prot, int flags, struct memobj *obj, uint64_t off);
int mmap_unmap(uint64_t addr, uint64_t len);
int mmap_protect(uint64_t addr, uint64_t len, int prot);
int mmap_sync(uint64_t addr, uint64_t len);
// Page fault of the current process in the memory of an object (a page not mapped
// yet, or a write to one mapped read only): 1 if a page was mapped (the access can
// be retried)
int mmap_fault(page_dir_t *pdir, uint64_t addr, int write);
// fork: the child gets a copy of the list, with copy-on-write clones of the private
// memory (the pages without an object come with vmm_fork_address_space)
int mmap_fork(struct proc *parent, struct proc *child);
// exit, exec: takes the list away from the process, then writes the dirty pages of
// shared file mappings back (pdir: the page tables that still map them), closes the
// files and frees the list. The pages go with the address space
vm_area_t *mmap_detach(struct proc *p);
void mmap_release(vm_area_t *list, page_dir_t *pdir);
// For /proc/<pid>/maps (call with the scheduler lock held: p stays)
int mmap_info(struct proc *p, vm_area_info_t *out, int max);
// The object mapped shared at addr in p and the offset in it, 0 if there is none (a name of
// that memory for futexes, no reference; sched_lock may be held)
int mmap_object_at(struct proc *p, uint64_t addr, struct memobj **obj, uint64_t *off);
// KB of pages present in p's mmap areas (device memory not counted)
uint64_t mmap_resident_kb(struct proc *p);

#endif
