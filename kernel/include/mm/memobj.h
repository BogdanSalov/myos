#ifndef MEMOBJ_H
#define MEMOBJ_H

#include <types.h>
#include <proc/spinlock.h>
#include <proc/mutex.h>

/*
 * Memory objects (kernel/mm/memobj.c): pages by their index, and the areas
 * (vm_area_t) that map them. A VMO is a handle to one. Not a kobject: no
 * handles or signals here, so private mmap memory uses them too.
 *
 * A page belongs to the objects (and caches) that hold it: each has one pmm
 * reference. Mappings have none (PAGE_OBJECT in the page table entry): a page
 * leaves the page tables before its object lets go of it. So a page with one
 * reference has one owner, however many processes map it.
 *
 * Copies: memobj_clone shares the pages, marked copy-on-write in both objects
 * and read only in every mapping. The first write through either object gives
 * that object a page of its own.
 */

struct vm_area;

// One lock for the pages and areas of every object, the areas of every process
// (kernel/mm/mmap.c) and the page tables the objects' pages are mapped in.
// Order: sched_lock, mmap_lock, the pmm's
extern spinlock_t mmap_lock;

#define MEMOBJ_FIXED    1       // the pages can't be replaced (contiguous): no clones
#define MEMOBJ_RESERVE  2       // allocations leave the last MEMOBJ_KEEP pages to the system
#define MEMOBJ_KEEP     4096    // 16 MB

#define MEMOBJ_CHUNK    512     // pages of one second level table (one page itself)
#define MEMOBJ_SMALL    128     // up to so many pages the table is in the object

typedef struct memobj {
    volatile int refs;
    int flags;
    uint64_t id;                // the "inode" of /proc/<pid>/maps
    uint64_t size;              // bytes
    uint64_t npages;
    uint64_t used;              // pages it has
    // Tables of MEMOBJ_CHUNK entries, made when first needed: the physical
    // address of the page | MEMOBJ_COW, 0: none yet (reads as zeros)
    uint64_t **chunks;
    struct vm_area *areas;      // that map it (obj_next)
    // Held while the kernel writes into the pages through the direct map, and
    // by memobj_clone: a clone never changes after it was made
    mutex_t io;
    int pins;                   // the pages stay where they are (DMA); under io
    // Device memory: no pages, only mapped
    uint64_t phys;              // 0: ordinary memory
    int wc;                     // write combining, else uncached
    void (*release)(void *ctx); // when the object goes
    void *ctx;
    uint64_t *small;            // chunks[] of a small object: its entries
    uint64_t entries[];
} memobj_t;

// An empty object with one reference, NULL without memory
memobj_t *memobj_new(uint64_t size, int flags);
memobj_t *memobj_get(memobj_t *o);
void memobj_put(memobj_t *o);           // the last one frees the pages (may sleep)

// The page index for an access, with mmap_lock held. A missing one is allocated; a
// shared one is copied before a write (the old page leaves every mapping first).
// 1: may be mapped writable, 0: only read only, or -ENOMEM, -EINVAL past the end
int memobj_page(memobj_t *o, uint64_t index, int write, uint64_t *phys);
// The same without allocating: 1, 0 or -ENOENT
int memobj_lookup(memobj_t *o, uint64_t index, uint64_t *phys);
// Gives the object, not mapped yet, a frame as page index (no such page yet) with
// the caller's reference. shared: others have it too (the page cache), so it is
// copied before a write. 0 or -ENOMEM
int memobj_set_page(memobj_t *o, uint64_t index, uint64_t phys, int shared);
// Lets go of n pages no area maps any more: they read as zeros again
void memobj_discard(memobj_t *o, uint64_t first, uint64_t n);

// Allocates every page of the first size bytes. 0 or -ENOMEM
int memobj_commit(memobj_t *o, uint64_t size);
// Copies n bytes between buf and the object at off (inside it). Bytes done:
// less only when there is no memory for a page
uint64_t memobj_read(memobj_t *o, void *buf, uint64_t off, uint64_t n);
uint64_t memobj_write(memobj_t *o, const void *buf, uint64_t off, uint64_t n);
// A new object of size bytes with a copy of the pages from first on. 0 or -errno:
// -EINVAL the pages can't be shared (device, contiguous), -EBUSY pinned
int memobj_clone(memobj_t *o, uint64_t first, uint64_t size, memobj_t **out);
// From pin to unpin memobj_pinned_page always gives the same page (0: no memory)
void memobj_pin(memobj_t *o);
void memobj_unpin(memobj_t *o);
uint64_t memobj_pinned_page(memobj_t *o, uint64_t index);

// What the object needs from its mappings (kernel/mm/mmap.c), with mmap_lock
// held. No CPU uses the old entries when they return
void memobj_unmap_page(memobj_t *o, uint64_t index);
void memobj_write_protect(memobj_t *o, uint64_t first, uint64_t n);

#endif
