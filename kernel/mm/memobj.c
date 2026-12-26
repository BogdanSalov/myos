/*
 * Memory objects: see mm/memobj.h
 */

#include <mm/memobj.h>
#include <mm/mm.h>
#include <mm/kheap.h>
#include <mm/arch_memory.h>
#include <shared/string.h>
#include <shared/errno.h>

#define MEMOBJ_COW      1ULL    // of an entry: other objects have the page too

spinlock_t mmap_lock = SPINLOCK_INIT("mmap");
static uint64_t next_id = 1;

memobj_t *memobj_new(uint64_t size, int flags) {
    uint64_t npages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    // Most private areas are small: one allocation, not a page for the table
    uint64_t bytes = sizeof(memobj_t) + (npages <= MEMOBJ_SMALL ? npages * sizeof(uint64_t) : 0);
    memobj_t *o = kmalloc(bytes);
    if(o == NULL)
        return NULL;
    memset(o, 0, bytes);
    static const mutex_t io_init = MUTEX_INIT;
    o->io = io_init;
    o->refs = 1;
    o->flags = flags;
    o->id = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
    o->size = size;
    o->npages = npages;
    uint64_t n = (npages + MEMOBJ_CHUNK - 1) / MEMOBJ_CHUNK;
    if(npages && npages <= MEMOBJ_SMALL) {
        o->small = o->entries;
        o->chunks = &o->small;
    } else if(n) {
        o->chunks = kmalloc(n * sizeof(uint64_t *));
        if(o->chunks == NULL) {
            kfree(o);
            return NULL;
        }
        memset(o->chunks, 0, n * sizeof(uint64_t *));
    }
    return o;
}

memobj_t *memobj_get(memobj_t *o) {
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    return o;
}

void memobj_put(memobj_t *o) {
    if(o == NULL || __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL))
        return;
    // Every area had a reference: nothing maps the pages any more
    void *batch[PMM_BATCH];
    unsigned n = 0;
    for(uint64_t c = 0; o->chunks && c * MEMOBJ_CHUNK < o->npages; c++) {
        uint64_t *chunk = o->chunks[c];
        for(uint64_t i = 0; chunk && i < MEMOBJ_CHUNK && c * MEMOBJ_CHUNK + i < o->npages; i++) {
            if(chunk[i] == 0)
                continue;
            batch[n++] = (void *) (chunk[i] & ~MEMOBJ_COW);
            if(n == PMM_BATCH) {
                pmm_free_batch(batch, n);
                n = 0;
            }
        }
        if(chunk != o->entries)
            page_table_free(chunk);
    }
    pmm_free_batch(batch, n);
    if(o->release)
        o->release(o->ctx);
    if(o->chunks != &o->small)
        kfree(o->chunks);
    kfree(o);
}

// The entry of page index, NULL if its table is missing (and can't be made)
static uint64_t *entry_of(memobj_t *o, uint64_t index, int make) {
    if(index >= o->npages || o->chunks == NULL)     // the end, device memory
        return NULL;
    uint64_t **chunk = &o->chunks[index / MEMOBJ_CHUNK];
    if(*chunk == NULL && make)
        *chunk = page_table_malloc();
    return *chunk ? &(*chunk)[index % MEMOBJ_CHUNK] : NULL;
}

static void *new_frame(memobj_t *o) {
    if((o->flags & MEMOBJ_RESERVE) && get_max_blocks() - get_used_blocks() < MEMOBJ_KEEP)
        return NULL;
    return pmm_malloc();
}

int memobj_lookup(memobj_t *o, uint64_t index, uint64_t *phys) {
    uint64_t *e = entry_of(o, index, 0);
    if(e == NULL || *e == 0)
        return -ENOENT;
    *phys = *e & ~MEMOBJ_COW;
    if((*e & MEMOBJ_COW) && !pmm_shared((void *) *phys))
        *e = *phys;             // the last owner
    return !(*e & MEMOBJ_COW);
}

int memobj_page(memobj_t *o, uint64_t index, int write, uint64_t *phys) {
    if(index >= o->npages || o->phys)
        return -EINVAL;
    uint64_t *e = entry_of(o, index, 1);
    if(e == NULL)
        return -ENOMEM;
    if(*e == 0) {
        void *frame = new_frame(o);
        if(frame == NULL)
            return -ENOMEM;
        arch_clear_page(PHYS_TO_VIRT(frame));
        *e = (uint64_t) frame;
        o->used++;
    } else if((*e & MEMOBJ_COW) && write) {
        void *old = (void *) (*e & ~MEMOBJ_COW);
        // The last owner keeps the page
        if(pmm_shared(old)) {
            void *copy = new_frame(o);
            if(copy == NULL)
                return -ENOMEM;
            arch_copy_page(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(old));
            *e = (uint64_t) copy;
            memobj_unmap_page(o, index);
            pmm_free(old);
        } else {
            *e = (uint64_t) old;
        }
    }
    *phys = *e & ~MEMOBJ_COW;
    return !(*e & MEMOBJ_COW);
}

int memobj_set_page(memobj_t *o, uint64_t index, uint64_t phys, int shared) {
    uint64_t *e = entry_of(o, index, 1);
    if(e == NULL)
        return -ENOMEM;
    *e = shared ? phys | MEMOBJ_COW : phys;
    o->used++;
    return 0;
}

void memobj_discard(memobj_t *o, uint64_t first, uint64_t n) {
    uint64_t end = first + n < o->npages ? first + n : o->npages;
    void *batch[PMM_BATCH];
    while(first < end) {
        unsigned nb = 0;
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        while(first < end && nb < PMM_BATCH) {
            uint64_t *e = entry_of(o, first, 0);
            if(e == NULL) {     // no table: nothing up to the next one
                first = (first / MEMOBJ_CHUNK + 1) * MEMOBJ_CHUNK;
                continue;
            }
            if(*e) {
                batch[nb++] = (void *) (*e & ~MEMOBJ_COW);
                *e = 0;
                o->used--;
            }
            first++;
        }
        spin_unlock_irqrestore(&mmap_lock, f);
        pmm_free_batch(batch, nb);
    }
}

// memobj_page for writing: the page's address, 0 without memory. With io held it
// stays the object's own page after the lock is let go
static uint64_t own_page(memobj_t *o, uint64_t index) {
    uint64_t phys;
    uint64_t f = spin_lock_irqsave(&mmap_lock);
    int r = memobj_page(o, index, 1, &phys);
    spin_unlock_irqrestore(&mmap_lock, f);
    return r < 0 ? 0 : phys;
}

int memobj_commit(memobj_t *o, uint64_t size) {
    for(uint64_t i = 0; i * PAGE_SIZE < size && i < o->npages; i++) {
        uint64_t phys;
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        int r = memobj_page(o, i, 0, &phys);
        spin_unlock_irqrestore(&mmap_lock, f);
        if(r < 0)
            return r;
    }
    return 0;
}

// Bytes of the piece at pos: up to the end of its page, at most left
static uint64_t piece(uint64_t pos, uint64_t left) {
    uint64_t k = PAGE_SIZE - pos % PAGE_SIZE;
    return k < left ? k : left;
}

uint64_t memobj_write(memobj_t *o, const void *buf, uint64_t off, uint64_t n) {
    uint64_t done = 0;
    mutex_lock(&o->io);
    while(done < n) {
        uint64_t pos = off + done, k = piece(pos, n - done);
        uint64_t phys = own_page(o, pos / PAGE_SIZE);
        if(phys == 0)
            break;
        memcpy((uint8_t *) PHYS_TO_VIRT(phys) + pos % PAGE_SIZE, (const uint8_t *) buf + done, k);
        done += k;
    }
    mutex_unlock(&o->io);
    return done;
}

uint64_t memobj_read(memobj_t *o, void *buf, uint64_t off, uint64_t n) {
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done, k = piece(pos, n - done);
        uint8_t *to = (uint8_t *) buf + done;
        // A reference of ours: a write through a mapping may replace the page
        // of a cloned object while we copy
        uint64_t phys;
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        int found = memobj_lookup(o, pos / PAGE_SIZE, &phys) >= 0;
        int held = found && pmm_ref((void *) phys);
        spin_unlock_irqrestore(&mmap_lock, f);
        if(!found) {
            memset(to, 0, k);       // never written
        } else if(held) {
            memcpy(to, (uint8_t *) PHYS_TO_VIRT(phys) + pos % PAGE_SIZE, k);
            pmm_free((void *) phys);
        } else {
            // Too many owners for one more: a page of its own can't go away
            mutex_lock(&o->io);
            phys = own_page(o, pos / PAGE_SIZE);
            if(phys)
                memcpy(to, (uint8_t *) PHYS_TO_VIRT(phys) + pos % PAGE_SIZE, k);
            mutex_unlock(&o->io);
            if(phys == 0)
                break;
        }
        done += k;
    }
    return done;
}

/*
 * The pages [first, first + n) of o, all in one of its tables, into c from page
 * at on. 0 or -ENOMEM
 */
static int share_pages(memobj_t *o, memobj_t *c, uint64_t first, uint64_t at, uint64_t n) {
    uint64_t *from = entry_of(o, first, 0);
    if(from == NULL)
        return 0;
    int writable = 0, r = 0;
    for(uint64_t i = 0; i < n && r == 0; i++) {
        if(from[i] == 0)
            continue;
        void *frame = (void *) (from[i] & ~MEMOBJ_COW);
        uint64_t *to = entry_of(c, at + i, 1);
        if(to == NULL) {
            r = -ENOMEM;
        } else if(pmm_ref(frame)) {
            writable |= !(from[i] & MEMOBJ_COW);
            from[i] |= MEMOBJ_COW;
            *to = from[i];
            c->used++;
        } else {
            // It has as many owners as can be counted: a copy now
            void *copy = new_frame(c);
            if(copy == NULL) {
                r = -ENOMEM;
            } else {
                arch_copy_page(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(frame));
                *to = (uint64_t) copy;
                c->used++;
            }
        }
    }
    if(writable)
        memobj_write_protect(o, first, n);
    return r;
}

int memobj_clone(memobj_t *o, uint64_t first, uint64_t size, memobj_t **out) {
    if(o->phys || (o->flags & MEMOBJ_FIXED))
        return -EINVAL;
    memobj_t *c = memobj_new(size, o->flags);
    if(c == NULL)
        return -ENOMEM;
    int r = 0;
    mutex_lock(&o->io);
    if(o->pins)
        r = -EBUSY;
    // A table at a time: the lock is not held for long
    for(uint64_t i = 0; i < c->npages && r == 0; ) {
        uint64_t n = MEMOBJ_CHUNK - (first + i) % MEMOBJ_CHUNK;
        if(n > c->npages - i)
            n = c->npages - i;
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        r = share_pages(o, c, first + i, i, n);
        spin_unlock_irqrestore(&mmap_lock, f);
        i += n;
    }
    mutex_unlock(&o->io);
    if(r < 0) {
        memobj_put(c);
        return r;
    }
    *out = c;
    return 0;
}

void memobj_pin(memobj_t *o) {
    mutex_lock(&o->io);
    o->pins++;
    mutex_unlock(&o->io);
}

void memobj_unpin(memobj_t *o) {
    mutex_lock(&o->io);
    o->pins--;
    mutex_unlock(&o->io);
}

uint64_t memobj_pinned_page(memobj_t *o, uint64_t index) {
    return own_page(o, index);
}
