#ifndef PAGECACHE_H
#define PAGECACHE_H

#include <types.h>

/*
 * Page cache (kernel/mm/pagecache.c): the pages of files that programs map,
 * kept once and shared by every process that maps them. Program images and
 * libraries (read-only segments, MAP_PRIVATE file mappings) map the cached page
 * read only; a write copies it first (copy-on-write: the cache holds its own
 * reference, so the page is always "shared"). Only files of filesystems with
 * FS_PAGE_CACHE (FAT). A change of the file (write, truncate, unlink, rename,
 * unmount) drops its pages from the cache; mappings keep the pages they have
 * (the same snapshot a private mapping always had)
 */

struct vnode;
struct vfile;
struct mount;

// Which file: the mount, the inode and the generation of its cache entry
typedef struct {
    struct mount *mnt;      // NULL: not cached
    uint64_t ino;
    uint64_t gen;
} pc_key_t;

/*
 * Before reading a whole file to share its pages later (ELF loader): takes
 * the file's cache entry (size bytes). A change of the file after this call
 * drops the entry and pagecache_get_buf then gives private pages. 1 if the
 * pages of the file can be cached (key set), 0 if not
 */
int pagecache_open(struct vnode *vn, uint64_t size, pc_key_t *key);
/*
 * The page of the file at index (bytes index * PAGE_SIZE...), read if missing
 * (may sleep). The caller gets its own reference in *phys (pmm_free it); when
 * the cache is full or the file changed meanwhile it is a private page with
 * the same bytes. The bytes after the end of the file are zero. 0, or -errno
 * (-ENXIO: after the end, -ENODEV: the file is not cached)
 */
int pagecache_get(struct vfile *f, uint64_t index, uint64_t *phys);
// The same, with the bytes taken from buf: the whole file (size bytes) read
// after pagecache_open
int pagecache_get_buf(pc_key_t *key, uint64_t index, const uint8_t *buf, uint64_t size, uint64_t *phys);
// The file changed: its cached pages go
void pagecache_invalidate(struct vnode *vn);
void pagecache_invalidate_mount(struct mount *m);
// Pages held by the cache (/proc/meminfo)
uint64_t pagecache_pages(void);

#endif
