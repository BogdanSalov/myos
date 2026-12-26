/*
 * ext4: which blocks of the volume a file has (the extent tree)
 *
 * The root is in the inode (up to 4 entries), the other nodes are blocks. An
 * entry of an index node is the first file block below it and the node's place;
 * an entry of a leaf is a run of blocks. A run can be "unwritten": the blocks
 * are the file's, but they read as zeros.
 *
 * Changes go in small steps that each leave a correct tree: to insert into a
 * full leaf it is split (or the tree gets a level) and the search starts again.
 */

#include "ext4_int.h"

typedef struct {
    e4_buf_t *b;                // NULL: the root in the inode
    e4_ext_header_t *h;
    int at;                     // the entry taken; in a leaf -1 if all are after the block
} node_t;

typedef struct {
    node_t n[E4_EXT_DEPTH_MAX + 1];
    int depth;                  // n[depth] is the leaf
} path_t;

static e4_extent_t *extents(e4_ext_header_t *h) { return (e4_extent_t *) (h + 1); }
static e4_ext_index_t *indexes(e4_ext_header_t *h) { return (e4_ext_index_t *) (h + 1); }

static uint64_t ext_start(const e4_extent_t *e) { return e->start_lo | (uint64_t) e->start_hi << 32; }
static int ext_unwritten(const e4_extent_t *e) { return e->len > E4_EXT_MAX; }
static uint32_t ext_len(const e4_extent_t *e) { return ext_unwritten(e) ? e->len - E4_EXT_MAX : e->len; }

static void ext_set(e4_extent_t *e, uint32_t block, uint32_t len, uint64_t start, int unwritten) {
    e->block = block;
    e->len = (uint16_t) (unwritten ? len + E4_EXT_MAX : len);
    e->start_lo = (uint32_t) start;
    e->start_hi = (uint16_t) (start >> 32);
}

static uint64_t index_leaf(const e4_ext_index_t *x) { return x->leaf_lo | (uint64_t) x->leaf_hi << 32; }
static void index_set(e4_ext_index_t *x, uint32_t block, uint64_t leaf) {
    x->block = block;
    x->leaf_lo = (uint32_t) leaf;
    x->leaf_hi = (uint16_t) (leaf >> 32);
    x->unused = 0;
}

static int node_max(ext4_fs_t *fs) {
    return (fs->bs - sizeof(e4_ext_header_t)) / sizeof(e4_extent_t);    // the rest: the checksum
}

static uint32_t *node_csum(ext4_fs_t *fs, e4_ext_header_t *h) {
    return (uint32_t *) ((uint8_t *) (h + 1) + node_max(fs) * sizeof(e4_extent_t));
}

static uint32_t calc_csum(ext4_inode_t *in, e4_ext_header_t *h) {
    return e4_crc32c(in->seed, h, (uint8_t *) node_csum(in->fs, h) - (uint8_t *) h);
}

// The node changed. The caller stores the inode after its last change
static void node_dirty(ext4_inode_t *in, node_t *n) {
    if(n->b == NULL) {
        in->fs->op_dirtied = 1;
        return;
    }
    if(in->fs->csum)
        *node_csum(in->fs, n->h) = calc_csum(in, n->h);
    e4_bdirty(in->fs, n->b);
}

static int node_check(ext4_inode_t *in, e4_ext_header_t *h, int depth, int max) {
    if(h->magic != E4_EXT_MAGIC || h->depth != depth || h->max > max || h->entries > h->max ||
       (depth > 0 && h->entries == 0))
        return e4_fail(in->fs, "inode %u: damaged extent tree", in->ino);
    return 0;
}

static void path_put(ext4_inode_t *in, path_t *p) {
    for(int i = 0; i <= p->depth; i++)
        e4_bput(in->fs, p->n[i].b);
}

/**
 * The way to the entry for a file block
 */
static int path_find(ext4_inode_t *in, uint32_t lblk, path_t *p) {
    memset(p, 0, sizeof(*p));
    e4_ext_header_t *h = (e4_ext_header_t *) in->d->block;
    int depth = h->depth;
    int r = depth > E4_EXT_DEPTH_MAX ? e4_fail(in->fs, "inode %u: damaged extent tree", in->ino) :
                                       node_check(in, h, depth, 4);
    if(r < 0)
        return r;
    p->n[0].h = h;
    for(int i = 0; ; i++) {
        node_t *n = &p->n[i];
        p->depth = i;
        // Both kinds of entries start with the file block
        e4_extent_t *e = extents(n->h);
        int lo = 0, hi = n->h->entries;
        while(lo < hi) {
            int mid = (lo + hi) / 2;
            if(e[mid].block <= lblk)
                lo = mid + 1;
            else
                hi = mid;
        }
        n->at = lo - 1;
        if(i == depth)
            return 0;
        if(n->at < 0)
            n->at = 0;
        node_t *c = &p->n[i + 1];
        r = e4_bread(in->fs, index_leaf(&indexes(n->h)[n->at]), &c->b);
        if(r == 0) {
            c->h = (e4_ext_header_t *) c->b->data;
            p->depth = i + 1;
            r = node_check(in, c->h, depth - i - 1, node_max(in->fs));
        }
        if(r == 0 && in->fs->csum && !c->b->verified) {
            if(*node_csum(in->fs, c->h) != calc_csum(in, c->h))
                r = e4_fail(in->fs, "inode %u: wrong checksum of an extent block", in->ino);
            else
                c->b->verified = 1;
        }
        if(r < 0) {
            path_put(in, p);
            return r;
        }
    }
}

void e4_ext_init(ext4_inode_t *in) {
    memset(in->d->block, 0, sizeof(in->d->block));
    e4_ext_header_t *h = (e4_ext_header_t *) in->d->block;
    h->magic = E4_EXT_MAGIC;
    h->max = 4;
}

// The first file block after the leaf of the path (0xFFFFFFFF: none)
static uint32_t next_leaf_block(path_t *p) {
    for(int i = p->depth - 1; i >= 0; i--)
        if(p->n[i].at + 1 < p->n[i].h->entries)
            return indexes(p->n[i].h)[p->n[i].at + 1].block;
    return 0xFFFFFFFF;
}

int e4_ext_map(ext4_inode_t *in, uint32_t lblk, e4_map_t *m) {
    path_t p;
    int r = path_find(in, lblk, &p);
    if(r < 0)
        return r;
    node_t *n = &p.n[p.depth];
    e4_extent_t *e = extents(n->h);
    memset(m, 0, sizeof(*m));
    if(n->at >= 0) {
        e += n->at;
        uint32_t off = lblk - e->block, len = ext_len(e);
        if(off < len) {
            m->state = ext_unwritten(e) ? E4_UNWRITTEN : E4_MAPPED;
            m->start = ext_start(e) + off;
            m->len = len - off;
            if(m->start + m->len > in->fs->blocks)
                r = e4_fail(in->fs, "inode %u: blocks outside the volume", in->ino);
            path_put(in, &p);
            return r;
        }
        m->goal = ext_start(e) + off;       // as if the file had no holes
    }
    uint32_t next = n->at + 1 < n->h->entries ? extents(n->h)[n->at + 1].block : next_leaf_block(&p);
    m->state = E4_HOLE;
    m->len = next - lblk;
    path_put(in, &p);
    if(m->goal == 0)
        m->goal = e4_group_first(in->fs, (in->ino - 1) / in->fs->sb->inodes_per_group);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Changing the tree                                                         */
/* ------------------------------------------------------------------------- */

// A block for a new node, with an empty header
static int new_node(ext4_inode_t *in, uint64_t goal, int depth, node_t *out) {
    uint64_t blk;
    uint32_t got;
    int r = e4_alloc_blocks(in->fs, goal, 1, 0, &blk, &got);
    if(r < 0)
        return r;
    if((r = e4_bzero(in->fs, blk, &out->b)) < 0)
        return r;
    out->h = (e4_ext_header_t *) out->b->data;
    out->h->magic = E4_EXT_MAGIC;
    out->h->max = (uint16_t) node_max(in->fs);
    out->h->depth = (uint16_t) depth;
    e4_add_blocks(in, 1);
    return 0;
}

// The root is full: its entries go to a new node, the only one below it
static int grow(ext4_inode_t *in) {
    e4_ext_header_t *root = (e4_ext_header_t *) in->d->block;
    if(root->depth == E4_EXT_DEPTH_MAX)
        return -EFBIG;
    e4_map_t near;
    node_t n;
    int r = e4_ext_map(in, 0, &near);
    if(r == 0)
        r = new_node(in, near.state == E4_HOLE ? near.goal : near.start, root->depth, &n);
    if(r < 0)
        return r;
    memcpy(n.h + 1, root + 1, root->entries * sizeof(e4_extent_t));
    n.h->entries = root->entries;
    node_dirty(in, &n);
    index_set(indexes(root), extents(n.h)->block, n.b->blk);
    root->entries = 1;
    root->depth++;
    e4_bput(in->fs, n.b);
    in->fs->op_dirtied = 1;
    return 0;
}

/**
 * Makes room in the full node at level: a part of it goes to a new one after it.
 * Whatever is changed, the caller searches again
 */
static int split(ext4_inode_t *in, path_t *p, int level) {
    while(level > 0 && p->n[level - 1].h->entries == p->n[level - 1].h->max)
        level--;
    if(level == 0)
        return grow(in);
    node_t *old = &p->n[level], *up = &p->n[level - 1], n;
    int count = old->h->entries;
    // A file written from its start to its end: full nodes, only one entry moves
    int move = old->at == count - 1 ? 1 : count / 2;
    int r = new_node(in, old->b->blk, old->h->depth, &n);
    if(r < 0)
        return r;
    memcpy(n.h + 1, extents(old->h) + count - move, move * sizeof(e4_extent_t));
    n.h->entries = (uint16_t) move;
    old->h->entries = (uint16_t) (count - move);
    e4_ext_index_t *x = indexes(up->h) + up->at + 1;
    memmove(x + 1, x, (up->h->entries - up->at - 1) * sizeof(*x));
    index_set(x, extents(n.h)->block, n.b->blk);
    up->h->entries++;
    node_dirty(in, &n);
    node_dirty(in, old);
    node_dirty(in, up);
    e4_bput(in->fs, n.b);
    return 0;
}

// Joins entries i and i + 1 of a leaf if they are one run
static int try_merge(e4_ext_header_t *h, int i) {
    e4_extent_t *a = extents(h) + i, *b = a + 1;
    if(i < 0 || i + 1 >= h->entries || ext_unwritten(a) != ext_unwritten(b))
        return 0;
    uint32_t la = ext_len(a), lb = ext_len(b);
    if(a->block + la != b->block || ext_start(a) + la != ext_start(b) ||
       la + lb > (ext_unwritten(a) ? E4_EXT_MAX_UNWR : E4_EXT_MAX))
        return 0;
    ext_set(a, a->block, la + lb, ext_start(a), ext_unwritten(a));
    memmove(b, b + 1, (h->entries - i - 2) * sizeof(*b));
    h->entries--;
    return 1;
}

// The first entry of the leaf changed: the index entries above it follow
static void fix_indexes(ext4_inode_t *in, path_t *p, uint32_t lblk) {
    for(int i = p->depth - 1; i >= 0; i--) {
        e4_ext_index_t *x = indexes(p->n[i].h) + p->n[i].at;
        if(x->block <= lblk)
            break;
        x->block = lblk;
        node_dirty(in, &p->n[i]);
    }
}

static int insert(ext4_inode_t *in, uint32_t lblk, uint32_t len, uint64_t start, int unwritten) {
    for(;;) {
        path_t p;
        int r = path_find(in, lblk, &p);
        if(r < 0)
            return r;
        node_t *n = &p.n[p.depth];
        e4_extent_t *e = extents(n->h);
        int at = n->at, count = n->h->entries;
        // It may just make its neighbour longer
        uint32_t max = unwritten ? E4_EXT_MAX_UNWR : E4_EXT_MAX;
        e4_extent_t *l = at >= 0 ? &e[at] : NULL, *g = at + 1 < count ? &e[at + 1] : NULL;
        if(l && ext_unwritten(l) == unwritten && l->block + ext_len(l) == lblk &&
           ext_start(l) + ext_len(l) == start && ext_len(l) + len <= max) {
            ext_set(l, l->block, ext_len(l) + len, ext_start(l), unwritten);
            try_merge(n->h, at);
        } else if(g && ext_unwritten(g) == unwritten && lblk + len == g->block && start + len == ext_start(g) &&
                  ext_len(g) + len <= max) {
            ext_set(g, lblk, ext_len(g) + len, start, unwritten);
            if(at < 0)
                fix_indexes(in, &p, lblk);
        } else if(count < n->h->max) {
            memmove(&e[at + 2], &e[at + 1], (count - at - 1) * sizeof(*e));
            ext_set(&e[at + 1], lblk, len, start, unwritten);
            n->h->entries++;
            if(at < 0)
                fix_indexes(in, &p, lblk);
        } else {
            r = split(in, &p, p.depth);
            path_put(in, &p);
            if(r < 0)
                return r;
            continue;
        }
        node_dirty(in, n);
        path_put(in, &p);
        return 0;
    }
}

/**
 * Blocks for a hole of the file. The caller stores the inode
 */
int e4_ext_add(ext4_inode_t *in, uint32_t lblk, uint32_t len, uint64_t start) {
    while(len > 0) {
        uint32_t n = len < E4_EXT_MAX ? len : E4_EXT_MAX;
        int r = insert(in, lblk, n, start, 0);
        if(r < 0)
            return r;
        lblk += n;
        start += n;
        len -= n;
    }
    return 0;
}

/**
 * A part of an unwritten run now has data: the run becomes up to three
 */
int e4_ext_written(ext4_inode_t *in, uint32_t lblk, uint32_t len) {
    path_t p;
    int r = path_find(in, lblk, &p);
    if(r < 0)
        return r;
    node_t *n = &p.n[p.depth];
    e4_extent_t *e = extents(n->h) + n->at;
    if(n->at < 0 || !ext_unwritten(e) || lblk + len > e->block + ext_len(e)) {
        path_put(in, &p);
        return e4_fail(in->fs, "inode %u: damaged extent tree", in->ino);
    }
    uint32_t first = e->block, total = ext_len(e), head = lblk - first, tail = total - head - len;
    uint64_t start = ext_start(e);
    if(head == 0) {
        ext_set(e, first, len, start, 0);
        if(tail == 0)
            try_merge(n->h, n->at);
        try_merge(n->h, n->at - 1);
    } else {
        ext_set(e, first, head, start, 1);
    }
    node_dirty(in, n);
    path_put(in, &p);
    if(head)
        r = insert(in, lblk, len, start + head, 0);
    if(r == 0 && tail)
        r = insert(in, lblk + len, tail, start + head + len, 1);
    // Half of the run would be lost with the blocks still taken
    return r < 0 ? e4_fail(in->fs, "inode %u: can't split an extent (error %d)", in->ino, -r) : 0;
}

/**
 * Frees the last run of the file, or its part at from and after it, with the
 * nodes that get empty. 1: there may be more, 0: nothing is left after from
 */
int e4_ext_cut(ext4_inode_t *in, uint32_t from) {
    path_t p;
    int r = path_find(in, 0xFFFFFFFF, &p);
    if(r < 0)
        return r;
    node_t *n = &p.n[p.depth];
    if(n->at < 0) {
        path_put(in, &p);
        return 0;
    }
    e4_extent_t *e = extents(n->h) + n->at;
    uint32_t len = ext_len(e);
    if(e->block + len <= from) {
        path_put(in, &p);
        return 0;
    }
    uint32_t keep = e->block < from ? from - e->block : 0;
    uint64_t start = ext_start(e) + keep;
    if(keep)
        ext_set(e, e->block, keep, ext_start(e), ext_unwritten(e));
    else
        n->h->entries--;
    uint64_t empty[E4_EXT_DEPTH_MAX];
    int nempty = 0, i = p.depth;
    while(i > 0 && p.n[i].h->entries == 0) {
        empty[nempty++] = p.n[i].b->blk;
        i--;
        p.n[i].h->entries--;        // the last one: path_find took the rightmost way
    }
    if(p.n[0].h->entries == 0)
        p.n[0].h->depth = 0;
    node_dirty(in, &p.n[i]);
    path_put(in, &p);
    // Directories have their blocks in buffers
    r = e4_free_run(in->fs, start, len - keep, e4_is(in, E4_MODE_DIR));
    for(int k = 0; k < nempty && r == 0; k++)
        r = e4_free_run(in->fs, empty[k], 1, 1);
    e4_add_blocks(in, -(int64_t) (len - keep) - nempty);
    return r < 0 ? r : 1;
}
