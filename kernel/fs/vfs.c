/*
 * Virtual file system: mount table, path walk, vnodes and open files.
 * See kernel/include/fs/vfs.h for the model.
 *
 * One tree: a filesystem is mounted on "/" (the root, path "" inside the VFS) and
 * the others inside it ("/proc", "/dev", "/tmp", "/mnt/sda"). A mount point
 * doesn't need a directory in the filesystem below it: the directories on the
 * way to a mount ("/mnt") exist by themselves, and a directory lists the mount
 * points inside it with its own entries.
 * Without a root filesystem "/" lists the mounts. /mnt (where the disks go) always exists.
 */

#include <shared/string.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <mm/pagecache.h>
#include <proc/info.h>
#include <proc/mutex.h>
#include <proc/sched.h>
#include <proc/subject.h>
#include <proc/waitq.h>
#include <proc/proc.h>
#include <shared/poll.h>
#include <shared/errno.h>
#include <shared/fcntl.h>
#include <shared/sys/stat.h>
#include <fs/devfs.h>
#include "namecache.h"

static mount_t *mounts = NULL;
static mutex_t mounts_lock = MUTEX_INIT;    // the list of mounts and their busy counters

// Mounts in use by an operation can't be unmounted: busy counter per slot
#define MAX_MOUNTS 64
static mount_t *mount_slot[MAX_MOUNTS];
static int mount_busy[MAX_MOUNTS];

/*
 * Directories that exist only for the mounts inside them ("/" without a root
 * filesystem, "/mnt", "/mnt" when the root has none): an open one uses the root
 * vnode of this pathless mount
 */
static const vnode_ops_t vdir_ops = { 0 };
static const file_ops_t vdir_fops = { 0 };

static int vdir_mount(mount_t *m, void *source) {
    (void) source;
    m->root = vnode_new(m, 1, FS_DIR, &vdir_ops, &vdir_fops, NULL);
    return m->root ? VFS_OK : VFS_ENOMEM;
}

static fs_type_t vdir_type = { .name = "vdir", .mount = vdir_mount, .flags = FS_NEWS };
static mount_t *vdir_mnt = NULL;

void vfs_init() {
    pagecache_init();
    mounts = NULL;
    memset(mount_busy, 0, sizeof(mount_busy));
    memset(mount_slot, 0, sizeof(mount_slot));
    vdir_mnt = vfs_kern_mount(&vdir_type, "vdir", NULL);
}

/* ------------------------------------------------------------------------- */
/* Paths                                                                     */
/* ------------------------------------------------------------------------- */

/**
 * Removes "." and ".." components: "/sda/a/./b/../c" -> "/sda/a/c"
 * ".." above the device gives "" (the root, the list of mounts)
 */
void vfs_normalize_path(char *path) {
    char out[VFS_PATH_LEN];
    int len = 0;
    char *p = path;
    out[0] = 0;
    while(*p) {
        while(*p == '/')
            p++;
        if(*p == 0)
            break;
        int n = 0;
        while(p[n] && p[n] != '/')
            n++;
        if(n == 1 && p[0] == '.') {
            // nothing
        } else if(n == 2 && p[0] == '.' && p[1] == '.') {
            while(len > 0 && out[len - 1] != '/')
                len--;
            if(len > 0)
                len--;  // the '/'
            out[len] = 0;
        } else {
            if(len + 1 + n >= VFS_PATH_LEN)
                break;
            out[len++] = '/';
            memcpy(out + len, p, n);
            len += n;
            out[len] = 0;
        }
        p += n;
    }
    strcpy(path, out);
}

/**
 * Absolute path of path (relative to cwd unless it starts with '/') into out
 * (VFS_PATH_LEN bytes). Returns 0 if it is too long
 */
int vfs_make_path(char *cwd, char *path, char *out) {
    int plen = strlen(path);
    if(path[0] == '/') {
        if(plen >= VFS_PATH_LEN)
            return 0;
        strcpy(out, path);
    } else {
        int clen = strlen(cwd);
        if(clen + 1 + plen >= VFS_PATH_LEN)
            return 0;
        strcpy(out, cwd);
        strcat(out, "/");
        strcat(out, path);
    }
    vfs_normalize_path(out);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Mount table                                                               */
/* ------------------------------------------------------------------------- */

static int slot_of(mount_t *m) {
    for(int i = 0; i < MAX_MOUNTS; i++)
        if(mount_slot[i] == m)
            return i;
    return -1;
}

/**
 * The mount of a normalized path (longest matching mount path), marked busy.
 * *rest: the path inside the mount ("" for its root, otherwise "/a/b")
 */
static mount_t *mount_get(const char *path, const char **rest) {
    mutex_lock(&mounts_lock);
    mount_t *best = NULL;
    for(mount_t *m = mounts; m; m = m->next) {
        if(strncmp(path, m->path, m->path_len) != 0)
            continue;
        char c = path[m->path_len];
        if(c != 0 && c != '/')
            continue;
        if(best == NULL || m->path_len > best->path_len)
            best = m;
    }
    if(best) {
        mount_busy[slot_of(best)]++;
        *rest = path + best->path_len;
    }
    mutex_unlock(&mounts_lock);
    return best;
}

static void mount_put(mount_t *m) {
    mutex_lock(&mounts_lock);
    mount_busy[slot_of(m)]--;
    mutex_unlock(&mounts_lock);
}

/**
 * Names of the mount points right inside dir (normalized, "" for the root):
 * "/mnt/sda" gives "mnt" in "" and "sda" in "/mnt". Returns how many (at most max)
 */
#define MAX_CHILDREN 16
static int mount_children(const char *dir, char names[][VFS_NAME_MAX + 1], int max) {
    int dlen = strlen(dir), n = 0;
    mutex_lock(&mounts_lock);
    for(mount_t *m = mounts; m && n < max; m = m->next) {
        if(m->path_len <= dlen || strncmp(m->path, dir, dlen) != 0 || m->path[dlen] != '/')
            continue;
        const char *c = m->path + dlen + 1;
        int len = 0;
        while(c[len] && c[len] != '/')
            len++;
        if(len == 0 || len > VFS_NAME_MAX)
            continue;
        int dup = 0;
        for(int i = 0; i < n && !dup; i++)
            dup = (strncmp(names[i], c, len) == 0 && names[i][len] == 0);
        if(dup)
            continue;
        memcpy(names[n], c, len);
        names[n][len] = 0;
        n++;
    }
    mutex_unlock(&mounts_lock);
    return n;
}

static int has_root() {
    mutex_lock(&mounts_lock);
    int r = 0;
    for(mount_t *m = mounts; m && !r; m = m->next)
        r = (m->path_len == 0);
    mutex_unlock(&mounts_lock);
    return r;
}

static int is_mount_point(const char *path) {
    mutex_lock(&mounts_lock);
    int r = 0;
    for(mount_t *m = mounts; m && !r; m = m->next)
        if(strcmp(m->path, path) == 0)
            r = 1;
    mutex_unlock(&mounts_lock);
    return r;
}

// Something about vn is different: its contents, the names in it, its own name
static void changed(vnode_t *vn) {
    if(vn)
        sigsrc_notify(&vn->src, H_SIGNAL_CHANGED);
}

static int walk(mount_t *m, const char *rest, vnode_t **out);

// A filesystem came to p or left it: the directory around shows another list
static void tell_around(const char *p) {
    changed(vdir_mnt->root);
    char dir[VFS_PATH_LEN];
    strcpy(dir, p);
    int n = strlen(dir);
    if(n == 0)
        return;                     // the root itself
    while(dir[n] != '/')
        n--;
    dir[n] = 0;
    const char *rest;
    mount_t *m = mount_get(dir, &rest);
    if(m == NULL)
        return;
    vnode_t *vn;
    mutex_lock(m->lock);
    if(walk(m, rest, &vn) == VFS_OK) {
        changed(vn);
        vnode_put(vn);
    }
    mutex_unlock(m->lock);
    mount_put(m);
}

/**
 * Creates a mount and runs the driver's mount function. NULL on error (*err)
 */
static mount_t *mount_create(const char *path, fs_type_t *type, const char *source, void *data, int *err) {
    mount_t *m = kmalloc(sizeof(mount_t));
    if(m == NULL) {
        *err = VFS_ENOMEM;
        return NULL;
    }
    memset(m, 0, sizeof(mount_t));
    strcpy(m->path, path);
    m->path_len = strlen(path);
    strlcpy(m->source, source ? source : type->name, sizeof(m->source));
    strlcpy(m->fsname, type->name, sizeof(m->fsname));
    m->type = type;
    m->own_lock = (mutex_t) MUTEX_INIT;
    m->lock = type->lock ? type->lock : &m->own_lock;

    mutex_lock(m->lock);
    int r = type->mount(m, data);
    mutex_unlock(m->lock);
    if(r < 0 || m->root == NULL) {
        kfree(m);
        *err = r < 0 ? r : VFS_EINVAL;
        return NULL;
    }
    *err = VFS_OK;
    return m;
}

mount_t *vfs_kern_mount(fs_type_t *type, const char *source, void *data) {
    int err;
    return mount_create("", type, source, data, &err);
}

/**
 * Attaches a filesystem to path. source names it in /proc/mounts, data goes to
 * the driver (FAT: the device)
 */
int vfs_mount(const char *path, fs_type_t *type, const char *source, void *data) {
    char p[VFS_PATH_LEN];
    if(strlen(path) >= VFS_PATH_LEN)
        return VFS_EINVAL;
    strcpy(p, path);
    vfs_normalize_path(p);
    if(type == NULL || type->mount == NULL)
        return VFS_EINVAL;
    if(is_mount_point(p) || (p[0] == 0 && has_root()))
        return VFS_EBUSY;

    int r;
    mount_t *m = mount_create(p, type, source, data, &r);
    if(m == NULL)
        return r;

    mutex_lock(&mounts_lock);
    int slot = slot_of(NULL);
    if(slot < 0) {
        mutex_unlock(&mounts_lock);
        mutex_lock(m->lock);
        vnode_put(m->root);
        if(type->unmount)
            type->unmount(m);
        mutex_unlock(m->lock);
        kfree(m);
        return VFS_ENOMEM;
    }
    mount_slot[slot] = m;
    mount_busy[slot] = 0;
    // Keep the list in mount order (the root lists them in this order)
    mount_t **tail = &mounts;
    while(*tail)
        tail = &(*tail)->next;
    *tail = m;
    mutex_unlock(&mounts_lock);
    system_news(H_SIGNAL_MOUNTS);
    tell_around(p);
    return VFS_OK;
}

// Whether only open directories use the vnodes of m, besides the mount its root (mount lock held)
static int only_dirs_open(mount_t *m) {
    int refs = 0;
    for(int i = 0; i < VNODE_BUCKETS; i++)
        for(vnode_t *vn = m->vnodes[i]; vn; vn = vn->next) {
            if(vn->type != FS_DIR)
                return 0;
            refs += vn->refs;
        }
    return m->open_files == m->open_dirs && refs == m->open_dirs + 1;
}

/**
 * The filesystem of m goes away while directories are open on it: they become like
 * deleted ones, and m stays, without its driver, until the last is closed. Who watches
 * a directory must not keep the disk (mount lock held)
 */
static void abandon_dirs(mount_t *m) {
    for(int i = 0; i < VNODE_BUCKETS; i++)
        for(vnode_t *vn = m->vnodes[i]; vn; vn = vn->next) {
            if(vn->ops && vn->ops->release)
                vn->ops->release(vn);
            vn->ops = &vdir_ops;
            vn->fops = &vdir_fops;
            vn->priv = NULL;
            vn->removed = 1;
            changed(vn);
        }
}

/**
 * Detaches a filesystem: refused while files are open on it or an operation
 * is running (EBUSY). Open directories don't count
 */
int vfs_unmount(const char *path) {
    char p[VFS_PATH_LEN];
    if(strlen(path) >= VFS_PATH_LEN)
        return VFS_EINVAL;
    strcpy(p, path);
    vfs_normalize_path(p);

    // Lock order: the lock of a mount, then mounts_lock (procfs reads the mount
    // list with its own lock held)
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL || *rest != 0) {
        if(m)
            mount_put(m);
        return VFS_ENOENT;
    }
    mutex_lock(m->lock);
    names_forget_mount(m);
    mutex_lock(&mounts_lock);
    // Only this call may use it
    if(mount_busy[slot_of(m)] != 1 || !only_dirs_open(m)) {
        mount_busy[slot_of(m)]--;
        mutex_unlock(&mounts_lock);
        mutex_unlock(m->lock);
        return VFS_EBUSY;
    }
    mount_t **link = &mounts;
    while(*link != m)
        link = &(*link)->next;
    *link = m->next;
    mount_busy[slot_of(m)] = 0;
    mount_slot[slot_of(m)] = NULL;
    mutex_unlock(&mounts_lock);
    // First why, then what: who follows both knows that a disk went, not only a directory
    system_news(H_SIGNAL_MOUNTS);
    abandon_dirs(m);
    vnode_put(m->root);
    if(m->type->unmount)
        m->type->unmount(m);
    pagecache_invalidate_mount(m);
    m->type = &vdir_type;
    int in_use = m->gone = m->open_files > 0;
    mutex_unlock(m->lock);
    if(!in_use)
        kfree(m);
    tell_around(p);
    return VFS_OK;
}

void vfs_mounts_list(info_buf_t *b) {
    mutex_lock(&mounts_lock);
    for(mount_t *m = mounts; m; m = m->next) {
        mx_mount_record_t *r = info_next(b);
        if(r == NULL)
            continue;
        strlcpy(r->source, m->source, sizeof(r->source));
        strlcpy(r->type, m->fsname, sizeof(r->type));
        strlcpy(r->path, m->path[0] ? m->path : "/", sizeof(r->path));
        r->flags = m->readonly ? MX_MOUNT_READ_ONLY : 0;
    }
    mutex_unlock(&mounts_lock);
}

/**
 * st_dev of the files of a mount: its slot in the table + 1 (pathless mounts:
 * pipes, sockets get numbers from their name)
 */
uint64_t vfs_mount_dev(mount_t *m) {
    mutex_lock(&mounts_lock);
    int slot = slot_of(m);
    mutex_unlock(&mounts_lock);
    if(slot >= 0)
        return slot + 1;
    uint64_t h = 0;
    for(const char *c = m->fsname; *c; c++)
        h = h * 31 + (uint8_t) *c;
    return 0x100 + h % 0x100;
}

/**
 * st_mode of a file of mount m (no permissions are kept: fixed bits by type).
 * vn: the vnode if there is one (devfs tells the kind of device from it)
 */
static uint32_t mode_of(mount_t *m, int type, const file_ops_t *fops, vnode_t *vn) {
    uint32_t mode;
    if(type == FS_DIR)
        mode = S_IFDIR | 0755;
    else if(type == FS_LINK)
        return S_IFLNK | 0777;
    else if(m->type == &devfs_type)
        mode = vn ? devfs_mode(vn) : (S_IFCHR | 0666);
    else if(strcmp(m->fsname, "pipefs") == 0)
        mode = S_IFIFO | 0600;
    else if(strcmp(m->fsname, "sockfs") == 0)
        mode = S_IFSOCK | 0777;
    else if(strcmp(m->fsname, "devpts") == 0)
        mode = S_IFCHR | 0620;
    else if(strcmp(m->fsname, "tmpfs") == 0)
        mode = S_IFREG | 0644;
    else
        mode = S_IFREG | 0755;      // FAT (like the vfat default)
    if(S_ISREG(mode) && (fops == NULL || fops->write == NULL))
        mode &= ~0222;              // procfs, /dev/pci
    if(m->readonly)
        mode &= ~0222;
    return mode;
}

static uint32_t node_mode(vnode_t *vn) {
    return mode_of(vn->mnt, vn->type, vn->fops, vn);
}

/**
 * The inverse is fat_to_unix in vfs_syscalls.c
 */
void unix_to_fat(int64_t t, uint32_t *date, uint32_t *time) {
    if(t < 315532800)
        t = 315532800;      // 1980-01-01
    if(t > 4354819199)
        t = 4354819199;     // 2107-12-31 23:59:59
    int64_t days = t / 86400, s = t % 86400;
    // The civil calendar, years from March
    int64_t z = days + 719468;
    int64_t era = z / 146097, doe = z % 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    int64_t y = yoe + era * 400 + (m <= 2);
    *date = (uint32_t) ((y - 1980) << 9 | m << 5 | d);
    *time = (uint32_t) ((s / 3600) << 11 | (s / 60 % 60) << 5 | (s % 60) / 2);
}

/**
 * What a stat of vn tells (mount lock held); not st->dev
 */
static void fill_stat(vnode_t *vn, vfs_stat_t *st) {
    memset(st, 0, sizeof(*st));
    st->type = vn->type;
    st->size = vn->size;
    st->ino = vn->ino;
    st->date = vn->date;
    st->time = vn->time;
    st->mode = node_mode(vn);
    if(vn->ops && vn->ops->stat)
        vn->ops->stat(vn, st);
    if(vn->mnt->readonly && vn->type != FS_LINK)
        st->mode &= ~0222;
}

/**
 * Inode number of a directory without a vnode (the way to a mount): from its path
 */
static uint64_t path_ino(const char *p) {
    uint64_t h = 1469598103934665603ULL;
    for(; *p; p++)
        h = (h ^ (uint8_t) *p) * 1099511628211ULL;
    return h | 1;
}

/* ------------------------------------------------------------------------- */
/* Vnodes (mount lock held)                                                  */
/* ------------------------------------------------------------------------- */

vnode_t *vnode_find(mount_t *m, uint64_t ino) {
    for(vnode_t *vn = m->vnodes[ino % VNODE_BUCKETS]; vn; vn = vn->next) {
        if(vn->ino == ino && !vn->removed) {
            vn->refs++;
            return vn;
        }
    }
    return NULL;
}

vnode_t *vnode_new(mount_t *m, uint64_t ino, int type, const vnode_ops_t *ops,
                   const file_ops_t *fops, void *priv) {
    vnode_t *vn = kmalloc(sizeof(vnode_t));
    if(vn == NULL)
        return NULL;
    memset(vn, 0, sizeof(vnode_t));
    vn->mnt = m;
    vn->ino = ino;
    vn->type = type;
    vn->refs = 1;
    vn->ops = ops;
    vn->fops = fops;
    vn->priv = priv;
    vn->next = m->vnodes[ino % VNODE_BUCKETS];
    m->vnodes[ino % VNODE_BUCKETS] = vn;
    m->live++;
    return vn;
}

void vnode_ref(vnode_t *vn) {
    if(vn)
        vn->refs++;
}

void vnode_put(vnode_t *vn) {
    if(vn == NULL || --vn->refs > 0)
        return;
    mount_t *m = vn->mnt;
    m->live--;
    for(vnode_t **link = &m->vnodes[vn->ino % VNODE_BUCKETS]; *link; link = &(*link)->next) {
        if(*link == vn) {
            *link = vn->next;
            break;
        }
    }
    if(vn->ops && vn->ops->release)
        vn->ops->release(vn);
    kfree(vn);
}

/* ------------------------------------------------------------------------- */
/* Path walk (mount lock held)                                               */
/* ------------------------------------------------------------------------- */

/**
 * Copies the next component of *p into name and moves *p after it.
 * Returns 0 at the end of the path, < 0 if a component is too long
 */
static int next_component(const char **p, char *name) {
    const char *s = *p;
    while(*s == '/')
        s++;
    if(*s == 0)
        return 0;
    int n = 0;
    while(s[n] && s[n] != '/')
        n++;
    if(n > VFS_NAME_MAX)
        return VFS_EINVAL;
    memcpy(name, s, n);
    name[n] = 0;
    *p = s + n;
    return 1;
}

static int is_last_component(const char *p) {
    while(*p == '/')
        p++;
    return *p == 0;
}

/**
 * Vnode of rest (path inside the mount), referenced
 */
static int walk(mount_t *m, const char *rest, vnode_t **out) {
    char name[VFS_NAME_MAX + 1];
    vnode_t *vn = m->root;
    vnode_ref(vn);
    int r;
    while((r = next_component(&rest, name)) > 0) {
        if(vn->type != FS_DIR || vn->ops->lookup == NULL) {
            vnode_put(vn);
            return VFS_ENOTDIR;
        }
        vnode_t *child = NULL;
        r = names_lookup(vn, name, &child);
        vnode_put(vn);
        if(r < 0)
            return r;
        vn = child;
    }
    if(r < 0) {
        vnode_put(vn);
        return r;
    }
    *out = vn;
    return VFS_OK;
}

/**
 * Directory that holds the last component of rest (referenced) and that name
 */
static int walk_parent(mount_t *m, const char *rest, vnode_t **dir, char *last) {
    char name[VFS_NAME_MAX + 1];
    vnode_t *vn = m->root;
    vnode_ref(vn);
    int r;
    while((r = next_component(&rest, name)) > 0) {
        if(vn->type != FS_DIR) {
            vnode_put(vn);
            return VFS_ENOTDIR;
        }
        if(is_last_component(rest)) {
            strcpy(last, name);
            *dir = vn;
            return VFS_OK;
        }
        vnode_t *child = NULL;
        r = names_lookup(vn, name, &child);
        vnode_put(vn);
        if(r < 0)
            return r;
        vn = child;
    }
    vnode_put(vn);
    return r < 0 ? r : VFS_EBUSY;     // the root of the mount itself
}

/**
 * Copy of a path, normalized. Returns 0 if it is too long
 */
static int prepare(const char *path, char *out) {
    if(path == NULL || strlen(path) >= VFS_PATH_LEN)
        return 0;
    strcpy(out, path);
    vfs_normalize_path(out);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Symbolic links                                                            */
/* ------------------------------------------------------------------------- */

#define MAX_LINKS   40      // of one path, like Linux

/**
 * The first symbolic link on the way rest (inside m; mount lock held). 1: *out
 * is the link (referenced), *start and *end its place in rest with the '/'
 * before it. 0: none, or the way ends early (the operation finds the error)
 */
static int find_link(mount_t *m, const char *rest, int follow_last, vnode_t **out, int *start, int *end) {
    char name[VFS_NAME_MAX + 1];
    const char *p = rest;
    vnode_t *vn = m->root;
    vnode_ref(vn);
    while(1) {
        const char *before = p;
        if(vn->type != FS_DIR || vn->ops->lookup == NULL || next_component(&p, name) <= 0)
            break;
        vnode_t *child = NULL;
        int r = names_lookup(vn, name, &child);
        vnode_put(vn);
        if(r < 0)
            return 0;
        vn = child;
        if(vn->type == FS_LINK && (follow_last || !is_last_component(p))) {
            *out = vn;
            *start = (int) (before - rest);
            *end = (int) (p - rest);
            return 1;
        }
    }
    vnode_put(vn);
    return 0;
}

int vfs_resolve(char *path, int follow_last) {
    char target[VFS_PATH_LEN] = "", next[VFS_PATH_LEN];
    for(int n = 0; n <= MAX_LINKS; n++) {
        const char *rest;
        mount_t *m = mount_get(path, &rest);
        if(m == NULL)
            return VFS_OK;
        vnode_t *vn;
        int start = 0, end = 0, found = 0, r = 0;
        if(m->type->flags & FS_LINKS) {
            mutex_lock(m->lock);
            found = find_link(m, rest, follow_last, &vn, &start, &end);
            if(found) {
                r = vn->ops->readlink(vn, target, sizeof(target));
                vnode_put(vn);
            }
            mutex_unlock(m->lock);
        }
        // "<directory>/link<after>" becomes "<directory>/<target><after>", or
        // "<target><after>". There is no other link in <directory>, so a ".." of
        // the target can be resolved in the text
        int head = found && target[0] == '/' ? 0 : m->path_len + start;
        mount_put(m);
        if(!found || r < 0)
            return r;
        const char *after = rest + end;
        int tlen = strlen(target), alen = strlen(after);
        if(tlen == 0)
            return VFS_ENOENT;
        if(head + 1 + tlen + alen >= VFS_PATH_LEN)
            return VFS_ENAMETOOLONG;
        memcpy(next, path, head);
        next[head] = '/';
        memcpy(next + head + 1, target, tlen);
        memcpy(next + head + 1 + tlen, after, alen + 1);
        vfs_normalize_path(next);
        strcpy(path, next);
    }
    return -ELOOP;
}

/**
 * prepare and vfs_resolve: 0 or -errno
 */
static int prepare_links(char *path, char *out, int follow_last) {
    return prepare(path, out) ? vfs_resolve(out, follow_last) : VFS_EINVAL;
}

/* ------------------------------------------------------------------------- */
/* Operations by path                                                        */
/* ------------------------------------------------------------------------- */

static int stat_path(const char *p, vfs_stat_t *st);

static int do_stat(char *path, vfs_stat_t *st, int follow) {
    char p[VFS_PATH_LEN];
    int l = prepare_links(path, p, follow);
    if(l < 0)
        return l;
    if(!subject_path_visible(p))
        return VFS_EACCES;
    int r = stat_path(p, st);
    if(r == VFS_OK && (st->mode & 0222) && subject_path_check(p, H_SUBJECT_PATH_WRITE) < 0)
        st->mode &= ~0222;
    return r;
}

int vfs_stat(char *path, vfs_stat_t *st) {
    return do_stat(path, st, 1);
}

int vfs_lstat(char *path, vfs_stat_t *st) {
    return do_stat(path, st, 0);
}

// p is normalized, the path rules were checked
static int stat_path(const char *p, vfs_stat_t *st) {
    memset(st, 0, sizeof(*st));
    char kids[1][VFS_NAME_MAX + 1];
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL) {
        // No root filesystem: "/" and the directories on the way to the mounts
        if(p[0] == 0 || strcmp(p, "/mnt") == 0 || mount_children(p, kids, 1) > 0) {
            st->type = FS_DIR;
            st->mode = S_IFDIR | 0755;
            st->ino = path_ino(p);
            return VFS_OK;
        }
        return VFS_ENOENT;
    }
    mutex_lock(m->lock);
    vnode_t *vn;
    int r = walk(m, rest, &vn);
    if(r == VFS_OK) {
        fill_stat(vn, st);
        vnode_put(vn);
    }
    mutex_unlock(m->lock);
    if(r == VFS_OK)
        st->dev = vfs_mount_dev(m);
    mount_put(m);
    if(r < 0 && (strcmp(p, "/mnt") == 0 || mount_children(p, kids, 1) > 0)) {
        // A directory on the way to a mount point ("/mnt" for "/mnt/sda")
        memset(st, 0, sizeof(*st));
        st->type = FS_DIR;
        st->mode = S_IFDIR | 0755;
        st->ino = path_ino(p);
        r = VFS_OK;
    }
    return r;
}

/**
 * FS_FILE, FS_DIR or FS_NULL
 */
int vfs_type(char *path) {
    vfs_stat_t st;
    if(vfs_stat(path, &st) < 0)
        return FS_NULL;
    return st.type;
}

/**
 * The driver's entry at pos, with ino and mode filled in (mount lock held)
 */
static int drv_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    memset(out, 0, sizeof(*out));
    int r = dir->ops->readdir(dir, pos, out);
    if(r != 1)
        return r;
    if(out->next == 0)
        out->next = pos + 1;
    vnode_t *c = NULL;
    if(out->ino == 0 && dir->ops->lookup && dir->ops->lookup(dir, out->name, &c) == VFS_OK) {
        // The driver doesn't give inode numbers (procfs, devfs): its vnode does
        out->ino = c->ino;
        out->mode = node_mode(c);
        vnode_put(c);
        return 1;
    }
    if(out->ino == 0)
        out->ino = path_ino(out->name);
    if(out->mode == 0)
        out->mode = mode_of(dir->mnt, out->is_dir ? FS_DIR : FS_FILE, dir->fops, NULL);
    return 1;
}

/**
 * The entry of a directory at pos (0: the first one, then out->next). "/" lists the mounts.
 * Returns 1 if it exists, 0 after the last one, < 0 on errors
 */
static int readdir_path(const char *p, uint64_t pos, vfs_dirent_t *out);

int vfs_readdir(char *path, uint64_t pos, vfs_dirent_t *out) {
    char p[VFS_PATH_LEN];
    int l = prepare_links(path, p, 1);
    if(l < 0)
        return l;
    if(subject_path_check(p, H_SUBJECT_PATH_LIST) < 0)
        return VFS_EACCES;
    return readdir_path(p, pos, out);
}

// Positions of the mount points in a directory: after all the driver's ones
#define POS_MOUNTS  (1ULL << 62)

// p is normalized, the path rules were checked (an open directory: when it was opened)
static int readdir_path(const char *p, uint64_t pos, vfs_dirent_t *out) {
    // The way there again for each entry, and all directories one after the other: only a
    // directory with mount points in it comes here (vfs_readdir_file)
    static char kids[MAX_CHILDREN][VFS_NAME_MAX + 1];
    static mutex_t kids_lock = MUTEX_INIT;
    mutex_lock(&kids_lock);
    int nk = mount_children(p, kids, MAX_CHILDREN);

    // The entries of the filesystem, then the mount points that are not one of them
    int r = 0;
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m && pos < POS_MOUNTS) {
        mutex_lock(m->lock);
        vnode_t *vn;
        r = walk(m, rest, &vn);
        if(r == VFS_OK) {
            if(vn->type != FS_DIR || vn->ops->readdir == NULL) {
                r = VFS_ENOTDIR;
            } else {
                // Skip the entries that a mount point hides
                int hidden;
                do {
                    hidden = 0;
                    r = drv_readdir(vn, pos, out);
                    for(int k = 0; k < nk && r == 1 && !hidden; k++)
                        hidden = (strcmp(out->name, kids[k]) == 0);
                    pos = out->next;
                } while(hidden);
            }
            vnode_put(vn);
        }
        mutex_unlock(m->lock);
    }
    if(m)
        mount_put(m);
    if(r < 0 && nk == 0 && strcmp(p, "/mnt") == 0)
        r = 0;      // where disks are mounted: always there
    if(r == 1 || (r < 0 && nk == 0) || nk == 0) {
        mutex_unlock(&kids_lock);
        return (m == NULL && nk == 0) ? ((p[0] == 0 || strcmp(p, "/mnt") == 0) ? 0 : VFS_ENOENT) : r;
    }
    // A mount point (r == 0: after the entries, r < 0: a directory on the way to a mount)
    uint64_t k = pos < POS_MOUNTS ? 0 : pos - POS_MOUNTS;
    if(k < (uint64_t) nk) {
        memset(out, 0, sizeof(*out));
        out->next = POS_MOUNTS + k + 1;
        strcpy(out->name, kids[k]);
        out->is_dir = 1;
        out->mode = S_IFDIR | 0755;
        // The root of what is mounted there, or a directory on the way to one
        char kp[VFS_PATH_LEN];
        if(strlen(p) + 1 + strlen(kids[k]) < VFS_PATH_LEN) {
            strcpy(kp, p);
            strcat(kp, "/");
            strcat(kp, kids[k]);
            out->ino = path_ino(kp);
        } else {
            out->ino = path_ino(kids[k]);
        }
        r = 1;
    } else {
        r = 0;
    }
    mutex_unlock(&kids_lock);
    return r;
}

/**
 * A new name: a file or directory, or a symbolic link to target
 */
static int create(char *path, int type, uint32_t mode, const char *target) {
    char p[VFS_PATH_LEN];
    char last[VFS_NAME_MAX + 1];
    int l = prepare_links(path, p, 0);
    if(l < 0)
        return l;
    if(p[0] == 0)
        return VFS_EEXIST;
    if(subject_name_check(p) < 0)
        return VFS_EACCES;
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL)
        return VFS_ENOENT;
    mutex_lock(m->lock);
    vnode_t *dir;
    int r = walk_parent(m, rest, &dir, last);
    if(r == VFS_OK) {
        if(m->readonly)
            r = VFS_EROFS;
        else if(type == FS_LINK)
            r = dir->ops->symlink ? dir->ops->symlink(dir, last, target) : -EPERM;
        else if(dir->ops->create == NULL)
            r = VFS_EACCES;
        else {
            vnode_t *vn = NULL;
            r = dir->ops->create(dir, last, type, mode, &vn);
            if(r == VFS_OK) {
                names_added(dir, last, vn);
                vnode_put(vn);
            }
        }
        if(r == VFS_OK && type == FS_LINK)
            names_added(dir, last, NULL);
        if(r == VFS_OK)
            changed(dir);
        vnode_put(dir);
    } else if(r == VFS_EBUSY) {
        r = VFS_EEXIST;
    }
    mutex_unlock(m->lock);
    mount_put(m);
    return r;
}

int vfs_mkdir(char *path, uint32_t mode) {
    return create(path, FS_DIR, mode, NULL);
}

int vfs_touch(char *path) {
    return create(path, FS_FILE, 0644, NULL);
}

int vfs_symlink(char *path, const char *target) {
    return create(path, FS_LINK, 0777, target);
}

/**
 * link(2): a second name of the file oldpath, on the same mount. Who may use
 * the new name may use the file, so the caller needs all rights to it
 */
int vfs_link(char *oldpath, char *newpath) {
    char po[VFS_PATH_LEN], pn[VFS_PATH_LEN];
    char last[VFS_NAME_MAX + 1];
    int r = prepare_links(oldpath, po, 0);
    if(r == VFS_OK)
        r = prepare_links(newpath, pn, 0);
    if(r < 0)
        return r;
    if(subject_path_check(po, H_SUBJECT_PATH_READ | H_SUBJECT_PATH_WRITE) < 0 || subject_name_check(pn) < 0)
        return VFS_EACCES;
    const char *ro, *rn;
    mount_t *m = mount_get(po, &ro);
    if(m == NULL)
        return VFS_ENOENT;
    mount_t *mn = mount_get(pn, &rn);
    if(mn != m) {
        if(mn)
            mount_put(mn);
        mount_put(m);
        return VFS_EXDEV;
    }
    mutex_lock(m->lock);
    vnode_t *vn = NULL, *dir = NULL;
    r = walk(m, ro, &vn);
    if(r == VFS_OK)
        r = walk_parent(m, rn, &dir, last);
    if(r == VFS_EBUSY)
        r = VFS_EEXIST;             // the root of the mount
    if(r == VFS_OK) {
        if(m->readonly)
            r = VFS_EROFS;
        else if(dir->ops->link == NULL || vn->type == FS_DIR)
            r = -EPERM;
        else if((r = dir->ops->link(dir, last, vn)) == VFS_OK) {
            names_added(dir, last, vn);
            changed(dir);
        }
    }
    vnode_put(dir);
    vnode_put(vn);
    mutex_unlock(m->lock);
    mount_put(m);
    mount_put(m);
    return r;
}

int vfs_readlink(char *path, char *buf, int size) {
    char p[VFS_PATH_LEN];
    vfs_stat_t st;
    int r = prepare_links(path, p, 0);
    if(r < 0)
        return r;
    if(!subject_path_visible(p))
        return VFS_EACCES;
    if((r = stat_path(p, &st)) < 0)
        return r;
    if(st.type != FS_LINK)
        return VFS_EINVAL;
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL)
        return VFS_ENOENT;
    mutex_lock(m->lock);
    vnode_t *vn;
    r = walk(m, rest, &vn);
    if(r == VFS_OK) {
        r = vn->type == FS_LINK ? vn->ops->readlink(vn, buf, size) : VFS_EINVAL;
        vnode_put(vn);
    }
    mutex_unlock(m->lock);
    mount_put(m);
    return r;
}

// What chmod or utimensat changes
typedef struct {
    int is_time;
    uint32_t mode;
    int64_t sec;
    uint32_t nsec;
} change_t;

static int keeps(vnode_t *vn, const change_t *c) {
    return vn->ops && (c->is_time ? vn->ops->utime != NULL : vn->ops->chmod != NULL);
}

/**
 * Changes vn (mount lock held). allowed: the caller may write it. Where nothing of
 * it is kept (permissions on FAT and tmpfs, both in /proc and /dev) it is a success
 */
static int change_vnode(vnode_t *vn, const change_t *c, int allowed) {
    const vnode_ops_t *ops = vn->ops;
    if(!keeps(vn, c))
        return VFS_OK;
    if(!allowed)
        return VFS_EACCES;
    if(vn->mnt->readonly)
        return VFS_EROFS;
    int r = c->is_time ? ops->utime(vn, c->sec, c->nsec) : ops->chmod(vn, c->mode);
    if(r == VFS_OK)
        changed(vn);
    return r;
}

static int change_path(char *path, const change_t *c, int follow) {
    char p[VFS_PATH_LEN];
    vfs_stat_t st;
    int r = prepare_links(path, p, follow);
    if(r < 0)
        return r;
    if(!subject_path_visible(p))
        return VFS_EACCES;
    if((r = stat_path(p, &st)) < 0)
        return r;
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL)
        return VFS_OK;
    mutex_lock(m->lock);
    vnode_t *vn;
    if(walk(m, rest, &vn) == VFS_OK) {
        r = change_vnode(vn, c, subject_path_check(p, H_SUBJECT_PATH_WRITE) == 0);
        vnode_put(vn);
    }
    mutex_unlock(m->lock);
    mount_put(m);
    return r;
}

/**
 * Of a file open for writing, or a directory the caller may write
 */
static int change_file(vfile_t *f, const change_t *c) {
    if(f == NULL)
        return -EBADF;
    vnode_t *vn = f->vn;
    if(!keeps(vn, c))
        return VFS_OK;      // (a pipe or a socket: not through the lock of its mount)
    int allowed = !subject_current() || (f->mode & VFS_WRITE) ||
                  ((f->mode & VFS_DIR) && subject_path_check(f->path, H_SUBJECT_PATH_WRITE) == 0);
    mutex_lock(vn->mnt->lock);
    int r = change_vnode(vn, c, allowed);
    mutex_unlock(vn->mnt->lock);
    return r;
}

int vfs_chmod(char *path, uint32_t mode) {
    change_t c = {.mode = mode};
    return change_path(path, &c, 1);
}

int vfs_fchmod(vfile_t *f, uint32_t mode) {
    change_t c = {.mode = mode};
    return change_file(f, &c);
}

/**
 * Sets the time of the last change of a file; follow: not of a symbolic link itself
 */
int vfs_utime(char *path, int64_t sec, uint32_t nsec, int follow) {
    change_t c = {.is_time = 1, .sec = sec, .nsec = nsec};
    return change_path(path, &c, follow);
}

int vfs_futime(vfile_t *f, int64_t sec, uint32_t nsec) {
    change_t c = {.is_time = 1, .sec = sec, .nsec = nsec};
    return change_file(f, &c);
}

/**
 * Deletes a file or an empty directory. Files that are open and mount points
 * can't be deleted (EBUSY)
 */
int vfs_delete(char *path) {
    return vfs_remove(path, 0);
}

/**
 * The driver has deleted vn (r == VFS_OK). A directory can be open then: programs that
 * delete a tree remove each directory while they still read it. It was empty, so
 * nothing of the disk is needed for it any more; only vn must not be found again when a
 * new file gets its inode number (FAT: the place of the entry)
 */
static void dir_removed(vnode_t *vn, int r) {
    if(vn && r == VFS_OK && vn->type == FS_DIR)
        vn->removed = 1;
}

/**
 * Directories on the way to a mount point ("/mnt" for "/mnt/sda") can't be
 * removed or renamed
 */
static int has_mounts_inside(const char *p) {
    char kids[1][VFS_NAME_MAX + 1];
    return mount_children(p, kids, 1) > 0;
}

int vfs_remove(char *path, int how) {
    char p[VFS_PATH_LEN];
    char last[VFS_NAME_MAX + 1];
    int l = prepare_links(path, p, 0);
    if(l < 0)
        return l;
    if(!(how & VFS_RM_KERNEL) && subject_name_check(p) < 0)
        return VFS_EACCES;
    how &= ~VFS_RM_KERNEL;
    if(p[0] == 0 || is_mount_point(p) || has_mounts_inside(p))
        return how == VFS_RM_FILE ? VFS_EISDIR : VFS_EBUSY;
    const char *rest;
    mount_t *m = mount_get(p, &rest);
    if(m == NULL)
        return VFS_ENOENT;
    mutex_lock(m->lock);
    vnode_t *dir;
    int r = walk_parent(m, rest, &dir, last);
    if(r == VFS_OK) {
        vnode_t *vn = NULL;
        r = names_lookup(dir, last, &vn);
        if(r == VFS_OK) {
            names_forget(vn);
            if(how == VFS_RM_FILE && vn->type == FS_DIR)
                r = VFS_EISDIR;
            else if(how == VFS_RM_DIR && vn->type != FS_DIR)
                r = VFS_ENOTDIR;
            else if(m->readonly)
                r = VFS_EROFS;
            else if(dir->ops->unlink == NULL)
                r = VFS_EACCES;
            else if(vn->refs > 1 && vn->type != FS_DIR && !(m->type->flags & FS_UNLINK_OPEN))
                r = VFS_EBUSY;
            else {
                pagecache_invalidate(vn);
                r = dir->ops->unlink(dir, last, vn);
                dir_removed(vn, r);
                if(r == VFS_OK) {
                    changed(dir);
                    changed(vn);
                }
            }
            vnode_put(vn);
        }
        vnode_put(dir);
    }
    mutex_unlock(m->lock);
    mount_put(m);
    return r;
}

/**
 * rename(2): oldpath gets the name newpath, replacing what is there (a file by
 * a file, an empty directory by a directory). Both on the same mount (EXDEV)
 */
int vfs_rename(char *oldpath, char *newpath, int flags) {
    char po[VFS_PATH_LEN], pn[VFS_PATH_LEN];
    char oname[VFS_NAME_MAX + 1], nname[VFS_NAME_MAX + 1];
    int l = prepare_links(oldpath, po, 0);
    if(l == VFS_OK)
        l = prepare_links(newpath, pn, 0);
    if(l < 0)
        return l;
    if(subject_name_check(po) < 0 || subject_name_check(pn) < 0)
        return VFS_EACCES;
    if(po[0] == 0 || pn[0] == 0 || is_mount_point(po) || is_mount_point(pn) ||
       has_mounts_inside(po) || has_mounts_inside(pn))
        return VFS_EBUSY;
    // A directory can't go inside itself
    int lo = strlen(po);
    if(strncmp(pn, po, lo) == 0 && pn[lo] == '/')
        return VFS_EINVAL;

    const char *ro, *rn;
    mount_t *m = mount_get(po, &ro);
    if(m == NULL)
        return VFS_ENOENT;
    mount_t *mn = mount_get(pn, &rn);
    if(mn != m) {
        if(mn)
            mount_put(mn);
        mount_put(m);
        return mn ? VFS_EXDEV : VFS_ENOENT;
    }
    mutex_lock(m->lock);
    vnode_t *odir = NULL, *ndir = NULL, *vn = NULL, *target = NULL;
    int r = walk_parent(m, ro, &odir, oname);
    if(r == VFS_OK)
        r = walk_parent(m, rn, &ndir, nname);
    if(r == VFS_OK)
        r = names_lookup(odir, oname, &vn);
    if(r == VFS_OK) {
        r = ndir->ops->lookup ? names_lookup(ndir, nname, &target) : VFS_ENOENT;
        if(r == VFS_ENOENT) {
            target = NULL;
            r = VFS_OK;
        }
        names_forget(vn);
        names_forget(target);
    }
    if(r == VFS_OK) {
        if(target == vn)
            r = 1;                  // the same file (FAT: another case): nothing to do
        else if(target && (flags & VFS_RENAME_NOREPLACE))
            r = VFS_EEXIST;
        else if(target && vn->type == FS_DIR && target->type != FS_DIR)
            r = VFS_ENOTDIR;
        else if(target && vn->type != FS_DIR && target->type == FS_DIR)
            r = VFS_EISDIR;
        else if(target && target->refs > 1 && target->type != FS_DIR && !(m->type->flags & FS_UNLINK_OPEN))
            r = VFS_EBUSY;
        else if(m->readonly)
            r = VFS_EROFS;
        else if(odir->ops->rename == NULL)
            r = -EPERM;
        else {
            // FAT: the inode number is the place of the entry, it changes
            pagecache_invalidate(vn);
            pagecache_invalidate(target);
            r = odir->ops->rename(odir, oname, vn, ndir, nname, target);
            names_added(ndir, nname, NULL);
            dir_removed(target, r);
            if(r == VFS_OK) {
                changed(odir);
                if(ndir != odir)
                    changed(ndir);
                changed(vn);
                changed(target);
            }
        }
    }
    if(r == 1)
        r = VFS_OK;
    vnode_put(target);
    vnode_put(vn);
    vnode_put(ndir);
    vnode_put(odir);
    mutex_unlock(m->lock);
    mount_put(m);
    mount_put(m);
    return r;
}

/* ------------------------------------------------------------------------- */
/* Open files                                                                */
/* ------------------------------------------------------------------------- */

/*
 * poll bits <-> signals, one to one. As with poll, a pipe whose reader is gone
 * shows ERROR on the write end (and PEER_CLOSED only on the read end)
 */
uint32_t poll_to_signals(int ev) {
    uint32_t s = 0;
    if(ev & (POLLIN | POLLRDNORM))
        s |= H_SIGNAL_READABLE;
    if(ev & (POLLOUT | POLLWRNORM))
        s |= H_SIGNAL_WRITABLE;
    if(ev & POLLHUP)
        s |= H_SIGNAL_PEER_CLOSED;
    if(ev & POLLERR)
        s |= H_SIGNAL_ERROR;
    if(ev & POLLRDHUP)
        s |= H_SIGNAL_READ_ENDED;
    return s;
}

int signals_to_poll(uint32_t s) {
    return ((s & H_SIGNAL_READABLE) ? POLLIN | POLLRDNORM : 0) | ((s & H_SIGNAL_WRITABLE) ? POLLOUT | POLLWRNORM : 0) |
           ((s & H_SIGNAL_PEER_CLOSED) ? POLLHUP : 0) | ((s & H_SIGNAL_ERROR) ? POLLERR : 0) |
           ((s & H_SIGNAL_READ_ENDED) ? POLLRDHUP : 0);
}

static uint32_t file_signals(kobject_t *o) {
    return poll_to_signals(vfs_poll((vfile_t *) o));
}

// Of a pipe, a terminal, a socket: what the driver has behind it. Of others the vnode's,
// where changed() tells every open file and directory
static sigsrc_t *file_source(kobject_t *o) {
    vfile_t *f = (vfile_t *) o;
    return f->vn->fops->source && !(f->mode & VFS_DIR) ? f->vn->fops->source(f) : &f->vn->src;
}

static uint32_t file_news(kobject_t *o) {
    vnode_t *vn = ((vfile_t *) o)->vn;
    return (vn->mnt->type->flags & FS_NEWS) ? H_SIGNAL_CHANGED : 0;
}

// The file like /proc/<pid>/fd shows it: filesystem, inode, access
static void file_describe(kobject_t *o, kobj_desc_t *d) {
    vfile_t *f = (vfile_t *) o;
    snprintf(d->info, sizeof(d->info), "file=%s:%lu %s%s", f->vn->mnt ? f->vn->mnt->fsname : "?",
             (unsigned long) f->vn->ino, (f->mode & VFS_READ) ? "r" : "-", (f->mode & VFS_WRITE) ? "w" : "-");
}

static void file_destroy(kobject_t *o);

static const kobject_ops_t file_obj_ops = {
    .name = "fd",
    .destroy = file_destroy,
    .get_signals = file_signals,
    .source = file_source,
    .news = file_news,
    .describe = file_describe,
};

// A zeroed vfile_t with its path (or NULL) in the same block
static vfile_t *file_new(const char *path) {
    size_t len = path ? strlen(path) + 1 : 0;
    vfile_t *f = kmalloc(sizeof(vfile_t) + len);
    if(f == NULL)
        return NULL;
    memset(f, 0, sizeof(vfile_t));
    if(path)
        f->path = memcpy(f + 1, path, len);
    return f;
}

/**
 * A new open directory on vn (referenced, the caller's reference goes to it)
 */
static vfile_t *open_dir(vnode_t *vn, const char *p, int flags, int *err) {
    vfile_t *f = file_new(p);
    if(f == NULL) {
        *err = VFS_ENOMEM;
        return NULL;
    }
    f->vn = vn;
    f->mode = VFS_READ | VFS_DIR | ((flags & O_NONBLOCK) ? VFS_NONBLOCK : 0);
    f->pos_lock = (mutex_t) MUTEX_INIT;
    kobj_init(&f->obj, H_TYPE_FD, &file_obj_ops, 0);
    *err = VFS_OK;
    return f;
}

/**
 * open(2): flags O_RDONLY / O_WRONLY / O_RDWR | O_CREAT, O_EXCL, O_TRUNC,
 * O_APPEND, O_NONBLOCK, O_DIRECTORY, O_NOCTTY (O_CLOEXEC is the caller's).
 * Directories open read only (VFS_DIR)
 */
static vfile_t *open_path(const char *path, int flags, uint32_t mode, int checked, int *err);

vfile_t *vfs_open_flags(const char *path, int flags, int *err) {
    return open_path(path, flags, 0644, 1, err);
}

vfile_t *vfs_open_mode(const char *path, int flags, uint32_t mode, int *err) {
    return open_path(path, flags, mode, 1, err);
}

vfile_t *vfs_open_kernel(const char *path, int flags, int *err) {
    return open_path(path, flags, 0644, 0, err);
}

static vfile_t *open_path(const char *path, int flags, uint32_t mode, int checked, int *err) {
    char p[VFS_PATH_LEN];
    char last[VFS_NAME_MAX + 1];
    int dummy;
    if(err == NULL)
        err = &dummy;
    int acc = flags & O_ACCMODE;
    if(!prepare(path, p) || acc == O_ACCMODE || ((flags & O_DIRECTORY) && (flags & O_CREAT))) {
        *err = VFS_EINVAL;
        return NULL;
    }
    if((flags & O_TMPFILE) == O_TMPFILE || (flags & O_PATH)) {
        *err = -EOPNOTSUPP;
        return NULL;
    }
    // The rules below are for the file the links lead to
    int l = vfs_resolve(p, !(flags & O_NOFOLLOW) && (flags & (O_CREAT | O_EXCL)) != (O_CREAT | O_EXCL));
    if(l < 0) {
        *err = l;
        return NULL;
    }
    int m_flags = (acc == O_RDONLY) ? VFS_READ : (acc == O_WRONLY) ? VFS_WRITE : (VFS_READ | VFS_WRITE);
    int dir_only = 0;
    if(checked) {
        uint32_t want = ((m_flags & VFS_READ) ? H_SUBJECT_PATH_READ : 0) |
                        ((m_flags & VFS_WRITE) ? H_SUBJECT_PATH_WRITE : 0);
        if(subject_path_check(p, want) < 0) {
            // It may still be a directory that can be listed: known after the walk
            dir_only = acc == O_RDONLY && !(flags & (O_CREAT | O_TRUNC)) &&
                       subject_path_check(p, H_SUBJECT_PATH_LIST) == 0;
            if(!dir_only) {
                *err = VFS_EACCES;
                return NULL;
            }
        }
    }
    if(flags & O_APPEND)
        m_flags |= VFS_APPEND;
    if(flags & O_NONBLOCK)
        m_flags |= VFS_NONBLOCK;
    if(flags & O_NOCTTY)
        m_flags |= VFS_NOCTTY;
    if(flags & O_SYNC)              // its bits include O_DSYNC
        m_flags |= VFS_SYNC;

    vfile_t *f = NULL;
    vnode_t *vn = NULL;
    const char *rest;
    int r = VFS_ENOENT;
    mount_t *m = mount_get(p, &rest);
    if(m) {
        mutex_lock(m->lock);
        r = walk(m, rest, &vn);
        if(r == VFS_OK && dir_only && vn->type != FS_DIR) {
            r = VFS_EACCES;
        } else if(r == VFS_OK && (flags & O_CREAT) && (flags & O_EXCL)) {
            r = VFS_EEXIST;
        } else if(r == VFS_ENOENT && (flags & O_CREAT)) {
            // Create it (the walk didn't find the last name, or the directory of it)
            vnode_t *dir;
            r = walk_parent(m, rest, &dir, last);
            if(r == VFS_OK) {
                if(m->readonly)
                    r = VFS_EROFS;
                else if(dir->ops->create == NULL || (checked && subject_name_check(p) < 0))
                    r = VFS_EACCES;
                else
                    r = dir->ops->create(dir, last, FS_FILE, mode, &vn);
                if(r == VFS_OK) {
                    names_added(dir, last, vn);
                    changed(dir);
                }
                vnode_put(dir);
            } else if(r == VFS_EBUSY) {
                r = VFS_EISDIR;     // the root of the mount
            }
        }
        if(r == VFS_OK && vn->type == FS_LINK) {
            r = -ELOOP;     // O_NOFOLLOW, or made after the links were resolved
        } else if(r == VFS_OK && vn->type == FS_DIR) {
            if(acc != O_RDONLY || (flags & (O_CREAT | O_TRUNC)))
                r = VFS_EISDIR;
            else if((f = open_dir(vn, p, flags, &r)) != NULL) {
                m->open_files++;
                m->open_dirs++;
            }
        } else if(r == VFS_OK && (flags & O_DIRECTORY)) {
            r = VFS_ENOTDIR;
        }
        if(f == NULL && r == VFS_OK) {
            if((m_flags & VFS_WRITE) && (m->readonly || vn->fops->write == NULL))
                r = m->readonly ? VFS_EROFS : VFS_EACCES;
            if(r == VFS_OK && (flags & O_TRUNC) && (m_flags & VFS_WRITE) && vn->size > 0 && !vn->fops->stream) {
                r = vn->ops->truncate ? vn->ops->truncate(vn, 0) : VFS_EACCES;
                pagecache_invalidate(vn);
                if(r == VFS_OK)
                    changed(vn);
            }
            if(r == VFS_OK && (f = file_new(p)) == NULL)
                r = VFS_ENOMEM;
            if(r == VFS_OK) {
                f->vn = vn;
                f->mode = m_flags;
                f->wrote = (flags & O_TRUNC) != 0;
                if(vn->fops->open)
                    r = vn->fops->open(f);
                if(r < 0) {
                    kfree(f);
                    f = NULL;
                } else {
                    f->pos_lock = (mutex_t) MUTEX_INIT;
                    kobj_init(&f->obj, H_TYPE_FD, &file_obj_ops, 0);
                    m->open_files++;
                }
            }
        }
        if(f == NULL && vn)
            vnode_put(vn);
        mutex_unlock(m->lock);
        mount_put(m);
    }
    if(f == NULL && (r == VFS_ENOENT || r == VFS_ENOTDIR) && vdir_mnt) {
        // "/" without a root filesystem, "/mnt", the way to a mount point
        vfs_stat_t st;
        if(stat_path(p, &st) == VFS_OK && st.type == FS_DIR) {
            if((flags & O_CREAT) && (flags & O_EXCL))
                r = VFS_EEXIST;
            else if(acc != O_RDONLY || (flags & (O_CREAT | O_TRUNC)))
                r = VFS_EISDIR;
            else {
                mutex_lock(vdir_mnt->lock);
                vnode_ref(vdir_mnt->root);
                f = open_dir(vdir_mnt->root, p, flags, &r);
                if(f) {
                    vdir_mnt->open_files++;
                    vdir_mnt->open_dirs++;
                } else {
                    vnode_put(vdir_mnt->root);
                }
                mutex_unlock(vdir_mnt->lock);
            }
        }
    }
    *err = r;
    return f;
}

/**
 * Kernel opens with a mode like fopen: "r", "r+", "w", "w+", "a", "a+".
 * Directories are refused (EISDIR)
 */
vfile_t *vfs_open(const char *path, const char *mode, int *err) {
    int dummy;
    if(err == NULL)
        err = &dummy;
    if(mode == NULL || (mode[0] != 'r' && mode[0] != 'w' && mode[0] != 'a')) {
        *err = VFS_EINVAL;
        return NULL;
    }
    int plus = (mode[1] == '+');
    int flags = (mode[0] == 'r') ? (plus ? O_RDWR : O_RDONLY) :
                (plus ? O_RDWR : O_WRONLY) | O_CREAT | (mode[0] == 'w' ? O_TRUNC : O_APPEND);
    vfile_t *f = vfs_open_flags(path, flags, err);
    if(f && (f->mode & VFS_DIR)) {
        vfs_close(f);
        f = NULL;
        *err = VFS_EISDIR;
    }
    return f;
}

/**
 * Opens a vnode that has no path (one end of a pipe). Takes its own reference
 */
vfile_t *vfs_open_vnode(vnode_t *vn, int mode, int *err) {
    mount_t *m = vn->mnt;
    vfile_t *f = file_new(NULL);
    if(f == NULL) {
        *err = VFS_ENOMEM;
        return NULL;
    }
    f->vn = vn;
    f->mode = mode;
    mutex_lock(m->lock);
    int r = vn->fops->open ? vn->fops->open(f) : VFS_OK;
    if(r < 0) {
        kfree(f);
        f = NULL;
    } else {
        f->pos_lock = (mutex_t) MUTEX_INIT;
        kobj_init(&f->obj, H_TYPE_FD, &file_obj_ops, 0);
        vnode_ref(vn);
        m->open_files++;
    }
    mutex_unlock(m->lock);
    *err = r;
    return f;
}

vfile_t *vfs_dup(vfile_t *f) {
    if(f)
        kobj_get(&f->obj);
    return f;
}

void vfs_close(vfile_t *f) {
    if(f)
        kobj_put(&f->obj);
}

// f was written and is being closed: its directory shows another size and time. Not at
// each write, that would be too often (mount lock held)
static void tell_directory(vfile_t *f) {
    mount_t *m = f->vn->mnt;
    char last[VFS_NAME_MAX + 1];
    vnode_t *dir;
    if(f->path == NULL || !(m->type->flags & FS_NEWS) || strncmp(f->path, m->path, m->path_len) != 0 ||
       walk_parent(m, f->path + m->path_len, &dir, last) != VFS_OK)
        return;
    changed(dir);
    vnode_put(dir);
}

// The last reference is gone
static void file_destroy(kobject_t *o) {
    vfile_t *f = (vfile_t *) o;
    mount_t *m = f->vn->mnt;
    void (*released)(vfile_t *) = f->vn->fops->released;
    mutex_lock(m->lock);
    if(f->vn->fops->close && !(f->mode & VFS_DIR))
        f->vn->fops->close(f);
    if(f->wrote)
        tell_directory(f);
    vnode_put(f->vn);
    m->open_files--;
    if(f->mode & VFS_DIR)
        m->open_dirs--;
    int last = m->gone && m->open_files == 0;
    mutex_unlock(m->lock);
    if(last)
        kfree(m);
    if(released && !(f->mode & VFS_DIR))
        released(f);
    kfree(f);
}

static int io_locked(mount_t *m) {
    return !(m->type->flags & FS_IO_UNLOCKED);
}

static int may_read(vfile_t *f) {
    if(f == NULL)
        return -EBADF;
    if(f->mode & VFS_DIR)
        return VFS_EISDIR;
    return (f->mode & VFS_READ) && f->vn->fops->read ? 0 : -EBADF;
}

// Reads at off, whichever way the file goes
static int64_t read_at(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    if(pagecache_has(f))
        return pagecache_read(f, buf, NULL, off, n);
    mount_t *m = f->vn->mnt;
    int lock = io_locked(m);
    if(lock)
        mutex_lock(m->lock);
    int64_t r = f->vn->fops->read(f, buf, off, n);
    if(lock)
        mutex_unlock(m->lock);
    return r;
}

int64_t vfs_read(vfile_t *f, void *buf, uint64_t n) {
    int64_t r = may_read(f);
    if(r < 0)
        return r;
    int lock = io_locked(f->vn->mnt);
    if(lock)
        mutex_lock(&f->pos_lock);
    r = read_at(f, buf, f->pos, n);
    if(r > 0)
        f->pos += r;
    if(lock)
        mutex_unlock(&f->pos_lock);
    return r;
}

int64_t vfs_read_user(vfile_t *f, struct uiov *to, int64_t off, uint64_t n) {
    int64_t r = may_read(f);
    if(r < 0 || off >= 0)
        return r < 0 ? r : pagecache_read(f, NULL, to, (uint64_t) off, n);
    mutex_lock(&f->pos_lock);
    r = pagecache_read(f, NULL, to, f->pos, n);
    if(r > 0)
        f->pos += r;
    mutex_unlock(&f->pos_lock);
    return r;
}

/**
 * Zeros from the end of the file to off (a write after the end, FS_NO_HOLES)
 */
static int64_t fill_gap(vfile_t *f, uint64_t off) {
    static const uint8_t zeros[4096];
    uint64_t size = vfs_fsize(f);
    while(size < off) {
        uint64_t k = off - size < sizeof(zeros) ? off - size : sizeof(zeros);
        int64_t r = f->vn->fops->write(f, zeros, size, k);
        if(r <= 0)
            return r < 0 ? r : VFS_ENOSPC;
        size += r;
    }
    return 0;
}

/**
 * The result of a write of done bytes: with O_SYNC they are on the disk first
 */
static int64_t write_through(vfile_t *f, int64_t done) {
    mount_t *m = f->vn->mnt;
    if(!(f->mode & VFS_SYNC) || m->type->sync == NULL)
        return done;
    int r = m->type->sync(m, VFS_SYNC_DATA);
    return r < 0 ? r : done;
}

/**
 * Writes at *pos and moves it (the mount lock is held). Everything else on the disk
 * waits for that lock: opening a menu, starting a program. So a long write is done in
 * pieces, and whoever waits gets its turn after each. Another write to the same file
 * can come in between, as between two write calls
 */
#define WRITE_PIECE (128 * 1024)

static int64_t write_pieces(vfile_t *f, const uint8_t *buf, uint64_t *pos, uint64_t n, int append) {
    mount_t *m = f->vn->mnt;
    int stream = f->vn->fops->stream;
    int split = !stream && (m->type->flags & FS_LONG_WRITES);
    uint64_t done = 0;
    int64_t r;
    do {
        uint64_t k = n - done;
        if(split && k > WRITE_PIECE)
            k = WRITE_PIECE;
        if(append && !stream)
            *pos = vfs_fsize(f);
        r = 0;
        if(n > 0 && !stream && (m->type->flags & FS_NO_HOLES) && *pos > vfs_fsize(f))
            r = fill_gap(f, *pos);
        if(r == 0)
            r = f->vn->fops->write(f, buf + done, *pos, k);
        if(r > 0 && !stream)
            pagecache_write(f->vn, *pos, buf + done, r);
        else if(n > 0 && !stream)
            pagecache_invalidate(f->vn);
        if(r > 0) {
            *pos += r;
            done += r;
        }
        if(r <= 0 || (uint64_t) r < k)
            break;
        if(done < n)
            mutex_let_others(m->lock);
    } while(done < n);
    if(done > 0 && !stream) {
        f->wrote = 1;
        changed(f->vn);
    }
    return done > 0 ? write_through(f, (int64_t) done) : r;
}

/**
 * Between the pieces of a long write done with several calls: the same turn for others
 */
void vfs_let_others(vfile_t *f) {
    mount_t *m = f->vn->mnt;
    if(f->vn->fops->stream || !(m->type->flags & FS_LONG_WRITES))
        return;
    mutex_lock(m->lock);
    mutex_let_others(m->lock);
    mutex_unlock(m->lock);
}

int64_t vfs_write(vfile_t *f, const void *buf, uint64_t n) {
    if(f == NULL)
        return -EBADF;
    if(!(f->mode & VFS_WRITE) || f->vn->fops->write == NULL)
        return -EBADF;
    mount_t *m = f->vn->mnt;
    int lock = io_locked(m);
    if(lock) {
        mutex_lock(&f->pos_lock);
        mutex_lock(m->lock);
    }
    int64_t r = write_pieces(f, buf, &f->pos, n, f->mode & VFS_APPEND);
    if(lock) {
        mutex_unlock(m->lock);
        mutex_unlock(&f->pos_lock);
    }
    return r;
}

/**
 * Reads at an offset without moving the position (the file of a mapping)
 */
int64_t vfs_pread(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    int r = may_read(f);
    if(r < 0)
        return r;
    return f->vn->fops->stream ? VFS_ESPIPE : read_at(f, buf, off, n);
}

/**
 * Writes at an offset without moving the position (no append)
 */
int64_t vfs_pwrite(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    if(f == NULL)
        return -EBADF;
    if(f->mode & VFS_DIR)
        return VFS_EISDIR;
    if(!(f->mode & VFS_WRITE) || f->vn->fops->write == NULL)
        return -EBADF;
    if(f->vn->fops->stream)
        return VFS_ESPIPE;
    mount_t *m = f->vn->mnt;
    int lock = io_locked(m);
    if(lock)
        mutex_lock(m->lock);
    int64_t r = write_pieces(f, buf, &off, n, 0);
    if(lock)
        mutex_unlock(m->lock);
    return r;
}

/**
 * Device control (ENOTTY: the file is not a device that has any)
 */
int vfs_ioctl(vfile_t *f, uint64_t req, void *arg) {
    if(f == NULL)
        return -EBADF;
    if(f->vn->fops->ioctl == NULL || (f->mode & VFS_DIR))
        return -ENOTTY;
    mount_t *m = f->vn->mnt;
    int lock = io_locked(m);
    if(lock)
        mutex_lock(m->lock);
    int r = f->vn->fops->ioctl(f, req, arg);
    if(lock)
        mutex_unlock(m->lock);
    return r;
}

/**
 * What poll sees: POLL* bits (a file without a wait is always ready)
 */
int vfs_poll(vfile_t *f) {
    if(f == NULL)
        return POLLNVAL;
    if(f->vn->fops->poll == NULL || (f->mode & VFS_DIR))
        return POLLIN | POLLOUT;
    return f->vn->fops->poll(f);
}

/**
 * The memory page of a file at off (MAP_SHARED of tmpfs files): -ENODEV if the
 * file has no pages of its own
 */
int vfs_mmap_page(vfile_t *f, uint64_t off, uint64_t *phys) {
    if(f == NULL || f->vn->fops->mmap_page == NULL || (f->mode & VFS_DIR))
        return -ENODEV;
    mount_t *m = f->vn->mnt;
    int lock = io_locked(m);
    if(lock)
        mutex_lock(m->lock);
    int r = f->vn->fops->mmap_page(f, off, phys);
    if(lock)
        mutex_unlock(m->lock);
    return r;
}

/**
 * ftruncate: new size of an open file (opened for writing)
 */
int vfs_ftruncate(vfile_t *f, uint64_t size) {
    if(f == NULL)
        return -EBADF;
    if(!(f->mode & VFS_WRITE))
        return -EINVAL;
    if(f->vn->type != FS_FILE || f->vn->fops->stream)
        return -EINVAL;
    mount_t *m = f->vn->mnt;
    if(f->vn->ops->truncate == NULL)
        return m->readonly ? VFS_EROFS : VFS_EACCES;
    mutex_lock(m->lock);
    int r = f->vn->ops->truncate(f->vn, size);
    pagecache_invalidate(f->vn);
    if(r == VFS_OK) {
        f->wrote = 1;
        changed(f->vn);
    }
    mutex_unlock(m->lock);
    return r;
}

uint64_t vfs_fsize(vfile_t *f) {
    if(f == NULL)
        return 0;
    if(f->mode & VFS_DIR)
        return 0;
    return f->vn->fops->size ? f->vn->fops->size(f) : f->vn->size;
}

/**
 * lseek(2). whence: 0 from the start, 1 from the current position, 2 from the
 * end. Positions after the end are allowed (a write there fills the gap with
 * zeros). Directories: the number of the next entry. Returns the new position,
 * < 0 on error
 */
int64_t vfs_seek(vfile_t *f, int64_t off, int whence) {
    if(f == NULL)
        return -EBADF;
    if(f->vn->fops->stream && !(f->mode & VFS_DIR))
        return VFS_ESPIPE;
    if(whence < 0 || whence > 2 || ((f->mode & VFS_DIR) && whence == 2))
        return VFS_EINVAL;
    // Not the mount lock, which is held while the disk works: it protects the position only
    // where reads and writes take it, and the size only where a driver counts it
    mutex_t *size_lock = whence == 2 && f->vn->fops->size ? f->vn->mnt->lock : NULL;
    mutex_lock(&f->pos_lock);
    if(size_lock)
        mutex_lock(size_lock);
    int64_t base = (whence == 0) ? 0 : (whence == 1) ? (int64_t) f->pos : (int64_t) vfs_fsize(f);
    if(size_lock)
        mutex_unlock(size_lock);
    int64_t pos;
    int64_t r = VFS_EINVAL;
    if(!__builtin_add_overflow(base, off, &pos) && pos >= 0) {
        f->pos = pos;
        r = pos;
    }
    mutex_unlock(&f->pos_lock);
    return r;
}

/**
 * fstat: like vfs_stat for an open file (pipes, sockets, terminals too)
 */
int vfs_fstat(vfile_t *f, vfs_stat_t *st) {
    if(f == NULL)
        return -EBADF;
    memset(st, 0, sizeof(*st));
    vnode_t *vn = f->vn;
    if(vn->mnt == vdir_mnt) {
        st->type = FS_DIR;
        st->mode = S_IFDIR | 0755;
        st->ino = path_ino(f->path);
        return VFS_OK;
    }
    int lock = vn->ops && vn->ops->stat;
    if(lock)
        mutex_lock(vn->mnt->lock);
    fill_stat(vn, st);
    st->size = (vn->type == FS_FILE) ? vfs_fsize(f) : 0;
    if(lock)
        mutex_unlock(vn->mnt->lock);
    st->dev = vfs_mount_dev(vn->mnt);
    return VFS_OK;
}

/* ------------------------------------------------------------------------- */
/* To the disk                                                               */
/* ------------------------------------------------------------------------- */

int vfs_fsync(vfile_t *f) {
    if(f == NULL)
        return -EBADF;
    mount_t *m = f->vn->mnt;
    if(m->type->sync == NULL)
        return VFS_OK;
    mutex_lock(m->lock);
    int r = m->gone ? VFS_OK : m->type->sync(m, VFS_SYNC_DATA);
    mutex_unlock(m->lock);
    return r;
}

/**
 * sync of every mount, waiting at most wait_ms for one that is busy. The mount
 * isn't counted as in use: an unmount meanwhile would fail for no reason anybody
 * sees. Its lock keeps it there, taken with mounts_lock held (a trylock: the
 * order of the two is the other way round)
 */
static void sync_mounts(int how, int wait_ms) {
    for(int i = 0; i < MAX_MOUNTS; i++) {
        for(int waited = 0; ; waited += 10) {
            mutex_lock(&mounts_lock);
            mount_t *m = mount_slot[i];
            if(m && m->type->sync == NULL)
                m = NULL;
            int locked = m && mutex_trylock(m->lock);
            mutex_unlock(&mounts_lock);
            if(locked) {
                m->type->sync(m, how);
                mutex_unlock(m->lock);
            }
            if(m == NULL || locked || waited >= wait_ms)
                break;
            sleep_ms(10);
        }
    }
}

void vfs_sync_all(int how) {
    sync_mounts(how, 10000);
}

static void sync_main() {
    while(1) {
        sleep_ms(VFS_TICK_MS);
        sched_load_sample();        // (wants a thread that wakes every 5 s)
        sync_mounts(VFS_SYNC_TICK, 0);
    }
}

void vfs_sync_start() {
    start_kernel_proc("sync", &sync_main);
}

/**
 * Entry pos of an open directory: 0 ".", 1 "..", then the entries of vfs_readdir
 */
int vfs_readdir_file(vfile_t *f, uint64_t pos, vfs_dirent_t *out) {
    if(f == NULL)
        return -EBADF;
    if(!(f->mode & VFS_DIR))
        return VFS_ENOTDIR;
    if(f->vn->removed)
        return VFS_ENOENT;      // there may be a new directory with its name
    if(pos >= 2) {
        mount_t *m = f->vn->mnt;
        int r;
        if(m == vdir_mnt || has_mounts_inside(f->path)) {
            r = readdir_path(f->path, pos - 2, out);
        } else if(f->vn->ops->readdir == NULL) {
            r = VFS_ENOTDIR;
        } else {
            mutex_lock(m->lock);
            r = f->vn->removed ? VFS_ENOENT : drv_readdir(f->vn, pos - 2, out);
            mutex_unlock(m->lock);
        }
        out->next += 2;
        return r;
    }
    memset(out, 0, sizeof(*out));
    out->next = pos + 1;
    strcpy(out->name, pos == 0 ? "." : "..");
    out->is_dir = 1;
    out->mode = S_IFDIR | 0755;
    char p[VFS_PATH_LEN];
    strcpy(p, f->path);
    if(pos == 1 && strlen(p) + 3 < VFS_PATH_LEN) {
        strcat(p, "/..");
        vfs_normalize_path(p);
    }
    vfs_stat_t st;
    out->ino = (stat_path(p, &st) == VFS_OK) ? st.ino : path_ino(p);
    return 1;
}
