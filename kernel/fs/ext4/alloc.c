/*
 * ext4: free blocks and inodes (the bitmaps of the groups)
 */

#include "ext4_int.h"

static int bit_get(const uint8_t *map, uint32_t i) { return map[i / 8] >> (i % 8) & 1; }
static void bit_set(uint8_t *map, uint32_t i) { map[i / 8] |= 1 << (i % 8); }
static void bit_clear(uint8_t *map, uint32_t i) { map[i / 8] &= ~(1 << (i % 8)); }

// The first bit of [from, to) with that value, to if there is none
static uint32_t bit_find(const uint8_t *map, uint32_t from, uint32_t to, int value) {
    uint8_t skip = value ? 0x00 : 0xFF;
    uint64_t all = value ? 0 : ~0ULL;
    while(from < to) {
        if(from % 64 == 0 && to - from >= 64 && *(const uint64_t *) (map + from / 8) == all)
            from += 64;
        else if(from % 8 == 0 && map[from / 8] == skip)
            from += 8;
        else if(bit_get(map, from) == value)
            return from;
        else
            from++;
    }
    return to;
}

static void set_range(uint8_t *map, uint32_t from, uint32_t to) {
    while(from < to) {
        if(from % 8 == 0 && to - from >= 8) {
            map[from / 8] = 0xFF;
            from += 8;
        } else {
            bit_set(map, from++);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Bitmaps                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t bitmap_csum(ext4_fs_t *fs, e4_buf_t *b, int blocks) {
    uint32_t bits = blocks ? fs->sb->clusters_per_group : fs->sb->inodes_per_group;
    return e4_crc32c(fs->csum_seed, b->data, bits / 8);
}

// A block bitmap nobody wrote yet: only the group's own metadata is in use
static void first_block_bitmap(ext4_fs_t *fs, uint32_t g, e4_group_t *gd, uint8_t *map) {
    uint64_t first = e4_group_first(fs, g);
    uint32_t n = e4_group_blocks(fs, g);
    memset(map, 0, fs->bs);
    set_range(map, 0, e4_group_desc_blocks(fs, g));
    uint64_t at[3] = {
        e4_gd64(fs, gd->block_bitmap_lo, gd->block_bitmap_hi),
        e4_gd64(fs, gd->inode_bitmap_lo, gd->inode_bitmap_hi),
        e4_gd64(fs, gd->inode_table_lo, gd->inode_table_hi),
    };
    uint32_t len[3] = {1, 1, fs->itable_blocks};
    for(int k = 0; k < 3; k++)
        for(uint32_t i = 0; i < len[k]; i++)
            if(at[k] + i >= first && at[k] + i < first + n)
                bit_set(map, (uint32_t) (at[k] + i - first));
    set_range(map, n, fs->bs * 8);
}

/**
 * The bitmap of a group (blocks or inodes), checked. One that was never written
 * is made here, bitmap_dirty makes it real
 */
static int bitmap_get(ext4_fs_t *fs, uint32_t g, e4_group_t *gd, int blocks, e4_buf_t **out) {
    uint64_t blk = blocks ? e4_gd64(fs, gd->block_bitmap_lo, gd->block_bitmap_hi) :
                            e4_gd64(fs, gd->inode_bitmap_lo, gd->inode_bitmap_hi);
    int fresh = (fs->csum || fs->gdt_csum) && (gd->flags & (blocks ? E4_BG_BLOCK_UNINIT : E4_BG_INODE_UNINIT));
    int r = fresh ? e4_bzero(fs, blk, out) : e4_bread(fs, blk, out);
    if(r < 0)
        return r;
    e4_buf_t *b = *out;
    if(fresh) {
        if(blocks)
            first_block_bitmap(fs, g, gd, b->data);
        else
            set_range(b->data, fs->sb->inodes_per_group, fs->bs * 8);
        return 0;
    }
    if(fs->csum && !b->verified) {
        uint32_t want = blocks ? e4_gd32(fs, gd->block_bitmap_csum_lo, gd->block_bitmap_csum_hi) :
                                 e4_gd32(fs, gd->inode_bitmap_csum_lo, gd->inode_bitmap_csum_hi);
        uint32_t c = bitmap_csum(fs, b, blocks);
        if((fs->desc_size >= 64 ? c : c & 0xFFFF) != want) {
            e4_bput(fs, b);
            *out = NULL;
            return e4_fail(fs, "group %u: wrong checksum of the %s bitmap", g, blocks ? "block" : "inode");
        }
        b->verified = 1;
    }
    return 0;
}

// The bitmap changed. The caller writes the descriptor after it
static void bitmap_dirty(ext4_fs_t *fs, e4_group_t *gd, int blocks, e4_buf_t *b) {
    uint32_t c = fs->csum ? bitmap_csum(fs, b, blocks) : 0;
    if(blocks) {
        gd->flags &= ~E4_BG_BLOCK_UNINIT;
        if(fs->csum) {
            gd->block_bitmap_csum_lo = (uint16_t) c;
            if(fs->desc_size >= 64)
                gd->block_bitmap_csum_hi = (uint16_t) (c >> 16);
        }
    } else {
        gd->flags &= ~E4_BG_INODE_UNINIT;
        if(fs->csum) {
            gd->inode_bitmap_csum_lo = (uint16_t) c;
            if(fs->desc_size >= 64)
                gd->inode_bitmap_csum_hi = (uint16_t) (c >> 16);
        }
    }
    e4_bdirty(fs, b);
}

static void set_group_free(ext4_fs_t *fs, e4_group_t *gd, uint32_t n) {
    gd->free_blocks_lo = (uint16_t) n;
    if(fs->desc_size >= 64)
        gd->free_blocks_hi = (uint16_t) (n >> 16);
}

/* ------------------------------------------------------------------------- */
/* Blocks                                                                    */
/* ------------------------------------------------------------------------- */

/**
 * The bitmap of g with the blocks the running transaction freed still taken,
 * in fs->scratch
 */
static void busy_bitmap(ext4_fs_t *fs, uint32_t g, const uint8_t *map) {
    uint64_t first = e4_group_first(fs, g);
    memcpy(fs->scratch, map, fs->bs);
    for(int i = 0; i < fs->nfreed; i++)
        if(fs->freed[i].start >= first && fs->freed[i].start - first < fs->sb->blocks_per_group)
            set_range(fs->scratch, (uint32_t) (fs->freed[i].start - first),
                      (uint32_t) (fs->freed[i].start - first) + fs->freed[i].len);
}

// The best run of free blocks for want: the first long enough after at, else the longest
static uint32_t find_run(const uint8_t *map, uint32_t n, uint32_t at, uint32_t want, uint32_t *start) {
    uint32_t best = 0;
    for(int pass = 0; pass < 2; pass++) {
        uint32_t i = pass ? 0 : at, end = pass ? at : n;
        while((i = bit_find(map, i, end, 0)) < end) {
            uint32_t e = bit_find(map, i, n, 1);
            // At the goal itself anything is good: the file goes on there
            if(e - i >= want || (!pass && i == at && at > 0)) {
                *start = i;
                return e - i < want ? e - i : want;
            }
            if(e - i > best) {
                best = e - i;
                *start = i;
            }
            i = e;
        }
    }
    return best;
}

/**
 * Free blocks that aren't promised to delayed writes or waiting for a commit.
 * New file data also leaves what the volume reserves and some for the metadata
 */
uint64_t e4_room(ext4_fs_t *fs, int data) {
    uint64_t taken = fs->freed_blocks + fs->reserved;
    // Delayed writes were told that there is room when they came
    if(!fs->promised) {
        taken += 16;
        if(data) {
            taken += fs->sb->r_blocks_count_lo + E4_STEP_BLOCKS;
            if(e4_incompat(fs, E4_INCOMPAT_64BIT))
                taken += (uint64_t) fs->sb->r_blocks_count_hi << 32;
        }
    }
    uint64_t left = e4_free_blocks(fs);
    return left > taken ? left - taken : 0;
}

/**
 * Takes up to want consecutive blocks, close to goal. data: for file contents,
 * which can't have the last blocks the volume reserves
 */
int e4_alloc_blocks(ext4_fs_t *fs, uint64_t goal, uint32_t want, int data, uint64_t *start, uint32_t *got) {
    uint64_t left = e4_room(fs, data);
    if(left == 0 || want == 0)
        return -ENOSPC;
    if(want > left)
        want = (uint32_t) left;
    if(goal < fs->sb->first_data_block || goal >= fs->blocks)
        goal = fs->sb->first_data_block;
    uint32_t bpg = fs->sb->blocks_per_group;
    uint32_t gg = (uint32_t) ((goal - fs->sb->first_data_block) / bpg);
    uint32_t at = (uint32_t) ((goal - fs->sb->first_data_block) % bpg);

    // First pass: a few groups that may have it all in one piece; then any
    for(int pass = 0; pass < 2; pass++) {
        int tries = 0;
        for(uint32_t k = 0; k < fs->groups; k++) {
            uint32_t g = (gg + k) % fs->groups;
            e4_buf_t *gb, *mb;
            e4_group_t *gd;
            int r = e4_group_get(fs, g, &gb, &gd);
            if(r < 0)
                return r;
            uint32_t nfree = e4_gd32(fs, gd->free_blocks_lo, gd->free_blocks_hi);
            if(nfree == 0 || (pass == 0 && k > 0 && (nfree < want || tries >= 8))) {
                e4_bput(fs, gb);
                continue;
            }
            tries++;
            if((r = bitmap_get(fs, g, gd, 1, &mb)) < 0) {
                e4_bput(fs, gb);
                return r;
            }
            busy_bitmap(fs, g, mb->data);
            uint32_t s = 0;
            uint32_t n = find_run(fs->scratch, e4_group_blocks(fs, g), k ? 0 : at, want, &s);
            if(n > nfree)
                n = nfree;
            if(n == 0 || (pass == 0 && n < want && !(k == 0 && s == at))) {
                e4_bput(fs, mb);
                e4_bput(fs, gb);
                continue;
            }
            set_range(mb->data, s, s + n);
            bitmap_dirty(fs, gd, 1, mb);
            set_group_free(fs, gd, nfree - n);
            e4_group_dirty(fs, g, gb, gd);
            e4_bput(fs, mb);
            e4_bput(fs, gb);
            e4_add_free_blocks(fs, -(int64_t) n);
            *start = e4_group_first(fs, g) + s;
            *got = n;
            return fs->failed ? -EIO : 0;
        }
    }
    return -ENOSPC;
}

/**
 * Frees blocks (a run may cross groups). metadata: they were in buffers
 */
int e4_free_run(ext4_fs_t *fs, uint64_t start, uint32_t len, int metadata) {
    if(start <= fs->sb->first_data_block || start >= fs->blocks || len > fs->blocks - start)
        return e4_fail(fs, "freeing blocks outside the volume");
    while(len > 0) {
        uint32_t bpg = fs->sb->blocks_per_group;
        uint32_t g = (uint32_t) ((start - fs->sb->first_data_block) / bpg);
        uint32_t s = (uint32_t) ((start - fs->sb->first_data_block) % bpg);
        uint32_t n = len < bpg - s ? len : bpg - s;
        e4_buf_t *gb, *mb;
        e4_group_t *gd;
        int r = e4_group_get(fs, g, &gb, &gd);
        if(r < 0)
            return r;
        if((r = bitmap_get(fs, g, gd, 1, &mb)) < 0) {
            e4_bput(fs, gb);
            return r;
        }
        if(bit_find(mb->data, s, s + n, 0) < s + n || fs->nfreed == E4_FREED_MAX) {
            e4_bput(fs, mb);
            e4_bput(fs, gb);
            return e4_fail(fs, "group %u: freeing free blocks", g);
        }
        for(uint32_t i = 0; i < n; i++)
            bit_clear(mb->data, s + i);
        bitmap_dirty(fs, gd, 1, mb);
        set_group_free(fs, gd, e4_gd32(fs, gd->free_blocks_lo, gd->free_blocks_hi) + n);
        e4_group_dirty(fs, g, gb, gd);
        e4_bput(fs, mb);
        e4_bput(fs, gb);
        e4_add_free_blocks(fs, n);
        for(uint32_t i = 0; metadata && i < n; i++)
            e4_bforget(fs, start + i);
        // One group a run: busy_bitmap looks only at where it starts
        fs->freed[fs->nfreed++] = (e4_run_t) {start, n};
        fs->freed_blocks += n;
        start += n;
        len -= n;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Inodes                                                                    */
/* ------------------------------------------------------------------------- */

/**
 * Where to put a new inode: a file with its directory, a directory in a group
 * with a lot of room (so what will be in it fits near)
 */
static int pick_group(ext4_fs_t *fs, uint32_t parent, int is_dir, uint32_t *out) {
    uint32_t mean_inodes = fs->sb->free_inodes / fs->groups;
    uint32_t mean_blocks = (uint32_t) (e4_free_blocks(fs) / fs->groups);
    for(int pass = is_dir ? 0 : 1; pass < 2; pass++) {
        for(uint32_t k = 0; k < fs->groups; k++) {
            uint32_t g = (parent + k) % fs->groups;
            e4_buf_t *b;
            e4_group_t *gd;
            int r = e4_group_get(fs, g, &b, &gd);
            if(r < 0)
                return r;
            uint32_t inodes = e4_gd32(fs, gd->free_inodes_lo, gd->free_inodes_hi);
            uint32_t blocks = e4_gd32(fs, gd->free_blocks_lo, gd->free_blocks_hi);
            e4_bput(fs, b);
            if(inodes == 0 || (pass == 0 && (inodes < mean_inodes || blocks < mean_blocks)))
                continue;
            *out = g;
            return 0;
        }
    }
    return -ENOSPC;
}

int e4_alloc_inode(ext4_fs_t *fs, ext4_inode_t *dir, int is_dir, uint32_t *ino) {
    uint32_t ipg = fs->sb->inodes_per_group, g = 0;
    int r = pick_group(fs, (dir->ino - 1) / ipg, is_dir, &g);
    if(r < 0)
        return r;
    e4_buf_t *gb, *mb = NULL, *bb = NULL;
    e4_group_t *gd;
    if((r = e4_group_get(fs, g, &gb, &gd)) < 0)
        return r;
    if((r = bitmap_get(fs, g, gd, 0, &mb)) < 0)
        goto out;
    uint32_t from = g == 0 ? (fs->sb->rev_level ? fs->sb->first_ino : 11) - 1 : 0;
    uint32_t i = bit_find(mb->data, from, ipg, 0);
    if(i == ipg) {
        r = e4_fail(fs, "group %u: no free inode, the descriptor counts some", g);
        goto out;
    }
    // Linux does the same: a group with inodes has a real block bitmap
    if((fs->csum || fs->gdt_csum) && (gd->flags & E4_BG_BLOCK_UNINIT)) {
        if((r = bitmap_get(fs, g, gd, 1, &bb)) < 0)
            goto out;
        bitmap_dirty(fs, gd, 1, bb);
    }
    bit_set(mb->data, i);
    bitmap_dirty(fs, gd, 0, mb);
    uint32_t n = e4_gd32(fs, gd->free_inodes_lo, gd->free_inodes_hi) - 1;
    uint32_t dirs = e4_gd32(fs, gd->used_dirs_lo, gd->used_dirs_hi) + (is_dir ? 1 : 0);
    // The end of the inode table that was never used: e2fsck doesn't look there
    uint32_t unused = e4_gd32(fs, gd->itable_unused_lo, gd->itable_unused_hi);
    if((fs->csum || fs->gdt_csum) && unused > ipg - (i + 1))
        unused = ipg - (i + 1);
    gd->free_inodes_lo = (uint16_t) n;
    gd->used_dirs_lo = (uint16_t) dirs;
    gd->itable_unused_lo = (uint16_t) unused;
    if(fs->desc_size >= 64) {
        gd->free_inodes_hi = (uint16_t) (n >> 16);
        gd->used_dirs_hi = (uint16_t) (dirs >> 16);
        gd->itable_unused_hi = (uint16_t) (unused >> 16);
    }
    e4_group_dirty(fs, g, gb, gd);
    fs->sb->free_inodes--;
    fs->sb_changed = 1;
    *ino = g * ipg + i + 1;
    r = 0;
out:
    e4_bput(fs, bb);
    e4_bput(fs, mb);
    e4_bput(fs, gb);
    return r;
}

int e4_release_inode(ext4_fs_t *fs, uint32_t ino, int is_dir) {
    uint32_t ipg = fs->sb->inodes_per_group;
    uint32_t g = (ino - 1) / ipg, i = (ino - 1) % ipg;
    e4_buf_t *gb, *mb = NULL;
    e4_group_t *gd;
    int r = e4_group_get(fs, g, &gb, &gd);
    if(r < 0)
        return r;
    if((r = bitmap_get(fs, g, gd, 0, &mb)) < 0)
        goto out;
    if(!bit_get(mb->data, i)) {
        r = e4_fail(fs, "inode %u is already free", ino);
        goto out;
    }
    bit_clear(mb->data, i);
    bitmap_dirty(fs, gd, 0, mb);
    uint32_t n = e4_gd32(fs, gd->free_inodes_lo, gd->free_inodes_hi) + 1;
    uint32_t dirs = e4_gd32(fs, gd->used_dirs_lo, gd->used_dirs_hi);
    if(is_dir && dirs)
        dirs--;
    gd->free_inodes_lo = (uint16_t) n;
    gd->used_dirs_lo = (uint16_t) dirs;
    if(fs->desc_size >= 64) {
        gd->free_inodes_hi = (uint16_t) (n >> 16);
        gd->used_dirs_hi = (uint16_t) (dirs >> 16);
    }
    e4_group_dirty(fs, g, gb, gd);
    fs->sb->free_inodes++;
    fs->sb_changed = 1;
out:
    e4_bput(fs, mb);
    e4_bput(fs, gb);
    return r;
}
