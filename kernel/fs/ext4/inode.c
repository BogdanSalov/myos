/*
 * ext4: inodes, truncating and deleting, the orphan list
 *
 * An inode in use is in memory once (ext4_iget); every operation that changes it
 * ends with e4_store, which puts it into its block of the inode table.
 *
 * Freeing a big file takes several transactions. Meanwhile (and while a file
 * without a name is still open) its inode is on the orphan list of the
 * superblock: after a crash the work is finished by whoever writes to the
 * volume next.
 */

#include "ext4_int.h"

/* ------------------------------------------------------------------------- */
/* Fields                                                                    */
/* ------------------------------------------------------------------------- */

// The inode has the field f of its large part
#define HAS_FIELD(in, f) ((in)->fs->inode_size > E4_OLD_INODE_SIZE && \
    E4_OLD_INODE_SIZE + (uint32_t) (in)->d->extra_isize >= \
    __builtin_offsetof(e4_dinode_t, f) + sizeof((in)->d->f))

uint64_t e4_isize(ext4_inode_t *in) {
    return in->d->size_lo | (uint64_t) in->d->size_hi << 32;
}

void e4_set_isize(ext4_inode_t *in, uint64_t size) {
    in->d->size_lo = (uint32_t) size;
    in->d->size_hi = (uint32_t) (size >> 32);
}

static uint64_t get_blocks(ext4_inode_t *in) {
    uint64_t n = in->d->blocks_lo;
    if(e4_rocompat(in->fs, E4_RO_HUGE_FILE))
        n |= (uint64_t) in->d->blocks_hi << 32;
    return (in->d->flags & E4_HUGE_FILE_FL) ? n * in->fs->spb : n;
}

void e4_add_blocks(ext4_inode_t *in, int64_t n) {
    uint64_t v = get_blocks(in) + n * (int64_t) in->fs->spb;
    in->d->flags &= ~E4_HUGE_FILE_FL;
    if(v >> 48) {
        in->d->flags |= E4_HUGE_FILE_FL;
        v /= in->fs->spb;
    }
    in->d->blocks_lo = (uint32_t) v;
    in->d->blocks_hi = (uint16_t) (v >> 32);
}

static uint64_t file_acl(ext4_inode_t *in) {
    return in->d->file_acl_lo | (e4_incompat(in->fs, E4_INCOMPAT_64BIT) ? (uint64_t) in->d->file_acl_hi << 32 : 0);
}

// Seconds after 2038: two more bits, beside the nanoseconds
static void set_time(uint32_t *sec, uint32_t *extra, int64_t s, uint32_t ns) {
    *sec = (uint32_t) s;
    int64_t epoch = (s - (int32_t) s) >> 32;
    *extra = ns << 2 | ((uint32_t) epoch & 3);
}

void e4_touch(ext4_inode_t *in, int mtime) {
    uint64_t now = in->fs->env.now();
    e4_dinode_t *d = in->d;
    uint32_t t, x;
    int extra = HAS_FIELD(in, ctime_extra);
    set_time(&t, &x, (int64_t) (now / 1000000000ULL), (uint32_t) (now % 1000000000ULL));
    d->ctime = t;
    if(extra)
        d->ctime_extra = x;
    if(mtime) {
        d->mtime = t;
        if(HAS_FIELD(in, mtime_extra))
            d->mtime_extra = x;
    }
}

/* ------------------------------------------------------------------------- */
/* Loading and storing                                                       */
/* ------------------------------------------------------------------------- */

static int table_block(ext4_fs_t *fs, uint32_t ino, uint64_t *blk, uint32_t *off) {
    uint32_t g = (ino - 1) / fs->sb->inodes_per_group, i = (ino - 1) % fs->sb->inodes_per_group;
    e4_buf_t *b;
    e4_group_t *gd;
    int r = e4_group_get(fs, g, &b, &gd);
    if(r < 0)
        return r;
    uint64_t at = (uint64_t) i * fs->inode_size;
    *blk = e4_gd64(fs, gd->inode_table_lo, gd->inode_table_hi) + (at >> fs->bs_bits);
    *off = (uint32_t) at & (fs->bs - 1);
    e4_bput(fs, b);
    return 0;
}

static uint32_t inode_csum(ext4_inode_t *in, int with_hi) {
    // The fields of the checksum count as zeros
    e4_dinode_t *d = in->d;
    uint16_t lo = d->checksum_lo, hi = 0;
    d->checksum_lo = 0;
    if(with_hi) {
        hi = d->checksum_hi;
        d->checksum_hi = 0;
    }
    uint32_t c = e4_crc32c(in->seed, d, in->fs->inode_size);
    d->checksum_lo = lo;
    if(with_hi)
        d->checksum_hi = hi;
    return c;
}

static void set_seed(ext4_inode_t *in) {
    in->seed = e4_crc32c(in->fs->csum_seed, &in->ino, 4);
    in->seed = e4_crc32c(in->seed, &in->d->generation, 4);
}

int e4_store(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    uint64_t blk;
    uint32_t off;
    e4_buf_t *b;
    fs->op_dirtied = 1;         // the inode in memory did change
    int r = table_block(fs, in->ino, &blk, &off);
    if(r < 0 || (r = e4_bread(fs, blk, &b)) < 0)
        return r;
    if(fs->csum) {
        int hi = HAS_FIELD(in, checksum_hi);
        uint32_t c = inode_csum(in, hi);
        in->d->checksum_lo = (uint16_t) c;
        if(hi)
            in->d->checksum_hi = (uint16_t) (c >> 16);
    }
    memcpy(b->data + off, in->d, fs->inode_size);
    e4_bdirty(fs, b);
    e4_bput(fs, b);
    return fs->failed ? -EIO : 0;
}

static ext4_inode_t *inode_new(ext4_fs_t *fs, uint32_t ino) {
    ext4_inode_t *in = fs->env.alloc(sizeof(*in));
    if(in == NULL)
        return NULL;
    memset(in, 0, sizeof(*in));
    // At least the whole structure: HAS_FIELD tells what is real
    size_t size = fs->inode_size > sizeof(e4_dinode_t) ? fs->inode_size : sizeof(e4_dinode_t);
    in->d = fs->env.alloc(size);
    if(in->d == NULL) {
        fs->env.free(in);
        return NULL;
    }
    memset(in->d, 0, size);
    in->fs = fs;
    in->ino = ino;
    in->refs = 1;
    in->next = fs->inodes[ino % E4_INODE_BUCKETS];
    fs->inodes[ino % E4_INODE_BUCKETS] = in;
    return in;
}

static void inode_drop(ext4_inode_t *in) {
    ext4_inode_t **link = &in->fs->inodes[in->ino % E4_INODE_BUCKETS];
    while(*link != in)
        link = &(*link)->next;
    *link = in->next;
    in->fs->env.free(in->d);
    in->fs->env.free(in);
}

static int inode_check(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    e4_dinode_t *d = in->d;
    if(fs->inode_size > E4_OLD_INODE_SIZE && E4_OLD_INODE_SIZE + (uint32_t) d->extra_isize > fs->inode_size)
        return e4_fail(fs, "inode %u: damaged", in->ino);
    if(fs->csum) {
        int hi = HAS_FIELD(in, checksum_hi);
        uint32_t c = inode_csum(in, hi);
        if((uint16_t) c != d->checksum_lo || (hi && (uint16_t) (c >> 16) != d->checksum_hi))
            return e4_fail(fs, "inode %u: wrong checksum", in->ino);
    }
    return d->mode == 0 ? -ENOENT : 0;
}

// unlinked: one without names is welcome too (an orphan of the last mount)
static int get_inode(ext4_fs_t *fs, uint32_t ino, int unlinked, ext4_inode_t **out) {
    for(ext4_inode_t *in = fs->inodes[ino % E4_INODE_BUCKETS]; in; in = in->next) {
        if(in->ino == ino) {
            in->refs++;
            *out = in;
            return 0;
        }
    }
    *out = NULL;
    if(ino == 0 || ino > fs->sb->inodes_count)
        return e4_fail(fs, "inode number %u is impossible", ino);
    uint64_t blk;
    uint32_t off;
    e4_buf_t *b;
    int r = table_block(fs, ino, &blk, &off);
    if(r < 0 || (r = e4_bread(fs, blk, &b)) < 0)
        return r;
    ext4_inode_t *in = inode_new(fs, ino);
    if(in) {
        memcpy(in->d, b->data + off, fs->inode_size);
        set_seed(in);
    }
    e4_bput(fs, b);
    if(in == NULL)
        return -ENOMEM;
    r = inode_check(in);
    if(r == 0 && in->d->links == 0 && !unlinked)
        r = -ENOENT;
    if(r < 0) {
        inode_drop(in);
        return r;
    }
    *out = in;
    return 0;
}

int ext4_iget(ext4_fs_t *fs, uint32_t ino, ext4_inode_t **out) {
    return get_inode(fs, ino, 0, out);
}

/**
 * A new inode for something in dir, without a name yet (links 0)
 */
int e4_inew(ext4_fs_t *fs, ext4_inode_t *dir, uint32_t mode, ext4_inode_t **out) {
    uint32_t ino;
    int r = e4_alloc_inode(fs, dir, (mode & E4_MODE_FMT) == E4_MODE_DIR, &ino);
    if(r < 0)
        return r;
    ext4_inode_t *in = inode_new(fs, ino);
    if(in == NULL) {
        r = e4_release_inode(fs, ino, (mode & E4_MODE_FMT) == E4_MODE_DIR);
        return r < 0 ? r : -ENOSPC;
    }
    e4_dinode_t *d = in->d;
    d->mode = (uint16_t) mode;
    // The caller knows no users: what is made in somebody's directory is theirs
    d->uid_lo = dir->d->uid_lo;
    d->uid_hi = dir->d->uid_hi;
    d->gid_lo = dir->d->gid_lo;
    d->gid_hi = dir->d->gid_hi;
    d->generation = fs->env.random();
    if(fs->inode_size > E4_OLD_INODE_SIZE) {
        uint32_t extra = fs->sb->want_extra_isize ? fs->sb->want_extra_isize : 32;
        if(extra > fs->inode_size - E4_OLD_INODE_SIZE)
            extra = fs->inode_size - E4_OLD_INODE_SIZE;
        d->extra_isize = (uint16_t) extra;
    }
    set_seed(in);
    e4_touch(in, 1);
    d->atime = d->mtime;
    if(HAS_FIELD(in, atime_extra))
        d->atime_extra = d->mtime_extra;
    if(HAS_FIELD(in, crtime_extra)) {
        d->crtime = d->mtime;
        d->crtime_extra = d->mtime_extra;
    }
    d->flags = E4_EXTENTS_FL;
    e4_ext_init(in);
    if((r = e4_store(in)) < 0) {
        inode_drop(in);
        return r;
    }
    *out = in;
    return 0;
}

// Directories count at most this many links, 1 means "a lot" (dir_nlink)
#define LINK_MAX_DIR    65000

int e4_link_inc(ext4_inode_t *in) {
    int dir = e4_is(in, E4_MODE_DIR);
    if(dir && in->d->links == 1)
        return 0;
    if(in->d->links >= LINK_MAX_DIR) {
        if(!dir || !e4_rocompat(in->fs, E4_RO_DIR_NLINK))
            return -EMLINK;
        in->d->links = 1;
        return 0;
    }
    in->d->links++;
    return 0;
}

void e4_link_dec(ext4_inode_t *in) {
    // A directory in use has at least 2, or 1 for "a lot"
    if(in->d->links && !(e4_is(in, E4_MODE_DIR) && in->d->links <= 2))
        in->d->links--;
}

void ext4_stat(ext4_inode_t *in, ext4_stat_t *st) {
    e4_dinode_t *d = in->d;
    memset(st, 0, sizeof(*st));
    st->ino = in->ino;
    st->mode = d->mode;
    st->uid = d->uid_lo | (uint32_t) d->uid_hi << 16;
    st->gid = d->gid_lo | (uint32_t) d->gid_hi << 16;
    st->nlink = d->links;
    st->size = e4_isize(in);
    if(in->wb_len && in->wb_off + in->wb_len > st->size)
        st->size = in->wb_off + in->wb_len;
    st->blocks = get_blocks(in) + (uint64_t) in->wb_blocks * in->fs->spb;
    st->mtime = (int32_t) d->mtime;
    if(HAS_FIELD(in, mtime_extra))
        st->mtime += (int64_t) (d->mtime_extra & 3) << 32;
}

int ext4_chmod(ext4_inode_t *in, uint32_t mode) {
    int r = e4_op_begin(in->fs, 0);
    if(r < 0)
        return r;
    in->d->mode = (uint16_t) ((in->d->mode & E4_MODE_FMT) | (mode & 07777));
    e4_touch(in, 0);
    return e4_op_end(in->fs, e4_store(in));
}

int ext4_utime(ext4_inode_t *in, int64_t sec, uint32_t nsec) {
    int extra = HAS_FIELD(in, mtime_extra);
    // 1901 to 2446, or to 2038 in small inodes
    int64_t min = -(1LL << 31), max = (extra ? 3LL << 32 : 0) + (1LL << 31) - 1;
    if(sec < min || sec > max) {
        sec = sec < min ? min : max;
        nsec = 0;
    }
    int r = e4_op_begin(in->fs, 0);
    if(r < 0)
        return r;
    uint32_t t, x;
    set_time(&t, &x, sec, nsec);
    in->d->mtime = t;
    if(extra)
        in->d->mtime_extra = x;
    e4_touch(in, 0);
    return e4_op_end(in->fs, e4_store(in));
}

/* ------------------------------------------------------------------------- */
/* Freeing                                                                   */
/* ------------------------------------------------------------------------- */

int e4_orphan_add(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    if(in->orphan)
        return 0;
    // After a crash the list goes from the superblock through dtime
    in->d->dtime = fs->sb->last_orphan;
    fs->sb->last_orphan = in->ino;
    fs->sb_changed = 1;
    in->orphan = 1;
    in->oprev = NULL;
    in->onext = fs->orphans;
    if(fs->orphans)
        fs->orphans->oprev = in;
    fs->orphans = in;
    return e4_store(in);
}

int e4_orphan_del(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    int r = 0;
    if(!in->orphan)
        return 0;
    uint32_t next = in->d->dtime;
    if(in->oprev) {
        in->oprev->d->dtime = next;
        in->oprev->onext = in->onext;
        r = e4_store(in->oprev);
    } else {
        fs->sb->last_orphan = next;
        fs->sb_changed = 1;
        fs->orphans = in->onext;
    }
    if(in->onext)
        in->onext->oprev = in->oprev;
    in->orphan = 0;
    in->onext = in->oprev = NULL;
    in->d->dtime = 0;
    int s = e4_store(in);
    return r < 0 ? r : s;
}

/**
 * Frees the blocks after size, in as many transactions as it takes. The inode
 * is on the orphan list
 */
static int cut_blocks(ext4_inode_t *in, uint64_t size) {
    ext4_fs_t *fs = in->fs;
    uint64_t from = (size + fs->bs - 1) >> fs->bs_bits;
    if(from > 0xFFFFFFFFULL)
        return 0;
    int r;
    while((r = e4_ext_cut(in, (uint32_t) from)) > 0) {
        if((r = e4_store(in)) < 0 || (r = e4_op_split(fs)) < 0)
            break;
    }
    return r;
}

int ext4_truncate(ext4_inode_t *in, uint64_t size) {
    ext4_fs_t *fs = in->fs;
    if(!e4_is(in, E4_MODE_REG))
        return -EINVAL;
    int r = e4_may_change(in);
    if(r < 0)
        return r;
    if(in->d->flags & E4_APPEND_FL)
        return -EPERM;
    if(size > 0 && (r = e4_wb_flush(in)) < 0)
        return r;
    e4_wb_drop(in);
    if(size > 0xFFFFFFFEULL << fs->bs_bits)
        return -EFBIG;
    if((r = e4_op_begin(fs, 0)) < 0)
        return r;
    uint64_t old = e4_isize(in);
    uint32_t tail = (uint32_t) size & (fs->bs - 1);
    if(size < old && tail) {
        // The rest of the last block must read as zeros if the file grows again
        e4_map_t m;
        r = e4_ext_map(in, (uint32_t) (size >> fs->bs_bits), &m);
        if(r == 0 && m.state == E4_MAPPED && (r = e4_dev_read(fs, m.start, 1, fs->bounce)) == 0) {
            memset(fs->bounce + tail, 0, fs->bs - tail);
            r = e4_data_write(fs, m.start, 1, fs->bounce);
        }
        if(r < 0)
            return e4_op_end(fs, r);
    }
    e4_set_isize(in, size);
    e4_touch(in, 1);
    // Also without a smaller size: there may be blocks after the end (fallocate)
    if(size > old) {
        r = e4_store(in);
    } else {
        int listed = in->orphan;    // deleted and still open: it stays there
        r = e4_orphan_add(in);
        if(r == 0)
            r = cut_blocks(in, size);
        if(r == 0 && !listed)
            r = e4_orphan_del(in);
        else if(r == 0)
            r = e4_store(in);
    }
    return e4_op_end(fs, r);
}

// The block with extended attributes, which several inodes can share
static int free_xattrs(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    uint64_t blk = file_acl(in);
    e4_buf_t *b;
    if(blk == 0)
        return 0;
    int r = e4_bread(fs, blk, &b);
    if(r < 0)
        return r;
    // magic, refcount, blocks, hash, checksum
    uint32_t *h = (uint32_t *) b->data;
    if(h[0] != 0xEA020000) {
        e4_bput(fs, b);
        return e4_fail(fs, "inode %u: damaged attribute block", in->ino);
    }
    if(h[1] > 1) {
        h[1]--;
        if(fs->csum) {
            h[4] = 0;
            uint32_t c = e4_crc32c(fs->csum_seed, &blk, 8);
            h[4] = e4_crc32c(c, b->data, fs->bs);
        }
        e4_bdirty(fs, b);
        e4_bput(fs, b);
    } else {
        e4_bput(fs, b);
        r = e4_free_run(fs, blk, 1, 1);
    }
    in->d->file_acl_lo = 0;
    in->d->file_acl_hi = 0;
    e4_add_blocks(in, -1);
    return r;
}

// The last user of an inode without names is gone
static int delete_inode(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    int r = e4_op_begin(fs, 0);
    if(r < 0)
        return r;
    int is_dir = e4_is(in, E4_MODE_DIR);
    r = e4_orphan_add(in);
    // Devices and short links have no blocks: no tree either
    if(r == 0 && (in->d->flags & E4_EXTENTS_FL)) {
        e4_set_isize(in, 0);
        r = cut_blocks(in, 0);
    }
    if(r == 0)
        r = free_xattrs(in);
    if(r == 0)
        r = e4_orphan_del(in);
    if(r == 0) {
        in->d->dtime = (uint32_t) (fs->env.now() / 1000000000ULL);
        r = e4_store(in);
    }
    if(r == 0)
        r = e4_release_inode(fs, in->ino, is_dir);
    return e4_op_end(fs, r);
}

void ext4_iput(ext4_inode_t *in) {
    if(in == NULL || in->refs > 1) {
        if(in)
            in->refs--;
        return;
    }
    // The reference stays until the end: nobody finds the inode half deleted
    if(in->d->links)
        e4_wb_flush(in);
    e4_wb_drop(in);
    if(in->d->links == 0 && !ext4_is_readonly(in->fs))
        delete_inode(in);
    if(in->orphan) {
        // Read only after an error: the list on the disk keeps it
        if(in->oprev)
            in->oprev->onext = in->onext;
        else
            in->fs->orphans = in->onext;
        if(in->onext)
            in->onext->oprev = in->oprev;
    }
    inode_drop(in);
}

/* ------------------------------------------------------------------------- */
/* Orphans of the last mount                                                 */
/* ------------------------------------------------------------------------- */

// Finishes what a crash interrupted, on an inode of the list. Takes the reference
static int finish_orphan(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    int r = 0;
    if(in->d->links) {
        // It was being truncated; the others are deleted by the put
        r = e4_op_begin(fs, 0);
        if(r == 0 && (in->d->flags & E4_EXTENTS_FL))
            r = cut_blocks(in, e4_isize(in));
        if(r == 0)
            r = e4_orphan_del(in);
        r = e4_op_end(fs, r);
    }
    ext4_iput(in);
    return fs->failed ? -EIO : r;
}

/**
 * The orphan file (a list that many CPUs can add to): only read here, own
 * orphans go to the other list
 */
static int recover_orphan_file(ext4_fs_t *fs) {
    ext4_inode_t *file;
    int r = ext4_iget(fs, fs->sb->orphan_file_inum, &file);
    if(r < 0)
        return r;
    uint32_t slots = fs->bs / 4 - 2;    // then a magic number and the checksum
    uint64_t total = e4_isize(file) >> fs->bs_bits;
    for(uint32_t lblk = 0; lblk < total && r == 0; lblk++) {
        e4_map_t m;
        e4_buf_t *b;
        if((r = e4_ext_map(file, lblk, &m)) < 0)
            break;
        if(m.state != E4_MAPPED || (r = e4_bread(fs, m.start, &b)) < 0) {
            r = -EIO;
            break;
        }
        uint32_t *slot = (uint32_t *) b->data;
        int used = 0;
        for(uint32_t i = 0; i < slots && r == 0; i++) {
            if(slot[i] == 0)
                continue;
            used = 1;
            ext4_inode_t *in;
            // Put on the other list first, so that a crash here loses nothing
            if((r = get_inode(fs, slot[i], 1, &in)) < 0)
                break;
            if((r = e4_op_begin(fs, 0)) == 0)
                r = e4_op_end(fs, e4_orphan_add(in));
            if(r == 0)
                r = finish_orphan(in);
            else
                ext4_iput(in);
        }
        if(used && r == 0 && (r = e4_op_begin(fs, 0)) == 0) {
            memset(slot, 0, slots * 4);
            if(fs->csum) {
                uint64_t blk = m.start;
                uint32_t c = e4_crc32c(file->seed, &blk, 8);
                slot[slots + 1] = e4_crc32c(c, slot, slots * 4);
            }
            e4_bdirty(fs, b);
            r = e4_op_end(fs, 0);
        }
        e4_bput(fs, b);
    }
    ext4_iput(file);
    if(r == 0 && (r = e4_op_begin(fs, 0)) == 0) {
        fs->sb->ro_compat &= ~E4_RO_ORPHAN_PRESENT;
        fs->sb_changed = 1;
        r = e4_op_end(fs, 0);
    }
    return r;
}

int e4_orphans_recover(ext4_fs_t *fs) {
    int r = 0, count = 0;
    while(fs->sb->last_orphan && r == 0) {
        uint32_t ino = fs->sb->last_orphan;
        ext4_inode_t *in;
        if((r = get_inode(fs, ino, 1, &in)) < 0)
            break;
        // As if this mount had put it on the list
        in->orphan = 1;
        in->oprev = NULL;
        in->onext = NULL;
        fs->orphans = in;
        r = finish_orphan(in);
        count++;
        if(r == 0 && fs->sb->last_orphan == ino)
            r = e4_fail(fs, "damaged orphan list");
    }
    if(r == 0 && e4_rocompat(fs, E4_RO_ORPHAN_PRESENT))
        r = recover_orphan_file(fs);
    if(count && r == 0)
        e4_log(fs, EXT4_LOG_INFO, "finished %d deleted or truncated files of the last time", count);
    return r < 0 ? e4_fail(fs, "can't clean the orphan list (error %d)", -r) : 0;
}
