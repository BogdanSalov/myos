/*
 * ext4: structures on the disk and what the files of kernel/fs/ext4/ share
 *
 *   super.c    mount, features, superblock and group descriptors
 *   cache.c    metadata blocks in memory and the running transaction
 *   journal.c  jbd2: recovery and commit
 *   alloc.c    bitmaps: blocks and inodes
 *   extent.c   file blocks in extent trees
 *   inode.c    inodes, truncating, deleting, orphans
 *   file.c     reading and writing, delayed writes, reading ahead
 *   dir.c      directory blocks and the hashed index (htree)
 *   namei.c    names: create, link, unlink, rename
 *   hash.c     crc32c, crc16 and the directory hashes
 *
 * Only what Linux makes with "mkfs.ext4" is written: extents, a journal inside
 * the volume, the half MD4 index. A volume without extents (ext2, ext3) isn't
 * mounted, one with a feature that the writing doesn't know is read only.
 *
 * On the disk everything is little endian (like the CPU), only the journal is
 * big endian.
 */

#ifndef EXT4_INT_H
#define EXT4_INT_H

#include "ext4.h"

#ifdef __MYOS_KERNEL__
#include <shared/string.h>
#include <shared/errno.h>
#else
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#endif

#define PACKED __attribute__((__packed__))

#define E4_MODE_FMT     0170000
#define E4_MODE_FIFO    0010000
#define E4_MODE_CHR     0020000
#define E4_MODE_DIR     0040000
#define E4_MODE_BLK     0060000
#define E4_MODE_REG     0100000
#define E4_MODE_LNK     0120000
#define E4_MODE_SOCK    0140000

/* ------------------------------------------------------------------------- */
/* The superblock                                                            */
/* ------------------------------------------------------------------------- */

#define E4_MAGIC        0xEF53
#define E4_SB_OFFSET    1024
#define E4_SB_SIZE      1024

typedef struct {
    uint32_t inodes_count;
    uint32_t blocks_count_lo;
    uint32_t r_blocks_count_lo;
    uint32_t free_blocks_lo;
    uint32_t free_inodes;
    uint32_t first_data_block;
    uint32_t log_block_size;
    uint32_t log_cluster_size;
    uint32_t blocks_per_group;
    uint32_t clusters_per_group;
    uint32_t inodes_per_group;
    uint32_t mtime;
    uint32_t wtime;
    uint16_t mnt_count;
    uint16_t max_mnt_count;
    uint16_t magic;
    uint16_t state;
    uint16_t errors;
    uint16_t minor_rev;
    uint32_t lastcheck;
    uint32_t checkinterval;
    uint32_t creator_os;
    uint32_t rev_level;
    uint16_t def_resuid;
    uint16_t def_resgid;
    uint32_t first_ino;
    uint16_t inode_size;
    uint16_t block_group_nr;
    uint32_t compat;
    uint32_t incompat;
    uint32_t ro_compat;
    uint8_t uuid[16];
    char volume_name[16];
    char last_mounted[64];
    uint32_t algorithm_bitmap;
    uint8_t prealloc_blocks;
    uint8_t prealloc_dir_blocks;
    uint16_t reserved_gdt_blocks;
    uint8_t journal_uuid[16];
    uint32_t journal_inum;
    uint32_t journal_dev;
    uint32_t last_orphan;
    uint32_t hash_seed[4];
    uint8_t def_hash_version;
    uint8_t jnl_backup_type;
    uint16_t desc_size;
    uint32_t default_mount_opts;
    uint32_t first_meta_bg;
    uint32_t mkfs_time;
    uint32_t jnl_blocks[17];
    uint32_t blocks_count_hi;
    uint32_t r_blocks_count_hi;
    uint32_t free_blocks_hi;
    uint16_t min_extra_isize;
    uint16_t want_extra_isize;
    uint32_t flags;
    uint16_t raid_stride;
    uint16_t mmp_interval;
    uint64_t mmp_block;
    uint32_t raid_stripe_width;
    uint8_t log_groups_per_flex;
    uint8_t checksum_type;
    uint16_t reserved_pad;
    uint64_t kbytes_written;
    uint8_t skip1[0x24C - 0x180];
    uint32_t backup_bgs[2];             // 0x24C
    uint8_t skip2[0x270 - 0x254];
    uint32_t checksum_seed;             // 0x270
    uint8_t skip3[0x280 - 0x274];
    uint32_t orphan_file_inum;          // 0x280
    uint8_t skip4[0x3FC - 0x284];
    uint32_t checksum;                  // 0x3FC
} PACKED e4_super_t;

_Static_assert(sizeof(e4_super_t) == E4_SB_SIZE, "ext4 superblock layout");

// state
#define E4_STATE_VALID  1
#define E4_STATE_ERROR  2

// flags
#define E4_FLAG_UNSIGNED_HASH   2

#define E4_COMPAT_HAS_JOURNAL   0x0004
#define E4_COMPAT_DIR_INDEX     0x0020
#define E4_COMPAT_SPARSE_SUPER2 0x0200
#define E4_COMPAT_ORPHAN_FILE   0x1000

#define E4_INCOMPAT_FILETYPE    0x0002
#define E4_INCOMPAT_RECOVER     0x0004
#define E4_INCOMPAT_META_BG     0x0010
#define E4_INCOMPAT_EXTENTS     0x0040
#define E4_INCOMPAT_64BIT       0x0080
#define E4_INCOMPAT_FLEX_BG     0x0200
#define E4_INCOMPAT_EA_INODE    0x0400
#define E4_INCOMPAT_CSUM_SEED   0x2000
#define E4_INCOMPAT_LARGEDIR    0x4000

#define E4_RO_SPARSE_SUPER      0x0001
#define E4_RO_LARGE_FILE        0x0002
#define E4_RO_HUGE_FILE         0x0008
#define E4_RO_GDT_CSUM          0x0010
#define E4_RO_DIR_NLINK         0x0020
#define E4_RO_EXTRA_ISIZE       0x0040
#define E4_RO_METADATA_CSUM     0x0400
#define E4_RO_ORPHAN_PRESENT    0x10000

// What the driver can't do without
#define E4_INCOMPAT_NEEDED  (E4_INCOMPAT_FILETYPE | E4_INCOMPAT_EXTENTS)
// With one that isn't here the volume can't be read
#define E4_INCOMPAT_KNOWN   (E4_INCOMPAT_FILETYPE | E4_INCOMPAT_RECOVER | E4_INCOMPAT_META_BG | \
                             E4_INCOMPAT_EXTENTS | E4_INCOMPAT_64BIT | E4_INCOMPAT_FLEX_BG | \
                             E4_INCOMPAT_EA_INODE | E4_INCOMPAT_CSUM_SEED | E4_INCOMPAT_LARGEDIR)
// EA_INODE: attributes in inodes of their own, deleting a file would leak them
#define E4_INCOMPAT_RDONLY  E4_INCOMPAT_EA_INODE
// With one that isn't here it can be read, not written
#define E4_RO_KNOWN         (E4_RO_SPARSE_SUPER | E4_RO_LARGE_FILE | E4_RO_HUGE_FILE | \
                             E4_RO_GDT_CSUM | E4_RO_DIR_NLINK | E4_RO_EXTRA_ISIZE | \
                             E4_RO_METADATA_CSUM | E4_RO_ORPHAN_PRESENT)

/* ------------------------------------------------------------------------- */
/* Groups, inodes, extents, directories                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t block_bitmap_lo;
    uint32_t inode_bitmap_lo;
    uint32_t inode_table_lo;
    uint16_t free_blocks_lo;
    uint16_t free_inodes_lo;
    uint16_t used_dirs_lo;
    uint16_t flags;
    uint32_t exclude_bitmap_lo;
    uint16_t block_bitmap_csum_lo;
    uint16_t inode_bitmap_csum_lo;
    uint16_t itable_unused_lo;
    uint16_t checksum;
    // From here only with 64-byte descriptors
    uint32_t block_bitmap_hi;
    uint32_t inode_bitmap_hi;
    uint32_t inode_table_hi;
    uint16_t free_blocks_hi;
    uint16_t free_inodes_hi;
    uint16_t used_dirs_hi;
    uint16_t itable_unused_hi;
    uint32_t exclude_bitmap_hi;
    uint16_t block_bitmap_csum_hi;
    uint16_t inode_bitmap_csum_hi;
    uint32_t reserved;
} PACKED e4_group_t;

#define E4_BG_INODE_UNINIT  1       // the inode bitmap was never written
#define E4_BG_BLOCK_UNINIT  2       // the block bitmap was never written

typedef struct {
    uint16_t mode;
    uint16_t uid_lo;
    uint32_t size_lo;
    uint32_t atime;
    uint32_t ctime;
    uint32_t mtime;
    uint32_t dtime;                 // deletion time; next inode while on the orphan list
    uint16_t gid_lo;
    uint16_t links;
    uint32_t blocks_lo;
    uint32_t flags;
    uint32_t osd1;
    uint32_t block[15];             // extent tree root or short link target
    uint32_t generation;
    uint32_t file_acl_lo;
    uint32_t size_hi;
    uint32_t obso_faddr;
    uint16_t blocks_hi;
    uint16_t file_acl_hi;
    uint16_t uid_hi;
    uint16_t gid_hi;
    uint16_t checksum_lo;
    uint16_t reserved;
    // From here only in inodes larger than 128 bytes, up to extra_isize
    uint16_t extra_isize;
    uint16_t checksum_hi;
    uint32_t ctime_extra;
    uint32_t mtime_extra;
    uint32_t atime_extra;
    uint32_t crtime;
    uint32_t crtime_extra;
    uint32_t version_hi;
    uint32_t projid;
} PACKED e4_dinode_t;

#define E4_OLD_INODE_SIZE   128

#define E4_IMMUTABLE_FL     0x00000010
#define E4_APPEND_FL        0x00000020
#define E4_ENCRYPT_FL       0x00000800
#define E4_INDEX_FL         0x00001000
#define E4_HUGE_FILE_FL     0x00040000
#define E4_EXTENTS_FL       0x00080000
#define E4_VERITY_FL        0x00100000
#define E4_INLINE_DATA_FL   0x10000000

typedef struct {
    uint16_t magic;
    uint16_t entries;
    uint16_t max;
    uint16_t depth;                 // 0: the entries are extents
    uint32_t generation;
} PACKED e4_ext_header_t;

typedef struct {
    uint32_t block;                 // first block of the file it maps
    uint16_t len;                   // above E4_EXT_MAX: unwritten, reads as zeros
    uint16_t start_hi;
    uint32_t start_lo;
} PACKED e4_extent_t;

typedef struct {
    uint32_t block;
    uint32_t leaf_lo;
    uint16_t leaf_hi;
    uint16_t unused;
} PACKED e4_ext_index_t;

#define E4_EXT_MAGIC        0xF30A
#define E4_EXT_MAX          32768   // blocks in one written extent
#define E4_EXT_MAX_UNWR     32767
#define E4_EXT_DEPTH_MAX    5

typedef struct {
    uint32_t inode;                 // 0: free
    uint16_t rec_len;
    uint8_t name_len;
    uint8_t file_type;
    char name[];
} PACKED e4_dirent_t;

#define E4_DIR_HEAD         8
#define E4_DIR_LEN(n)       (((uint32_t) (n) + E4_DIR_HEAD + 3) & ~3u)
#define E4_DIR_TAIL         12      // the checksum at the end of a directory block
#define E4_DIR_TAIL_TYPE    0xDE

typedef struct {
    uint32_t hash;
    uint32_t block;
} PACKED e4_dx_entry_t;             // in the first one hash is {limit, count}

/* ------------------------------------------------------------------------- */
/* In memory                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct e4_buf {
    uint64_t blk;
    uint8_t *data;
    int refs;
    uint8_t dirty;                  // part of the running transaction
    uint8_t verified;               // its checksum was checked
    struct e4_buf *hnext;
    struct e4_buf *prev, *next;     // unused clean ones, the oldest first
} e4_buf_t;

#define E4_HASH_SIZE        1024

typedef struct {
    uint64_t start;
    uint32_t len;
} e4_run_t;

#define E4_FREED_MAX        512
// Blocks one step of an operation can change at most
#define E4_STEP_BLOCKS      64
#define E4_TXN_SLACK        256
#define E4_TXN_BLOCKS       1024

#define E4_JMAP_SIZE        4096

// Where the journal's blocks are
typedef struct {
    uint32_t first;                 // block of the journal
    uint32_t len;
    uint64_t start;                 // block of the volume
} e4_jrun_t;

// A block whose current contents are in the journal (not replayed)
typedef struct e4_jmap {
    uint64_t blk;
    uint64_t where;
    int escaped;
    struct e4_jmap *next;
} e4_jmap_t;

typedef struct {
    uint32_t maxlen, first, last;   // the log is [first, last)
    uint32_t seq;                   // the next transaction
    uint32_t incompat;
    uint32_t csum_seed;
    uint8_t *sb;                    // its superblock (one block of the volume)
    e4_jrun_t *runs;
    int nruns;
    uint32_t log_pos;               // the block of the journal the first one in fs->io goes to
} e4_journal_t;

struct ext4_inode {
    ext4_fs_t *fs;
    uint32_t ino;
    int refs;
    ext4_inode_t *next;
    // The orphan list (inodes to free or truncate after a crash)
    int orphan;
    ext4_inode_t *onext, *oprev;
    uint32_t seed;                  // of its checksums
    uint32_t dir_hint;              // directories: the block of the last insertion
    // Written by programs, not yet given blocks (file.c)
    uint8_t *wb;
    uint32_t wb_cap, wb_len, wb_blocks;     // wb_blocks: reserved for it
    uint64_t wb_off;
    int wb_error;                           // it couldn't be written: told once
    // Read ahead of a program that reads in order
    uint8_t *ra;
    uint32_t ra_len;
    uint64_t ra_off, ra_next;               // ra_next: the end of the last read
    e4_dinode_t *d;                 // inode_size bytes, ext4_inode_store writes them
};

struct ext4_fs {
    ext4_env_t env;
    int rdonly;
    int failed;                     // an error: nothing is written any more
    int no_replay;                  // the journal is applied in memory only
    int counted;                    // the free counters of the superblock are right
    int active;                     // marked "in use" on the disk
    int orphans_done;

    uint32_t bs, bs_bits, spb;      // block size, sectors per block
    uint32_t inode_size, desc_size, desc_per_block;
    uint32_t groups, gdt_blocks, itable_blocks;
    uint64_t blocks;
    int csum, gdt_csum;             // metadata_csum; the older one of the descriptors
    uint32_t csum_seed;

    e4_buf_t *sb_buf;               // the block with the superblock, always in memory
    e4_super_t *sb;                 // inside it
    int sb_changed;

    e4_buf_t *hash[E4_HASH_SIZE];
    e4_buf_t lru;                   // head of the ring of unused buffers
    int nclean, clean_max;
    e4_buf_t **txn;                 // buffers of the running transaction
    int ntxn, txn_max, txn_size;    // txn_max: no new step after so many, txn_size: the array
    int op_dirtied;                 // the running operation changed something
    // Freed by the running transaction: not used again before its commit
    e4_run_t freed[E4_FREED_MAX];
    int nfreed;
    uint64_t freed_blocks;

    e4_journal_t j;
    e4_jmap_t **jmap;               // no_replay: hash table of blocks in the journal

    ext4_inode_t *inodes;
    ext4_inode_t *orphans;          // the first one of the list on the disk

    // File data on its way to the volume (batch_n blocks for batch_blk), and during
    // a commit the blocks of the log: neighbours go with one request
    uint8_t *io;
    uint32_t io_max, batch_n;
    uint64_t batch_blk;
    uint64_t reserved;              // blocks for the delayed writes of all inodes
    int promised;                   // one of them is being written: it can have what was reserved
    uint64_t buffered;              // memory they and the read ahead take

    uint8_t *bounce;                // one block
    uint8_t *scratch;               // one block (bitmap with the freed blocks in it)
};

static inline int e4_compat(ext4_fs_t *fs, uint32_t f) { return (fs->sb->compat & f) != 0; }
static inline int e4_incompat(ext4_fs_t *fs, uint32_t f) { return (fs->sb->incompat & f) != 0; }
static inline int e4_rocompat(ext4_fs_t *fs, uint32_t f) { return (fs->sb->ro_compat & f) != 0; }

/* hash.c */
uint32_t e4_crc32c(uint32_t crc, const void *data, size_t n);
uint16_t e4_crc16(uint16_t crc, const void *data, size_t n);
#define E4_HASH_HALF_MD4    1       // the only version of the index known here
uint32_t e4_dir_hash(ext4_fs_t *fs, const char *name, int len);

/* super.c */
void e4_log(ext4_fs_t *fs, int level, const char *fmt, ...);
// The volume is damaged or can't be written: read only from now on. Returns -EIO
int e4_fail(ext4_fs_t *fs, const char *fmt, ...);
int e4_group_get(ext4_fs_t *fs, uint32_t g, e4_buf_t **b, e4_group_t **gd);
void e4_group_dirty(ext4_fs_t *fs, uint32_t g, e4_buf_t *b, e4_group_t *gd);
int e4_has_super(ext4_fs_t *fs, uint32_t g);
uint32_t e4_group_desc_blocks(ext4_fs_t *fs, uint32_t g);   // superblock and descriptors in it
void e4_super_seal(ext4_fs_t *fs);                          // checksum
int e4_activate(ext4_fs_t *fs);                             // before the first change
static inline uint64_t e4_group_first(ext4_fs_t *fs, uint32_t g) {
    return fs->sb->first_data_block + (uint64_t) g * fs->sb->blocks_per_group;
}
static inline uint32_t e4_group_blocks(ext4_fs_t *fs, uint32_t g) {
    uint64_t left = fs->blocks - e4_group_first(fs, g);
    return left < fs->sb->blocks_per_group ? (uint32_t) left : fs->sb->blocks_per_group;
}
static inline uint64_t e4_gd64(ext4_fs_t *fs, uint32_t lo, uint32_t hi) {
    return fs->desc_size >= 64 ? lo | (uint64_t) hi << 32 : lo;
}
static inline uint32_t e4_gd32(ext4_fs_t *fs, uint16_t lo, uint16_t hi) {
    return fs->desc_size >= 64 ? lo | (uint32_t) hi << 16 : lo;
}
uint64_t e4_free_blocks(ext4_fs_t *fs);
void e4_add_free_blocks(ext4_fs_t *fs, int64_t n);

/* cache.c */
// Blocks straight from and to the volume (through the journal of a no_replay mount)
int e4_dev_read(ext4_fs_t *fs, uint64_t blk, uint32_t count, void *buf);
int e4_dev_write(ext4_fs_t *fs, uint64_t blk, uint32_t count, const void *buf);
int e4_dev_flush(ext4_fs_t *fs);
// The same for file data, but it may stay in fs->io until the next commit
int e4_data_write(ext4_fs_t *fs, uint64_t blk, uint32_t count, const void *buf);
int e4_data_submit(ext4_fs_t *fs);
int e4_bread(ext4_fs_t *fs, uint64_t blk, e4_buf_t **out);
int e4_bzero(ext4_fs_t *fs, uint64_t blk, e4_buf_t **out);  // new contents: zeros
void e4_bput(ext4_fs_t *fs, e4_buf_t *b);
void e4_bdirty(ext4_fs_t *fs, e4_buf_t *b);
void e4_bforget(ext4_fs_t *fs, uint64_t blk);               // the block was freed
void e4_cache_drop(ext4_fs_t *fs);                          // all unused buffers
// Every change is between op_begin and op_end. need: data blocks it wants to take
int e4_op_begin(ext4_fs_t *fs, uint64_t need);
// A failed operation that already changed something can't be undone: r < 0 with
// an I/O error or no memory stops the writing. Returns r
int e4_op_end(ext4_fs_t *fs, int r);
int e4_op_split(ext4_fs_t *fs);     // between two steps, all is consistent: commits if there is no room for another
int e4_commit(ext4_fs_t *fs);

/* journal.c */
int e4_journal_open(ext4_fs_t *fs);     // recovery included
void e4_journal_close(ext4_fs_t *fs);
int e4_journal_start(ext4_fs_t *fs);    // the log may be used from now on
int e4_journal_stop(ext4_fs_t *fs);     // empty and clean
int e4_journal_write(ext4_fs_t *fs);    // the running transaction, up to its commit block
int e4_journal_done(ext4_fs_t *fs);     // it is in place: the log is free again
uint32_t e4_journal_room(ext4_fs_t *fs);    // blocks one transaction can have
int e4_jmap_read(ext4_fs_t *fs, uint64_t blk, void *buf);   // 1 read, 0 not in the journal

/* alloc.c */
int e4_alloc_blocks(ext4_fs_t *fs, uint64_t goal, uint32_t want, int data, uint64_t *start, uint32_t *got);
int e4_free_run(ext4_fs_t *fs, uint64_t start, uint32_t len, int metadata);
int e4_alloc_inode(ext4_fs_t *fs, ext4_inode_t *dir, int is_dir, uint32_t *ino);
uint64_t e4_room(ext4_fs_t *fs, int data);     // blocks that file data or metadata can have now
int e4_release_inode(ext4_fs_t *fs, uint32_t ino, int is_dir);

/* Mapping of file blocks */
#define E4_HOLE         0
#define E4_MAPPED       1
#define E4_UNWRITTEN    2
typedef struct {
    int state;
    uint32_t len;               // blocks from the asked one with the same answer
    uint64_t start;             // on the volume, if not a hole
    uint64_t goal;              // a hole: where its blocks would fit best
} e4_map_t;

/* extent.c */
void e4_ext_init(ext4_inode_t *in);
int e4_ext_map(ext4_inode_t *in, uint32_t lblk, e4_map_t *m);
int e4_ext_add(ext4_inode_t *in, uint32_t lblk, uint32_t len, uint64_t start);
int e4_ext_written(ext4_inode_t *in, uint32_t lblk, uint32_t len);  // unwritten -> written
int e4_ext_cut(ext4_inode_t *in, uint32_t from);    // frees one piece after from: 1, 0 none left

/* inode.c */
static inline int e4_is(ext4_inode_t *in, uint32_t fmt) { return (in->d->mode & E4_MODE_FMT) == fmt; }
uint64_t e4_isize(ext4_inode_t *in);
void e4_set_isize(ext4_inode_t *in, uint64_t size);
void e4_add_blocks(ext4_inode_t *in, int64_t n);    // blocks it uses, in blocks of the volume
void e4_touch(ext4_inode_t *in, int mtime);         // ctime, mtime now
int e4_store(ext4_inode_t *in);                     // to its block of the inode table
int e4_inew(ext4_fs_t *fs, ext4_inode_t *dir, uint32_t mode, ext4_inode_t **out);
int e4_orphan_add(ext4_inode_t *in);
int e4_orphan_del(ext4_inode_t *in);
int e4_orphans_recover(ext4_fs_t *fs);
void e4_link_dec(ext4_inode_t *in);
int e4_link_inc(ext4_inode_t *in);

/* file.c */
int e4_data_ok(ext4_inode_t *in);       // the contents are in the way this driver knows
int e4_may_change(ext4_inode_t *in);
int e4_wb_flush(ext4_inode_t *in);      // delayed writes get their blocks
void e4_wb_drop(ext4_inode_t *in);      // forgets them and what was read ahead

/* dir.c */
int e4_dir_find(ext4_inode_t *dir, const char *name, int len, e4_buf_t **b, uint32_t *off, uint32_t *lblk);
int e4_dir_add(ext4_inode_t *dir, const char *name, int len, ext4_inode_t *in);
int e4_dir_remove(ext4_inode_t *dir, const char *name, int len);
int e4_dir_replace(ext4_inode_t *dir, const char *name, int len, ext4_inode_t *in);
int e4_dir_init(ext4_inode_t *dir, uint32_t parent);
int e4_dir_set_parent(ext4_inode_t *dir, uint32_t parent);
int e4_dir_empty(ext4_inode_t *dir);                // 1, 0 or < 0

#endif
