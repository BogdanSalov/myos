/*
 * ext4: mounting, the superblock and the group descriptors
 *
 * A mount alone writes nothing. The first change marks the volume in use
 * (e4_activate: the "needs recovery" flag), a sync with idle set or the unmount
 * marks it clean again: a volume nobody writes to survives a power cut without
 * any recovery.
 */

#include "ext4_int.h"

void e4_log(ext4_fs_t *fs, int level, const char *fmt, ...) {
    if(fs->env.log == NULL)
        return;
    char text[160];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), (char *) fmt, args);
    va_end(args);
    fs->env.log(fs->env.ctx, level, text);
}

void e4_super_seal(ext4_fs_t *fs) {
    if(fs->csum)
        fs->sb->checksum = e4_crc32c(~0u, fs->sb, E4_SB_SIZE - 4);
}

/**
 * Tells e2fsck and Linux about the error. The superblock in memory may have
 * changes of the lost transaction: the one on the disk is changed instead
 */
static void mark_error(ext4_fs_t *fs) {
    uint8_t *sector = fs->env.alloc(E4_SB_SIZE);
    if(sector == NULL)
        return;
    if(fs->env.read(fs->env.ctx, E4_SB_OFFSET / 512, E4_SB_SIZE / 512, sector) == 0) {
        e4_super_t *sb = (e4_super_t *) sector;
        sb->state |= E4_STATE_ERROR;
        if(fs->csum)
            sb->checksum = e4_crc32c(~0u, sb, E4_SB_SIZE - 4);
        fs->env.write(fs->env.ctx, E4_SB_OFFSET / 512, E4_SB_SIZE / 512, sector);
        e4_dev_flush(fs);
    }
    fs->env.free(sector);
}

int e4_fail(ext4_fs_t *fs, const char *fmt, ...) {
    char text[128];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), (char *) fmt, args);
    va_end(args);
    if(fs->rdonly || fs->failed) {
        e4_log(fs, EXT4_LOG_ERR, "%s", text);
        return -EIO;
    }
    e4_log(fs, EXT4_LOG_ERR, "%s: read only from now on, run e2fsck", text);
    // The running transaction is lost: the disk keeps the last committed state
    fs->failed = 1;
    if(fs->active)
        mark_error(fs);
    return -EIO;
}

/* ------------------------------------------------------------------------- */
/* Group descriptors                                                         */
/* ------------------------------------------------------------------------- */

static int power_of(uint32_t n, uint32_t base) {
    uint32_t p = base;
    while(p < n)
        p *= base;
    return p == n;
}

int e4_has_super(ext4_fs_t *fs, uint32_t g) {
    if(g == 0)
        return 1;
    if(e4_compat(fs, E4_COMPAT_SPARSE_SUPER2))
        return g == fs->sb->backup_bgs[0] || g == fs->sb->backup_bgs[1];
    if(g == 1 || !e4_rocompat(fs, E4_RO_SPARSE_SUPER))
        return 1;
    return (g & 1) && (power_of(g, 3) || power_of(g, 5) || power_of(g, 7));
}

static int in_meta_bg(ext4_fs_t *fs, uint32_t g) {
    return e4_incompat(fs, E4_INCOMPAT_META_BG) && g / fs->desc_per_block >= fs->sb->first_meta_bg;
}

uint32_t e4_group_desc_blocks(ext4_fs_t *fs, uint32_t g) {
    uint32_t n = e4_has_super(fs, g);
    if(in_meta_bg(fs, g)) {
        uint32_t k = g % fs->desc_per_block;
        return n + (k == 0 || k == 1 || k == fs->desc_per_block - 1);
    }
    if(n) {
        n += e4_incompat(fs, E4_INCOMPAT_META_BG) ? fs->sb->first_meta_bg : fs->gdt_blocks;
        n += fs->sb->reserved_gdt_blocks;
    }
    return n;
}

static uint64_t desc_block(ext4_fs_t *fs, uint32_t g) {
    uint32_t meta = g / fs->desc_per_block;
    if(!in_meta_bg(fs, g))
        return E4_SB_OFFSET / fs->bs + 1 + meta;
    uint32_t first = meta * fs->desc_per_block;
    return e4_group_first(fs, first) + e4_has_super(fs, first);
}

static uint16_t group_csum(ext4_fs_t *fs, uint32_t g, e4_group_t *gd) {
    const uint8_t *p = (const uint8_t *) gd;
    size_t at = __builtin_offsetof(e4_group_t, checksum);
    uint16_t zero = 0;
    if(fs->csum) {
        uint32_t c = e4_crc32c(fs->csum_seed, &g, 4);
        c = e4_crc32c(c, p, at);
        c = e4_crc32c(c, &zero, 2);
        return (uint16_t) e4_crc32c(c, p + at + 2, fs->desc_size - at - 2);
    }
    uint16_t c = e4_crc16(0xFFFF, fs->sb->uuid, 16);
    c = e4_crc16(c, &g, 4);
    c = e4_crc16(c, p, at);
    return e4_crc16(c, p + at + 2, fs->desc_size - at - 2);
}

/**
 * The descriptor of group g, inside *b (referenced)
 */
int e4_group_get(ext4_fs_t *fs, uint32_t g, e4_buf_t **b, e4_group_t **gd) {
    *b = NULL;
    if(g >= fs->groups)
        return -EIO;
    int r = e4_bread(fs, desc_block(fs, g), b);
    if(r < 0)
        return r;
    *gd = (e4_group_t *) ((*b)->data + g % fs->desc_per_block * fs->desc_size);
    if((fs->csum || fs->gdt_csum) && group_csum(fs, g, *gd) != (*gd)->checksum) {
        e4_bput(fs, *b);
        *b = NULL;
        return e4_fail(fs, "group %u: wrong descriptor checksum", g);
    }
    return 0;
}

void e4_group_dirty(ext4_fs_t *fs, uint32_t g, e4_buf_t *b, e4_group_t *gd) {
    if(fs->csum || fs->gdt_csum)
        gd->checksum = group_csum(fs, g, gd);
    e4_bdirty(fs, b);
}

uint64_t e4_free_blocks(ext4_fs_t *fs) {
    return fs->sb->free_blocks_lo | (e4_incompat(fs, E4_INCOMPAT_64BIT) ? (uint64_t) fs->sb->free_blocks_hi << 32 : 0);
}

static void set_free_blocks(ext4_fs_t *fs, uint64_t n) {
    fs->sb->free_blocks_lo = (uint32_t) n;
    if(e4_incompat(fs, E4_INCOMPAT_64BIT))
        fs->sb->free_blocks_hi = (uint32_t) (n >> 32);
    fs->sb_changed = 1;
}

void e4_add_free_blocks(ext4_fs_t *fs, int64_t n) {
    set_free_blocks(fs, e4_free_blocks(fs) + n);
}

/* ------------------------------------------------------------------------- */
/* In use, clean                                                             */
/* ------------------------------------------------------------------------- */

static int write_super(ext4_fs_t *fs) {
    e4_super_seal(fs);
    int r = e4_dev_write(fs, fs->sb_buf->blk, 1, fs->sb_buf->data);
    return r < 0 ? r : e4_dev_flush(fs);
}

/*
 * Who used the volume last: "MyOS <time>" with the time of the mount, which
 * Linux changes at each of its mounts (and nobody shows us as a directory)
 */
static void owner_mark(ext4_fs_t *fs, char *mark, size_t size) {
    snprintf(mark, size, "MyOS %u", fs->sb->mtime);
}

static int owner_is_us(ext4_fs_t *fs) {
    char mark[24];
    owner_mark(fs, mark, sizeof(mark));
    return strncmp(fs->sb->last_mounted, mark, sizeof(mark)) == 0;
}

int e4_activate(ext4_fs_t *fs) {
    // Linux updates the counters of the superblock only now and then
    uint64_t blocks = 0;
    uint32_t inodes = 0;
    int r;
    for(uint32_t g = 0; g < fs->groups && !fs->counted; g++) {
        e4_buf_t *b;
        e4_group_t *gd;
        if((r = e4_group_get(fs, g, &b, &gd)) < 0)
            return r;
        blocks += e4_gd32(fs, gd->free_blocks_lo, gd->free_blocks_hi);
        inodes += e4_gd32(fs, gd->free_inodes_lo, gd->free_inodes_hi);
        e4_bput(fs, b);
    }
    if(!fs->counted) {
        set_free_blocks(fs, blocks);
        fs->sb->free_inodes = inodes;
        fs->counted = 1;
    }
    fs->sb->incompat |= E4_INCOMPAT_RECOVER;
    fs->sb->ro_compat |= E4_RO_LARGE_FILE;
    fs->sb->mtime = (uint32_t) (fs->env.now() / 1000000000ULL);
    owner_mark(fs, fs->sb->last_mounted, sizeof(fs->sb->last_mounted));
    fs->active = 1;
    if((r = write_super(fs)) == 0 && (r = e4_journal_start(fs)) == 0)
        r = e4_dev_flush(fs);
    if(r < 0)
        return e4_fail(fs, "can't mark the volume in use (error %d)", -r);
    if(!fs->orphans_done) {
        fs->orphans_done = 1;       // its operations come here again
        r = e4_orphans_recover(fs);
    }
    return r;
}

int ext4_sync(ext4_fs_t *fs, int idle) {
    if(fs->rdonly)
        return 0;
    int r = 0;
    for(int i = 0; i < E4_INODE_BUCKETS; i++) {
        for(ext4_inode_t *in = fs->inodes[i]; in; in = in->next) {
            int w = e4_wb_flush(in);
            r = r < 0 ? r : w;
        }
    }
    if(!fs->active)
        return r;
    int c = e4_commit(fs);
    r = c < 0 ? c : r;
    if(r < 0 || !idle)
        return r;
    fs->sb->incompat &= ~E4_INCOMPAT_RECOVER;
    if((r = e4_journal_stop(fs)) == 0 && (r = e4_dev_flush(fs)) == 0)
        r = write_super(fs);
    if(r < 0)
        return e4_fail(fs, "can't mark the volume clean (error %d)", -r);
    fs->active = 0;
    return 0;
}

int ext4_is_active(ext4_fs_t *fs) {
    return (fs->active || fs->reserved) && !fs->failed;
}

int ext4_is_readonly(ext4_fs_t *fs) {
    return fs->rdonly || fs->failed;
}

int ext4_needs_replay(ext4_fs_t *fs) {
    return fs->no_replay && e4_incompat(fs, E4_INCOMPAT_RECOVER);
}

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

int ext4_probe(const void *superblock, uint8_t *uuid) {
    const e4_super_t *sb = superblock;
    if(sb->magic != E4_MAGIC || (sb->incompat & E4_INCOMPAT_NEEDED) != E4_INCOMPAT_NEEDED)
        return 0;
    if(uuid)
        memcpy(uuid, sb->uuid, 16);
    return 1;
}

static int power_of_2(uint32_t n) {
    return n && (n & (n - 1)) == 0;
}

/**
 * Reads the superblock and everything that follows from it (again after the
 * recovery of the journal, which may have a newer one)
 */
static int load_super(ext4_fs_t *fs) {
    if(fs->sb_buf)
        e4_bput(fs, fs->sb_buf);
    fs->sb_buf = NULL;
    e4_cache_drop(fs);
    if(fs->bs == 0) {
        // The block size isn't known yet
        uint8_t *sector = fs->env.alloc(E4_SB_SIZE);
        if(sector == NULL)
            return -ENOMEM;
        int r = fs->env.read(fs->env.ctx, E4_SB_OFFSET / 512, E4_SB_SIZE / 512, sector);
        e4_super_t *sb = (e4_super_t *) sector;
        if(r == 0 && (!ext4_probe(sb, NULL) || sb->log_block_size > 5))
            r = -EINVAL;
        if(r == 0) {
            fs->bs_bits = 10 + sb->log_block_size;
            fs->bs = 1u << fs->bs_bits;
            fs->spb = fs->bs / 512;
            fs->blocks = E4_SB_OFFSET / fs->bs + 1;     // enough to read it
        }
        fs->env.free(sector);
        if(r < 0)
            return r;
    }
    int r = e4_bread(fs, E4_SB_OFFSET / fs->bs, &fs->sb_buf);
    if(r < 0)
        return r;
    e4_super_t *sb = fs->sb = (e4_super_t *) (fs->sb_buf->data + E4_SB_OFFSET % fs->bs);

    uint32_t unknown = sb->incompat & ~E4_INCOMPAT_KNOWN;
    if(unknown) {
        e4_log(fs, EXT4_LOG_ERR, "unknown features %x, not mounted", unknown);
        return -EINVAL;
    }
    fs->csum = e4_rocompat(fs, E4_RO_METADATA_CSUM);
    fs->gdt_csum = !fs->csum && e4_rocompat(fs, E4_RO_GDT_CSUM);
    if(fs->csum && (sb->checksum_type != 1 || e4_crc32c(~0u, sb, E4_SB_SIZE - 4) != sb->checksum)) {
        e4_log(fs, EXT4_LOG_ERR, "superblock: wrong checksum");
        return -EIO;
    }
    fs->csum_seed = e4_incompat(fs, E4_INCOMPAT_CSUM_SEED) ? sb->checksum_seed : e4_crc32c(~0u, sb->uuid, 16);

    int wide = e4_incompat(fs, E4_INCOMPAT_64BIT);
    fs->blocks = sb->blocks_count_lo | (wide ? (uint64_t) sb->blocks_count_hi << 32 : 0);
    fs->inode_size = sb->rev_level ? sb->inode_size : E4_OLD_INODE_SIZE;
    fs->desc_size = wide ? sb->desc_size : 32;
    if(10 + sb->log_block_size != fs->bs_bits || !power_of_2(fs->inode_size) ||
       fs->inode_size < E4_OLD_INODE_SIZE || fs->inode_size > fs->bs || !power_of_2(fs->desc_size) ||
       fs->desc_size < 32 || fs->desc_size > fs->bs || sb->blocks_per_group == 0 ||
       sb->blocks_per_group > fs->bs * 8 || (sb->blocks_per_group & 7) || sb->inodes_per_group == 0 ||
       sb->inodes_per_group > fs->bs * 8 || (sb->inodes_per_group & 7) ||
       sb->first_data_block != (fs->bs == 1024 ? 1 : 0) || fs->blocks <= sb->first_data_block ||
       (fs->env.sectors && fs->blocks > fs->env.sectors / fs->spb)) {
        e4_log(fs, EXT4_LOG_ERR, "superblock: impossible values");
        return -EIO;
    }
    fs->desc_per_block = fs->bs / fs->desc_size;
    uint64_t groups = (fs->blocks - sb->first_data_block + sb->blocks_per_group - 1) / sb->blocks_per_group;
    if(groups > 0xFFFFFFFFULL / sb->inodes_per_group || (uint64_t) sb->inodes_count != groups * sb->inodes_per_group) {
        e4_log(fs, EXT4_LOG_ERR, "superblock: impossible values");
        return -EIO;
    }
    fs->groups = (uint32_t) groups;
    fs->gdt_blocks = (fs->groups + fs->desc_per_block - 1) / fs->desc_per_block;
    fs->itable_blocks = (sb->inodes_per_group * fs->inode_size + fs->bs - 1) / fs->bs;
    return 0;
}

static void destroy(ext4_fs_t *fs) {
    e4_journal_close(fs);
    // After an error the lost transaction is still there
    for(int i = 0; i < fs->ntxn; i++) {
        fs->txn[i]->dirty = 0;
        if(fs->txn[i]->refs == 0) {
            // As e4_bput does for an unused clean one
            fs->txn[i]->refs = 1;
            e4_bput(fs, fs->txn[i]);
        }
    }
    if(fs->sb_buf)
        e4_bput(fs, fs->sb_buf);
    e4_cache_drop(fs);
    if(fs->txn)
        fs->env.free(fs->txn);
    if(fs->io)
        fs->env.free(fs->io);
    if(fs->bounce)
        fs->env.free(fs->bounce);
    if(fs->scratch)
        fs->env.free(fs->scratch);
    fs->env.free(fs);
}

#define IO_BUFFER   (128 * 1024)

static int prepare(ext4_fs_t *fs) {
    int r = load_super(fs);
    if(r < 0)
        return r;
    fs->clean_max = 4096 * 1024 / fs->bs;
    fs->bounce = fs->env.alloc(fs->bs);
    fs->scratch = fs->env.alloc(fs->bs);
    if(fs->bounce == NULL || fs->scratch == NULL)
        return -ENOMEM;
    int dirty = e4_incompat(fs, E4_INCOMPAT_RECOVER);
    fs->no_replay = dirty && (fs->env.read_only || (fs->no_replay && !owner_is_us(fs)));
    if(!e4_compat(fs, E4_COMPAT_HAS_JOURNAL) || fs->sb->journal_inum == 0) {
        if(dirty) {
            e4_log(fs, EXT4_LOG_ERR, "the journal is on another device and needs recovery");
            return -EINVAL;
        }
        if(!fs->rdonly)
            e4_log(fs, EXT4_LOG_WARN, "no journal on the volume: read only");
        fs->rdonly = 1;
        return 0;
    }
    if((r = e4_journal_open(fs)) < 0) {
        e4_log(fs, EXT4_LOG_ERR, "can't use the journal (error %d)", -r);
        if(dirty)
            return r;
        fs->rdonly = 1;             // clean: everything is in place
        return 0;
    }
    if(dirty) {
        if((r = load_super(fs)) < 0)
            return r;
        if(fs->no_replay) {
            fs->rdonly = 1;
        } else {
            // The recovered superblock is still marked
            fs->sb->incompat &= ~E4_INCOMPAT_RECOVER;
            if((r = write_super(fs)) < 0)
                return r;
        }
    }
    uint32_t room = e4_journal_room(fs);
    fs->txn_size = room < E4_TXN_BLOCKS + E4_TXN_SLACK ? room : E4_TXN_BLOCKS + E4_TXN_SLACK;
    fs->txn_max = fs->txn_size - E4_TXN_SLACK;
    if(room < E4_TXN_SLACK + 2 * E4_STEP_BLOCKS) {
        e4_log(fs, EXT4_LOG_WARN, "the journal is too small: read only");
        fs->rdonly = 1;
    }
    if(fs->rdonly)
        return 0;
    fs->io_max = IO_BUFFER / fs->bs;
    fs->io = fs->env.alloc(IO_BUFFER);
    fs->txn = fs->env.alloc(fs->txn_size * sizeof(e4_buf_t *));
    return fs->io && fs->txn ? 0 : -ENOMEM;
}

ext4_fs_t *ext4_mount(const ext4_env_t *env, int flags, int *err) {
    ext4_fs_t *fs = env->alloc(sizeof(ext4_fs_t));
    if(fs == NULL) {
        *err = -ENOMEM;
        return NULL;
    }
    memset(fs, 0, sizeof(*fs));
    fs->env = *env;
    fs->lru.next = fs->lru.prev = &fs->lru;
    fs->rdonly = (flags & EXT4_MOUNT_RDONLY) || env->read_only;
    fs->no_replay = (flags & EXT4_MOUNT_NO_REPLAY) != 0;
    int r = prepare(fs);
    if(r < 0) {
        destroy(fs);
        *err = r;
        return NULL;
    }
    uint32_t strange = (fs->sb->ro_compat & ~E4_RO_KNOWN) | (fs->sb->incompat & E4_INCOMPAT_RDONLY);
    if(!fs->rdonly && strange) {
        e4_log(fs, EXT4_LOG_WARN, "features %x can't be written: read only", strange);
        fs->rdonly = 1;
    }
    if(!fs->rdonly && (fs->sb->state & E4_STATE_ERROR)) {
        e4_log(fs, EXT4_LOG_WARN, "the volume has errors: read only, run e2fsck");
        fs->rdonly = 1;
    }
    *err = 0;
    return fs;
}

void ext4_unmount(ext4_fs_t *fs) {
    ext4_sync(fs, 1);
    destroy(fs);
}
