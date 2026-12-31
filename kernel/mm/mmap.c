/*
 * The memory of programs: mmap, munmap, mprotect, msync, brk, page faults, fork
 *
 * An address space (mm/aspace.h) is a list of areas sorted by address: the program's image, its
 * stack and its heap (below MMAP_BASE), and what mmap made (MMAP_BASE..MMAP_END).
 * Every area but device memory gets its pages from an object (mm/memobj.h):
 *
 *  anonymous private   an object of its own, made on the first touch, with zeroed
 *                      pages that come on the first touch (mmap_fault): a big
 *                      mapping costs nothing until it is used. fork gives the
 *                      child a copy-on-write clone
 *  image               the loader (kernel/proc/elf.c) made the object with the
 *                      program's segments in it. Else as above
 *  stack               as above, for as much as the stack may grow
 *  heap                as above; brk moves the end of the last heap area
 *  anonymous shared    an object that fork maps in the child too, so parent and
 *                      children see each other's writes
 *  file private        an object with the file's pages when mapped: from the
 *                      page cache (mm/pagecache.c, FAT files) the same page
 *                      every process maps, copied before a write; else (or when
 *                      the cache is full) a copy of its own
 *  file shared         an object with the file's data read when mapped; pages the
 *                      program wrote (dirty bit) go back to the file on msync,
 *                      munmap, exec and exit
 *  file pages          MAP_SHARED of a file kept in memory pages (tmpfs, /dev/shm,
 *                      memfd: file_ops_t mmap_page): an object with the file's own
 *                      pages, one more pmm reference each. Every process sees
 *                      the others' writes at once and nothing is written back.
 *                      Only the pages inside the file when it is mapped (an
 *                      access after its end faults): ftruncate first
 *  VMO                 a memory object of a handle: the pages it has are mapped
 *                      at once, the others on the first touch
 *  device              memory given by the driver (file_ops_t mmap: /dev/fb),
 *                      PAGE_DEVICE
 *
 * So the page tables own no page, they only map the objects' ones: an object
 * knows its areas and takes a page out of them before it frees it.
 *
 * The lists change under the lock of the address space, so the work that may wait
 * (reading or writing a file) runs without a spinlock; mmap_lock protects them
 * against the readers without it: the page fault handler, /proc/<pid>/maps and
 * the objects. Order: sched_lock, then mmap_lock.
 */

#include <mm/mmap.h>
#include <mm/memobj.h>
#include <proc/info.h>
#include <proc/mutex.h>
#include <mm/arch_memory.h>
#include "vma_index.h"
#include <mm/object_cache.h>
#include <mm/memory.h>
#include <mm/kheap.h>
#include <mm/pagecache.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/sys/mman.h>

OBJECT_CACHE(vma_cache, vm_area_t);

#define PAGE_MASK_LOW   ((uint64_t) PAGE_SIZE - 1)

/**
 * Page table bits of an area's pages
 */
static uint64_t page_flags(int prot) {
    uint64_t f = PAGE_PRESENT;
    if(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))
        f |= PAGE_USER;         // PROT_NONE: present, but not for user mode
    if(prot & PROT_WRITE)
        f |= PAGE_RW;
    if(!(prot & PROT_EXEC))
        f |= vmm_nx_flag();
    return f;
}

// Memory of this process alone (after fork: copy-on-write)
static int is_private(vm_area_t *a) {
    return (a->flags & MAP_PRIVATE) && !(a->flags & VMA_DEVICE);
}

// The area a joins, leaves the list of its object (mmap_lock held)
static void link_area(vm_area_t *a) {
    a->obj_next = a->obj->areas;
    a->obj_link = &a->obj->areas;
    if(a->obj_next)
        a->obj_next->obj_link = &a->obj_next;
    a->obj->areas = a;
}

static void unlink_area(vm_area_t *a) {
    *a->obj_link = a->obj_next;
    if(a->obj_next)
        a->obj_next->obj_link = a->obj_link;
}

// Gives a an object, with the caller's reference
static void set_object(vm_area_t *a, memobj_t *obj, uint64_t obj_off) {
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    a->obj = obj;
    a->obj_off = obj_off;
    link_area(a);
    spin_unlock_irqrestore(&mmap_lock, f);
}

/**
 * Lets go of what an area has: its file or its object (whose pages are not
 * mapped there any more), and the area
 */
static void put_area(vm_area_t *a) {
    if(a->file)
        vfs_close(a->file);
    if(a->obj) {
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        unlink_area(a);
        int others = a->obj->areas != NULL;
        spin_unlock_irqrestore(&mmap_lock, f);
        // Part of a private mapping: nobody else can reach these pages
        if(others && is_private(a))
            memobj_discard(a->obj, a->obj_off / PAGE_SIZE, (a->end - a->start) / PAGE_SIZE);
        memobj_put(a->obj);
    }
    object_free(&vma_cache, a);
}

/**
 * Splits a at addr (inside it) using the free node n: a keeps the lower part
 */
static void split_area(vm_area_t *a, uint64_t addr, vm_area_t *n) {
    *n = *a;
    n->start = addr;
    if(a->file || a->obj)
        n->off += addr - a->start;
    n->obj_off += addr - a->start;
    vfs_dup(a->file);
    if(a->obj) {
        memobj_get(a->obj);
        link_area(n);
    }
    a->end = addr;
    a->next = n;
}

static vm_area_t *new_area(page_dir_t *pdir, uint64_t start, uint64_t end, int prot, int flags) {
    vm_area_t *a = object_alloc(&vma_cache);
    if(a) {
        memset(a, 0, sizeof(*a));
        a->start = start;
        a->end = end;
        a->prot = prot;
        a->flags = flags;
        a->pdir = pdir;
    }
    return a;
}

/**
 * Splits the areas of the range at its ends, so that areas are either inside
 * the range or outside it. spare: two free nodes (used ones become NULL)
 */
static void split_at(aspace_t *as, uint64_t start, uint64_t end, vm_area_t **spare) {
    for(vm_area_t *a = as->areas; a; a = a->next) {
        if(a->start < start && start < a->end) {
            vma_invalidate(as);
            as->count++;
            split_area(a, start, spare[0]);
            spare[0] = NULL;
            continue;   // the upper part comes next
        }
        if(a->start < end && end < a->end) {
            vma_invalidate(as);
            as->count++;
            split_area(a, end, spare[1]);
            spare[1] = NULL;
            break;
        }
    }
}

/**
 * Writes the pages of a shared file mapping that the program wrote since they
 * were mapped (dirty bit) back to the file, for [from, to) inside the area
 */
static int write_back(vm_area_t *a, page_dir_t *pdir, uint64_t from, uint64_t to) {
    if(a->file == NULL || !(a->flags & MAP_SHARED) || (a->flags & (VMA_DEVICE | VMA_PAGES)) || pdir == NULL)
        return 0;
    int err = 0;
    uint64_t size = vfs_fsize(a->file);
    // Clear dirty bits, invalidate once per group, then write. A concurrent
    // writer after the shootdown will set the bit again.
    for(uint64_t base = from; base < to; ) {
        uint64_t end = base + 16 * PAGE_SIZE;
        if(end > to)
            end = to;
        uint64_t *dirty[16], address[16];
        unsigned n = 0;
        for(uint64_t v = base; v < end; v += PAGE_SIZE) {
            uint64_t *pte = vmm_pte(pdir, v);
            if(!pte || (*pte & (PAGE_PRESENT | PAGE_DIRTY)) != (PAGE_PRESENT | PAGE_DIRTY))
                continue;
            __atomic_fetch_and(pte, ~(uint64_t)PAGE_DIRTY, __ATOMIC_ACQ_REL);
            address[n] = v;
            dirty[n++] = pte;
        }
        if(n)
            tlb_flush_user(pdir, base, end);
        for(unsigned i = 0; i < n; i++) {
            uint64_t *pte = dirty[i];
            uint64_t v = address[i];
            uint64_t off = a->off + (v - a->start);
            if(off >= size)
                continue;
            uint64_t bytes = size - off < PAGE_SIZE ? size - off : PAGE_SIZE;
            int64_t r = vfs_pwrite(a->file, PHYS_TO_VIRT(*pte & PAGE_FRAME_MASK), off, bytes);
            if(r != (int64_t)bytes) {
                __atomic_fetch_or(pte, PAGE_DIRTY, __ATOMIC_RELEASE);
                err = r < 0 ? (int)r : -EIO;
            }
        }
        base = end;
    }
    return err;
}

// The page of its object that a maps at addr
static uint64_t page_index(vm_area_t *a, uint64_t addr) {
    return (a->obj_off + (addr - a->start)) / PAGE_SIZE;
}

/**
 * Maps the pages the object of a has already (the others come on the first
 * touch). 0 or -ENOMEM (nothing left mapped)
 */
static int map_object(vm_area_t *a) {
    uint64_t flags = page_flags(a->prot);
    int ok = 1;
    for(uint64_t v = a->start; v < a->end && ok; ) {
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        for(int i = 0; i < MEMOBJ_CHUNK && v < a->end && ok; i++, v += PAGE_SIZE) {
            uint64_t phys;
            int r = memobj_lookup(a->obj, page_index(a, v), &phys);
            if(r >= 0)
                ok = vmm_map_phys(a->pdir, v, phys, r ? flags : flags & ~(uint64_t) PAGE_RW);
        }
        spin_unlock_irqrestore(&mmap_lock, f);
    }
    if(!ok)
        vmm_unmap_range(a->pdir, a->start, a->end);
    return ok ? 0 : -ENOMEM;
}

// The part of [first, first + n) (pages of the object) that a maps: its addresses
static int area_part(vm_area_t *a, uint64_t first, uint64_t n, uint64_t *start, uint64_t *end) {
    uint64_t at = a->obj_off / PAGE_SIZE, pages = (a->end - a->start) / PAGE_SIZE;
    uint64_t lo = first > at ? first : at;
    uint64_t hi = first + n < at + pages ? first + n : at + pages;
    if(lo >= hi)
        return 0;
    *start = a->start + (lo - at) * PAGE_SIZE;
    *end = a->start + (hi - at) * PAGE_SIZE;
    return 1;
}

void memobj_unmap_page(memobj_t *o, uint64_t index) {
    uint64_t start, end;
    for(vm_area_t *a = o->areas; a; a = a->obj_next)
        if(area_part(a, index, 1, &start, &end))
            vmm_unmap_object_page(a->pdir, start);
}

void memobj_write_protect(memobj_t *o, uint64_t first, uint64_t n) {
    uint64_t start, end;
    for(vm_area_t *a = o->areas; a; a = a->obj_next)
        if(area_part(a, first, n, &start, &end))
            vmm_protect_object_range(a->pdir, start, end);
}

/**
 * A mapping of a file: the area gets an object with its pages. Private: shared with
 * the page cache if it has them. 0 or -errno
 */
static int read_file(vm_area_t *a) {
    uint64_t len = a->end - a->start, size = vfs_fsize(a->file);
    memobj_t *o = memobj_new(len, 0);
    if(o == NULL)
        return -ENOMEM;
    set_object(a, o, 0);
    int cached = is_private(a);
    // After the end of the file: zeros, on the first touch
    for(uint64_t i = 0; i < len && a->off + i < size; i += PAGE_SIZE) {
        uint64_t foff = a->off + i, phys = 0;
        int shared = 0;
        if(cached) {
            int r = pagecache_get(a->file, foff / PAGE_SIZE, &phys);
            shared = r == 0;
            if(r == -ENODEV)
                cached = 0;     // not a cached file: copies from here on
        }
        if(!shared) {
            void *frame = pmm_malloc();
            if(frame == NULL)
                return -ENOMEM;
            uint64_t n = size - foff < PAGE_SIZE ? size - foff : PAGE_SIZE;
            int64_t r = vfs_pread(a->file, PHYS_TO_VIRT(frame), foff, n);
            if(r < 0) {
                pmm_free(frame);
                return (int) r;
            }
            memset((uint8_t *) PHYS_TO_VIRT(frame) + r, 0, PAGE_SIZE - r);
            phys = (uint64_t) frame;
        }
        if(memobj_set_page(o, i / PAGE_SIZE, phys, shared) < 0) {
            pmm_free((void *) phys);
            return -ENOMEM;
        }
    }
    return 0;
}

/**
 * MAP_SHARED of a file kept in memory: an object with the file's own pages. Not
 * marked shared: a write must reach the file. 0 or -errno
 */
static int take_file_pages(vm_area_t *a) {
    memobj_t *o = memobj_new(a->end - a->start, 0);
    if(o == NULL)
        return -ENOMEM;
    set_object(a, o, 0);
    for(uint64_t i = 0; i < o->npages; i++) {
        uint64_t phys;
        int r = vfs_mmap_page(a->file, a->off + i * PAGE_SIZE, &phys);
        if(r == -ENXIO)
            break;      // after the end of the file
        if(r < 0)
            return r;
        if(!pmm_ref((void *) phys))
            return -ENOMEM;
        if(memobj_set_page(o, i, phys, 0) < 0) {
            pmm_free((void *) phys);
            return -ENOMEM;
        }
    }
    return 0;
}

static int map_device(vm_area_t *a) {
    uint64_t phys, len = a->end - a->start;
    int wc = 0;
    if(a->obj) {
        phys = a->obj->phys + a->off;
        wc = a->obj->wc;
    } else {
        int r = a->file->vn->fops->mmap(a->file, a->off, len, &phys, &wc);
        if(r < 0)
            return r;
    }
    uint64_t flags = page_flags(a->prot) | PAGE_DEVICE | vmm_cache_flags(wc);
    for(uint64_t i = 0; i < len; i += PAGE_SIZE) {
        if(!vmm_map_phys(a->pdir, a->start + i, (phys & ~PAGE_MASK_LOW) + i, flags)) {
            vmm_unmap_range(a->pdir, a->start, a->start + i);
            return -ENOMEM;
        }
    }
    return 0;
}

/**
 * Gives a new area its object (anonymous private memory: on the first touch) and
 * maps the pages there are already. 0 or -errno (nothing left mapped)
 */
static int populate(vm_area_t *a) {
    if(a->flags & VMA_DEVICE)
        return map_device(a);
    int r = 0;
    if(a->flags & VMA_PAGES) {
        r = take_file_pages(a);
    } else if(a->file) {
        r = read_file(a);
    } else if(a->obj == NULL && !is_private(a)) {
        memobj_t *o = memobj_new(a->end - a->start, 0);
        if(o == NULL)
            return -ENOMEM;
        set_object(a, o, 0);
        return 0;
    }
    return r == 0 && a->obj ? map_object(a) : r;
}

/**
 * Takes [start, end) out of the list of as (splitting areas at the ends) and
 * returns the removed areas. -ENOMEM in *err if the split needs memory
 */
static vm_area_t *take_range(aspace_t *as, uint64_t start, uint64_t end, int *err) {
    vm_area_t *spare[2] = { object_alloc(&vma_cache), object_alloc(&vma_cache) };
    *err = 0;
    if(spare[0] == NULL || spare[1] == NULL) {
        object_free(&vma_cache, spare[0]);
        object_free(&vma_cache, spare[1]);
        *err = -ENOMEM;
        return NULL;
    }
    vm_area_t *removed = NULL, **tail = &removed;
    uint64_t flags = spin_lock_irqsave(&mmap_lock);
    split_at(as, start, end, spare);
    vm_area_t **pp = &as->areas;
    while(*pp) {
        vm_area_t *a = *pp;
        if(a->start >= start && a->end <= end) {
            vma_invalidate(as);
            as->count--;
            *pp = a->next;
            a->next = NULL;
            *tail = a;
            tail = &a->next;
        } else {
            pp = &a->next;
        }
    }
    spin_unlock_irqrestore(&mmap_lock, flags);
    object_free(&vma_cache, spare[0]);
    object_free(&vma_cache, spare[1]);
    return removed;
}

/**
 * Checks a range given by the program: page aligned start, len > 0.
 * *end gets the end rounded up to a page. 0 or -EINVAL
 */
static int check_range(uint64_t addr, uint64_t len, uint64_t *end) {
    if((addr & PAGE_MASK_LOW) || len == 0 || len > USER_SPACE_END)
        return -EINVAL;
    uint64_t e = addr + ((len + PAGE_MASK_LOW) & ~PAGE_MASK_LOW);
    if(e < addr || e > USER_SPACE_END)
        return -EINVAL;
    *end = e;
    return 0;
}

static int do_mmap_unmap(aspace_t *as, uint64_t addr, uint64_t len);

// file or obj (or none of them: anonymous)
static int64_t do_mmap_map(aspace_t *as, uint64_t addr, uint64_t len, int prot, int flags, vfile_t *file,
                           memobj_t *obj, uint64_t off) {
    int type = flags & (MAP_SHARED | MAP_PRIVATE);
    if(len == 0 || len > MMAP_MAX_LEN || (off & PAGE_MASK_LOW) || (prot & ~7) ||
       (flags & ~(MAP_SHARED | MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS | VMA_READONLY | VMA_LOW)) ||
       (type != MAP_SHARED && type != MAP_PRIVATE))
        return -EINVAL;
    len = (len + PAGE_MASK_LOW) & ~PAGE_MASK_LOW;
    if(flags & MAP_FIXED) {
        // mmap: only in the mapping area, the program's image, stack and heap stay
        uint64_t lowest = (flags & VMA_LOW) ? USER_SPACE_START : MMAP_BASE;
        if((addr & PAGE_MASK_LOW) || addr < lowest || addr + len > MMAP_END || addr + len < addr)
            return -EINVAL;
    }

    int area_flags = flags & (MAP_SHARED | MAP_PRIVATE | MAP_ANONYMOUS);
    if(obj) {
        area_flags |= flags & VMA_READONLY;
        if(obj->phys)
            area_flags |= VMA_DEVICE;
    } else if(flags & MAP_ANONYMOUS) {
        file = NULL;
        off = 0;
    } else {
        if(file == NULL)
            return -EBADF;
        if(off + len < off)
            return -EINVAL;
        if(file->vn->fops->mmap) {
            // Device memory: always shared (the screen is the screen)
            area_flags |= VMA_DEVICE;
            if(!(file->mode & VFS_READ) && !(file->mode & VFS_WRITE))
                return -EACCES;
            if((prot & PROT_WRITE) && !(file->mode & VFS_WRITE))
                return -EACCES;
        } else {
            if(file->vn->fops->stream || file->vn->fops->read == NULL)
                return -ENODEV;
            if(type == MAP_SHARED && file->vn->fops->mmap_page)
                area_flags |= VMA_PAGES;
            if(!(file->mode & VFS_READ))
                return -EACCES;
            if(type == MAP_SHARED && (prot & PROT_WRITE) && !(file->mode & VFS_WRITE))
                return -EACCES;
            if(type == MAP_SHARED && file->vn->fops->memobj) {
                // The descriptor of a VMO: the object, like mx_vmo_map
                obj = file->vn->fops->memobj(file);
                if(!(file->mode & VFS_WRITE))
                    area_flags |= VMA_READONLY;
                file = NULL;
            }
        }
    }
    if(as->count >= MMAP_MAX_AREAS)
        return -ENOMEM;

    vm_area_t *a = new_area(as->pdir, 0, 0, prot, area_flags);
    if(a == NULL)
        return -ENOMEM;
    if(flags & MAP_FIXED) {
        // What was there goes away
        int r = do_mmap_unmap(as, addr, len);
        if(r < 0) {
            object_free(&vma_cache, a);
            return r;
        }
    } else {
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        addr = vma_gap(as, addr, len);
        spin_unlock_irqrestore(&mmap_lock, f);
        if(addr == 0) {
            object_free(&vma_cache, a);
            return -ENOMEM;
        }
    }
    a->start = addr;
    a->end = addr + len;
    a->file = file;
    a->off = off;
    // Before its pages are mapped: the object has to find them
    if(obj)
        set_object(a, memobj_get(obj), off);
    // The pages (the list doesn't have the area yet: a fault there is not ours)
    int r = populate(a);
    if(r < 0) {
        a->file = NULL;         // no reference yet
        put_area(a);
        return r;
    }
    vfs_dup(file);
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    vma_insert(as, a);
    spin_unlock_irqrestore(&mmap_lock, f);
    return (int64_t) addr;
}

/**
 * The page tables [start, end) no longer uses go back: taken out under mmap_lock
 * (a page fault of another thread could be filling one), freed once no CPU can
 * walk them any more
 */
static void free_empty_tables(page_dir_t *pdir, uint64_t start, uint64_t end) {
    void *tables[48];
    int n;
    do {
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        n = vmm_take_empty_tables(pdir, start, end, tables, 48);
        spin_unlock_irqrestore(&mmap_lock, f);
        if(n)
            tlb_flush_user(pdir, start, end);
        for(int i = 0; i < n; i++)
            page_table_free(tables[i]);
    } while(n == 48);
}

static int do_mmap_unmap(aspace_t *as, uint64_t addr, uint64_t len) {
    uint64_t end;
    int r = check_range(addr, len, &end);
    if(r < 0)
        return r;
    vm_area_t *list = take_range(as, addr, end, &r);
    if(r < 0)
        return r;
    while(list) {
        vm_area_t *next = list->next;
        write_back(list, as->pdir, list->start, list->end);
        vmm_unmap_range(as->pdir, list->start, list->end);
        free_empty_tables(as->pdir, list->start, list->end);
        put_area(list);
        list = next;
    }
    return 0;
}

/**
 * The whole range must be mapped: 0, or -ENOMEM if there is a hole
 */
static int covered(aspace_t *as, uint64_t start, uint64_t end) {
    uint64_t at = start;
    for(vm_area_t *a = as->areas; a && at < end; a = a->next) {
        if(a->end <= at)
            continue;
        if(a->start > at)
            return -ENOMEM;
        at = a->end;
    }
    return at >= end ? 0 : -ENOMEM;
}

static int do_mmap_protect(aspace_t *as, uint64_t addr, uint64_t len, int prot) {
    uint64_t end;
    int r = check_range(addr, len, &end);
    if(r < 0)
        return r;
    if(prot & ~7)
        return -EINVAL;
    if((r = covered(as, addr, end)) < 0)
        return r;
    // A shared file or a device opened read only can't become writable
    for(vm_area_t *a = as->areas; a && a->start < end; a = a->next) {
        if(a->end <= addr)
            continue;
        if((prot & PROT_WRITE) && (a->flags & VMA_READONLY))
            return -EACCES;
        if(a->file && (prot & PROT_WRITE) && ((a->flags & MAP_SHARED) || (a->flags & VMA_DEVICE)) &&
           !(a->file->mode & VFS_WRITE))
            return -EACCES;
    }
    vm_area_t *spare[2] = { object_alloc(&vma_cache), object_alloc(&vma_cache) };
    if(spare[0] == NULL || spare[1] == NULL) {
        object_free(&vma_cache, spare[0]);
        object_free(&vma_cache, spare[1]);
        return -ENOMEM;
    }
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    if(as->count + 2 > MMAP_MAX_AREAS) {
        spin_unlock_irqrestore(&mmap_lock, f);
        object_free(&vma_cache, spare[0]);
        object_free(&vma_cache, spare[1]);
        return -ENOMEM;
    }
    split_at(as, addr, end, spare);
    for(vm_area_t *a = as->areas; a && a->start < end; a = a->next)
        if(a->start >= addr)
            a->prot = prot;
    spin_unlock_irqrestore(&mmap_lock, f);
    object_free(&vma_cache, spare[0]);
    object_free(&vma_cache, spare[1]);
    vmm_protect_range(as->pdir, addr, end, prot);
    return 0;
}

static int do_mmap_sync(aspace_t *as, uint64_t addr, uint64_t len) {
    uint64_t end;
    int r = check_range(addr, len, &end);
    if(r < 0)
        return r;
    if((r = covered(as, addr, end)) < 0)
        return r;
    int err = 0;
    for(vm_area_t *a = as->areas; a && a->start < end; a = a->next) {
        if(a->end <= addr)
            continue;
        uint64_t from = a->start > addr ? a->start : addr;
        uint64_t to = a->end < end ? a->end : end;
        int e = write_back(a, as->pdir, from, to);
        if(e == 0 && a->file && (a->flags & MAP_SHARED))
            e = vfs_fsync(a->file);
        if(e < 0)
            err = e;
    }
    return err;
}

/**
 * The area of an access to page the program may make, with mmap_lock held (*flags),
 * and its object if it is private; NULL (not held): none
 */
static vm_area_t *fault_area(aspace_t *as, uint64_t page, int write, uint64_t *flags) {
    memobj_t *spare = NULL;
    vm_area_t *a;
    for(;;) {
        *flags = spin_lock_irqsave(&mmap_lock);
        a = vma_find(as, page);
        if(a == NULL || !(a->prot & (PROT_READ | PROT_WRITE | PROT_EXEC)) || (write && !(a->prot & PROT_WRITE)))
            a = NULL;
        if(a == NULL || a->obj || !is_private(a))
            break;
        // The first touch of anonymous memory: its object, made without the lock
        uint64_t size = a->end - a->start;
        if(spare && spare->size == size) {
            a->obj = spare;
            a->obj_off = 0;
            link_area(a);
            return a;
        }
        spin_unlock_irqrestore(&mmap_lock, *flags);
        memobj_put(spare);
        if((spare = memobj_new(size, 0)) == NULL)
            return NULL;
    }
    if(a && spare == NULL)
        return a;
    spin_unlock_irqrestore(&mmap_lock, *flags);
    memobj_put(spare);          // another thread was faster
    return a ? fault_area(as, page, write, flags) : NULL;
}

/**
 * Maps the page phys of an object at v. If it is there already it only gets
 * writable: the dirty bit stays (write_back). 0 without memory for a page table
 */
static int map_page(page_dir_t *pdir, uint64_t v, uint64_t phys, uint64_t flags) {
    uint64_t *pte = vmm_pte(pdir, v);
    if(pte == NULL || !(*pte & PAGE_PRESENT) || (*pte & PAGE_FRAME_MASK) != phys)
        return vmm_map_phys(pdir, v, phys, flags);
    __atomic_fetch_or(pte, flags & PAGE_RW, __ATOMIC_ACQ_REL);
    return 1;
}

// Pages one fault maps if the object has them: after fork the child's page tables
// are empty, and the parent's pages stay read only when the child is gone
#define FAULT_AROUND    16

int mmap_fault(page_dir_t *pdir, uint64_t addr, int write) {
    process_t *p = get_cur_proc();
    aspace_t *as = p ? p->as : NULL;
    if(as == NULL || as->pdir != pdir)
        return 0;
    uint64_t page = addr & ~PAGE_MASK_LOW, f, phys;
    vm_area_t *a = fault_area(as, page, write, &f);
    if(a == NULL)
        return 0;
    int ok = 0;
    uint64_t had = 0;
    // (a file in memory gives no pages after its end)
    if(!(a->flags & VMA_DEVICE) &&
       (memobj_lookup(a->obj, page_index(a, page), &had) >= 0 || !(a->flags & VMA_PAGES))) {
        uint64_t flags = page_flags(a->prot), ro = flags & ~(uint64_t) PAGE_RW;
        int r = memobj_page(a->obj, page_index(a, page), write, &phys);
        if(r >= 0)
            ok = map_page(pdir, page, phys, r ? flags : ro);
        // Not when memory is new or copied: its neighbours will be too
        int around = ok && had == phys;
        uint64_t v = page & ~((uint64_t) FAULT_AROUND * PAGE_SIZE - 1), end = v + FAULT_AROUND * PAGE_SIZE;
        // In one page table, which is there now
        uint64_t *pte = around ? vmm_pte(pdir, v) : NULL;
        for(; pte && v < end; v += PAGE_SIZE, pte++) {
            if(v < a->start || v >= a->end || (*pte & (PAGE_PRESENT | PAGE_RW)) == (PAGE_PRESENT | PAGE_RW))
                continue;
            r = memobj_lookup(a->obj, page_index(a, v), &phys);
            if(r >= 0)
                map_page(pdir, v, phys, r ? flags : ro);
        }
    }
    spin_unlock_irqrestore(&mmap_lock, f);
    return ok;
}

static uint64_t page_up(uint64_t addr) {
    return (addr + PAGE_MASK_LOW) & ~PAGE_MASK_LOW;
}

// Where the last heap area ends, if brk moved it only
static uint64_t heap_end(aspace_t *as) {
    return page_up(as->mem.heap_limit);
}

/**
 * The memory of area a of parent for its copy n. 0 or -errno
 */
static int fork_memory(aspace_t *parent, vm_area_t *a, vm_area_t *n) {
    if(a->flags & VMA_DEVICE) {
        // The same pages with the same rights
        for(uint64_t v = a->start; v < a->end; v += PAGE_SIZE) {
            uint64_t *pte = vmm_pte(a->pdir, v);
            if(pte && (*pte & PAGE_PRESENT) &&
               !vmm_map_phys(n->pdir, v, *pte & PAGE_FRAME_MASK, *pte & ~PAGE_FRAME_MASK))
                return -ENOMEM;
        }
    }
    // Threads of the parent may touch an area without an object now: the child has
    // it empty then, as at the start of the fork
    memobj_t *obj = a->obj;
    if(obj == NULL)
        return 0;
    if(!is_private(a)) {
        set_object(n, memobj_get(obj), a->obj_off);
        return 0;
    }
    // The heap keeps the room its object has to grow
    uint64_t size = a->end - a->start;
    if((a->flags & VMA_HEAP) && a->end == heap_end(parent))
        size = obj->size - a->obj_off;
    int r = memobj_clone(obj, a->obj_off / PAGE_SIZE, size, &obj);
    if(r == 0)
        set_object(n, obj, 0);
    return r;
}

aspace_t *aspace_clone(aspace_t *parent) {
    aspace_t *as = aspace_new();
    if(as == NULL)
        return NULL;
    // The threads of the parent may touch their memory meanwhile, but not change
    // what is mapped
    mutex_lock(&parent->lock);
    as->mem = parent->mem;
    as->start = parent->start;
    if(as->start)
        __atomic_add_fetch(&as->start->refs, 1, __ATOMIC_RELAXED);
    vm_area_t **tail = &as->areas;
    int r = 0;
    for(vm_area_t *a = parent->areas; a && r == 0; a = a->next) {
        vm_area_t *n = new_area(as->pdir, a->start, a->end, a->prot, a->flags);
        r = -ENOMEM;
        if(n) {
            n->off = a->off;
            n->file = a->file;
            vfs_dup(n->file);
            *tail = n;
            tail = &n->next;
            as->count++;
            r = fork_memory(parent, a, n);
        }
    }
    mutex_unlock(&parent->lock);
    if(r < 0) {
        aspace_put(as);
        return NULL;
    }
    return as;
}

int mmap_add(aspace_t *as, uint64_t start, uint64_t end, int prot, int flags, memobj_t *obj, uint64_t obj_off) {
    vm_area_t *a = new_area(as->pdir, start, end, prot, flags | MAP_PRIVATE | MAP_ANONYMOUS);
    if(a == NULL)
        return -ENOMEM;
    set_object(a, memobj_get(obj), obj_off);
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    vma_insert(as, a);
    spin_unlock_irqrestore(&mmap_lock, f);
    return map_object(a);
}

// An object for new heap memory has room for at least so much, and for as much as
// the heap has already: a heap that grows in small steps stays a few areas
#define HEAP_ROOM   (MEMOBJ_SMALL * PAGE_SIZE)

int mmap_move_brk(aspace_t *as, uint64_t end) {
    uint64_t old = heap_end(as);
    end = page_up(end);
    if(end < old)
        return do_mmap_unmap(as, end, old - end);
    if(end == old)
        return 0;
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    vm_area_t *a = vma_find(as, old - 1);
    int fits = a && (a->flags & VMA_HEAP) && a->prot == (PROT_READ | PROT_WRITE) &&
               a->obj_off + (end - a->start) <= a->obj->size;
    if(fits)
        a->end = end;
    int full = as->count >= MMAP_MAX_AREAS;
    spin_unlock_irqrestore(&mmap_lock, f);
    if(fits)
        return 0;
    uint64_t room = end - old;
    if(room < old - as->mem.heap)
        room = old - as->mem.heap;
    if(room < HEAP_ROOM)
        room = HEAP_ROOM;
    memobj_t *obj = full ? NULL : memobj_new(room, 0);
    a = obj ? new_area(as->pdir, old, end, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | VMA_HEAP) : NULL;
    if(a == NULL) {
        memobj_put(obj);
        return -ENOMEM;
    }
    set_object(a, obj, 0);
    f = spin_lock_irqsave(&mmap_lock);
    vma_insert(as, a);
    spin_unlock_irqrestore(&mmap_lock, f);
    return 0;
}

void aspace_clear(aspace_t *as) {
    mutex_lock(&as->lock);
    as->dead = 1;
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    vm_area_t *list = as->areas;
    as->areas = NULL;
    as->count = 0;
    vma_invalidate(as);
    spin_unlock_irqrestore(&mmap_lock, f);
    // Page tables no CPU uses stay as they are, with addresses of freed pages:
    // nothing runs on them again
    int active = as->pdir == vmm_current();
    while(list) {
        vm_area_t *next = list->next;
        write_back(list, as->pdir, list->start, list->end);
        if(active)
            vmm_unmap_range(as->pdir, list->start, list->end);
        put_area(list);
        list = next;
    }
    mutex_unlock(&as->lock);
}

void mmap_list(aspace_t *as, info_buf_t *b) {
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    for(vm_area_t *a = as->areas; a; a = a->next) {
        mx_map_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        r->start = a->start;
        r->end = a->end;
        r->offset = a->off;
        r->prot = (uint32_t) a->prot;
        r->flags = ((a->flags & MAP_SHARED) ? MX_MAP_SHARED : 0) | ((a->flags & VMA_DEVICE) ? MX_MAP_DEVICE : 0);
        const char *kind = "";
        if(a->file) {
            kind = a->file->vn->mnt->fsname;
            r->ino = a->file->vn->ino;
            if(a->file->path)
                strlcpy(r->path, a->file->path, sizeof(r->path));
        } else if(a->flags & (VMA_IMAGE | VMA_HEAP | VMA_STACK)) {
            int linker = as->mem.interp_base && a->start >= as->mem.interp_base;
            kind = (a->flags & VMA_IMAGE) ? (linker ? "linker" : "image") : (a->flags & VMA_HEAP) ? "heap" : "stack";
        } else if(a->obj && !(a->flags & MAP_ANONYMOUS)) {
            kind = "vmo";
            r->ino = a->obj->id;
        }
        strlcpy(r->fs, kind, sizeof(r->fs));
    }
    spin_unlock_irqrestore(&mmap_lock, f);
}

int mmap_shared_at(aspace_t *as, uint64_t addr, memobj_t **obj, uint64_t *off) {
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    vm_area_t *a = vma_find(as, addr);
    int found = a && a->obj && !is_private(a) && !(a->flags & VMA_DEVICE);
    if(found) {
        *obj = a->file ? NULL : a->obj;
        *off = a->obj_off + (addr - a->start);
    }
    spin_unlock_irqrestore(&mmap_lock, f);
    return found;
}

/*
 * Pages present in the areas: what a program has in memory. Device pages (/dev/fb)
 * are not memory of the process. Page tables can't go away meanwhile: they are
 * taken from the address space under mmap_lock
 */
void mmap_usage(aspace_t *as, mmap_usage_t *out) {
    memset(out, 0, sizeof(*out));
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    for(vm_area_t *a = as->areas; a; a = a->next) {
        if(a->flags & VMA_DEVICE)
            continue;
        uint64_t addr = a->start, pages = 0;
        while(addr < a->end) {
            uint64_t *pte = vmm_pte(as->pdir, addr);
            if(pte == NULL) {   // no page table: skip its 2 MB
                addr = (addr + 0x200000) & ~(uint64_t) 0x1FFFFF;
                continue;
            }
            if(*pte & PAGE_PRESENT)
                pages++;
            addr += PAGE_SIZE;
        }
        uint64_t *kb = (a->flags & VMA_IMAGE) ? &out->image_kb : (a->flags & VMA_HEAP) ? &out->heap_kb :
                       (a->flags & VMA_STACK) ? &out->stack_kb : &out->mapped_kb;
        *kb += pages * (PAGE_SIZE / 1024);
    }
    spin_unlock_irqrestore(&mmap_lock, f);
}

/*
 * The threads of a process share its mappings, and other processes may change
 * them too: one mmap, munmap, mprotect or msync at a time per address space
 * (they may sleep: file reads and writes), so an address being unmapped is not
 * handed out again before its pages are gone. Page faults only take mmap_lock
 * (the list)
 */
static int begin_change(aspace_t *as) {
    if(as == NULL)
        return -EPERM;          // a kernel process
    mutex_lock(&as->lock);
    if(!as->dead)
        return 0;
    mutex_unlock(&as->lock);
    return -EBADFD;
}

int64_t mmap_map(aspace_t *as, uint64_t addr, uint64_t len, int prot, int flags, vfile_t *file, uint64_t off) {
    if(flags & (VMA_READONLY | VMA_LOW))
        return -EINVAL;
    int64_t r = begin_change(as);
    if(r < 0)
        return r;
    r = do_mmap_map(as, addr, len, prot, flags, file, NULL, off);
    mutex_unlock(&as->lock);
    return r;
}

int64_t mmap_map_object(aspace_t *as, uint64_t addr, uint64_t len, int prot, int flags, memobj_t *obj, uint64_t off) {
    int64_t r = begin_change(as);
    if(r < 0)
        return r;
    r = do_mmap_map(as, addr, len, prot, MAP_SHARED | flags, NULL, obj, off);
    mutex_unlock(&as->lock);
    return r;
}

int mmap_unmap(aspace_t *as, uint64_t addr, uint64_t len) {
    int r = begin_change(as);
    if(r < 0)
        return r;
    r = do_mmap_unmap(as, addr, len);
    mutex_unlock(&as->lock);
    return r;
}

int64_t mmap_remap_in_place(aspace_t *as, uint64_t addr, uint64_t old_len, uint64_t new_len) {
    uint64_t old_end, new_end;
    int r = check_range(addr, old_len, &old_end);
    if(r < 0)
        return r;
    r = check_range(addr, new_len, &new_end);
    if(r < 0)
        return r;
    r = begin_change(as);
    if(r < 0)
        return r;
    int64_t result = (int64_t) addr;
    /* Linux distinguishes invalid old mappings (EFAULT) from failure to
     * expand a valid mapping (ENOMEM). musl uses this distinction to find
     * the initial stack boundary; treating holes as ENOMEM loops forever. */
    if(covered(as, addr, old_end) < 0)
        result = -EFAULT;
    else if(new_end > old_end)
        result = -ENOMEM;
    else if(new_end < old_end) {
        r = do_mmap_unmap(as, new_end, old_end - new_end);
        if(r < 0)
            result = r;
    }
    mutex_unlock(&as->lock);
    return result;
}

int mmap_protect(aspace_t *as, uint64_t addr, uint64_t len, int prot) {
    int r = begin_change(as);
    if(r < 0)
        return r;
    r = do_mmap_protect(as, addr, len, prot);
    mutex_unlock(&as->lock);
    return r;
}

int mmap_sync(aspace_t *as, uint64_t addr, uint64_t len) {
    int r = begin_change(as);
    if(r < 0)
        return r;
    r = do_mmap_sync(as, addr, len);
    mutex_unlock(&as->lock);
    return r;
}
