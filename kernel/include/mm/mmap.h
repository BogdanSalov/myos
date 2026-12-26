#ifndef MMAP_H
#define MMAP_H

#include <types.h>
#include <mm/paging.h>

/*
 * The memory of a process (kernel/mm/mmap.c): a sorted list of areas (vm_area_t),
 * for its image, stack, heap and mappings. Their pages are in memory objects
 * (mm/memobj.h), or are device memory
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
#define VMA_IMAGE       0x80000                 // the program or its dynamic linker
#define VMA_HEAP        0x100000                // brk
#define VMA_STACK       0x200000                // the main thread's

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
    char fs[16];                // filesystem of the file, "vmo", "image", "heap", "stack" ("" anonymous)
    uint64_t ino;
} vm_area_info_t;

// Memory present in the page tables of a process, in KB (device memory not counted)
typedef struct {
    uint64_t image_kb, stack_kb, heap_kb;
    uint64_t mapped_kb;         // mmap
} mmap_usage_t;

// System calls of the current process: an address / 0, or -errno
int64_t mmap_map(uint64_t addr, uint64_t len, int prot, int flags, struct vfile *file, uint64_t off);
// Maps [off, off + len) of an object shared. flags: 0 or MAP_FIXED, and VMA_READONLY
int64_t mmap_map_object(uint64_t addr, uint64_t len, int prot, int flags, struct memobj *obj, uint64_t off);
int mmap_unmap(uint64_t addr, uint64_t len);
int mmap_protect(uint64_t addr, uint64_t len, int prot);
int mmap_sync(uint64_t addr, uint64_t len);
// Page fault of the current process (a page not mapped yet, or a write to one
// mapped read only): 1 if a page was mapped (the access can be retried)
int mmap_fault(page_dir_t *pdir, uint64_t addr, int write);
// fork: the child (its page tables are empty) gets a copy of the list, with
// copy-on-write clones of the private memory. mm_lock of the parent held
int mmap_fork(struct proc *parent, struct proc *child);
// The memory of a new program, before a process has it: adds an area with private
// memory from obj (a reference of its own) to the end of the list. 0 or -errno
int mmap_add(vm_area_t **list, page_dir_t *pdir, uint64_t start, uint64_t end, int prot, int flags,
             struct memobj *obj, uint64_t obj_off);
// Gives p an address space and its areas (exec; exit: none). Returns the old areas
vm_area_t *mmap_replace(struct proc *p, vm_area_t *list, page_dir_t *pdir);
// Areas no process has any more: writes the dirty pages of shared file mappings back
// (pdir: the page tables that still map them, or NULL), closes the files, frees them
void mmap_release(vm_area_t *list, page_dir_t *pdir);
// The heap ends at end from now on (p->mem.heap_limit: still the old end). mm_lock
// held. 0 or -errno
int mmap_move_brk(struct proc *p, uint64_t end);
// For /proc/<pid>/maps (call with the scheduler lock held: p stays)
int mmap_info(struct proc *p, vm_area_info_t *out, int max);
// Is shared memory mapped at addr in p: the object and the offset in it (a name of that
// memory for futexes, no reference; sched_lock may be held). obj NULL: pages of a file, the
// same in the objects of all its mappings
int mmap_shared_at(struct proc *p, uint64_t addr, struct memobj **obj, uint64_t *off);
void mmap_usage(struct proc *p, mmap_usage_t *out);

#endif
