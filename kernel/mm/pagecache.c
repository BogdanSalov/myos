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

typedef struct pc_file {
    struct mount *mnt;
    uint64_t ino;
    uint64_t size;              // file size when the entry was made
    uint64_t npages;
    uint64_t gen;               // unique: a new entry of the same file differs
    uint64_t *pages;            // physical addresses, 0: not read yet
    struct pc_file *next;
} pc_file_t;

static mutex_t pc_lock = MUTEX_INIT;
static pc_file_t *pc_files;
static uint64_t pc_count;       // pages held
static uint64_t pc_gen;         // generation of the last entry made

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

static void file_free(pc_file_t *f) {
    for(uint64_t i = 0; i < f->npages; i++)
        if(f->pages[i])
            pmm_free((void *) f->pages[i]);
    kfree(f->pages);
    kfree(f);
}

static uint64_t file_pages(pc_file_t *f) {
    uint64_t n = 0;
    for(uint64_t i = 0; i < f->npages; i++)
        n += f->pages[i] != 0;
    return n;
}

// Takes the entry out of the list and frees it (pc_lock held)
static void drop(pc_file_t **link) {
    pc_file_t *f = *link;
    *link = f->next;
    pc_count -= file_pages(f);
    file_free(f);
}

// The entry of the key's file if it is still generation gen (pc_lock held)
static pc_file_t *find(pc_key_t *key, uint64_t gen) {
    for(pc_file_t *f = pc_files; f; f = f->next)
        if(f->mnt == key->mnt && f->ino == key->ino)
            return f->gen == gen ? f : NULL;
    return NULL;
}

// Frees pages only the cache holds until the cache is below its limit (pc_lock held)
static void shrink(void) {
    uint64_t limit = pc_limit();
    for(pc_file_t **link = &pc_files; *link && pc_count >= limit; ) {
        pc_file_t *f = *link;
        for(uint64_t i = 0; i < f->npages && pc_count >= limit; i++) {
            if(f->pages[i] && !pmm_shared((void *) f->pages[i])) {
                pmm_free((void *) f->pages[i]);
                f->pages[i] = 0;
                pc_count--;
            }
        }
        if(file_pages(f) == 0) {
            *link = f->next;
            file_free(f);       // no pages left: a reader still filling one keeps it private
        } else {
            link = &f->next;
        }
    }
}

/*
 * The entry of key for a file of size bytes, made if missing (pc_lock held).
 * An entry of another size is stale (the file changed without the VFS: not
 * expected) and is dropped. NULL if there is no memory
 */
static pc_file_t *entry(pc_key_t *key, uint64_t size) {
    pc_file_t **link = &pc_files;
    while(*link && !((*link)->mnt == key->mnt && (*link)->ino == key->ino))
        link = &(*link)->next;
    if(*link && (*link)->size == size)
        return *link;
    if(*link)
        drop(link);
    uint64_t npages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if(npages == 0)
        return NULL;
    pc_file_t *f = kmalloc(sizeof(pc_file_t));
    uint64_t *pages = kmalloc(npages * sizeof(uint64_t));
    if(f == NULL || pages == NULL) {
        kfree(f);
        kfree(pages);
        return NULL;
    }
    memset(pages, 0, npages * sizeof(uint64_t));
    f->mnt = key->mnt;
    f->ino = key->ino;
    f->size = size;
    f->npages = npages;
    f->gen = ++pc_gen;
    f->pages = pages;
    f->next = pc_files;
    pc_files = f;
    return f;
}

// Fills a zeroed page with the file's bytes at off: 0 or -errno
typedef int (*fill_t)(void *ctx, uint64_t off, uint8_t *page, uint64_t n);

/*
 * The page at index of the key's file (size bytes): with gen 0 the entry is
 * made if missing (the bytes are read now), else only that generation of it
 * is used (the bytes were read before: by the time of pagecache_open)
 */
static int get_page(pc_key_t *key, uint64_t gen, uint64_t size, uint64_t index, fill_t fill, void *ctx,
                    uint64_t *phys) {
    if(index * PAGE_SIZE >= size)
        return -ENXIO;
    mutex_lock(&pc_lock);
    pc_file_t *f = gen ? find(key, gen) : entry(key, size);
    if(f && f->size != size)
        f = NULL;
    if(f && f->pages[index] && pmm_ref((void *) f->pages[index])) {
        *phys = f->pages[index];
        mutex_unlock(&pc_lock);
        return 0;
    }
    gen = f ? f->gen : 0;
    mutex_unlock(&pc_lock);

    // Read it without the lock (the file's mount lock is taken by the read)
    void *page = pmm_malloc();
    if(page == NULL)
        return -ENOMEM;
    memset(PHYS_TO_VIRT(page), 0, PAGE_SIZE);
    uint64_t off = index * PAGE_SIZE;
    uint64_t n = size - off < PAGE_SIZE ? size - off : PAGE_SIZE;
    int r = fill(ctx, off, PHYS_TO_VIRT(page), n);
    if(r < 0) {
        pmm_free(page);
        return r;
    }

    if(gen) {
        mutex_lock(&pc_lock);
        if((f = find(key, gen)) != NULL) {
            if(f->pages[index] && pmm_ref((void *) f->pages[index])) {
                // Another process read it meanwhile: share that one
                *phys = f->pages[index];
                mutex_unlock(&pc_lock);
                pmm_free(page);
                return 0;
            }
            if(pc_count >= pc_limit())
                shrink();
            // shrink may have freed the entry (it had no pages)
            if((f = find(key, gen)) != NULL && f->pages[index] == 0 && pc_count < pc_limit() &&
               pmm_ref(page)) {
                f->pages[index] = (uint64_t) page;     // the cache's reference + the caller's
                pc_count++;
            }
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
    return 0;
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
    pc_file_t *f = entry(key, size);
    key->gen = f ? f->gen : 0;
    mutex_unlock(&pc_lock);
    if(key->gen == 0)
        key->mnt = NULL;
    return key->mnt != NULL;
}

static int fill_buf(void *ctx, uint64_t off, uint8_t *page, uint64_t n) {
    memcpy(page, (const uint8_t *) ctx + off, n);
    return 0;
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
    for(pc_file_t **link = &pc_files; *link; link = &(*link)->next) {
        if((*link)->mnt == key.mnt && (*link)->ino == key.ino) {
            drop(link);     // a page being read now no longer finds its generation
            break;
        }
    }
    mutex_unlock(&pc_lock);
}

void pagecache_invalidate_mount(struct mount *m) {
    mutex_lock(&pc_lock);
    pc_file_t **link = &pc_files;
    while(*link) {
        if((*link)->mnt == m)
            drop(link);
        else
            link = &(*link)->next;
    }
    mutex_unlock(&pc_lock);
}

uint64_t pagecache_pages(void) {
    return pc_count;    // a word: read without the lock
}
