/*
 * Page cache: the contents of files in memory (kernel/include/mm/pagecache.h)
 *
 * A file of a filesystem with FS_PAGE_CACHE (FAT, ext4) has an entry with one slot per
 * page; a slot holds a physical page with the file's bytes and one pmm reference of the
 * cache. read copies from these pages, a private mapping and the ELF loader map them:
 * libc.so is in memory once for all programs.
 *
 * Reading. A page that is there is copied without the lock of the mount: a program that
 * reads what is in memory doesn't wait for the disk work of others. A missing one is
 * looked up on the disk under that lock (file_ops.map) and read without it, so a fast disk
 * gets the requests of many programs at a time; with more pages after it when the file is
 * read in order (up to RA_MAX), straight into the pages that the cache keeps. vn->changes
 * tells whether the file changed meanwhile: then it is read again under the lock.
 *
 * Writing. A write goes to the filesystem first and then changes the cached pages, so
 * they always say what a read of the filesystem would. A page that somebody else holds
 * (a mapping, a read that is copying it) is replaced by a new one and not changed: a
 * private mapping stays the snapshot it was. The bytes of a cached page after the end of
 * the file are zeros.
 *
 * Locking: pc_lock (a spinlock) protects the index and vn->changes. The mount lock is held
 * by whoever changes a file and its pages; without it they are looked up, taken out, and
 * put in only if the file didn't change since they were read (vn->changes; for the ELF
 * loader, which has read the file before, the generation of the entry). The size in an
 * entry changes after its pages, so whoever reads without the mount lock sees new bytes
 * or the old end, never a gap. Order: mount lock -> pc_lock -> pmm.
 *
 * Size: at most 1/PC_SHARE of the memory; above it, and when the pmm has no free page,
 * pages that only the cache holds go. Pages in use by programs are never taken.
 */

#include <mm/pagecache.h>
#include <mm/memory.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <fs/vfs.h>
#include <drivers/block.h>
#include <proc/mutex.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>

#include "page_index.h"

#define PC_SHARE    4
#define RA_MIN      8                       // pages read at once: at first
#define RA_MAX      64                      // and at most
#define SECTOR      512
#define TAKE_MAX    16                      // pages copied without looking again

static spinlock_t pc_lock = SPINLOCK_INIT("page cache");

static int pagecache_key(vnode_t *vn, pc_key_t *key) {
    key->mnt = NULL;
    key->ino = 0;
    key->gen = 0;
    if(vn == NULL || vn->type != FS_FILE || vn->ino == 0 || vn->mnt == NULL ||
       !(vn->mnt->type->flags & FS_PAGE_CACHE) || vn->fops == NULL || vn->fops->read == NULL ||
       vn->fops->stream || vn->fops->mmap)
        return 0;
    key->mnt = vn->mnt;
    key->ino = vn->ino;
    return 1;
}

static uint64_t pc_limit(void) {
    return get_max_blocks() / PC_SHARE;
}

// For the pmm, which may be called with any spinlock held, also pc_lock
static unsigned reclaim(void) {
    uint64_t flags;
    if(!spin_trylock_irqsave(&pc_lock, &flags))
        return 0;
    // Pages used lately only lose their mark in the first round
    unsigned n = 0;
    for(int i = 0; i < 64 && n == 0 && pagecache_pages(); i++)
        n = pc_shrink(0);
    spin_unlock_irqrestore(&pc_lock, flags);
    return n;
}

void pagecache_init(void) {
    pmm_set_reclaim(reclaim);
}

// A page less than the limit, if there are pages that can go (pc_lock held)
static int make_room(void) {
    uint64_t limit = pc_limit();
    if(pagecache_pages() >= limit)
        pc_shrink(limit);
    return pagecache_pages() < limit;
}

/* ------------------------------------------------------------------------- */
/* Reading                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * The cached pages of the file from index on, at most max, one reference of each for
 * the caller. *size: of the file; without an entry 0 pages and *size stays
 */
static unsigned take(pc_key_t *key, uint64_t index, void **pages, unsigned max, uint64_t *size) {
    unsigned n = 0;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = pc_lookup(key);
    if(f) {
        *size = f->size;
        uint64_t end = (f->size + PAGE_SIZE - 1) / PAGE_SIZE;
        if(index < end)
            n = pc_take(f, index, pages, end - index < max ? end - index : max);
    }
    spin_unlock_irqrestore(&pc_lock, flags);
    return n;
}

// How many pages to read at index, where want are asked for (the mount lock is held)
static uint64_t window(vfile_t *f, uint64_t index, uint64_t want) {
    if(index == f->ra_next)
        f->ra_pages = f->ra_pages < RA_MIN ? RA_MIN : f->ra_pages < RA_MAX ? f->ra_pages * 2 : RA_MAX;
    else
        f->ra_pages = 0;
    if(want < f->ra_pages)
        want = f->ra_pages;
    return want < RA_MAX ? want : RA_MAX;
}

/**
 * Reads what is in one piece on the disk of the n pages at off (bytes of the file) without
 * the lock of the mount, so that others can read and write at the same time. The lock is
 * held at the start; afterwards it isn't, *changes tells whether the file is still the
 * same, and the result is how many bytes were read. If it wasn't possible or the file
 * changed meanwhile (the blocks may belong to another one now): 0, and the lock is held
 */
static uint64_t read_unlocked(vfile_t *f, uint8_t *to, uint64_t off, uint64_t n, uint64_t bytes,
                              uint32_t *changes) {
    vnode_t *vn = f->vn;
    struct device *dev = NULL;
    uint64_t sector = 0;
    int64_t have = vn->fops->map ? vn->fops->map(f, off, n * PAGE_SIZE, &dev, &sector) : 0;
    if(have < (int64_t) bytes)
        have &= ~(int64_t) (PAGE_SIZE - 1);
    else
        have = bytes;
    if(have <= 0)
        return 0;
    *changes = vn->changes;
    mutex_unlock(vn->mnt->lock);
    if(block_read_direct(dev, sector, (have + SECTOR - 1) / SECTOR, to) == 0 &&
       __atomic_load_n(&vn->changes, __ATOMIC_ACQUIRE) == *changes)
        return have;
    mutex_lock(vn->mnt->lock);
    return 0;
}

/**
 * Reads the missing pages from index on (*locked: the mount lock is held). Gives the caller a
 * reference of up to max of them, like take. 0 at the end of the file, or -errno
 */
static int fill(vfile_t *f, pc_key_t *key, uint64_t index, uint64_t want, void **pages, unsigned max,
                uint64_t *size, int *locked) {
    *size = vfs_fsize(f);
    uint64_t end = (*size + PAGE_SIZE - 1) / PAGE_SIZE, n;
    if(index >= end)
        return 0;
    // Another program may have read it while this one waited for the lock
    uint64_t seen = 0;
    if((n = take(key, index, pages, max, &seen)) > 0 && seen == *size)
        return (int) n;
    pmm_free_batch(pages, n);

    want = window(f, index, want);
    if(want > end - index)
        want = end - index;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *e = pc_lookup(key);
    for(n = 1; n < want && !(e && pc_get(e, index + n)); n++) {}
    spin_unlock_irqrestore(&pc_lock, flags);

    void *phys;
    while((phys = n > 1 ? pmm_malloc_contiguous_below(n, HHDM_SIZE - 1) : pmm_malloc()) == NULL && n > 1)
        n /= 2;
    if(phys == NULL)
        return -ENOMEM;
    uint64_t off = index * PAGE_SIZE, bytes = n * PAGE_SIZE, done;
    if(bytes > *size - off)
        bytes = *size - off;
    uint8_t *to = PHYS_TO_VIRT(phys);
    int64_t r = 0;
    uint32_t changes = 0;
    done = read_unlocked(f, to, off, n, bytes, &changes);
    *locked = done == 0;
    // (asks for the whole pages: the filesystem can use the room after the end)
    while(*locked && done < bytes && (r = f->vn->fops->read(f, to + done, off + done, n * PAGE_SIZE - done)) > 0)
        done += r;
    if(done == 0 && r < 0 && n > 1) {
        // Perhaps only a page that nobody asked for yet can't be read
        pmm_free_range((uint8_t *) phys + PAGE_SIZE, n - 1);
        n = 1;
        bytes = bytes < PAGE_SIZE ? bytes : PAGE_SIZE;
        while(done < bytes && (r = f->vn->fops->read(f, to + done, off + done, PAGE_SIZE - done)) > 0)
            done += r;
    }
    uint64_t got = done == bytes ? n : done / PAGE_SIZE;    // whole pages only
    if(got < n)
        pmm_free_range((uint8_t *) phys + got * PAGE_SIZE, n - got);
    if(got == 0)
        return r < 0 ? (int) r : -EIO;
    if(done == bytes)
        memset(to + bytes, 0, n * PAGE_SIZE - bytes);
    f->ra_next = index + got;

    flags = spin_lock_irqsave(&pc_lock);
    // (without the mount lock: what a change since then made of the file isn't here)
    for(uint64_t i = 0; i < got && (*locked || f->vn->changes == changes) && make_room(); i++) {
        if((e = pc_entry(key, *size)) == NULL)
            break;
        // Two programs may have read the same: one copy stays
        if(!pc_get(e, index + i) && !pc_store(e, index + i, (uint64_t) phys + i * PAGE_SIZE))
            break;
    }
    spin_unlock_irqrestore(&pc_lock, flags);
    // This reference goes to the caller
    unsigned given = got < max ? got : max;
    for(unsigned i = 0; i < given; i++)
        pages[i] = (uint8_t *) phys + (uint64_t) i * PAGE_SIZE;
    if(given < got)
        pmm_free_range((uint8_t *) phys + (uint64_t) given * PAGE_SIZE, got - given);
    return (int) given;
}

static int get_pages(vfile_t *f, pc_key_t *key, uint64_t index, uint64_t want, void **pages, unsigned max,
                     uint64_t *size) {
    *size = 0;
    int n = (int) take(key, index, pages, max, size);
    if(n > 0 || (*size > 0 && index >= (*size + PAGE_SIZE - 1) / PAGE_SIZE))
        return n;
    mutex_t *lock = f->vn->mnt->lock;
    mutex_lock(lock);
    int locked = 1;
    n = fill(f, key, index, want, pages, max, size, &locked);
    if(locked)
        mutex_unlock(lock);
    return n;
}

int pagecache_has(vfile_t *f) {
    pc_key_t key;
    return pagecache_key(f->vn, &key);
}

int64_t pagecache_read(vfile_t *f, void *buf, uiov_t *user, uint64_t off, uint64_t n) {
    pc_key_t key;
    if(!pagecache_key(f->vn, &key))
        return -ENODEV;
    void *pages[TAKE_MAX];
    uint64_t done = 0;
    int64_t r = 0;
    while(done < n) {
        uint64_t pos = off + done, size;
        if(pos < off)
            break;
        uint64_t in_page = pos % PAGE_SIZE, want = (in_page + (n - done) + PAGE_SIZE - 1) / PAGE_SIZE;
        int got = get_pages(f, &key, pos / PAGE_SIZE, want, pages, want < TAKE_MAX ? want : TAKE_MAX, &size);
        if(got <= 0) {
            r = got;
            break;
        }
        for(int i = 0; i < got && r == 0 && done < n && off + done < size; i++) {
            uint64_t k = PAGE_SIZE - in_page;
            if(k > n - done)
                k = n - done;
            if(k > size - (off + done))
                k = size - (off + done);
            uint8_t *from = (uint8_t *) PHYS_TO_VIRT(pages[i]) + in_page;
            if(user)
                r = uiov_copy(user, from, k, 1);
            else
                memcpy((uint8_t *) buf + done, from, k);
            if(r == 0)
                done += k;
            in_page = 0;
        }
        pmm_free_batch(pages, got);
        if(r < 0 || off + done >= size)
            break;
    }
    return done ? (int64_t) done : r;
}

int pagecache_get(vfile_t *f, uint64_t index, uint64_t *phys) {
    pc_key_t key;
    void *page;
    uint64_t size;
    if(f == NULL || !(f->mode & VFS_READ) || !pagecache_key(f->vn, &key))
        return -ENODEV;
    int r = get_pages(f, &key, index, 1, &page, 1, &size);
    if(r == 1)
        *phys = (uint64_t) page;
    return r == 1 ? 0 : r == 0 ? -ENXIO : r;
}

/* ------------------------------------------------------------------------- */
/* The ELF loader                                                            */
/* ------------------------------------------------------------------------- */

int pagecache_open(vnode_t *vn, uint64_t size, pc_key_t *key) {
    if(!pagecache_key(vn, key))
        return 0;
    mutex_lock(vn->mnt->lock);
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = vn->size == size ? pc_entry(key, size) : NULL;
    key->gen = f ? f->gen : 0;
    spin_unlock_irqrestore(&pc_lock, flags);
    mutex_unlock(vn->mnt->lock);
    if(key->gen == 0)
        key->mnt = NULL;
    return key->mnt != NULL;
}

int pagecache_get_buf(pc_key_t *key, uint64_t index, const uint8_t *buf, uint64_t size, uint64_t *phys) {
    if(key == NULL || key->mnt == NULL || key->gen == 0)
        return -ENODEV;
    if(index >= (size + PAGE_SIZE - 1) / PAGE_SIZE)
        return -ENXIO;
    void *page = NULL;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = pc_lookup(key);
    unsigned hit = f && f->gen == key->gen ? pc_take(f, index, &page, 1) : 0;
    spin_unlock_irqrestore(&pc_lock, flags);
    if(!hit) {
        if((page = pmm_malloc()) == NULL)
            return -ENOMEM;
        uint64_t off = index * PAGE_SIZE, n = size - off < PAGE_SIZE ? size - off : PAGE_SIZE;
        memcpy(PHYS_TO_VIRT(page), buf + off, n);
        memset((uint8_t *) PHYS_TO_VIRT(page) + n, 0, PAGE_SIZE - n);
        flags = spin_lock_irqsave(&pc_lock);
        if(make_room() && (f = pc_lookup(key)) != NULL && f->gen == key->gen && !pc_get(f, index))
            pc_store(f, index, (uint64_t) page);
        spin_unlock_irqrestore(&pc_lock, flags);
    }
    *phys = (uint64_t) page;    // cached, or a private page of the caller
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Changes of files (the mount lock is held)                                 */
/* ------------------------------------------------------------------------- */

// k bytes of the page at index, from at on, are the ones of buf now
static void update_page(pc_key_t *key, uint64_t index, uint64_t at, const uint8_t *buf, uint64_t k, uint64_t size) {
    void *old = NULL;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = pc_lookup(key);
    uint64_t phys = f ? pc_get(f, index) : 0;
    int alone = phys && !pmm_shared((void *) phys);
    if(alone)
        memcpy((uint8_t *) PHYS_TO_VIRT(phys) + at, buf, k);
    else if(phys && pc_take(f, index, &old, 1) == 0)
        pc_remove(f, index);
    spin_unlock_irqrestore(&pc_lock, flags);
    // A page that isn't there is made only if all its bytes are known
    if(alone || (old == NULL && (at > 0 || (k < PAGE_SIZE && index * PAGE_SIZE + k < size))))
        return;

    uint8_t *page = pmm_malloc();
    if(page) {
        uint8_t *to = PHYS_TO_VIRT(page);
        if(old && k < PAGE_SIZE)
            memcpy(to, PHYS_TO_VIRT(old), PAGE_SIZE);
        else
            memset(to + k, 0, PAGE_SIZE - k);
        memcpy(to + at, buf, k);
    }
    flags = spin_lock_irqsave(&pc_lock);
    // (pages may have gone meanwhile, with the last one the entry)
    f = page && make_room() ? pc_lookup(key) : NULL;
    if(page && f == NULL && pagecache_pages() < pc_limit())
        f = pc_entry(key, size);
    if(f == NULL || !pc_store(f, index, (uint64_t) page))
        if((f = pc_lookup(key)) != NULL)
            pc_remove(f, index);
    spin_unlock_irqrestore(&pc_lock, flags);
    if(page)
        pmm_free(page);
    if(old)
        pmm_free(old);
}

// Whole pages from index on, at most n, where none are cached: put in together. How many
static uint64_t add_pages(pc_key_t *key, uint64_t index, const uint8_t *buf, uint64_t n, uint64_t size) {
    if(n > RA_MAX)
        n = RA_MAX;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = pc_lookup(key);
    uint64_t k = 0;
    while(k < n && !(f && pc_get(f, index + k)))
        k++;
    spin_unlock_irqrestore(&pc_lock, flags);
    uint8_t *phys = k > 1 ? pmm_malloc_contiguous_below(k, HHDM_SIZE - 1) : NULL;
    if(phys == NULL)
        return 0;
    memcpy(PHYS_TO_VIRT(phys), buf, k * PAGE_SIZE);
    flags = spin_lock_irqsave(&pc_lock);
    for(uint64_t i = 0; i < k && make_room(); i++) {
        // (an entry with the old size stays: pagecache_write sets the new one at the end)
        if((f = pc_lookup(key)) == NULL)
            f = pc_entry(key, size);
        if(f == NULL || !pc_store(f, index + i, (uint64_t) phys + i * PAGE_SIZE))
            break;
    }
    spin_unlock_irqrestore(&pc_lock, flags);
    pmm_free_range(phys, k);
    return k;
}

void pagecache_write(vnode_t *vn, uint64_t off, const void *buf, uint64_t n) {
    pc_key_t key;
    if(!pagecache_key(vn, &key))
        return;
    uint64_t size = vn->size;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    pc_file_t *f = pc_lookup(&key);
    vn->changes++;
    if(f)
        pc_changed(f);
    spin_unlock_irqrestore(&pc_lock, flags);
    for(uint64_t done = 0; done < n; ) {
        uint64_t at = (off + done) % PAGE_SIZE;
        uint64_t k = n - done < PAGE_SIZE - at ? n - done : PAGE_SIZE - at;
        uint64_t added = at ? 0 : add_pages(&key, (off + done) / PAGE_SIZE, (const uint8_t *) buf + done,
                                            (n - done) / PAGE_SIZE, size);
        if(added) {
            done += added * PAGE_SIZE;
            continue;
        }
        update_page(&key, (off + done) / PAGE_SIZE, at, (const uint8_t *) buf + done, k, size);
        done += k;
    }
    flags = spin_lock_irqsave(&pc_lock);
    if((f = pc_lookup(&key)) != NULL)
        f->size = size;
    spin_unlock_irqrestore(&pc_lock, flags);
}

// Frees a file that nobody finds any more, a piece at a time
static void drop_rest(pc_file_t *f) {
    for(int more = f != NULL; more; ) {
        uint64_t flags = spin_lock_irqsave(&pc_lock);
        more = pc_drop_some(f);
        spin_unlock_irqrestore(&pc_lock, flags);
    }
}

void pagecache_invalidate(vnode_t *vn) {
    pc_key_t key;
    if(!pagecache_key(vn, &key))
        return;
    uint64_t flags = spin_lock_irqsave(&pc_lock);
    vn->changes++;
    pc_file_t *f = pc_drop_start(&key);
    spin_unlock_irqrestore(&pc_lock, flags);
    drop_rest(f);
}

void pagecache_invalidate_mount(struct mount *m) {
    pc_file_t *f;
    do {
        uint64_t flags = spin_lock_irqsave(&pc_lock);
        f = pc_drop_start_mount(m);
        spin_unlock_irqrestore(&pc_lock, flags);
        drop_rest(f);
    } while(f);
}
