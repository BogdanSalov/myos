/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * tmpfs: files and directories in memory, mounted on /tmp. Everything is lost
 * at reboot.
 *
 * The data of a file is a list of 4KB pages taken from the physical memory
 * manager (not from the small kernel heap). A tmpfs may use at most half of the
 * RAM, and never the last TMPFS_RESERVE pages. The inode number of a vnode is
 * the address of its node.
 *
 * Shared memory (/dev/shm, memfd): MAP_SHARED of a tmpfs file maps the file's
 * own pages (file_ops_t mmap_page) in every process, so their writes are the
 * file's data at once. A file can be deleted while it is open or mapped: the
 * node leaves its directory (orphan) and is freed with its vnode, when the
 * last open and mapping go away.
 */

#include <shared/string.h>
#include <fs/vfs.h>
#include <fs/tmpfs.h>
#include <mm/kheap.h>
#include <mm/mm.h>
#include <drivers/rtc.h>
#include <shared/errno.h>

#define TPAGE           4096
#define TMPFS_RESERVE   4096    // pages (16MB) always left to the system

typedef struct tnode {
    char name[VFS_NAME_MAX + 1];
    int type;                   // FS_FILE, FS_DIR
    struct tnode *parent;
    struct tnode *children;     // directories
    struct tnode *next;         // next entry of the parent
    uint64_t place;             // position for readdir, grows along the list
    uint64_t size;
    uint8_t **pages;            // files: page i holds bytes [i * 4KB, (i + 1) * 4KB)
    uint32_t npages;            // allocated entries of pages
    uint32_t date, time;
    int orphan;                 // deleted while open: freed by tmp_release
} tnode_t;

typedef struct {
    tnode_t *root;
    uint64_t used_pages;
    uint64_t last_place;
    uint64_t max_pages;
} tmpfs_t;

static const vnode_ops_t tmp_vnode_ops;
static const file_ops_t tmp_file_ops;

static void stamp(tnode_t *t) {
    t->date = rtc_fat_date();
    t->time = rtc_fat_time();
}

// At the end of the list: ls shows the files in creation order
static void append_child(mount_t *m, tnode_t *d, tnode_t *t) {
    tnode_t **link = &d->children;
    while(*link)
        link = &(*link)->next;
    *link = t;
    t->next = NULL;
    t->place = ++((tmpfs_t *) m->priv)->last_place;
}

static int get_vnode(mount_t *m, tnode_t *t, vnode_t **out) {
    vnode_t *vn = vnode_find(m, (uint64_t) t);
    if(vn == NULL) {
        vn = vnode_new(m, (uint64_t) t, t->type, &tmp_vnode_ops, &tmp_file_ops, t);
        if(vn == NULL)
            return VFS_ENOMEM;
        vn->size = t->size;
        vn->date = t->date;
        vn->time = t->time;
    }
    *out = vn;
    return VFS_OK;
}

static tnode_t *child(tnode_t *dir, const char *name) {
    for(tnode_t *c = dir->children; c; c = c->next)
        if(strcmp(c->name, name) == 0)
            return c;
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Pages                                                                     */
/* ------------------------------------------------------------------------- */

/**
 * Page number index of a file, allocated (zeroed) if alloc is set. NULL if it
 * doesn't exist or there is no memory
 */
static uint8_t *page_of(tmpfs_t *fs, tnode_t *t, uint64_t index, int alloc) {
    if(index < t->npages && t->pages[index])
        return t->pages[index];
    if(!alloc)
        return NULL;
    if(index >= t->npages) {
        uint32_t n = t->npages ? t->npages : 4;
        while(n <= index)
            n *= 2;
        uint8_t **pages = kmalloc(n * sizeof(uint8_t *));
        if(pages == NULL)
            return NULL;
        memset(pages, 0, n * sizeof(uint8_t *));
        if(t->pages) {
            memcpy(pages, t->pages, t->npages * sizeof(uint8_t *));
            kfree(t->pages);
        }
        t->pages = pages;
        t->npages = n;
    }
    if(fs->used_pages >= fs->max_pages || get_max_blocks() - get_used_blocks() < TMPFS_RESERVE)
        return NULL;
    void *phys = pmm_malloc();
    if(phys == NULL)
        return NULL;
    uint8_t *page = (uint8_t *) PHYS_TO_VIRT(phys);
    memset(page, 0, TPAGE);
    t->pages[index] = page;
    fs->used_pages++;
    return page;
}

/**
 * Frees the pages after size bytes
 */
static void free_after(tmpfs_t *fs, tnode_t *t, uint64_t size) {
    uint64_t keep = (size + TPAGE - 1) / TPAGE;
    for(uint64_t i = keep; i < t->npages; i++) {
        if(t->pages[i]) {
            pmm_free((void *) ((uint64_t) t->pages[i] - HHDM_BASE));
            t->pages[i] = NULL;
            fs->used_pages--;
        }
    }
    // The end of the last page kept must read as zeros if the file grows again
    if(size % TPAGE && keep > 0 && keep - 1 < t->npages && t->pages[keep - 1])
        memset(t->pages[keep - 1] + size % TPAGE, 0, TPAGE - size % TPAGE);
}

/* ------------------------------------------------------------------------- */
/* Vnode operations                                                          */
/* ------------------------------------------------------------------------- */

static int tmp_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    tnode_t *c = child((tnode_t *) dir->priv, name);
    if(c == NULL)
        return VFS_ENOENT;
    return get_vnode(dir->mnt, c, out);
}

static int tmp_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    memset(out, 0, sizeof(*out));
    tnode_t *c = ((tnode_t *) dir->priv)->children;
    while(c && c->place < pos)
        c = c->next;
    if(c == NULL)
        return 0;
    out->next = c->place + 1;
    strcpy(out->name, c->name);
    out->is_dir = (c->type == FS_DIR);
    out->size = (c->type == FS_FILE) ? (uint32_t) c->size : 0;
    out->date = c->date;
    out->time = c->time;
    out->ino = (uint64_t) c;
    return 1;
}

static int tmp_create(vnode_t *dir, const char *name, int type, uint32_t mode, vnode_t **out) {
    (void) mode;
    tnode_t *d = (tnode_t *) dir->priv;
    if(child(d, name))
        return VFS_EEXIST;
    if(strlen(name) > VFS_NAME_MAX || name[0] == 0)
        return VFS_EINVAL;
    tnode_t *t = kmalloc(sizeof(tnode_t));
    if(t == NULL)
        return VFS_ENOMEM;
    memset(t, 0, sizeof(tnode_t));
    strcpy(t->name, name);
    t->type = type;
    t->parent = d;
    stamp(t);
    append_child(dir->mnt, d, t);
    stamp(d);
    return get_vnode(dir->mnt, t, out);
}

static int tmp_unlink(vnode_t *dir, const char *name, vnode_t *vn) {
    tmpfs_t *fs = (tmpfs_t *) dir->mnt->priv;
    tnode_t *d = (tnode_t *) dir->priv;
    tnode_t *t = (tnode_t *) vn->priv;
    if(t->type == FS_DIR && t->children)
        return VFS_ENOTEMPTY;
    for(tnode_t **link = &d->children; *link; link = &(*link)->next) {
        if(*link == t) {
            *link = t->next;
            break;
        }
    }
    (void) name;
    stamp(d);
    if(vn->refs > 1) {
        // Open (or mapped): the data stays until the vnode goes away
        t->orphan = 1;
        t->parent = NULL;
        t->next = NULL;
        return VFS_OK;
    }
    free_after(fs, t, 0);
    kfree(t->pages);
    kfree(t);
    vn->priv = NULL;    // the vnode goes away right after (the VFS holds the last reference)
    return VFS_OK;
}

/**
 * The last reference of a vnode went away (mount lock held): a deleted file
 * that was still open is freed now
 */
/**
 * rename: the node moves (its address is the inode number: open files and
 * mappings keep working). target, if any, is removed first (open: orphaned)
 */
static int tmp_rename(vnode_t *dir, const char *name, vnode_t *vn, vnode_t *ndir,
                      const char *nname, vnode_t *target) {
    tnode_t *d = (tnode_t *) dir->priv;
    tnode_t *nd = (tnode_t *) ndir->priv;
    tnode_t *t = (tnode_t *) vn->priv;
    (void) name;
    if(strlen(nname) > VFS_NAME_MAX || nname[0] == 0)
        return VFS_EINVAL;
    if(target) {
        int r = tmp_unlink(ndir, nname, target);
        if(r < 0)
            return r;
    }
    for(tnode_t **link = &d->children; *link; link = &(*link)->next) {
        if(*link == t) {
            *link = t->next;
            break;
        }
    }
    strcpy(t->name, nname);
    t->parent = nd;
    append_child(dir->mnt, nd, t);
    stamp(d);
    stamp(nd);
    return VFS_OK;
}

static void tmp_release(vnode_t *vn) {
    tnode_t *t = (tnode_t *) vn->priv;
    if(t == NULL || !t->orphan)
        return;
    free_after((tmpfs_t *) vn->mnt->priv, t, 0);
    kfree(t->pages);
    kfree(t);
    vn->priv = NULL;
}

static int tmp_truncate(vnode_t *vn, uint64_t size) {
    tnode_t *t = (tnode_t *) vn->priv;
    if(t->type != FS_FILE)
        return VFS_EISDIR;
    if(size < t->size)
        free_after((tmpfs_t *) vn->mnt->priv, t, size);
    t->size = vn->size = size;
    stamp(t);
    vn->date = t->date;
    vn->time = t->time;
    return VFS_OK;
}

static int tmp_utime(vnode_t *vn, int64_t sec, uint32_t nsec) {
    (void) nsec;
    tnode_t *t = (tnode_t *) vn->priv;
    unix_to_fat(sec, &t->date, &t->time);
    vn->date = t->date;
    vn->time = t->time;
    return VFS_OK;
}

static int64_t tmp_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    tnode_t *t = (tnode_t *) f->vn->priv;
    if(off >= t->size)
        return 0;
    if(n > t->size - off)
        n = t->size - off;
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done;
        uint64_t k = TPAGE - pos % TPAGE;
        if(k > n - done)
            k = n - done;
        uint8_t *page = page_of(NULL, t, pos / TPAGE, 0);
        if(page)
            memcpy((uint8_t *) buf + done, page + pos % TPAGE, k);
        else
            memset((uint8_t *) buf + done, 0, k);   // never written
        done += k;
    }
    return done;
}

static int64_t tmp_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    tmpfs_t *fs = (tmpfs_t *) f->vn->mnt->priv;
    tnode_t *t = (tnode_t *) f->vn->priv;
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done;
        uint64_t k = TPAGE - pos % TPAGE;
        if(k > n - done)
            k = n - done;
        uint8_t *page = page_of(fs, t, pos / TPAGE, 1);
        if(page == NULL)
            break;      // the tmpfs is full
        memcpy(page + pos % TPAGE, (const uint8_t *) buf + done, k);
        done += k;
    }
    if(off + done > t->size)
        t->size = off + done;
    f->vn->size = t->size;
    stamp(t);
    f->vn->date = t->date;
    f->vn->time = t->time;
    if(done == 0 && n > 0)
        return VFS_ENOSPC;
    return done;
}

/**
 * MAP_SHARED: the page of the file at off (allocated, zeroed, if it was never
 * written). Only inside the file (rounded up to a page): ENXIO after its end
 */
static int tmp_mmap_page(vfile_t *f, uint64_t off, uint64_t *phys) {
    tmpfs_t *fs = (tmpfs_t *) f->vn->mnt->priv;
    tnode_t *t = (tnode_t *) f->vn->priv;
    if(t->type != FS_FILE)
        return VFS_EISDIR;
    if(off >= ((t->size + TPAGE - 1) & ~(uint64_t) (TPAGE - 1)))
        return -ENXIO;
    uint8_t *page = page_of(fs, t, off / TPAGE, 1);
    if(page == NULL)
        return VFS_ENOMEM;
    *phys = (uint64_t) page - HHDM_BASE;
    return VFS_OK;
}

static const vnode_ops_t tmp_vnode_ops = {
    .lookup = tmp_lookup,
    .readdir = tmp_readdir,
    .create = tmp_create,
    .unlink = tmp_unlink,
    .rename = tmp_rename,
    .truncate = tmp_truncate,
    .utime = tmp_utime,
    .release = tmp_release,
};

static const file_ops_t tmp_file_ops = {
    .read = tmp_read,
    .write = tmp_write,
    .mmap_page = tmp_mmap_page,
};

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

static int tmpfs_mount(mount_t *m, void *data) {
    (void) data;
    tmpfs_t *fs = kmalloc(sizeof(tmpfs_t));
    tnode_t *root = kmalloc(sizeof(tnode_t));
    if(fs == NULL || root == NULL) {
        kfree(fs);
        kfree(root);
        return VFS_ENOMEM;
    }
    memset(fs, 0, sizeof(tmpfs_t));
    memset(root, 0, sizeof(tnode_t));
    root->type = FS_DIR;
    stamp(root);
    fs->root = root;
    fs->max_pages = get_max_blocks() / 2;
    m->priv = fs;
    strcpy(m->fsname, "tmpfs");
    int r = get_vnode(m, root, &m->root);
    if(r < 0) {
        kfree(root);
        kfree(fs);
    }
    return r;
}

fs_type_t tmpfs_type = {
    .name = "tmpfs",
    .mount = tmpfs_mount,
    .flags = FS_UNLINK_OPEN,
};

void tmpfs_init() {
    vfs_mount("/tmp", &tmpfs_type, "tmpfs", NULL);
    // POSIX shared memory (shm_open, memfd_create in the C library)
    vfs_mount("/dev/shm", &tmpfs_type, "shm", NULL);
}
