/*
 * ext4 in the kernel: between the VFS and the filesystem (kernel/fs/ext4/ext4.h)
 *
 * vnode_t.ino is the inode number, vnode_t.priv a node_t with the inode. Every
 * call runs with the mount lock held, which is all the locking ext4 needs.
 *
 * Changes stay in memory until a sync: the "sync" thread (VFS_SYNC_TICK) commits
 * them every few seconds, and marks a volume clean once nothing changed for a
 * tick, so a power cut later leaves nothing to recover.
 */

#include <fs/ext4_vfs.h>
#include <fs/vfs.h>
#include <drivers/block.h>
#include <drivers/random.h>
#include <arch/x86_64/clock.h>
#include <mm/kheap.h>
#include <mm/pagecache.h>
#include <proc/mutex.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/sys/stat.h>
#include <kmsg.h>
#include "ext4/ext4.h"

typedef struct ext4_mnt {
    volume_t vol;
    ext4_fs_t *fs;
    mount_t *m;
    int changed;                // since the last tick
    struct ext4_mnt *next;
} ext4_mnt_t;

typedef struct {
    ext4_inode_t *in;
    int64_t mtime;              // that vn->date and time were made from
    // A directory being listed: its entry number next is at pos
    int next;
    uint64_t pos;
} node_t;

// All mounted volumes: a second mount of one would not see the changes of the first
static ext4_mnt_t *mounted;
static mutex_t mounted_lock = MUTEX_INIT;

static const vnode_ops_t ext4_vnode_ops;
static const file_ops_t ext4_file_ops, ext4_special_ops;

#define MNT(vn)     ((ext4_mnt_t *) (vn)->mnt->priv)
#define NODE(vn)    ((node_t *) (vn)->priv)
#define INODE(vn)   (NODE(vn)->in)

/* ------------------------------------------------------------------------- */
/* What the filesystem needs                                                 */
/* ------------------------------------------------------------------------- */

static int env_read(void *ctx, uint64_t sector, uint32_t count, void *buf) {
    const volume_t *v = &((ext4_mnt_t *) ctx)->vol;
    return block_read(v->dev, v->first + sector, count, buf);
}

static int env_write(void *ctx, uint64_t sector, uint32_t count, const void *buf) {
    const volume_t *v = &((ext4_mnt_t *) ctx)->vol;
    if(v->sectors && (sector >= v->sectors || count > v->sectors - sector))
        return -EIO;            // never into the next partition
    return block_write_cached(v->dev, v->first + sector, count, buf);
}

static int env_flush(void *ctx) {
    return block_flush(((ext4_mnt_t *) ctx)->vol.dev);
}

static void *env_alloc(size_t size) {
    return kmalloc(size);
}

static void env_free(void *p) {
    kfree(p);
}

static void env_log(void *ctx, int level, const char *text) {
    const char *name = ((ext4_mnt_t *) ctx)->vol.name;
    if(level == EXT4_LOG_ERR)
        printk(KERN_ERR "ext4: %s: %s\n", name, text);
    else if(level == EXT4_LOG_WARN)
        printk(KERN_WARNING "ext4: %s: %s\n", name, text);
    else
        printk(KERN_NOTICE "ext4: %s: %s\n", name, text);
}

/* ------------------------------------------------------------------------- */
/* Vnodes                                                                    */
/* ------------------------------------------------------------------------- */

/**
 * Seconds since 1970 as a FAT date and time (1980 if before)
 */
static void unix_to_fat(int64_t t, uint32_t *date, uint32_t *time) {
    if(t < 315532800)
        t = 315532800;
    int64_t days = t / 86400, s = t % 86400;
    // The civil calendar, years from March (the inverse is in vfs_syscalls.c)
    int64_t z = days + 719468;
    int64_t era = z / 146097, doe = z % 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    int64_t y = yoe + era * 400 + (m <= 2);
    if(y > 2107)
        y = 2107;
    *date = (uint32_t) ((y - 1980) << 9 | m << 5 | d);
    *time = (uint32_t) ((s / 3600) << 11 | (s / 60 % 60) << 5 | (s % 60) / 2);
}

// The size and the time of vn after a change of the file
static void refresh(vnode_t *vn, const ext4_stat_t *st) {
    node_t *n = NODE(vn);
    vn->size = st->size;
    if(st->mtime != n->mtime || vn->date == 0) {
        n->mtime = st->mtime;
        unix_to_fat(st->mtime, &vn->date, &vn->time);
    }
}

/**
 * The result r of a change of the volume (and of vn, if not NULL)
 */
static int64_t changed(vnode_t *dir, vnode_t *vn, int64_t r) {
    ext4_mnt_t *e = MNT(dir);
    e->changed = 1;
    if(vn) {
        ext4_stat_t st;
        ext4_stat(INODE(vn), &st);
        refresh(vn, &st);
    }
    if(r < 0 && ext4_is_readonly(e->fs))
        dir->mnt->readonly = 1;     // the volume is broken
    return r;
}

static int get_vnode(mount_t *m, uint32_t ino, vnode_t **out) {
    *out = vnode_find(m, ino);
    if(*out)
        return 0;
    ext4_inode_t *in;
    int r = ext4_iget(((ext4_mnt_t *) m->priv)->fs, ino, &in);
    if(r < 0)
        return r;
    ext4_stat_t st;
    ext4_stat(in, &st);
    int type = S_ISDIR(st.mode) ? FS_DIR : S_ISLNK(st.mode) ? FS_LINK : FS_FILE;
    const file_ops_t *fops = type != FS_FILE || S_ISREG(st.mode) ? &ext4_file_ops : &ext4_special_ops;
    node_t *n = kmalloc(sizeof(node_t));
    vnode_t *vn = n ? vnode_new(m, ino, type, &ext4_vnode_ops, fops, n) : NULL;
    if(vn == NULL) {
        kfree(n);
        ext4_iput(in);
        return -ENOMEM;
    }
    memset(n, 0, sizeof(*n));
    n->in = in;
    refresh(vn, &st);
    *out = vn;
    return 0;
}

static void op_release(vnode_t *vn) {
    ext4_stat_t st;
    ext4_stat(INODE(vn), &st);
    if(st.nlink == 0) {
        // The inode goes with it, and its number to another file
        pagecache_invalidate(vn);
        MNT(vn)->changed = 1;
    }
    ext4_iput(INODE(vn));
    kfree(vn->priv);
}

static int op_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    uint32_t ino;
    int r = ext4_lookup(INODE(dir), name, &ino);
    return r < 0 ? r : get_vnode(dir->mnt, ino, out);
}

static int op_readdir(vnode_t *dir, int index, vfs_dirent_t *out) {
    static const uint16_t modes[] = {0, S_IFREG, S_IFDIR, S_IFCHR, S_IFBLK, S_IFIFO, S_IFSOCK, S_IFLNK};
    node_t *n = NODE(dir);
    if(index < n->next || index == 0)
        n->next = 0, n->pos = 0;
    ext4_dirent_t *e = kmalloc(sizeof(*e));
    if(e == NULL)
        return -ENOMEM;
    int r;
    // Entries asked for in turn are found at once, also after others were removed
    while((r = ext4_readdir(n->in, &n->pos, e)) == 1 && n->next++ < index)
        ;
    if(r == 1) {
        strcpy(out->name, e->name);
        out->ino = e->ino;
        out->mode = e->type < sizeof(modes) / sizeof(*modes) ? modes[e->type] : 0;
        out->is_dir = e->type == EXT4_FT_DIR;
    }
    kfree(e);
    return r;
}

static int op_create(vnode_t *dir, const char *name, int type, uint32_t mode, vnode_t **out) {
    uint32_t ino;
    int r = ext4_create(INODE(dir), name, (type == FS_DIR ? S_IFDIR : S_IFREG) | (mode & 07777), &ino);
    r = (int) changed(dir, dir, r);
    return r < 0 ? r : get_vnode(dir->mnt, ino, out);
}

static int op_symlink(vnode_t *dir, const char *name, const char *target) {
    uint32_t ino;
    return (int) changed(dir, dir, ext4_symlink(INODE(dir), name, target, &ino));
}

static int op_link(vnode_t *dir, const char *name, vnode_t *vn) {
    return (int) changed(dir, dir, ext4_link(INODE(dir), name, INODE(vn)));
}

static int op_unlink(vnode_t *dir, const char *name, vnode_t *vn) {
    return (int) changed(dir, dir, ext4_unlink(INODE(dir), name, INODE(vn)));
}

static int op_rename(vnode_t *dir, const char *name, vnode_t *vn, vnode_t *ndir, const char *nname,
                     vnode_t *target) {
    int r = ext4_rename(INODE(dir), name, INODE(vn), INODE(ndir), nname, target ? INODE(target) : NULL);
    changed(ndir, ndir, r);
    return (int) changed(dir, dir, r);
}

static int op_truncate(vnode_t *vn, uint64_t size) {
    return (int) changed(vn, vn, ext4_truncate(INODE(vn), size));
}

static int op_chmod(vnode_t *vn, uint32_t mode) {
    return (int) changed(vn, vn, ext4_chmod(INODE(vn), mode));
}

static int op_readlink(vnode_t *vn, char *buf, int size) {
    int r = ext4_readlink(INODE(vn), buf, size);
    return r < 0 ? r : 0;
}

static void op_stat(vnode_t *vn, vfs_stat_t *st) {
    ext4_stat_t e;
    ext4_stat(INODE(vn), &e);
    st->mode = e.mode;
    st->mtime = e.mtime;
    st->nlink = e.nlink;
    st->uid = e.uid;
    st->gid = e.gid;
    st->blocks = e.blocks;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static int64_t op_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    return ext4_read(INODE(f->vn), buf, off, n);
}

static int64_t op_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    return changed(f->vn, f->vn, ext4_write(INODE(f->vn), buf, off, n));
}

// Device nodes, pipes and sockets of the system that wrote the disk
static int special_open(vfile_t *f) {
    (void) f;
    return -ENXIO;
}

static const vnode_ops_t ext4_vnode_ops = {
    .lookup = op_lookup,
    .readdir = op_readdir,
    .create = op_create,
    .unlink = op_unlink,
    .rename = op_rename,
    .truncate = op_truncate,
    .stat = op_stat,
    .chmod = op_chmod,
    .readlink = op_readlink,
    .symlink = op_symlink,
    .link = op_link,
    .release = op_release,
};

static const file_ops_t ext4_file_ops = {
    .read = op_read,
    .write = op_write,
};

static const file_ops_t ext4_special_ops = {
    .open = special_open,
    .write = op_write,          // never called: keeps the write bits in st_mode
};

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    const volume_t *vol;
    int flags;                  // EXT4_MOUNT_*
} source_t;

// 0 or -EBUSY: a part of it is mounted
static int claim(ext4_mnt_t *e) {
    const volume_t *v = &e->vol;
    int r = 0;
    mutex_lock(&mounted_lock);
    for(ext4_mnt_t *o = mounted; o; o = o->next)
        if(o->vol.dev == v->dev && o->vol.first < v->first + v->sectors && v->first < o->vol.first + o->vol.sectors)
            r = -EBUSY;
    if(r == 0) {
        e->next = mounted;
        mounted = e;
        v->dev->volumes++;
        if(v->dev->fsname[0] == 0)      // for /proc/disks; FAT puts its own there
            strcpy(v->dev->fsname, v->part ? "ext4*" : "ext4");
    }
    mutex_unlock(&mounted_lock);
    return r;
}

static void unclaim(ext4_mnt_t *e) {
    mutex_lock(&mounted_lock);
    ext4_mnt_t **link = &mounted;
    while(*link != e)
        link = &(*link)->next;
    *link = e->next;
    if(--e->vol.dev->volumes == 0 && !e->vol.dev->mounted)
        e->vol.dev->fsname[0] = 0;
    mutex_unlock(&mounted_lock);
}

static int fs_mount(mount_t *m, void *data) {
    const source_t *s = data;
    ext4_mnt_t *e = kmalloc(sizeof(*e));
    if(e == NULL)
        return -ENOMEM;
    memset(e, 0, sizeof(*e));
    e->vol = *s->vol;
    e->m = m;
    int r = claim(e);
    if(r < 0) {
        kfree(e);
        return r;
    }
    device_t *dev = e->vol.dev;
    const ext4_env_t env = {
        .ctx = e, .sectors = e->vol.sectors, .read_only = dev->write == NULL && dev->write_multi == NULL,
        .read = env_read, .write = env_write, .flush = env_flush, .alloc = env_alloc, .free = env_free,
        .now = clock_realtime_ns, .random = get_random_u32, .log = env_log,
    };
    e->fs = ext4_mount(&env, s->flags, &r);
    if(e->fs) {
        m->priv = e;
        m->readonly = ext4_is_readonly(e->fs);
        r = get_vnode(m, EXT4_ROOT_INO, &m->root);
        if(r < 0)
            ext4_unmount(e->fs);
    }
    if(r < 0) {
        unclaim(e);
        kfree(e);
    }
    return r;
}

static void fs_unmount(mount_t *m) {
    ext4_mnt_t *e = m->priv;
    ext4_unmount(e->fs);
    unclaim(e);
    kfree(e);
}

static int fs_sync(mount_t *m, int how) {
    ext4_mnt_t *e = m->priv;
    if(!ext4_is_active(e->fs))
        return ext4_is_readonly(e->fs) && e->changed ? -EIO : 0;
    int idle = how == VFS_SYNC_CLEAN || (how == VFS_SYNC_TICK && !e->changed);
    if(how != VFS_SYNC_DATA)
        e->changed = 0;
    return ext4_sync(e->fs, idle);
}

static fs_type_t ext4_fs_type = {
    .name = "ext4",
    .mount = fs_mount,
    .unmount = fs_unmount,
    .sync = fs_sync,
    .flags = FS_UNLINK_OPEN | FS_PAGE_CACHE | FS_LINKS | FS_LONG_WRITES,
};

int ext4_volume_probe(const volume_t *v, uint8_t *uuid) {
    uint8_t *sb = kmalloc(1024);
    int r = sb && (v->sectors == 0 || v->sectors >= 4) && block_read(v->dev, v->first + 2, 2, sb) == 0 &&
            ext4_probe(sb, uuid);
    kfree(sb);
    return r;
}

int ext4_mount_volume(const char *path, const volume_t *v, int replay) {
    if(!ext4_volume_probe(v, NULL))
        return -EINVAL;
    source_t s = { v, replay ? 0 : EXT4_MOUNT_NO_REPLAY };
    return vfs_mount(path, &ext4_fs_type, v->name, &s);
}

int ext4_wants_replay(const char *path) {
    int r = 0;
    mutex_lock(&mounted_lock);
    for(ext4_mnt_t *e = mounted; e; e = e->next)
        if(e->fs && strcmp(e->m->path, strcmp(path, "/") == 0 ? "" : path) == 0)
            r = ext4_needs_replay(e->fs);
    mutex_unlock(&mounted_lock);
    return r;
}

int ext4_unmount_device(device_t *dev) {
    int busy = 0;
    for(int skip = 0; ; skip = busy) {
        // The one after those that didn't go
        char path[VFS_PATH_LEN] = "", name[24];
        int n = 0;
        mutex_lock(&mounted_lock);
        for(ext4_mnt_t *e = mounted; e; e = e->next) {
            if(e->vol.dev == dev && n++ == skip) {
                strcpy(path, e->m->path);
                strcpy(name, e->vol.name);
                break;
            }
        }
        mutex_unlock(&mounted_lock);
        if(path[0] == 0)
            return busy;
        if(vfs_unmount(path) == 0) {
            printk("ext4: %s: unmounted %s\n", name, path);
        } else {
            printk(KERN_WARNING "ext4: %s: pulled out while in use (%s stays, I/O fails)\n", name, path);
            busy++;
        }
    }
}
