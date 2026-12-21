/*
 * Page cache: file pages shared by the processes that map them
 *
 * A program image or a library is the same bytes in every process: libc.so
 * alone is ~750 KB that each dynamic program used to read into pages of its
 * own. Here a file of a filesystem with FS_PAGE_CACHE (FAT) has an entry with
 * one slot per page; a slot holds a physical page with the file's bytes and one
 * pmm reference of the cache. Whoever maps the page takes another reference,
 * so the page stays "shared" for pmm_shared and a write to it (copy-on-write,
 * mprotect) copies it: the cached bytes never change.
 *
 * Coherence: every change of a file through the VFS (write, truncate, unlink,
 * rename, unmount) drops the file's entry. Pages already mapped stay where
 * they are (what a private mapping always was: a snapshot); the next mapping
 * reads the file again.
 *
 * Locking: pc_lock (a mutex) protects the list; nothing is read with it held.
 * A missing page is read without the lock and put in only if the file's entry
 * is still the same one (its generation): a change of the file meanwhile drops
 * the entry, and the caller keeps what it read as a private page. The ELF
 * loader reads the whole file before it asks for pages: it takes the entry
 * (pagecache_open) before reading. The VFS calls pagecache_invalidate with the
 * mount lock held: order mount lock -> pc_lock.
 *
 * Size: at most PC_LIMIT (1/8 of the memory) pages; above it, pages only the
 * cache still holds are freed first. Pages in use by programs are never taken.
 */

#include <mm/pagecache.h>
#include <mm/memory.h>
#include <mm/kheap.h>
#include <fs/vfs.h>
#include <proc/mutex.h>
#include <shared/string.h>
#include <shared/errno.h>

#include "page_index.h"

static mutex_t pc_lock = MUTEX_INIT;

static int pagecache_key(vnode_t *vn, pc_key_t *key) {
    key->mnt = NULL;
    key->ino = 0;
    key->gen = 0;
    if(vn == NULL || vn->type != FS_FILE || vn->ino == 0 || vn->mnt == NULL ||
       !(vn->mnt->type->flags & FS_PAGE_CACHE) || (vn->fops && (vn->fops->stream || vn->fops->mmap)))
        return 0;
    key->mnt = vn->mnt;
    key->ino = vn->ino;
    return 1;
}

static uint64_t pc_limit(void) {
    return get_max_blocks() / 8;
}

static pc_file_t *find(pc_key_t *key, uint64_t gen) {
    pc_file_t *f = pc_lookup(key);
    return f && f->gen == gen ? f : NULL;
}

// Fill returns the number of initialized bytes or -errno.
typedef int (*fill_t)(void *ctx, uint64_t off, uint8_t *page, uint64_t n);

/*
 * The page at index of the key's file (size bytes): with gen 0 the entry is
 * made if missing (the bytes are read now), else only that generation of it
 * is used (the bytes were read before: by the time of pagecache_open)
 */
static int get_page(pc_key_t *key, uint64_t gen, uint64_t size, uint64_t index, fill_t fill, void *ctx,
                    uint64_t *phys) {
    if(!size || index > (size - 1) / PAGE_SIZE)
        return -ENXIO;
    mutex_lock(&pc_lock);
    pc_file_t *f = gen ? find(key, gen) : pc_entry(key, size);
    if(f && f->size != size)
        f = NULL;
    uint64_t hit = f ? pc_get(f, index) : 0;
    if(hit && pmm_ref((void *)hit)) {
        *phys = hit;
        mutex_unlock(&pc_lock);
        return 0;
    }
    gen = f ? f->gen : 0;
    mutex_unlock(&pc_lock);

    // Read it without the lock (the file's mount lock is taken by the read)
    void *page = pmm_malloc();
    if(page == NULL)
        return -ENOMEM;
    uint64_t off = index * PAGE_SIZE;
    uint64_t n = size - off < PAGE_SIZE ? size - off : PAGE_SIZE;
    int r = fill(ctx, off, PHYS_TO_VIRT(page), n);
    if(r < 0) {
        pmm_free(page);
        return r;
    }

    if(r < PAGE_SIZE)
        memset((uint8_t *)PHYS_TO_VIRT(page) + r, 0, PAGE_SIZE - r);

    if(gen) {
        mutex_lock(&pc_lock);
        if((f = find(key, gen)) != NULL) {
            hit = pc_get(f, index);
            if(hit && pmm_ref((void *)hit)) {
                // Another process read it meanwhile: share that one
                *phys = hit;
                mutex_unlock(&pc_lock);
                pmm_free(page);
                return 0;
            }
            uint64_t limit = pc_limit();
            pc_shrink(limit);
            // Recheck generation after eviction as well as after I/O.
            if(pagecache_pages() < limit && (f = find(key, gen)))
                pc_store(f, index, (uintptr_t)page);
        }
        mutex_unlock(&pc_lock);
    }
    *phys = (uint64_t) page;    // cached, or a private page of the caller
    return 0;
}

static int fill_file(void *ctx, uint64_t off, uint8_t *page, uint64_t n) {
    uint64_t done = 0;
    while(done < n) {
        int64_t r = vfs_pread((vfile_t *) ctx, page + done, off + done, n - done);
        if(r < 0)
            return (int) r;
        if(r == 0)
            break;          // shorter than its size: the rest stays zero
        done += r;
    }
    return (int)done;
}

int pagecache_get(vfile_t *f, uint64_t index, uint64_t *phys) {
    pc_key_t key;
    if(f == NULL || !pagecache_key(f->vn, &key))
        return -ENODEV;
    return get_page(&key, 0, vfs_fsize(f), index, fill_file, f, phys);
}

int pagecache_open(vnode_t *vn, uint64_t size, pc_key_t *key) {
    if(!pagecache_key(vn, key))
        return 0;
    mutex_lock(&pc_lock);
    pc_file_t *f = pc_entry(key, size);
    key->gen = f ? f->gen : 0;
    mutex_unlock(&pc_lock);
    if(key->gen == 0)
        key->mnt = NULL;
    return key->mnt != NULL;
}

static int fill_buf(void *ctx, uint64_t off, uint8_t *page, uint64_t n) {
    memcpy(page, (const uint8_t *) ctx + off, n);
    return (int)n;
}

int pagecache_get_buf(pc_key_t *key, uint64_t index, const uint8_t *buf, uint64_t size, uint64_t *phys) {
    if(key == NULL || key->mnt == NULL || key->gen == 0)
        return -ENODEV;
    return get_page(key, key->gen, size, index, fill_buf, (void *) buf, phys);
}

void pagecache_invalidate(vnode_t *vn) {
    pc_key_t key;
    if(!pagecache_key(vn, &key))
        return;
    mutex_lock(&pc_lock);
    pc_file_t *f = pc_lookup(&key);
    if(f)
        pc_drop(f);
    mutex_unlock(&pc_lock);
}

void pagecache_invalidate_mount(struct mount *m) {
    mutex_lock(&pc_lock);
    pc_drop_mount(m);
    mutex_unlock(&pc_lock);
}
