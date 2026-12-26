/*
 * ext4: metadata blocks in memory and the running transaction
 *
 * Bitmaps, descriptors, inode tables, extent and directory blocks are read and
 * changed only in buffers here (file data goes past them). A changed buffer
 * belongs to the running transaction and stays in memory until its commit:
 *
 *   log blocks -> commit block -> the blocks in place -> the log is free again
 *
 * so after a crash the journal has either all the changes of a transaction or
 * none. Many operations share one; a commit happens when it gets big, when the
 * caller syncs, or when an operation needs the blocks it freed. The medium is
 * asked to flush its own cache only at the borders of these steps. File data is
 * written before the metadata that points to it, and blocks freed by a
 * transaction aren't given out before it commits: until then a crash brings
 * their old file back. The log never holds more than one transaction, so no
 * revoke records are needed.
 */

#include "ext4_int.h"

/* ------------------------------------------------------------------------- */
/* Blocks of the volume                                                      */
/* ------------------------------------------------------------------------- */

int e4_dev_read(ext4_fs_t *fs, uint64_t blk, uint32_t count, void *buf) {
    if(blk >= fs->blocks || count > fs->blocks - blk)
        return -EIO;
    if(fs->batch_n && blk < fs->batch_blk + fs->batch_n && fs->batch_blk < blk + count) {
        int r = e4_data_submit(fs);
        if(r < 0)
            return r;
    }
    if(fs->jmap == NULL)
        return fs->env.read(fs->env.ctx, blk * fs->spb, count * fs->spb, buf);
    // Some of them may have a newer version in the journal
    uint8_t *out = buf;
    uint32_t i = 0;
    while(i < count) {
        int r = e4_jmap_read(fs, blk + i, out + (size_t) i * fs->bs);
        if(r == 0)
            r = fs->env.read(fs->env.ctx, (blk + i) * fs->spb, fs->spb, out + (size_t) i * fs->bs);
        if(r < 0)
            return r;
        i++;
    }
    return 0;
}

int e4_dev_write(ext4_fs_t *fs, uint64_t blk, uint32_t count, const void *buf) {
    if(blk >= fs->blocks || count > fs->blocks - blk || fs->no_replay || fs->env.read_only)
        return -EIO;
    return fs->env.write(fs->env.ctx, blk * fs->spb, count * fs->spb, buf);
}

int e4_dev_flush(ext4_fs_t *fs) {
    return fs->env.flush ? fs->env.flush(fs->env.ctx) : 0;
}

int e4_data_submit(ext4_fs_t *fs) {
    uint32_t n = fs->batch_n;
    fs->batch_n = 0;
    return n ? e4_dev_write(fs, fs->batch_blk, n, fs->io) : 0;
}

int e4_data_write(ext4_fs_t *fs, uint64_t blk, uint32_t count, const void *buf) {
    int r;
    if(fs->batch_n && (blk != fs->batch_blk + fs->batch_n || count > fs->io_max - fs->batch_n) &&
       (r = e4_data_submit(fs)) < 0)
        return r;
    if(count >= fs->io_max)
        return e4_dev_write(fs, blk, count, buf);
    if(fs->batch_n == 0)
        fs->batch_blk = blk;
    memcpy(fs->io + (size_t) fs->batch_n * fs->bs, buf, (size_t) count * fs->bs);
    fs->batch_n += count;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Buffers                                                                   */
/* ------------------------------------------------------------------------- */

static void lru_del(ext4_fs_t *fs, e4_buf_t *b) {
    b->prev->next = b->next;
    b->next->prev = b->prev;
    b->prev = b->next = NULL;
    fs->nclean--;
}

static void lru_add(ext4_fs_t *fs, e4_buf_t *b) {
    b->prev = fs->lru.prev;
    b->next = &fs->lru;
    b->prev->next = b;
    fs->lru.prev = b;
    fs->nclean++;
}

// b is unused, clean and on no list
static void buf_free(ext4_fs_t *fs, e4_buf_t *b) {
    e4_buf_t **link = &fs->hash[b->blk % E4_HASH_SIZE];
    while(*link != b)
        link = &(*link)->hnext;
    *link = b->hnext;
    fs->env.free(b->data);
    fs->env.free(b);
}

static void evict(ext4_fs_t *fs, int keep) {
    while(fs->nclean > keep) {
        e4_buf_t *b = fs->lru.next;
        lru_del(fs, b);
        buf_free(fs, b);
    }
}

void e4_cache_drop(ext4_fs_t *fs) {
    evict(fs, 0);
}

static e4_buf_t *buf_find(ext4_fs_t *fs, uint64_t blk) {
    e4_buf_t *b = fs->hash[blk % E4_HASH_SIZE];
    while(b && b->blk != blk)
        b = b->hnext;
    return b;
}

// The buffer of blk, referenced; *fresh: its data isn't there yet
static e4_buf_t *buf_get(ext4_fs_t *fs, uint64_t blk, int *fresh) {
    e4_buf_t *b = buf_find(fs, blk);
    *fresh = (b == NULL);
    if(b) {
        if(b->refs++ == 0 && !b->dirty)
            lru_del(fs, b);
        return b;
    }
    evict(fs, fs->clean_max);
    for(int again = 0; again < 2; again++) {
        b = fs->env.alloc(sizeof(e4_buf_t));
        uint8_t *data = b ? fs->env.alloc(fs->bs) : NULL;
        if(data) {
            memset(b, 0, sizeof(*b));
            b->data = data;
            b->blk = blk;
            b->refs = 1;
            b->hnext = fs->hash[blk % E4_HASH_SIZE];
            fs->hash[blk % E4_HASH_SIZE] = b;
            return b;
        }
        if(b)
            fs->env.free(b);
        evict(fs, 0);           // no memory: try with what the cache gives back
    }
    return NULL;
}

int e4_bread(ext4_fs_t *fs, uint64_t blk, e4_buf_t **out) {
    int fresh;
    *out = NULL;
    e4_buf_t *b = buf_get(fs, blk, &fresh);
    if(b == NULL)
        return -ENOMEM;
    if(fresh) {
        int r = e4_dev_read(fs, blk, 1, b->data);
        if(r < 0) {
            buf_free(fs, b);
            return r;
        }
    }
    *out = b;
    return 0;
}

int e4_bzero(ext4_fs_t *fs, uint64_t blk, e4_buf_t **out) {
    int fresh;
    *out = NULL;
    if(blk >= fs->blocks)
        return -EIO;
    e4_buf_t *b = buf_get(fs, blk, &fresh);
    if(b == NULL)
        return -ENOMEM;
    memset(b->data, 0, fs->bs);
    b->verified = 1;
    *out = b;
    return 0;
}

void e4_bput(ext4_fs_t *fs, e4_buf_t *b) {
    if(b && --b->refs == 0 && !b->dirty)
        lru_add(fs, b);
}

void e4_bdirty(ext4_fs_t *fs, e4_buf_t *b) {
    fs->op_dirtied = 1;
    b->verified = 1;
    if(b->dirty)
        return;
    if(fs->ntxn == fs->txn_size) {
        e4_fail(fs, "an operation is too big for the journal");
        return;
    }
    b->dirty = 1;
    fs->txn[fs->ntxn++] = b;
}

/**
 * A metadata block was freed: its buffer isn't written and not found any more
 */
void e4_bforget(ext4_fs_t *fs, uint64_t blk) {
    e4_buf_t *b = buf_find(fs, blk);
    if(b == NULL || b->refs > 0)
        return;
    if(b->dirty) {
        for(int i = 0; i < fs->ntxn; i++) {
            if(fs->txn[i] == b) {
                fs->txn[i] = fs->txn[--fs->ntxn];
                break;
            }
        }
        b->dirty = 0;
    } else {
        lru_del(fs, b);
    }
    buf_free(fs, b);
}

/* ------------------------------------------------------------------------- */
/* Operations and the transaction                                            */
/* ------------------------------------------------------------------------- */

static int txn_full(ext4_fs_t *fs) {
    return fs->ntxn + E4_STEP_BLOCKS > fs->txn_max || fs->nfreed + 8 > E4_FREED_MAX;
}

int e4_op_begin(ext4_fs_t *fs, uint64_t need) {
    if(fs->rdonly || fs->failed)
        return -EROFS;
    int r = 0;
    if(!fs->active)
        r = e4_activate(fs);
    // The blocks it needs may be the ones just freed
    if(r == 0 && (txn_full(fs) || (fs->nfreed && (e4_room(fs, 1) < need || e4_room(fs, 0) < E4_STEP_BLOCKS))))
        r = e4_commit(fs);
    fs->op_dirtied = 0;
    return r;
}

int e4_op_end(ext4_fs_t *fs, int r) {
    if((r == -EIO || r == -ENOMEM) && fs->op_dirtied)
        e4_fail(fs, "a change was left half done (error %d)", -r);
    return r;
}

int e4_op_split(ext4_fs_t *fs) {
    if(fs->failed)
        return -EIO;
    if(!txn_full(fs))
        return 0;
    int r = e4_commit(fs);
    if(r == 0)
        fs->op_dirtied = 0;
    return r;
}

// By block number: neighbours are written with one request
static void sort_txn(ext4_fs_t *fs) {
    for(int gap = fs->ntxn / 2; gap > 0; gap /= 2) {
        for(int i = gap; i < fs->ntxn; i++) {
            e4_buf_t *b = fs->txn[i];
            int k = i;
            for(; k >= gap && fs->txn[k - gap]->blk > b->blk; k -= gap)
                fs->txn[k] = fs->txn[k - gap];
            fs->txn[k] = b;
        }
    }
}

static int write_in_place(ext4_fs_t *fs) {
    for(int i = 0; i < fs->ntxn; ) {
        uint32_t n = 0;
        uint64_t first = fs->txn[i]->blk;
        while(i < fs->ntxn && n < fs->io_max && fs->txn[i]->blk == first + n) {
            memcpy(fs->io + (size_t) n * fs->bs, fs->txn[i]->data, fs->bs);
            n++;
            i++;
        }
        int r = e4_dev_write(fs, first, n, fs->io);
        if(r < 0)
            return r;
    }
    return e4_dev_flush(fs);
}

/**
 * Commits the running transaction. After it the changes survive a crash and
 * are in place, the log is empty
 */
int e4_commit(ext4_fs_t *fs) {
    if(fs->failed)
        return -EIO;
    if(fs->sb_changed) {
        fs->sb->wtime = (uint32_t) (fs->env.now() / 1000000000ULL);
        e4_super_seal(fs);
        e4_bdirty(fs, fs->sb_buf);
        fs->sb_changed = 0;
    }
    if(fs->ntxn == 0)
        return 0;
    sort_txn(fs);
    int r = e4_data_submit(fs);
    if(r == 0)
        r = e4_journal_write(fs);
    if(r == 0)
        r = write_in_place(fs);
    if(r == 0)
        r = e4_journal_done(fs);
    if(r < 0)
        return e4_fail(fs, "can't commit a transaction (error %d)", -r);
    for(int i = 0; i < fs->ntxn; i++) {
        fs->txn[i]->dirty = 0;
        if(fs->txn[i]->refs == 0)
            lru_add(fs, fs->txn[i]);
    }
    fs->ntxn = 0;
    fs->nfreed = 0;
    fs->freed_blocks = 0;
    return 0;
}
