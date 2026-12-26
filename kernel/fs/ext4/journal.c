/*
 * ext4: the journal (jbd2)
 *
 * A journal is a file (inode 8): its superblock and a ring of blocks, the log.
 * A transaction in the log: descriptor blocks (which block of the volume each of
 * the following ones is), the blocks themselves, revoke blocks (don't replay
 * older copies of these), a commit block. All with the sequence number of the
 * transaction. The superblock tells where the oldest one starts, 0: empty.
 *
 * Recovery reads any journal Linux leaves. The own transactions are simpler: one
 * at a time, always from the start of the log (cache.c tells why that's enough).
 *
 * With no_replay the transactions found aren't written to their places: a table
 * says which blocks have a newer version in the log, and reads take that.
 */

#include "ext4_int.h"

#define JMAGIC          0xC03B3998u
#define JT_DESCRIPTOR   1
#define JT_COMMIT       2
#define JT_SUPER_V2     4
#define JT_REVOKE       5

#define JF_REVOKE       0x01
#define JF_64BIT        0x02
#define JF_ASYNC        0x04
#define JF_CSUM2        0x08
#define JF_CSUM3        0x10
#define JF_FAST         0x20
#define JF_KNOWN        (JF_REVOKE | JF_64BIT | JF_ASYNC | JF_CSUM2 | JF_CSUM3 | JF_FAST)

#define TAG_ESCAPED     1       // the block starts with JMAGIC, zeroed in the log
#define TAG_SAME_UUID   2
#define TAG_LAST        8

// Everything here is big endian
typedef struct {
    uint32_t magic, type, seq;
} PACKED jhead_t;

typedef struct {
    jhead_t h;
    uint32_t block_size, maxlen, first;
    uint32_t seq, start;
    int32_t err;
    uint32_t compat, incompat, ro_compat;
    uint8_t uuid[16];
    uint32_t nr_users, dynsuper, max_transaction, max_trans_data;
    uint8_t csum_type, pad[3];
    uint32_t num_fc_blocks, head;
    uint32_t padding[40];
    uint32_t csum;
    uint8_t users[768];
} PACKED jsuper_t;

_Static_assert(sizeof(jsuper_t) == 1024, "jbd2 superblock layout");

typedef struct {
    jhead_t h;
    uint8_t csum_type, csum_size, pad[2];
    uint32_t csum[8];
    uint64_t sec;
    uint32_t nsec;
} PACKED jcommit_t;

static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static uint16_t be16(uint16_t v) { return __builtin_bswap16(v); }

static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return be32(v);
}

static void put32(uint8_t *p, uint32_t v) {
    v = be32(v);
    memcpy(p, &v, 4);
}

static int has_csum(e4_journal_t *j) {
    return (j->incompat & (JF_CSUM2 | JF_CSUM3)) != 0;
}

// Block of the volume of a block of the journal (0: none)
static uint64_t where(e4_journal_t *j, uint32_t jblk, uint32_t *run) {
    for(int i = 0; i < j->nruns; i++) {
        if(jblk >= j->runs[i].first && jblk - j->runs[i].first < j->runs[i].len) {
            if(run)
                *run = j->runs[i].len - (jblk - j->runs[i].first);
            return j->runs[i].start + (jblk - j->runs[i].first);
        }
    }
    return 0;
}

static int jread(ext4_fs_t *fs, uint32_t jblk, void *buf) {
    uint64_t blk = where(&fs->j, jblk, NULL);
    return blk ? fs->env.read(fs->env.ctx, blk * fs->spb, fs->spb, buf) : -EIO;
}

/* ------------------------------------------------------------------------- */
/* Tables of blocks (recovery)                                               */
/* ------------------------------------------------------------------------- */

static e4_jmap_t *table_find(e4_jmap_t **t, uint64_t blk) {
    e4_jmap_t *m = t[blk % E4_JMAP_SIZE];
    while(m && m->blk != blk)
        m = m->next;
    return m;
}

static int table_set(ext4_fs_t *fs, e4_jmap_t **t, uint64_t blk, uint64_t value, int escaped) {
    e4_jmap_t *m = table_find(t, blk);
    if(m == NULL) {
        if((m = fs->env.alloc(sizeof(*m))) == NULL)
            return -ENOMEM;
        m->blk = blk;
        m->next = t[blk % E4_JMAP_SIZE];
        t[blk % E4_JMAP_SIZE] = m;
    }
    m->where = value;
    m->escaped = escaped;
    return 0;
}

static e4_jmap_t **table_new(ext4_fs_t *fs) {
    e4_jmap_t **t = fs->env.alloc(E4_JMAP_SIZE * sizeof(*t));
    if(t)
        memset(t, 0, E4_JMAP_SIZE * sizeof(*t));
    return t;
}

static void table_free(ext4_fs_t *fs, e4_jmap_t **t) {
    if(t == NULL)
        return;
    for(int i = 0; i < E4_JMAP_SIZE; i++) {
        while(t[i]) {
            e4_jmap_t *m = t[i];
            t[i] = m->next;
            fs->env.free(m);
        }
    }
    fs->env.free(t);
}

static int read_logged(ext4_fs_t *fs, e4_jmap_t *m, void *buf) {
    int r = fs->env.read(fs->env.ctx, m->where * fs->spb, fs->spb, buf);
    if(r == 0 && m->escaped)
        put32(buf, JMAGIC);
    return r < 0 ? r : 1;
}

int e4_jmap_read(ext4_fs_t *fs, uint64_t blk, void *buf) {
    e4_jmap_t *m = table_find(fs->jmap, blk);
    return m ? read_logged(fs, m, buf) : 0;
}

/* ------------------------------------------------------------------------- */
/* Recovery                                                                  */
/* ------------------------------------------------------------------------- */

static int tag_size(e4_journal_t *j) {
    if(j->incompat & JF_CSUM3)
        return 16;
    return ((j->incompat & JF_CSUM2) ? 14 : 12) - ((j->incompat & JF_64BIT) ? 0 : 4);
}

// The checksum at the end of descriptor and revoke blocks
static int tail_ok(ext4_fs_t *fs, uint8_t *b) {
    if(!has_csum(&fs->j))
        return 1;
    uint32_t zero = 0;
    uint32_t c = e4_crc32c(fs->j.csum_seed, b, fs->bs - 4);
    return e4_crc32c(c, &zero, 4) == get32(b + fs->bs - 4);
}

static int commit_ok(ext4_fs_t *fs, uint8_t *b) {
    if(!has_csum(&fs->j))
        return 1;
    jcommit_t *c = (jcommit_t *) b;
    uint32_t want = be32(c->csum[0]);
    c->csum[0] = 0;
    return e4_crc32c(fs->j.csum_seed, b, fs->bs) == want;
}

// Sequence numbers wrap around
static int seq_before(uint32_t a, uint32_t b) {
    return (int32_t) (a - b) < 0;
}

enum { PASS_SCAN, PASS_REVOKE, PASS_BLOCKS };

typedef struct {
    uint8_t *head, *data;           // buffers of one block
    uint32_t end;                   // the first sequence number without a commit
    e4_jmap_t **revoked, **blocks;
} recovery_t;

static uint32_t next_block(e4_journal_t *j, uint32_t pos) {
    return pos + 1 >= j->last ? j->first : pos + 1;
}

/**
 * The tags of a descriptor block (rc->head); *pos moves over its blocks
 */
static int walk_tags(ext4_fs_t *fs, recovery_t *rc, int pass, uint32_t seq, uint32_t *pos) {
    e4_journal_t *j = &fs->j;
    int ts = tag_size(j);
    uint32_t end = fs->bs - (has_csum(j) ? 4 : 0);
    for(uint32_t at = sizeof(jhead_t); at + ts <= end; ) {
        const uint8_t *t = rc->head + at;
        uint64_t blk = get32(t);
        uint32_t flags = (j->incompat & JF_CSUM3) ? get32(t + 4) : get32(t + 4) & 0xFFFF;
        if(j->incompat & JF_64BIT)
            blk |= (uint64_t) get32(t + 8) << 32;
        at += ts + ((flags & TAG_SAME_UUID) ? 0 : 16);
        if(pass == PASS_BLOCKS) {
            e4_jmap_t *rev = table_find(rc->revoked, blk);
            if(rev == NULL || seq_before((uint32_t) rev->where, seq)) {
                if(blk >= fs->blocks)
                    return -EIO;
                if(has_csum(j)) {
                    int r = jread(fs, *pos, rc->data);
                    if(r < 0)
                        return r;
                    uint32_t s = be32(seq);
                    uint32_t c = e4_crc32c(e4_crc32c(j->csum_seed, &s, 4), rc->data, fs->bs);
                    if((j->incompat & JF_CSUM3) ? c != get32(t + 12) : (c & 0xFFFF) != get32(t + 4) >> 16)
                        return -EIO;
                }
                int r = table_set(fs, rc->blocks, blk, where(j, *pos, NULL), flags & TAG_ESCAPED);
                if(r < 0)
                    return r;
            }
        }
        *pos = next_block(j, *pos);
        if(flags & TAG_LAST)
            break;
    }
    return 0;
}

static int walk_revokes(ext4_fs_t *fs, recovery_t *rc, uint32_t seq) {
    uint32_t used = get32(rc->head + sizeof(jhead_t));
    uint32_t size = (fs->j.incompat & JF_64BIT) ? 8 : 4;
    if(used > fs->bs - (has_csum(&fs->j) ? 4 : 0))
        return -EIO;
    for(uint32_t at = sizeof(jhead_t) + 4; at + size <= used; at += size) {
        uint64_t blk = get32(rc->head + at);
        if(size == 8)
            blk = blk << 32 | get32(rc->head + at + 4);
        // The passes go forward: the last one that revokes it stays
        int r = table_set(fs, rc->revoked, blk, seq, 0);
        if(r < 0)
            return r;
    }
    return 0;
}

static int recovery_pass(ext4_fs_t *fs, recovery_t *rc, int pass, uint32_t start, uint32_t seq) {
    e4_journal_t *j = &fs->j;
    uint32_t pos = start;
    for(uint32_t steps = 0; steps < j->last; steps++) {
        if(pass != PASS_SCAN && seq == rc->end)
            break;
        int r = jread(fs, pos, rc->head);
        if(r < 0)
            return r;
        jhead_t *h = (jhead_t *) rc->head;
        if(be32(h->magic) != JMAGIC || be32(h->seq) != seq)
            break;
        uint32_t type = be32(h->type);
        pos = next_block(j, pos);
        if(type == JT_DESCRIPTOR) {
            if(!tail_ok(fs, rc->head))
                break;
            r = walk_tags(fs, rc, pass, seq, &pos);
        } else if(type == JT_REVOKE) {
            if(!tail_ok(fs, rc->head))
                break;
            if(pass == PASS_REVOKE)
                r = walk_revokes(fs, rc, seq);
        } else if(type == JT_COMMIT) {
            if(pass == PASS_SCAN && !commit_ok(fs, rc->head))
                break;
            seq++;
        } else {
            break;
        }
        if(r < 0)
            return r;
    }
    if(pass == PASS_SCAN)
        rc->end = seq;
    return 0;
}

static int write_super(ext4_fs_t *fs, uint32_t start) {
    e4_journal_t *j = &fs->j;
    jsuper_t *s = (jsuper_t *) j->sb;
    s->seq = be32(j->seq);
    s->start = be32(start);
    s->incompat = be32(j->incompat);
    if(has_csum(j)) {
        s->csum = 0;
        s->csum = be32(e4_crc32c(~0u, s, sizeof(*s)));
    }
    return e4_dev_write(fs, where(j, 0, NULL), 1, j->sb);
}

/**
 * The transactions in the log: written to their places, or with no_replay kept
 * in fs->jmap. ignore: they only give the next sequence number
 */
static int recover(ext4_fs_t *fs, uint32_t start, int ignore) {
    e4_journal_t *j = &fs->j;
    recovery_t rc = {0};
    int r = -ENOMEM;
    rc.head = fs->env.alloc(fs->bs);
    rc.data = fs->env.alloc(fs->bs);
    rc.revoked = table_new(fs);
    rc.blocks = table_new(fs);
    if(rc.head == NULL || rc.data == NULL || rc.revoked == NULL || rc.blocks == NULL)
        goto out;
    uint32_t seq = j->seq;
    r = recovery_pass(fs, &rc, PASS_SCAN, start, seq);
    if(r == 0 && !ignore)
        r = recovery_pass(fs, &rc, PASS_REVOKE, start, seq);
    if(r == 0 && !ignore)
        r = recovery_pass(fs, &rc, PASS_BLOCKS, start, seq);
    if(r < 0)
        goto out;
    // The log may have pieces of the transaction that didn't commit: skip its number
    j->seq = rc.end + 1;
    if(ignore)
        goto out;
    if(fs->no_replay) {
        fs->jmap = rc.blocks;
        rc.blocks = NULL;
        goto out;
    }
    uint32_t count = 0;
    for(int i = 0; i < E4_JMAP_SIZE && r == 0; i++) {
        for(e4_jmap_t *m = rc.blocks[i]; m && r == 0; m = m->next, count++) {
            r = read_logged(fs, m, rc.data);
            if(r == 1)
                r = e4_dev_write(fs, m->blk, 1, rc.data);
        }
    }
    if(r == 0)
        r = e4_dev_flush(fs);
    if(r == 0)
        r = write_super(fs, 0);
    if(r == 0)
        r = e4_dev_flush(fs);
    if(r == 0)
        e4_log(fs, EXT4_LOG_INFO, "journal recovered: %u transactions, %u blocks", rc.end - seq, count);
out:
    table_free(fs, rc.revoked);
    table_free(fs, rc.blocks);
    if(rc.head)
        fs->env.free(rc.head);
    if(rc.data)
        fs->env.free(rc.data);
    return r;
}

/* ------------------------------------------------------------------------- */
/* Opening                                                                   */
/* ------------------------------------------------------------------------- */

// Where the blocks of the journal are
static int map_journal(ext4_fs_t *fs, ext4_inode_t *in) {
    e4_journal_t *j = &fs->j;
    uint64_t total = e4_isize(in) >> fs->bs_bits;
    if(total > 0xFFFFFFFFULL || !(in->d->flags & E4_EXTENTS_FL))
        return -EIO;
    for(int pass = 0; pass < 2; pass++) {
        int n = 0;
        for(uint32_t lblk = 0; lblk < total; ) {
            e4_map_t m;
            int r = e4_ext_map(in, lblk, &m);
            if(r < 0)
                return r;
            if(m.state == E4_HOLE || m.start + m.len > fs->blocks)
                return -EIO;
            if(pass)
                j->runs[n] = (e4_jrun_t) {lblk, m.len, m.start};
            n++;
            lblk += m.len;
        }
        if(n == 0)
            return -EIO;
        if(!pass && (j->runs = fs->env.alloc(n * sizeof(e4_jrun_t))) == NULL)
            return -ENOMEM;
        j->nruns = n;
    }
    // jsuper_t.maxlen can't say more
    j->maxlen = (uint32_t) total;
    return 0;
}

/**
 * Reads the journal and recovers it. fs->jmap is set if there is something in
 * it that was not written to its place
 */
int e4_journal_open(ext4_fs_t *fs) {
    e4_journal_t *j = &fs->j;
    ext4_inode_t *in;
    int r = ext4_iget(fs, fs->sb->journal_inum, &in);
    if(r < 0)
        return r;
    r = map_journal(fs, in);
    ext4_iput(in);
    if(r < 0)
        return r;
    j->sb = fs->env.alloc(fs->bs);
    if(j->sb == NULL)
        return -ENOMEM;
    if((r = jread(fs, 0, j->sb)) < 0)
        return r;
    jsuper_t *s = (jsuper_t *) j->sb;
    j->incompat = be32(s->incompat);
    if(be32(s->h.magic) != JMAGIC || be32(s->h.type) != JT_SUPER_V2 || be32(s->block_size) != fs->bs ||
       (j->incompat & ~JF_KNOWN) || s->ro_compat) {
        e4_log(fs, EXT4_LOG_ERR, "unknown journal (features %x)", j->incompat);
        return -EIO;
    }
    if(has_csum(j)) {
        uint32_t want = be32(s->csum);
        s->csum = 0;
        if(e4_crc32c(~0u, s, sizeof(*s)) != want) {
            e4_log(fs, EXT4_LOG_ERR, "journal superblock: wrong checksum");
            return -EIO;
        }
    }
    j->csum_seed = e4_crc32c(~0u, s->uuid, 16);
    j->first = be32(s->first);
    j->seq = be32(s->seq);
    if(be32(s->maxlen) > j->maxlen)
        return -EIO;
    j->maxlen = j->last = be32(s->maxlen);
    uint32_t fc = 0;
    if(j->incompat & JF_FAST) {
        // The end of the journal is for fast commits
        fc = be32(s->num_fc_blocks) ? be32(s->num_fc_blocks) : 256;
        j->last = fc < j->last ? j->last - fc : 0;
    }
    if(j->first == 0 || j->first >= j->last || j->last - j->first < 2 * E4_TXN_SLACK)
        return -EIO;
    if(s->err) {
        e4_log(fs, EXT4_LOG_WARN, "the journal was aborted by an error: read only, run e2fsck");
        fs->rdonly = 1;
    }
    uint32_t start = be32(s->start);
    if(start == 0)
        return 0;
    if(start < j->first || start >= j->last)
        return -EIO;
    int dirty = e4_incompat(fs, E4_INCOMPAT_RECOVER);
    if(dirty && fc && !fs->no_replay) {
        e4_log(fs, EXT4_LOG_WARN, "fast commits can't be recovered: read only, run e2fsck");
        fs->no_replay = fs->rdonly = 1;
    }
    return recover(fs, start, !dirty);
}

void e4_journal_close(ext4_fs_t *fs) {
    e4_journal_t *j = &fs->j;
    if(j->runs)
        fs->env.free(j->runs);
    if(j->sb)
        fs->env.free(j->sb);
    memset(j, 0, sizeof(*j));
    table_free(fs, fs->jmap);
    fs->jmap = NULL;
}

/* ------------------------------------------------------------------------- */
/* Writing                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t tags_per_block(ext4_fs_t *fs) {
    return (fs->bs - sizeof(jhead_t) - 16 - 4) / tag_size(&fs->j);
}

uint32_t e4_journal_room(ext4_fs_t *fs) {
    uint32_t n = fs->j.last - fs->j.first - 1;      // the commit block
    return n - n / (tags_per_block(fs) + 1) - 1;
}

int e4_journal_start(ext4_fs_t *fs) {
    if(fs->blocks > 0xFFFFFFFFULL)
        fs->j.incompat |= JF_64BIT;
    return write_super(fs, fs->j.first);
}

int e4_journal_stop(ext4_fs_t *fs) {
    return write_super(fs, 0);
}

// The blocks of the log gathered in fs->io (*count of them)
static int log_flush(ext4_fs_t *fs, uint32_t *count) {
    e4_journal_t *j = &fs->j;
    uint32_t done = 0;
    while(done < *count) {
        uint32_t n;
        uint64_t blk = where(j, j->log_pos + done, &n);
        if(blk == 0 || j->log_pos + done >= j->last)
            return -EIO;
        if(n > *count - done)
            n = *count - done;
        int r = e4_dev_write(fs, blk, n, fs->io + (size_t) done * fs->bs);
        if(r < 0)
            return r;
        done += n;
    }
    j->log_pos += done;
    *count = 0;
    return 0;
}

// Room for the next block of the log
static int log_next(ext4_fs_t *fs, uint32_t *count, uint8_t **out) {
    if(*count == fs->io_max) {
        int r = log_flush(fs, count);
        if(r < 0)
            return r;
    }
    *out = fs->io + (size_t) (*count)++ * fs->bs;
    return 0;
}

static void put_head(e4_journal_t *j, uint8_t *b, uint32_t type) {
    jhead_t *h = (jhead_t *) b;
    h->magic = be32(JMAGIC);
    h->type = be32(type);
    h->seq = be32(j->seq);
}

static void put_tag(ext4_fs_t *fs, uint8_t *t, e4_buf_t *b, uint32_t flags) {
    e4_journal_t *j = &fs->j;
    uint32_t csum = 0;
    if(has_csum(j)) {
        // Of the block as it is in the log
        uint32_t seq = be32(j->seq), zero = 0;
        csum = e4_crc32c(j->csum_seed, &seq, 4);
        csum = e4_crc32c(csum, (flags & TAG_ESCAPED) ? (uint8_t *) &zero : b->data, 4);
        csum = e4_crc32c(csum, b->data + 4, fs->bs - 4);
    }
    put32(t, (uint32_t) b->blk);
    if(j->incompat & JF_CSUM3) {
        put32(t + 4, flags);
        put32(t + 12, csum);
    } else {
        uint16_t v[2] = {be16((uint16_t) csum), be16((uint16_t) flags)};
        memcpy(t + 4, v, 4);
    }
    if(j->incompat & JF_64BIT)
        put32(t + 8, (uint32_t) (b->blk >> 32));
}

int e4_journal_write(ext4_fs_t *fs) {
    e4_journal_t *j = &fs->j;
    int per = tags_per_block(fs), ts = tag_size(j), r;
    uint8_t *p;
    uint32_t gathered = 0;
    j->log_pos = j->first;
    for(int i = 0; i < fs->ntxn; i += per) {
        int n = fs->ntxn - i < per ? fs->ntxn - i : per;
        if((r = log_next(fs, &gathered, &p)) < 0)
            return r;
        memset(p, 0, fs->bs);
        put_head(j, p, JT_DESCRIPTOR);
        uint8_t *t = p + sizeof(jhead_t);
        for(int k = 0; k < n; k++) {
            e4_buf_t *b = fs->txn[i + k];
            uint32_t flags = (k ? TAG_SAME_UUID : 0) | (k == n - 1 ? TAG_LAST : 0) |
                             (get32(b->data) == JMAGIC ? TAG_ESCAPED : 0);
            put_tag(fs, t, b, flags);
            t += ts;
            if(k == 0) {
                memcpy(t, ((jsuper_t *) j->sb)->uuid, 16);
                t += 16;
            }
        }
        if(has_csum(j))
            put32(p + fs->bs - 4, e4_crc32c(j->csum_seed, p, fs->bs));
        for(int k = 0; k < n; k++) {
            e4_buf_t *b = fs->txn[i + k];
            if((r = log_next(fs, &gathered, &p)) < 0)
                return r;
            memcpy(p, b->data, fs->bs);
            if(get32(p) == JMAGIC)
                put32(p, 0);
        }
    }
    if((r = log_flush(fs, &gathered)) < 0)
        return r;
    // Also makes the file data written before durable, and the journal's superblock
    if((r = e4_dev_flush(fs)) < 0)
        return r;
    if((r = log_next(fs, &gathered, &p)) < 0)
        return r;
    memset(p, 0, fs->bs);
    put_head(j, p, JT_COMMIT);
    jcommit_t *c = (jcommit_t *) p;
    uint64_t now = fs->env.now();
    c->sec = __builtin_bswap64(now / 1000000000ULL);
    c->nsec = be32((uint32_t) (now % 1000000000ULL));
    if(has_csum(j))
        c->csum[0] = be32(e4_crc32c(j->csum_seed, p, fs->bs));
    if((r = log_flush(fs, &gathered)) < 0)
        return r;
    return e4_dev_flush(fs);
}

/**
 * The transaction is in place: the log starts over with the next number. On the
 * medium before anything reuses the blocks it freed
 */
int e4_journal_done(ext4_fs_t *fs) {
    fs->j.seq++;
    int r = write_super(fs, fs->j.first);
    return r < 0 || fs->nfreed == 0 ? r : e4_dev_flush(fs);
}
