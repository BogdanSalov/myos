/*
 * Virtual file system
 *
 *  mount_t   a filesystem attached to a path ("/mnt/sda", "/proc"). The mount used for
 *            a path is the one with the longest matching path, so a filesystem can
 *            also be mounted on a directory of another one.
 *  vnode_t   a file, directory or symbolic link of a mounted filesystem, with a reference count.
 *            Every mount keeps a table of its live vnodes: the same file opened
 *            twice is the same vnode (one size, one place to lock).
 *  vfile_t   an open file: vnode + mode + position, with a reference count so it
 *            can later be shared (dup, fork, pipes).
 *
 * A filesystem driver gives:
 *  fs_type_t     mount / unmount
 *  vnode_ops_t   lookup, readdir, create, unlink, truncate, release (directories, metadata)
 *  file_ops_t    open, read, write, size, close (data, through a vfile_t),
 *                ioctl and mmap (devices)
 *
 * Paths are normalized by the VFS before the walk: drivers never see "." or "..".
 * Symbolic links (FS_LINKS filesystems) are resolved on the path, before the path
 * rules of the subject are checked, so a link never leads around them. ".." is
 * resolved in the text: "link/.." is the directory of the link.
 * Every driver call runs with the lock of the mount held (drivers that share
 * buffers, like FAT, use one lock for all their mounts).
 */

#ifndef VFS_H
#define VFS_H

#include <types.h>
#include <proc/mutex.h>
#include <proc/kobject.h>
#include <shared/errno.h>

#define VFS_PATH_LEN    256
#define VFS_NAME_MAX    255

// Types of vnodes (FS_NULL: nothing at that path)
#define FS_FILE     0
#define FS_DIR      1
#define FS_NULL     2
#define FS_LINK     3       // a symbolic link (vfs_lstat, readdir)

// Errors: negative errno values (kernel/include/shared/errno.h)
#define VFS_OK          0
#define VFS_ENOENT      (-ENOENT)
#define VFS_EINTR       (-EINTR)
#define VFS_EIO         (-EIO)
#define VFS_ENOMEM      (-ENOMEM)
#define VFS_EACCES      (-EACCES)
#define VFS_EBUSY       (-EBUSY)
#define VFS_EEXIST      (-EEXIST)
#define VFS_ENOTDIR     (-ENOTDIR)
#define VFS_EISDIR      (-EISDIR)
#define VFS_EINVAL      (-EINVAL)
#define VFS_ENOSPC      (-ENOSPC)
#define VFS_ESPIPE      (-ESPIPE)
#define VFS_EROFS       (-EROFS)
#define VFS_EPIPE       (-EPIPE)
#define VFS_ENAMETOOLONG (-ENAMETOOLONG)
#define VFS_ENOSYS      (-ENOSYS)
#define VFS_ENOTEMPTY   (-ENOTEMPTY)
#define VFS_EXDEV       (-EXDEV)

// Open modes of vfile_t
#define VFS_READ    1
#define VFS_WRITE   2
#define VFS_APPEND  4
#define VFS_NONBLOCK 8      // O_NONBLOCK (fcntl): reads/writes that would wait give EAGAIN
#define VFS_DIR     16      // an open directory (O_DIRECTORY): only getdents, stat, seek
#define VFS_NOCTTY  32      // O_NOCTTY: a terminal doesn't become the controlling one
#define VFS_SYNC    64      // O_SYNC, O_DSYNC: a write is on the disk when it returns

// Directory entry for readdir
typedef struct {
    char name[256];
    uint32_t size;
    uint32_t is_dir;
    uint32_t date;      // FAT format: (year - 1980) << 9 | month << 5 | day
    uint32_t time;      // FAT format: hour << 11 | minute << 5 | second / 2
    uint64_t next;      // where the next readdir goes on
    uint64_t ino;       // the driver's inode number (0: vfs_readdir finds it)
    uint32_t mode;      // S_IF* type (shared/sys/stat.h), set by vfs_readdir
} vfs_dirent_t;

typedef struct {
    int type;           // FS_FILE, FS_DIR
    uint64_t size;
    uint64_t ino;
    uint32_t date;      // FAT format, 0 if unknown
    uint32_t time;
    uint32_t mode;      // S_IF* type | permission bits (shared/sys/stat.h)
    uint64_t dev;       // the mount (vfs_mount_dev)
    // Only from drivers with a stat operation:
    int64_t mtime;      // seconds since 1970 (0: date and time say it)
    uint32_t nlink;     // 0: not counted
    uint32_t uid, gid;
    uint64_t blocks;    // used on the disk, in 512 bytes
} vfs_stat_t;

struct vnode;
struct vfile;
struct mount;
struct memobj;

typedef struct vnode_ops {
    // Directories. lookup and create return a referenced vnode in *out
    int (*lookup) (struct vnode *dir, const char *name, struct vnode **out);
    // The entry at pos (0: the first one): 1 entry, 0 end, < 0 error. out->next is the
    // pos after it. A driver whose entries can be deleted chooses positions that the
    // others keep then: programs delete while they read. Left 0, next is pos + 1
    int (*readdir) (struct vnode *dir, uint64_t pos, vfs_dirent_t *out);
    // mode: permission bits, for filesystems that keep them
    int (*create) (struct vnode *dir, const char *name, int type, uint32_t mode, struct vnode **out);
    int (*unlink) (struct vnode *dir, const char *name, struct vnode *vn);
    // vn (name in dir) becomes name in ndir (same mount). target: the vnode that
    // has that name now (NULL if none): the VFS checked the types and that a
    // directory target is empty-able; the driver removes it. Optional (EPERM)
    int (*rename) (struct vnode *dir, const char *name, struct vnode *vn,
                   struct vnode *ndir, const char *nname, struct vnode *target);
    // Files
    int (*truncate) (struct vnode *vn, uint64_t size);
    // Fills in what the driver keeps of st: permissions (mode), nlink, uid...
    // st has the rest already. Optional
    void (*stat) (struct vnode *vn, vfs_stat_t *st);
    int (*chmod) (struct vnode *vn, uint32_t mode);         // optional: nothing is kept
    // Sets the time of the last change (seconds since 1970). Optional: nothing is kept
    int (*utime) (struct vnode *vn, int64_t sec, uint32_t nsec);
    // FS_LINKS: the target of vn into buf (0-terminated), 0 or < 0
    int (*readlink) (struct vnode *vn, char *buf, int size);
    int (*symlink) (struct vnode *dir, const char *name, const char *target);
    int (*link) (struct vnode *dir, const char *name, struct vnode *vn);
    // The last reference went away: free priv
    void (*release) (struct vnode *vn);
} vnode_ops_t;

struct device;
typedef struct file_ops {
    int (*open) (struct vfile *f);                                     // optional
    int64_t (*read) (struct vfile *f, void *buf, uint64_t off, uint64_t n);
    // Where the contents are on a disk, so that the page cache can read them without the lock
    // of the mount: *dev and *sector of the byte at off (at the start of a page), the result
    // is how many bytes, at most n, follow there in a row (0: only read knows). It is true
    // until the next change of the file. Optional, for filesystems with FS_PAGE_CACHE
    int64_t (*map) (struct vfile *f, uint64_t off, uint64_t n, struct device **dev, uint64_t *sector);
    int64_t (*write) (struct vfile *f, const void *buf, uint64_t off, uint64_t n);
    uint64_t (*size) (struct vfile *f);                                // optional: vn->size
    void (*close) (struct vfile *f);                                   // optional
    // After close, without the lock of the mount: for what may close other files
    // (f->vn is no longer there). Optional
    void (*released) (struct vfile *f);
    // Device control: arg is a pointer of the program (copy_from_user, copy_to_user);
    // everything else gets kernel memory
    int (*ioctl) (struct vfile *f, uint64_t req, void *arg);           // optional: ENOTTY
    // Device memory for mmap: *phys gets the physical address of the bytes
    // [off, off + len) (contiguous), *wc 1 for write combining (else uncached)
    int (*mmap) (struct vfile *f, uint64_t off, uint64_t len, uint64_t *phys, int *wc);  // optional
    // Files kept in memory pages (tmpfs): the page at off (allocated if missing), so
    // MAP_SHARED maps the file's own page in every process
    int (*mmap_page) (struct vfile *f, uint64_t off, uint64_t *phys);  // optional
    // The memory object that is the file (vmofs): MAP_SHARED maps it
    struct memobj *(*memobj) (struct vfile *f);                        // optional
    // poll: POLLIN, POLLOUT, POLLHUP, POLLERR, POLLRDHUP (kernel/include/shared/poll.h) as
    // they are now (optional: always ready). Called without spinlocks, may sleep
    int (*poll) (struct vfile *f);
    // With poll: the signal source of what the file is open on, the same one until close.
    // Whoever changes the answer of poll calls sigsrc_notify on it (proc/kobject.h)
    sigsrc_t *(*source) (struct vfile *f);
    int stream;         // pipe, terminal: no position (seek gives ESPIPE), reads may wait
} file_ops_t;

typedef struct vnode {
    struct mount *mnt;
    uint64_t ino;               // unique inside the mount
    int type;                   // FS_FILE, FS_DIR, FS_LINK
    uint64_t size;
    uint32_t date, time;        // last change, FAT format (0: unknown)
    int refs;
    int removed;                // a directory that is only still open
    const vnode_ops_t *ops;
    const file_ops_t *fops;
    void *priv;                 // data of the driver
    struct vnode *next;         // table of live vnodes of the mount
    // Name cache (kernel/fs/namecache.c): the names that lead here; of a directory the
    // names in it, and how often it got a new one
    struct name_entry *names, *entries;
    uint32_t names_gen;
    uint32_t changes;           // of the contents, counted by the page cache
    sigsrc_t src;               // who watches it (H_SIGNAL_CHANGED, FS_NEWS)
} vnode_t;

/*
 * An open file is a kernel object of type H_TYPE_FD: descriptors, handles
 * (h_from_fd) and the system calls using it hold references to that one
 * object, its signals are the answer of poll (file_signals)
 */
typedef struct vfile {
    kobject_t obj;              // first. vfs_dup, vfs_close: its references
    vnode_t *vn;
    int mode;
    int wrote;                  // something was written through it: news for the directory at the close
    uint64_t pos;
    mutex_t pos_lock;           // pos, where reads and writes don't run unlocked. Before the mount lock
    // Reading ahead (kernel/mm/pagecache.c, mount lock): the page after the last ones
    // read from the disk, and how many at once
    uint64_t ra_next, ra_pages;
    void *priv;                 // per open data of the driver (procfs: the text)
    // The normalized path it was opened by, NULL: it has none (pipe, socket). A directory
    // always has one (getdents, *at calls)
    char *path;
} vfile_t;

typedef struct fs_type {
    const char *name;
    int (*mount) (struct mount *m, void *source);   // sets m->root
    void (*unmount) (struct mount *m);              // optional
    // Writes what the driver keeps in memory to the disk. how: VFS_SYNC_*.
    // Optional: every change is on the disk at once
    int (*sync) (struct mount *m, int how);
    mutex_t *lock;              // shared by all its mounts (NULL: one lock per mount)
    int flags;
} fs_type_t;

// fs_type_t flags
#define FS_IO_UNLOCKED  1       // read/write run without the mount lock (they may wait:
                                // terminal, pipes); the driver protects its own data
#define FS_UNLINK_OPEN  2       // open files can be deleted (tmpfs: the data stays
                                // until the last open and mapping go away)
#define FS_NO_HOLES     4       // writes after the end need the gap written (FAT):
                                // vfs_write fills it with zeros
#define FS_PAGE_CACHE   8       // reads and private mappings go through the page cache
                                // (mm/pagecache.c); its read may use all of the buffer
#define FS_LINKS        16      // has symbolic links (readlink)
#define FS_NAME_CACHE   64      // names change only through the VFS: it keeps them (kernel/fs/namecache.c)
#define FS_NEWS         128     // changes only through the VFS, which tells who subscribed
#define FS_LONG_WRITES  32      // on a disk: a long write lets others use the filesystem
                                // between its pieces

// fs_type_t.sync
#define VFS_SYNC_DATA   0       // fsync, sync
#define VFS_SYNC_TICK   1       // every VFS_TICK_MS
#define VFS_SYNC_CLEAN  2       // before power off: also mark the volume clean
#define VFS_TICK_MS     5000

#define VNODE_BUCKETS   128

typedef struct mount {
    char path[VFS_PATH_LEN];    // normalized: "/mnt/sda", "/proc"
    int path_len;
    char source[16];            // "sda", "proc"
    char fsname[16];            // "fat16", "procfs"
    int readonly;
    fs_type_t *type;
    vnode_t *root;
    void *priv;
    mutex_t own_lock;
    mutex_t *lock;
    vnode_t *vnodes[VNODE_BUCKETS];     // live vnodes, by inode number
    int live;                   // how many
    struct name_cache *names;   // FS_NAME_CACHE
    int open_files, open_dirs;  // open_dirs: how many of them are directories
    int gone;                   // unmounted, kept for the directories still open (abandon_dirs)
    struct mount *next;
} mount_t;

void vfs_init();

/* Mounts */
// The tree at boot (kernel/fs/mount_boot.c): the root filesystem, /proc, /dev, /tmp, /mnt/<disk>
void vfs_mount_boot();
const char *vfs_root_device();      // "sda", "nvme0p2", "tmpfs"
// Mounts what a disk holds and isn't mounted yet: FAT on /mnt/<disk>, each ext4
// volume on /mnt/<disk or partition>
void vfs_mount_disk(struct device *dev);
int vfs_mount(const char *path, fs_type_t *type, const char *source, void *data);
int vfs_unmount(const char *path);
struct info_buf;
void vfs_mounts_list(struct info_buf *b);       // MX_INFO_MOUNTS
uint64_t vfs_mount_dev(mount_t *m);             // st_dev of its files
// A mount that has no path (pipes): its vnodes are reached only through open files
mount_t *vfs_kern_mount(fs_type_t *type, const char *source, void *data);

/* For drivers: live vnodes of a mount (call with the mount lock held) */
vnode_t *vnode_find(mount_t *m, uint64_t ino);  // referenced, NULL if not live
vnode_t *vnode_new(mount_t *m, uint64_t ino, int type, const vnode_ops_t *ops,
                   const file_ops_t *fops, void *priv);
void vnode_ref(vnode_t *vn);
void vnode_put(vnode_t *vn);

/* Paths */
void vfs_normalize_path(char *path);
int vfs_make_path(char *cwd, char *path, char *out);

/* By path: 0 or a negative error, readdir 1 / 0 / negative */
int vfs_stat(char *path, vfs_stat_t *st);
int vfs_lstat(char *path, vfs_stat_t *st);      // of a link itself
// path (normalized, VFS_PATH_LEN bytes) without symbolic links: 0, -ELOOP or
// -ENAMETOOLONG. What doesn't exist stays as it is. follow_last: the last name too
int vfs_resolve(char *path, int follow_last);
int vfs_type(char *path);
int vfs_readdir(char *path, uint64_t pos, vfs_dirent_t *out);     // pos: 0, then out->next
int vfs_mkdir(char *path, uint32_t mode);
int vfs_touch(char *path);
int vfs_readlink(char *path, char *buf, int size);          // 0-terminated
int vfs_symlink(char *path, const char *target);
int vfs_link(char *oldpath, char *newpath);
int vfs_chmod(char *path, uint32_t mode);
int vfs_utime(char *path, int64_t sec, uint32_t nsec, int follow);
int vfs_delete(char *path);
// how: 0 a file or an empty directory, VFS_RM_FILE (unlink: EISDIR for a
// directory), VFS_RM_DIR (rmdir: ENOTDIR for a file)
#define VFS_RM_FILE     1
#define VFS_RM_DIR      2
#define VFS_RM_KERNEL   4   // or-ed: the kernel's own file, no path rules
int vfs_remove(char *path, int how);
// rename(2): same mount (else EXDEV); flags VFS_RENAME_NOREPLACE
#define VFS_RENAME_NOREPLACE 1
int vfs_rename(char *oldpath, char *newpath, int flags);

/* Open files. Modes: "r", "r+", "w", "w+", "a", "a+" */
vfile_t *vfs_open(const char *path, const char *mode, int *err);
// open(2) flags (O_RDONLY... of lib/fcntl.h; O_CLOEXEC is for the caller)
vfile_t *vfs_open_flags(const char *path, int flags, int *err);
vfile_t *vfs_open_mode(const char *path, int flags, uint32_t mode, int *err);     // permissions of a new file
// The same for a file the kernel uses itself: the path rules of the running
// program's subject (kernel/proc/subject.c) don't apply
vfile_t *vfs_open_kernel(const char *path, int flags, int *err);
int vfs_fstat(vfile_t *f, vfs_stat_t *st);
// The entry of an open directory at pos (0, then out->next; "." and ".." first):
// 1 / 0 at the end / < 0. Doesn't move f->pos
int vfs_readdir_file(vfile_t *f, uint64_t pos, vfs_dirent_t *out);
void vfs_close(vfile_t *f);
vfile_t *vfs_dup(vfile_t *f);
vfile_t *vfs_open_vnode(vnode_t *vn, int mode, int *err);   // mode: VFS_READ / VFS_WRITE
int64_t vfs_read(vfile_t *f, void *buf, uint64_t n);
int64_t vfs_write(vfile_t *f, const void *buf, uint64_t n);
// Files in the page cache (pagecache_has): n bytes straight to the program's buffers,
// at off or if that is < 0 at the position, which moves
struct uiov;
int64_t vfs_read_user(vfile_t *f, struct uiov *to, int64_t off, uint64_t n);
void vfs_let_others(vfile_t *f);        // between two writes of a long one
int64_t vfs_seek(vfile_t *f, int64_t off, int whence);
uint64_t vfs_fsize(vfile_t *f);
// At an offset, the position doesn't change
int64_t vfs_pread(vfile_t *f, void *buf, uint64_t off, uint64_t n);
int64_t vfs_pwrite(vfile_t *f, const void *buf, uint64_t off, uint64_t n);
int vfs_ioctl(vfile_t *f, uint64_t req, void *arg);
int vfs_poll(vfile_t *f);                                   // POLL* bits now
// POLL* bits <-> the signals of a file's object
uint32_t poll_to_signals(int ev);
int signals_to_poll(uint32_t signals);
int vfs_mmap_page(vfile_t *f, uint64_t off, uint64_t *phys);
int vfs_ftruncate(vfile_t *f, uint64_t size);
int vfs_fchmod(vfile_t *f, uint32_t mode);
int vfs_futime(vfile_t *f, int64_t sec, uint32_t nsec);

// Seconds since 1970 as a FAT date and time, the nearest one FAT can tell (1980..2107)
void unix_to_fat(int64_t t, uint32_t *date, uint32_t *time);
// The file is on the disk when it returns
int vfs_fsync(vfile_t *f);
// All mounts: how is VFS_SYNC_DATA or VFS_SYNC_CLEAN
void vfs_sync_all(int how);
void vfs_sync_start();          // the kernel thread "sync" (VFS_SYNC_TICK)

#endif
