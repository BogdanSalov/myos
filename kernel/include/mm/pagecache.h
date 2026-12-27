#ifndef PAGECACHE_H
#define PAGECACHE_H

#include <types.h>

/*
 * Page cache (kernel/mm/pagecache.c): the contents of files on disks in memory pages, for
 * filesystems with FS_PAGE_CACHE (FAT, ext4). read copies from them; program images and
 * private mappings map them read only, and a write copies the page first (copy-on-write:
 * the cache holds its own reference, so the page is always "shared"). A write to the file
 * changes the cached pages too; pages that a program has mapped stay as they were
 */

struct vnode;
struct vfile;
struct mount;
struct uiov;

// Which file: the mount, the inode and the generation of its cache entry
typedef struct {
    struct mount *mnt;      // NULL: not cached
    uint64_t ino;
    uint64_t gen;
} pc_key_t;

void pagecache_init(void);

// Whether the file goes through the cache
int pagecache_has(struct vfile *f);
/*
 * n bytes at off into buf, or if user isn't NULL to the program's buffers: from the cache,
 * and what it hasn't is read from the disk (may sleep, takes the mount lock only for that).
 * Bytes (less at the end of the file), or -errno if there were none
 */
int64_t pagecache_read(struct vfile *f, void *buf, struct uiov *user, uint64_t off, uint64_t n);
/*
 * The page of the file at index (bytes index * PAGE_SIZE...), read if missing
 * (may sleep). The caller gets its own reference in *phys (pmm_free it); when
 * the cache is full it is a private page with the same bytes. The bytes after
 * the end of the file are zero. 0, or -errno (-ENXIO: after the end, -ENODEV:
 * the file is not cached)
 */
int pagecache_get(struct vfile *f, uint64_t index, uint64_t *phys);
/*
 * Before reading a whole file to share its pages later (ELF loader): takes
 * the file's cache entry (size bytes). After a change of the file since this call
 * pagecache_get_buf gives private pages. 1 if the pages of the file can be cached
 * (key set), 0 if not
 */
int pagecache_open(struct vnode *vn, uint64_t size, pc_key_t *key);
// Like pagecache_get, with the bytes taken from buf: the whole file (size bytes) read
// after pagecache_open
int pagecache_get_buf(pc_key_t *key, uint64_t index, const uint8_t *buf, uint64_t size, uint64_t *phys);

/* Changes of a file, with its mount lock held */
// The filesystem has written n bytes of buf at off, vn->size is the size since then
void pagecache_write(struct vnode *vn, uint64_t off, const void *buf, uint64_t n);
// It changed in another way (truncated, deleted, renamed): its cached pages go
void pagecache_invalidate(struct vnode *vn);
void pagecache_invalidate_mount(struct mount *m);
// Pages held by the cache (/proc/meminfo)
uint64_t pagecache_pages(void);

#endif
