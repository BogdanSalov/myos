/*
 * ext4: the filesystem itself, without the kernel around it
 *
 * The code in kernel/fs/ext4/ knows nothing about the VFS, devices or locks. It
 * gets what it needs through ext4_env_t (sectors, memory, time, log) and is
 * called through the functions below, so the same files are built into the
 * kernel (glue: kernel/fs/ext4_vfs.c) and into the host test (test/ext4-test.c),
 * and can become a user space service without changes.
 *
 * One filesystem is not reentrant: the caller serializes the calls (in the
 * kernel: the mount lock). Errors are negative errno values.
 */

#ifndef EXT4_H
#define EXT4_H

#ifdef __MYOS_KERNEL__
#include <types.h>
#else
#include <stdint.h>
#include <stddef.h>
#endif

#define EXT4_NAME_LEN   255

// Levels of ext4_env_t.log
#define EXT4_LOG_ERR    0
#define EXT4_LOG_WARN   1
#define EXT4_LOG_INFO   2

typedef struct ext4_env {
    void *ctx;                  // passed to the functions below
    uint64_t sectors;           // size of the volume in 512-byte sectors (0: unknown)
    int read_only;              // write can't be used
    // Sectors of the volume (0 is its first one). 0 or -errno
    int (*read)(void *ctx, uint64_t sector, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t sector, uint32_t count, const void *buf);
    // What was written so far is on the medium when it returns. Optional: NULL
    // if a write is there as soon as it returns
    int (*flush)(void *ctx);
    void *(*alloc)(size_t size);
    void (*free)(void *p);
    uint64_t (*now)(void);      // nanoseconds since 1970
    uint32_t (*random)(void);
    void (*log)(void *ctx, int level, const char *text);
} ext4_env_t;

typedef struct ext4_fs ext4_fs_t;
typedef struct ext4_inode ext4_inode_t;

/* ---- The volume ---- */

// superblock: sectors 2 and 3 of a volume. 1 if it is ext4 (ext2 and ext3 aren't:
// they have no extents). uuid (16 bytes, may be NULL) gets the volume's
int ext4_probe(const void *superblock, uint8_t *uuid);

#define EXT4_MOUNT_RDONLY       1
// A journal that needs recovery is applied in memory only: nothing is written
// and the volume is read only (somebody else may still count on the journal,
// for example a hibernated system). A journal this driver left is replayed
#define EXT4_MOUNT_NO_REPLAY    2

ext4_fs_t *ext4_mount(const ext4_env_t *env, int flags, int *err);
// Every inode must have been put
void ext4_unmount(ext4_fs_t *fs);
int ext4_is_readonly(ext4_fs_t *fs);        // also after an error on the volume
int ext4_needs_replay(ext4_fs_t *fs);       // mounted with NO_REPLAY and a dirty journal

// Commits what changed so far. idle: also marks the volume clean until the next
// change (losing power then needs no recovery)
int ext4_sync(ext4_fs_t *fs, int idle);
// There are changes a sync would write, or the volume isn't marked clean
int ext4_is_active(ext4_fs_t *fs);

/* ---- Inodes ---- */

#define EXT4_ROOT_INO   2

typedef struct {
    uint32_t ino;
    uint32_t mode;              // S_IF* | permission bits
    uint32_t uid, gid;
    uint32_t nlink;
    uint64_t size;
    uint64_t blocks;            // 512-byte units
    int64_t mtime;              // seconds since 1970
} ext4_stat_t;

// The inode, referenced. The last put of one without names frees it
int ext4_iget(ext4_fs_t *fs, uint32_t ino, ext4_inode_t **out);
void ext4_iput(ext4_inode_t *in);
void ext4_stat(ext4_inode_t *in, ext4_stat_t *st);
int ext4_chmod(ext4_inode_t *in, uint32_t mode);
int ext4_utime(ext4_inode_t *in, int64_t sec, uint32_t nsec);     // the time of the last change

/* ---- Files ---- */

// Bytes read, less at the end of the file. What is after them in buf (up to n) may change
int64_t ext4_read(ext4_inode_t *in, void *buf, uint64_t off, uint64_t n);
/*
 * For a caller that reads the volume itself: *sector gets the place of the byte at off (at
 * the start of a block). How many bytes, at most n, are there in a row; 0: a gap, or not
 * in the way they are in the file (use ext4_read); or -errno. True until the file changes
 */
int64_t ext4_map(ext4_inode_t *in, uint64_t off, uint64_t n, uint64_t *sector);
int64_t ext4_write(ext4_inode_t *in, const void *buf, uint64_t off, uint64_t n);
// Nobody has the file open any more (the inode may stay in memory): its delayed writes go
// to the disk and their memory is free
void ext4_closed(ext4_inode_t *in);
int ext4_truncate(ext4_inode_t *in, uint64_t size);
// The target of a symbolic link, 0-terminated in buf. Its length or -errno
int ext4_readlink(ext4_inode_t *in, char *buf, size_t size);

/* ---- Directories ---- */

// ext4_dirent_t.type
#define EXT4_FT_FILE    1
#define EXT4_FT_DIR     2
#define EXT4_FT_SYMLINK 7

typedef struct {
    uint32_t ino;
    uint8_t type;               // EXT4_FT_*, others: devices, pipes, sockets
    char name[EXT4_NAME_LEN + 1];
} ext4_dirent_t;

int ext4_lookup(ext4_inode_t *dir, const char *name, uint32_t *ino);
// The next entry at *pos (start: 0), without "." and "..": 1, 0 at the end, < 0
int ext4_readdir(ext4_inode_t *dir, uint64_t *pos, ext4_dirent_t *out);

// A new regular file or directory (mode: S_IFREG or S_IFDIR | permissions). It
// gets the owner of the directory
int ext4_create(ext4_inode_t *dir, const char *name, uint32_t mode, uint32_t *ino);
int ext4_symlink(ext4_inode_t *dir, const char *name, const char *target, uint32_t *ino);
int ext4_link(ext4_inode_t *dir, const char *name, ext4_inode_t *in);
// Removes name (of the file or empty directory in)
int ext4_unlink(ext4_inode_t *dir, const char *name, ext4_inode_t *in);
// target: the inode that has the new name now (NULL: none), replaced
int ext4_rename(ext4_inode_t *dir, const char *name, ext4_inode_t *in,
                ext4_inode_t *ndir, const char *nname, ext4_inode_t *target);

#endif
