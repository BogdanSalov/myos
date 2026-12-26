/*
 * ext4: directory blocks and their hashed index (htree)
 *
 * A directory is a file of blocks filled with entries; each entry reaches to
 * the next one, so a removed one is just joined with the one before it. Larger
 * directories have an index: block 0 is its root (disguised as "." and ".."
 * with a long empty rest), entries {hash, block} sorted by the hash of the names
 * lead to the block with the name, through up to two more levels. An index the
 * driver doesn't know can still be read, block by block.
 *
 * As with the extent tree, a full leaf or index node is split in one consistent
 * step and the insertion starts again.
 */

#include "ext4_int.h"

#define DX_LEVELS       3           // index nodes on the way, with the root
#define DX_ROOT_AT      32          // entries of the root: after ".", ".." and the info
#define DX_NODE_AT      8           // of the others: after an empty entry

typedef struct {
    uint32_t zero;
    uint8_t version;
    uint8_t length;                 // 8
    uint8_t levels;                 // below the root
    uint8_t unused;
} PACKED dx_info_t;

typedef struct {
    uint16_t limit, count;
    uint32_t block;
} PACKED dx_count_t;                // the first entry

typedef struct {
    e4_buf_t *b;
    e4_dx_entry_t *e;
    int at;
} dx_node_t;

typedef struct {
    dx_node_t n[DX_LEVELS];
    int depth;                      // n[depth] points to leaves
    uint32_t hash;
} dx_path_t;

static int inline_count(const e4_dx_entry_t *e) { return ((const dx_count_t *) e)->count; }
static int inline_limit(const e4_dx_entry_t *e) { return ((const dx_count_t *) e)->limit; }
static void set_count(e4_dx_entry_t *e, int n) { ((dx_count_t *) e)->count = (uint16_t) n; }
static void set_limit(e4_dx_entry_t *e, int n) { ((dx_count_t *) e)->limit = (uint16_t) n; }

static e4_dirent_t *ent(e4_buf_t *b, uint32_t off) { return (e4_dirent_t *) (b->data + off); }

// Bytes of a block for entries
static uint32_t room(ext4_fs_t *fs) {
    return fs->bs - (fs->csum ? E4_DIR_TAIL : 0);
}

static uint8_t type_of(uint32_t mode) {
    switch(mode & E4_MODE_FMT) {
        case E4_MODE_REG: return 1;
        case E4_MODE_DIR: return 2;
        case E4_MODE_CHR: return 3;
        case E4_MODE_BLK: return 4;
        case E4_MODE_FIFO: return 5;
        case E4_MODE_SOCK: return 6;
        case E4_MODE_LNK: return 7;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Blocks                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t leaf_csum(ext4_inode_t *dir, e4_buf_t *b) {
    return e4_crc32c(dir->seed, b->data, dir->fs->bs - E4_DIR_TAIL);
}

// The index entries in a block: NULL if it isn't an index node
static e4_dx_entry_t *dx_entries(ext4_inode_t *dir, e4_buf_t *b, uint32_t lblk) {
    if(!(dir->d->flags & E4_INDEX_FL))
        return NULL;
    if(lblk == 0)
        return (e4_dx_entry_t *) (b->data + DX_ROOT_AT);
    e4_dirent_t *d = ent(b, 0);
    if(d->inode == 0 && d->name_len == 0 && d->rec_len == dir->fs->bs)
        return (e4_dx_entry_t *) (b->data + DX_NODE_AT);
    return NULL;
}

static uint32_t dx_csum(ext4_inode_t *dir, e4_buf_t *b, e4_dx_entry_t *e) {
    // The used entries, then the tail {0, checksum} after the last possible one
    const uint32_t zero = 0;
    const uint8_t *tail = (const uint8_t *) (e + inline_limit(e));
    uint32_t c = e4_crc32c(dir->seed, b->data, (uint8_t *) (e + inline_count(e)) - b->data);
    c = e4_crc32c(c, tail, 4);
    return e4_crc32c(c, &zero, 4);
}

static int dx_shape_ok(ext4_inode_t *dir, e4_buf_t *b, e4_dx_entry_t *e) {
    uint32_t at = (uint8_t *) e - b->data;
    uint32_t limit = (dir->fs->bs - at - (dir->fs->csum ? 8 : 0)) / sizeof(e4_dx_entry_t);
    return inline_limit(e) == (int) limit && inline_count(e) >= 1 && inline_count(e) <= (int) limit;
}

static void leaf_dirty(ext4_inode_t *dir, e4_buf_t *b) {
    if(dir->fs->csum) {
        e4_dirent_t *t = ent(b, dir->fs->bs - E4_DIR_TAIL);
        t->inode = 0;
        t->rec_len = E4_DIR_TAIL;
        t->name_len = 0;
        t->file_type = E4_DIR_TAIL_TYPE;
        uint32_t c = leaf_csum(dir, b);
        memcpy(t->name, &c, 4);
    }
    e4_bdirty(dir->fs, b);
}

static void dx_dirty(ext4_inode_t *dir, e4_buf_t *b, e4_dx_entry_t *e) {
    if(dir->fs->csum) {
        uint32_t *tail = (uint32_t *) (e + inline_limit(e));
        tail[0] = 0;
        tail[1] = dx_csum(dir, b, e);
    }
    e4_bdirty(dir->fs, b);
}

/**
 * Block lblk of a directory, checked: every entry inside it, the checksum right
 */
static int dir_block(ext4_inode_t *dir, uint32_t lblk, e4_buf_t **out) {
    ext4_fs_t *fs = dir->fs;
    e4_map_t m;
    *out = NULL;
    int r = e4_ext_map(dir, lblk, &m);
    if(r < 0)
        return r;
    if(m.state != E4_MAPPED)
        return e4_fail(fs, "directory %u: a hole at block %u", dir->ino, lblk);
    if((r = e4_bread(fs, m.start, out)) < 0)
        return r;
    e4_buf_t *b = *out;
    if(b->verified)
        return 0;
    e4_dx_entry_t *e = dx_entries(dir, b, lblk);
    int ok = 1;
    if(e) {
        ok = dx_shape_ok(dir, b, e);
        if(ok && fs->csum)
            ok = ((uint32_t *) (e + inline_limit(e)))[1] == dx_csum(dir, b, e);
    } else if(fs->csum) {
        uint32_t c;
        memcpy(&c, ent(b, fs->bs - E4_DIR_TAIL)->name, 4);
        ok = ent(b, fs->bs - E4_DIR_TAIL)->file_type == E4_DIR_TAIL_TYPE && c == leaf_csum(dir, b);
    }
    for(uint32_t off = 0; ok && off < fs->bs; ) {
        e4_dirent_t *d = ent(b, off);
        ok = fs->bs - off >= E4_DIR_HEAD && d->rec_len >= E4_DIR_HEAD && (d->rec_len & 3) == 0 &&
             d->rec_len <= fs->bs - off && (d->inode == 0 || E4_DIR_LEN(d->name_len) <= d->rec_len) &&
             d->inode <= fs->sb->inodes_count;
        off += ok ? d->rec_len : 0;
    }
    if(!ok) {
        e4_bput(fs, b);
        *out = NULL;
        return e4_fail(fs, "directory %u: block %u is damaged", dir->ino, lblk);
    }
    b->verified = 1;
    return 0;
}

static uint32_t dir_blocks(ext4_inode_t *dir) {
    return (uint32_t) (e4_isize(dir) >> dir->fs->bs_bits);
}

// One more block at the end (zeros). The caller stores the inode
static int dir_append(ext4_inode_t *dir, e4_buf_t **b, uint32_t *lblk) {
    ext4_fs_t *fs = dir->fs;
    e4_map_t m;
    uint64_t start;
    uint32_t got, n = dir_blocks(dir);
    if(e4_isize(dir) + fs->bs > 0x7FFFFFFF && !e4_incompat(fs, E4_INCOMPAT_LARGEDIR))
        return -ENOSPC;
    int r = e4_ext_map(dir, n, &m);
    if(r < 0)
        return r;
    if(m.state != E4_HOLE)
        return e4_fail(fs, "directory %u: blocks after its end", dir->ino);
    if((r = e4_alloc_blocks(fs, m.goal, 1, 0, &start, &got)) < 0)
        return r;
    if((r = e4_ext_add(dir, n, 1, start)) < 0) {
        int f = e4_free_run(fs, start, 1, 0);
        return f < 0 ? f : r;
    }
    e4_add_blocks(dir, 1);
    e4_set_isize(dir, e4_isize(dir) + fs->bs);
    *lblk = n;
    return e4_bzero(fs, start, b);
}

/* ------------------------------------------------------------------------- */
/* The index: looking up                                                     */
/* ------------------------------------------------------------------------- */

static void dx_put(ext4_fs_t *fs, dx_path_t *p) {
    for(int i = 0; i <= p->depth; i++) {
        e4_bput(fs, p->n[i].b);
        p->n[i].b = NULL;
    }
}

static int dx_usable(ext4_inode_t *dir) {
    return (dir->d->flags & E4_INDEX_FL) && e4_compat(dir->fs, E4_COMPAT_DIR_INDEX);
}

/**
 * The way to the leaf for a hash. -EOPNOTSUPP: an index of a kind not known
 * here, the directory can only be read block by block
 */
static int dx_find(ext4_inode_t *dir, uint32_t hash, dx_path_t *p) {
    ext4_fs_t *fs = dir->fs;
    memset(p, 0, sizeof(*p));
    p->hash = hash;
    int r = dir_block(dir, 0, &p->n[0].b);
    if(r < 0)
        return r;
    dx_info_t *info = (dx_info_t *) (p->n[0].b->data + DX_ROOT_AT - sizeof(dx_info_t));
    if(info->version != E4_HASH_HALF_MD4 || info->length != sizeof(dx_info_t) || info->levels >= DX_LEVELS) {
        dx_put(fs, p);
        return -EOPNOTSUPP;
    }
    int levels = info->levels;
    uint32_t lblk = 0;
    for(int i = 0; ; i++) {
        dx_node_t *n = &p->n[i];
        n->e = dx_entries(dir, n->b, lblk);
        if(n->e == NULL) {
            dx_put(fs, p);
            return e4_fail(fs, "directory %u: damaged index", dir->ino);
        }
        // The last entry not after the hash; the first one has none (0)
        int lo = 1, hi = inline_count(n->e);
        while(lo < hi) {
            int mid = (lo + hi) / 2;
            if(n->e[mid].hash <= hash)
                lo = mid + 1;
            else
                hi = mid;
        }
        n->at = lo - 1;
        lblk = n->e[n->at].block & 0x0FFFFFFF;
        if(i == levels)
            return 0;
        if((r = dir_block(dir, lblk, &p->n[i + 1].b)) < 0) {
            dx_put(fs, p);
            return r;
        }
        p->depth = i + 1;
    }
}

/**
 * To the next leaf, if it goes on with the same hash: 1, else 0
 */
static int dx_next(ext4_inode_t *dir, dx_path_t *p) {
    int i = p->depth;
    while(p->n[i].at + 1 >= inline_count(p->n[i].e))
        if(--i < 0)
            return 0;
    p->n[i].at++;
    if((p->n[i].e[p->n[i].at].hash & ~1u) != p->hash)
        return 0;
    for(; i < p->depth; i++) {
        uint32_t lblk = p->n[i].e[p->n[i].at].block & 0x0FFFFFFF;
        dx_node_t *c = &p->n[i + 1];
        e4_bput(dir->fs, c->b);
        int r = dir_block(dir, lblk, &c->b);
        if(r < 0)
            return r;
        if((c->e = dx_entries(dir, c->b, lblk)) == NULL)
            return e4_fail(dir->fs, "directory %u: damaged index", dir->ino);
        c->at = 0;
    }
    return 1;
}

static uint32_t dx_leaf(dx_path_t *p) {
    dx_node_t *n = &p->n[p->depth];
    return n->e[n->at].block & 0x0FFFFFFF;
}

/* ------------------------------------------------------------------------- */
/* Names                                                                     */
/* ------------------------------------------------------------------------- */

static int find_in_block(ext4_inode_t *dir, e4_buf_t *b, const char *name, int len, uint32_t *off) {
    for(uint32_t o = 0; o < dir->fs->bs; o += ent(b, o)->rec_len) {
        e4_dirent_t *d = ent(b, o);
        if(d->inode && d->name_len == len && memcmp(d->name, name, len) == 0) {
            *off = o;
            return 1;
        }
    }
    return 0;
}

/**
 * The entry of a name: in *b (referenced) at *off, block *lblk of the directory
 */
int e4_dir_find(ext4_inode_t *dir, const char *name, int len, e4_buf_t **b, uint32_t *off, uint32_t *lblk) {
    ext4_fs_t *fs = dir->fs;
    int r;
    *b = NULL;
    if(dx_usable(dir)) {
        dx_path_t p;
        r = dx_find(dir, e4_dir_hash(fs, name, len), &p);
        if(r == 0) {
            do {
                *lblk = dx_leaf(&p);
                if((r = dir_block(dir, *lblk, b)) < 0)
                    break;
                if(find_in_block(dir, *b, name, len, off)) {
                    dx_put(fs, &p);
                    return 0;
                }
                e4_bput(fs, *b);
                *b = NULL;
            } while((r = dx_next(dir, &p)) > 0);
            dx_put(fs, &p);
            return r < 0 ? r : -ENOENT;
        }
        if(r != -EOPNOTSUPP)
            return r;
    }
    uint32_t n = dir_blocks(dir);
    for(uint32_t i = 0; i < n; i++) {
        if((r = dir_block(dir, i, b)) < 0)
            return r;
        if(find_in_block(dir, *b, name, len, off)) {
            *lblk = i;
            return 0;
        }
        e4_bput(fs, *b);
        *b = NULL;
    }
    return -ENOENT;
}

static void put_entry(e4_dirent_t *d, const char *name, int len, uint32_t ino, uint32_t mode) {
    d->inode = ino;
    d->name_len = (uint8_t) len;
    d->file_type = type_of(mode);
    memcpy(d->name, name, len);
}

// An entry into the free room of a block: 1, 0 if there isn't enough
static int insert_in_block(ext4_inode_t *dir, e4_buf_t *b, const char *name, int len, ext4_inode_t *in) {
    uint32_t need = E4_DIR_LEN(len), end = room(dir->fs);
    for(uint32_t off = 0; off < end; off += ent(b, off)->rec_len) {
        e4_dirent_t *d = ent(b, off);
        uint32_t used = d->inode ? E4_DIR_LEN(d->name_len) : 0;
        if(d->rec_len < used + need)
            continue;
        if(used) {
            uint16_t rest = (uint16_t) (d->rec_len - used);
            d->rec_len = (uint16_t) used;
            d = ent(b, off + used);
            d->rec_len = rest;
        }
        put_entry(d, name, len, in->ino, in->d->mode);
        leaf_dirty(dir, b);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The index: growing                                                        */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t hash;
    uint16_t off, len;
} dx_map_t;

// The entries of a leaf, sorted by hash. map has room for all that fit in a block
static int map_leaf(ext4_inode_t *dir, e4_buf_t *b, uint32_t from, dx_map_t *map) {
    int n = 0;
    for(uint32_t off = from; off < room(dir->fs); off += ent(b, off)->rec_len) {
        e4_dirent_t *d = ent(b, off);
        if(d->inode == 0)
            continue;
        dx_map_t m = {e4_dir_hash(dir->fs, d->name, d->name_len), (uint16_t) off, (uint16_t) E4_DIR_LEN(d->name_len)};
        int i = n++;
        for(; i > 0 && map[i - 1].hash > m.hash; i--)
            map[i] = map[i - 1];
        map[i] = m;
    }
    return n;
}

// Entries map[0..n) of src one after another into dst (another memory)
static void pack_leaf(ext4_inode_t *dir, uint8_t *dst, const uint8_t *src, const dx_map_t *map, int n) {
    uint32_t off = 0, last = 0;
    memset(dst, 0, dir->fs->bs);
    for(int i = 0; i < n; i++) {
        memcpy(dst + off, src + map[i].off, map[i].len);
        ((e4_dirent_t *) (dst + off))->rec_len = map[i].len;
        last = off;
        off += map[i].len;
    }
    ((e4_dirent_t *) (dst + last))->rec_len = (uint16_t) (room(dir->fs) - last);
}

static dx_map_t *map_alloc(ext4_fs_t *fs) {
    return fs->env.alloc(fs->bs / E4_DIR_LEN(1) * sizeof(dx_map_t));
}

// {hash, block} after the entry taken. There is room
static void dx_insert(ext4_inode_t *dir, dx_node_t *n, uint32_t hash, uint32_t block) {
    int count = inline_count(n->e);
    memmove(&n->e[n->at + 2], &n->e[n->at + 1], (count - n->at - 1) * sizeof(e4_dx_entry_t));
    n->e[n->at + 1].hash = hash;
    n->e[n->at + 1].block = block;
    set_count(n->e, count + 1);
    dx_dirty(dir, n->b, n->e);
}

// A new index node in a new block
static int dx_new_node(ext4_inode_t *dir, dx_node_t *n, uint32_t *lblk) {
    ext4_fs_t *fs = dir->fs;
    int r = dir_append(dir, &n->b, lblk);
    if(r < 0)
        return r;
    ent(n->b, 0)->rec_len = (uint16_t) fs->bs;
    n->e = (e4_dx_entry_t *) (n->b->data + DX_NODE_AT);
    set_limit(n->e, (fs->bs - DX_NODE_AT - (fs->csum ? 8 : 0)) / sizeof(e4_dx_entry_t));
    return 0;
}

/**
 * Room for one more entry in the lowest index node: splits the lowest full one
 * whose parent has room, or gives the index another level
 */
static int dx_make_room(ext4_inode_t *dir, dx_path_t *p) {
    int i = p->depth;
    while(i > 0 && inline_count(p->n[i - 1].e) == inline_limit(p->n[i - 1].e))
        i--;
    dx_node_t *old = &p->n[i], n;
    int count = inline_count(old->e), r;
    uint32_t lblk;
    dx_info_t *info = (dx_info_t *) (p->n[0].b->data + DX_ROOT_AT - sizeof(dx_info_t));
    if(i == 0 && info->levels + 1 >= (e4_incompat(dir->fs, E4_INCOMPAT_LARGEDIR) ? 3 : 2)) {
        e4_log(dir->fs, EXT4_LOG_WARN, "directory %u is full", dir->ino);
        return -ENOSPC;
    }
    if((r = dx_new_node(dir, &n, &lblk)) < 0)
        return r;
    int limit = inline_limit(n.e);
    if(i == 0) {
        // The entries of the root go one level down
        memcpy(n.e, old->e, count * sizeof(e4_dx_entry_t));
        set_limit(n.e, limit);
        set_count(old->e, 1);
        old->e[0].block = lblk;
        info->levels++;
    } else {
        int keep = count / 2;
        uint32_t hash = old->e[keep].hash;
        memcpy(n.e, old->e + keep, (count - keep) * sizeof(e4_dx_entry_t));
        set_limit(n.e, limit);
        set_count(n.e, count - keep);
        set_count(old->e, keep);
        dx_insert(dir, &p->n[i - 1], hash, lblk);
    }
    dx_dirty(dir, n.b, n.e);
    dx_dirty(dir, old->b, old->e);
    e4_bput(dir->fs, n.b);
    return 0;
}

/**
 * Half of the names of a full leaf (the larger hashes) go to a new block
 */
static int dx_split_leaf(ext4_inode_t *dir, dx_path_t *p, e4_buf_t *leaf) {
    ext4_fs_t *fs = dir->fs;
    dx_map_t *map = map_alloc(fs);
    uint8_t *copy = fs->env.alloc(fs->bs);
    e4_buf_t *nb = NULL;
    uint32_t lblk;
    int r = -ENOSPC;            // no memory: nothing was changed, nothing is lost
    if(map == NULL || copy == NULL)
        goto out;
    int n = map_leaf(dir, leaf, 0, map), keep = 0;
    if(n < 2) {
        r = e4_fail(fs, "directory %u: damaged block", dir->ino);
        goto out;
    }
    for(uint32_t size = 0; keep < n - 1 && size + map[keep].len <= room(fs) / 2; keep++)
        size += map[keep].len;
    if(keep == 0)
        keep = 1;
    if((r = dir_append(dir, &nb, &lblk)) < 0)
        goto out;
    memcpy(copy, leaf->data, fs->bs);
    pack_leaf(dir, leaf->data, copy, map, keep);
    pack_leaf(dir, nb->data, copy, map + keep, n - keep);
    leaf_dirty(dir, leaf);
    leaf_dirty(dir, nb);
    // Names with one hash in both: the low bit tells it goes on
    dx_insert(dir, &p->n[p->depth], map[keep].hash | (map[keep].hash == map[keep - 1].hash), lblk);
    e4_bput(fs, nb);
out:
    if(map)
        fs->env.free(map);
    if(copy)
        fs->env.free(copy);
    return r;
}

/**
 * A directory of one full block gets an index: the names go to a new block,
 * block 0 becomes the root
 */
static int dx_create(ext4_inode_t *dir) {
    ext4_fs_t *fs = dir->fs;
    e4_buf_t *b, *nb;
    uint32_t lblk;
    int r = dir_block(dir, 0, &b);
    if(r < 0)
        return r;
    e4_dirent_t *dot = ent(b, 0), *dots = ent(b, 12);
    if(dot->rec_len != 12 || dot->name_len != 1 || dots->name_len != 2 || dots->rec_len < 12) {
        e4_bput(fs, b);
        return -EOPNOTSUPP;         // not the way everybody makes them
    }
    uint32_t parent = dots->inode, from = 12 + dots->rec_len;
    dx_map_t *map = map_alloc(fs);
    if(map == NULL) {
        e4_bput(fs, b);
        return -ENOSPC;
    }
    int n = map_leaf(dir, b, from, map);
    if((r = dir_append(dir, &nb, &lblk)) == 0) {
        pack_leaf(dir, nb->data, b->data, map, n);
        leaf_dirty(dir, nb);
        e4_bput(fs, nb);

        memset(b->data + 12, 0, fs->bs - 12);
        dots->rec_len = (uint16_t) (fs->bs - 12);
        put_entry(dots, "..", 2, parent, E4_MODE_DIR);
        dx_info_t *info = (dx_info_t *) (b->data + DX_ROOT_AT - sizeof(dx_info_t));
        info->version = E4_HASH_HALF_MD4;
        info->length = sizeof(dx_info_t);
        e4_dx_entry_t *e = (e4_dx_entry_t *) (b->data + DX_ROOT_AT);
        set_limit(e, (fs->bs - DX_ROOT_AT - (fs->csum ? 8 : 0)) / sizeof(e4_dx_entry_t));
        set_count(e, 1);
        e[0].block = lblk;
        dir->d->flags |= E4_INDEX_FL;
        dx_dirty(dir, b, e);
    }
    fs->env.free(map);
    e4_bput(fs, b);
    return r;
}

static int dx_add(ext4_inode_t *dir, const char *name, int len, ext4_inode_t *in) {
    ext4_fs_t *fs = dir->fs;
    uint32_t hash = e4_dir_hash(fs, name, len);
    for(;;) {
        dx_path_t p;
        e4_buf_t *leaf;
        int r = dx_find(dir, hash, &p);
        if(r < 0)
            return r;
        if((r = dir_block(dir, dx_leaf(&p), &leaf)) < 0) {
            dx_put(fs, &p);
            return r;
        }
        int done = insert_in_block(dir, leaf, name, len, in);
        if(!done) {
            e4_dx_entry_t *e = p.n[p.depth].e;
            r = inline_count(e) == inline_limit(e) ? dx_make_room(dir, &p) : dx_split_leaf(dir, &p, leaf);
        }
        e4_bput(fs, leaf);
        dx_put(fs, &p);
        if(done || r < 0)
            return r;
    }
}

/* ------------------------------------------------------------------------- */
/* Changing a directory                                                      */
/* ------------------------------------------------------------------------- */

/**
 * A new entry; the name isn't there yet. The caller stores the directory
 */
int e4_dir_add(ext4_inode_t *dir, const char *name, int len, ext4_inode_t *in) {
    ext4_fs_t *fs = dir->fs;
    if(dx_usable(dir))
        return dx_add(dir, name, len, in);
    if(dir->d->flags & E4_INDEX_FL)
        return -EOPNOTSUPP;
    e4_buf_t *b;
    uint32_t n = dir_blocks(dir), lblk;
    int r;
    // From the block of the last insertion: the ones before it are mostly full
    for(uint32_t k = 0; k < n; k++) {
        uint32_t i = (dir->dir_hint + k) % n;
        if((r = dir_block(dir, i, &b)) < 0)
            return r;
        int done = insert_in_block(dir, b, name, len, in);
        e4_bput(fs, b);
        if(done) {
            dir->dir_hint = i;
            return 0;
        }
    }
    if(n == 1 && e4_compat(fs, E4_COMPAT_DIR_INDEX)) {
        r = dx_create(dir);
        if(r == 0)
            return dx_add(dir, name, len, in);
        if(r != -EOPNOTSUPP)
            return r;
    }
    if((r = dir_append(dir, &b, &lblk)) < 0)
        return r;
    ent(b, 0)->rec_len = (uint16_t) room(fs);
    insert_in_block(dir, b, name, len, in);
    e4_bput(fs, b);
    dir->dir_hint = lblk;
    return 0;
}

int e4_dir_remove(ext4_inode_t *dir, const char *name, int len) {
    e4_buf_t *b;
    uint32_t off, lblk;
    int r = e4_dir_find(dir, name, len, &b, &off, &lblk);
    if(r < 0)
        return r;
    e4_dirent_t *d = ent(b, off), *prev = NULL;
    for(uint32_t o = 0; o < off; o += prev->rec_len)
        prev = ent(b, o);
    if(prev)
        prev->rec_len += d->rec_len;
    d->inode = 0;
    leaf_dirty(dir, b);
    e4_bput(dir->fs, b);
    dir->dir_hint = lblk;
    return 0;
}

// The name now means another inode
int e4_dir_replace(ext4_inode_t *dir, const char *name, int len, ext4_inode_t *in) {
    e4_buf_t *b;
    uint32_t off, lblk;
    int r = e4_dir_find(dir, name, len, &b, &off, &lblk);
    if(r < 0)
        return r;
    ent(b, off)->inode = in->ino;
    ent(b, off)->file_type = type_of(in->d->mode);
    leaf_dirty(dir, b);
    e4_bput(dir->fs, b);
    return 0;
}

// The first block of a new directory: "." and ".."
int e4_dir_init(ext4_inode_t *dir, uint32_t parent) {
    e4_buf_t *b;
    uint32_t lblk;
    int r = dir_append(dir, &b, &lblk);
    if(r < 0)
        return r;
    put_entry(ent(b, 0), ".", 1, dir->ino, E4_MODE_DIR);
    ent(b, 0)->rec_len = 12;
    put_entry(ent(b, 12), "..", 2, parent, E4_MODE_DIR);
    ent(b, 12)->rec_len = (uint16_t) (room(dir->fs) - 12);
    leaf_dirty(dir, b);
    e4_bput(dir->fs, b);
    return 0;
}

int e4_dir_set_parent(ext4_inode_t *dir, uint32_t parent) {
    e4_buf_t *b;
    int r = dir_block(dir, 0, &b);
    if(r < 0)
        return r;
    e4_dirent_t *dots = ent(b, ent(b, 0)->rec_len);
    if(ent(b, 0)->rec_len + E4_DIR_LEN(2) > room(dir->fs) || dots->name_len != 2 || memcmp(dots->name, "..", 2) != 0) {
        e4_bput(dir->fs, b);
        return e4_fail(dir->fs, "directory %u: no \"..\"", dir->ino);
    }
    dots->inode = parent;
    e4_dx_entry_t *e = dx_entries(dir, b, 0);
    if(e)
        dx_dirty(dir, b, e);
    else
        leaf_dirty(dir, b);
    e4_bput(dir->fs, b);
    return 0;
}

static int is_dots(const e4_dirent_t *d) {
    return d->name[0] == '.' && (d->name_len == 1 || (d->name_len == 2 && d->name[1] == '.'));
}

int ext4_readdir(ext4_inode_t *dir, uint64_t *pos, ext4_dirent_t *out) {
    ext4_fs_t *fs = dir->fs;
    if(!e4_is(dir, E4_MODE_DIR))
        return -ENOTDIR;
    uint64_t size = (uint64_t) dir_blocks(dir) << fs->bs_bits;
    while(*pos < size) {
        e4_buf_t *b;
        uint32_t want = (uint32_t) *pos & (fs->bs - 1);
        uint64_t base = *pos - want;
        int r = dir_block(dir, (uint32_t) (base >> fs->bs_bits), &b);
        if(r < 0)
            return r;
        // From the start of the block: the entry at pos may be gone since the last call
        for(uint32_t off = 0; off < fs->bs; ) {
            e4_dirent_t *d = ent(b, off);
            uint32_t at = off;
            off += d->rec_len;
            if(at < want || d->inode == 0 || is_dots(d))
                continue;
            out->ino = d->inode;
            out->type = d->file_type;
            memcpy(out->name, d->name, d->name_len);
            out->name[d->name_len] = 0;
            *pos = base + off;
            e4_bput(fs, b);
            return 1;
        }
        e4_bput(fs, b);
        *pos = base + fs->bs;
    }
    return 0;
}

int e4_dir_empty(ext4_inode_t *dir) {
    uint64_t pos = 0;
    ext4_dirent_t *e = dir->fs->env.alloc(sizeof(*e));
    if(e == NULL)
        return -ENOSPC;
    int r = ext4_readdir(dir, &pos, e);
    dir->fs->env.free(e);
    return r < 0 ? r : r == 0;
}
