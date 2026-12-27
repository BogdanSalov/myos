/*
 * ext4: reading and writing files
 *
 * Small writes that follow each other are gathered in memory, up to WB_MAX for a
 * file (delayed writes). They get blocks when the buffer is full, at the last
 * close, at a sync, or when somebody reads them: one allocation and one large
 * request instead of many small ones, and the file is in one piece. Room for
 * them is reserved, so a full volume is told to the program that writes and not
 * found out later. The size on the disk grows only with the data.
 *
 * Reads in order take RA_BYTES at once.
 */

#include "ext4_int.h"

#define IO_BYTES        (1024 * 1024)       // one request to the device at most
#define WB_MAX          (256 * 1024)
#define WB_DIRECT       (64 * 1024)         // larger writes aren't gathered
#define RA_BYTES        (128 * 1024)
#define RA_DIRECT       (64 * 1024)
#define BUFFERED_MAX    (8 * 1024 * 1024)   // memory for both, all files together

int e4_data_ok(ext4_inode_t *in) {
    if(!(in->d->flags & E4_EXTENTS_FL) || (in->d->flags & (E4_INLINE_DATA_FL | E4_ENCRYPT_FL)))
        return -EOPNOTSUPP;
    return 0;
}

int e4_may_change(ext4_inode_t *in) {
    if(in->fs->rdonly || in->fs->failed)
        return -EROFS;
    if(in->d->flags & (E4_IMMUTABLE_FL | E4_VERITY_FL))
        return -EPERM;
    return e4_data_ok(in);
}

/* ------------------------------------------------------------------------- */
/* Reading                                                                   */
/* ------------------------------------------------------------------------- */

// From the blocks of the file
static int64_t read_blocks(ext4_inode_t *in, void *buf, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    uint64_t size = e4_isize(in);
    int r = 0;
    if(off >= size || n == 0)
        return 0;
    if(n > size - off)
        n = size - off;
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done;
        uint32_t in_block = (uint32_t) pos & (fs->bs - 1);
        uint8_t *to = (uint8_t *) buf + done;
        e4_map_t m;
        if(pos >> fs->bs_bits > 0xFFFFFFFEULL)
            break;
        if((r = e4_ext_map(in, (uint32_t) (pos >> fs->bs_bits), &m)) < 0)
            break;
        uint64_t k = ((uint64_t) m.len << fs->bs_bits) - in_block;
        if(k > n - done)
            k = n - done;
        if(m.state != E4_MAPPED) {
            memset(to, 0, k);
        } else if(in_block || k < fs->bs) {
            if(k > fs->bs - in_block)
                k = fs->bs - in_block;
            if((r = e4_dev_read(fs, m.start, 1, fs->bounce)) < 0)
                break;
            memcpy(to, fs->bounce + in_block, k);
        } else {
            if(k > IO_BYTES)
                k = IO_BYTES;
            k &= ~(uint64_t) (fs->bs - 1);
            if((r = e4_dev_read(fs, m.start, (uint32_t) (k >> fs->bs_bits), to)) < 0)
                break;
        }
        done += k;
    }
    return done ? (int64_t) done : r;
}

// A program reads in order: takes more than it asks for (1)
static int read_ahead(ext4_inode_t *in, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    if(n >= RA_DIRECT || off != in->ra_next || off + n >= e4_isize(in))
        return 0;
    if(in->ra == NULL) {
        if(fs->buffered + RA_BYTES > BUFFERED_MAX || (in->ra = fs->env.alloc(RA_BYTES)) == NULL)
            return 0;
        fs->buffered += RA_BYTES;
    }
    in->ra_len = 0;
    in->ra_off = off & ~(uint64_t) (fs->bs - 1);
    int64_t r = read_blocks(in, in->ra, in->ra_off, RA_BYTES);
    if(r > 0)
        in->ra_len = (uint32_t) r;
    return in->ra_len > 0;
}

int64_t ext4_read(ext4_inode_t *in, void *buf, uint64_t off, uint64_t n) {
    int r = e4_data_ok(in);
    if(r < 0)
        return e4_isize(in) ? r : 0;
    if(in->wb_len && (off + n > in->wb_off || off + n < off) && (r = e4_wb_flush(in)) < 0)
        return r;
    uint64_t done = 0;
    while(done < n) {
        uint64_t pos = off + done;
        if(pos >= in->ra_off && pos - in->ra_off < in->ra_len) {
            uint64_t k = in->ra_len - (pos - in->ra_off);
            if(k > n - done)
                k = n - done;
            memcpy((uint8_t *) buf + done, in->ra + (pos - in->ra_off), k);
            done += k;
            in->ra_next = pos + k;
            continue;
        }
        if(read_ahead(in, pos, n - done))
            continue;
        int64_t k = read_blocks(in, (uint8_t *) buf + done, pos, n - done);
        if(k < 0 && done == 0)
            return k;
        if(k > 0)
            done += k;
        in->ra_next = off + done;
        break;
    }
    return done;
}

/**
 * The target of a link: up to 59 bytes in the inode itself, longer in a block
 */
int ext4_readlink(ext4_inode_t *in, char *buf, size_t size) {
    uint64_t len = e4_isize(in);
    if(!e4_is(in, E4_MODE_LNK))
        return -EINVAL;
    if(len >= size)
        return -ENAMETOOLONG;
    if(len < sizeof(in->d->block) && !(in->d->flags & E4_EXTENTS_FL)) {
        memcpy(buf, in->d->block, len);
    } else {
        int64_t r = ext4_read(in, buf, 0, len);
        if(r < 0)
            return (int) r;
        if((uint64_t) r != len)
            return -EIO;
    }
    buf[len] = 0;
    return (int) len;
}

/* ------------------------------------------------------------------------- */
/* Writing                                                                   */
/* ------------------------------------------------------------------------- */

/**
 * Writes data into the blocks from blk. in_block, n: the bytes; fresh: the
 * blocks had nothing before, the rest of them gets zeros
 */
static int write_blocks(ext4_fs_t *fs, uint64_t blk, uint32_t in_block, const uint8_t *data, uint64_t n, int fresh) {
    int r;
    while(n > 0) {
        if(in_block == 0 && n >= fs->bs) {
            uint32_t count = (uint32_t) ((n < IO_BYTES ? n : IO_BYTES) >> fs->bs_bits);
            if((r = e4_data_write(fs, blk, count, data)) < 0)
                return r;
            blk += count;
            data += (uint64_t) count << fs->bs_bits;
            n -= (uint64_t) count << fs->bs_bits;
            continue;
        }
        uint32_t k = fs->bs - in_block;
        if(k > n)
            k = (uint32_t) n;
        if(fresh)
            memset(fs->bounce, 0, fs->bs);
        else if((r = e4_dev_read(fs, blk, 1, fs->bounce)) < 0)
            return r;
        memcpy(fs->bounce + in_block, data, k);
        if((r = e4_data_write(fs, blk, 1, fs->bounce)) < 0)
            return r;
        blk++;
        data += k;
        n -= k;
        in_block = 0;
    }
    return 0;
}

/**
 * Writes the bytes that one entry of the extent tree covers, at most n.
 * How many, or < 0
 */
static int64_t write_piece(ext4_inode_t *in, const uint8_t *data, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    uint32_t lblk = (uint32_t) (off >> fs->bs_bits), in_block = (uint32_t) off & (fs->bs - 1);
    e4_map_t m;
    int r = e4_ext_map(in, lblk, &m);
    if(r < 0)
        return r;
    uint64_t need = (in_block + n + fs->bs - 1) >> fs->bs_bits;
    uint32_t count = need < m.len ? (uint32_t) need : m.len;
    uint64_t start = m.start;
    if(m.state == E4_HOLE && (r = e4_alloc_blocks(fs, m.goal, count, 1, &start, &count)) < 0)
        return r;
    uint64_t k = ((uint64_t) count << fs->bs_bits) - in_block;
    if(k > n)
        k = n;
    // The data first: until the tree says so nobody reads these blocks
    r = write_blocks(fs, start, in_block, data, k, m.state != E4_MAPPED);
    if(m.state == E4_HOLE) {
        if(r == 0)
            r = e4_ext_add(in, lblk, count, start);
        if(r == 0) {
            e4_add_blocks(in, count);
        } else {
            int f = e4_free_run(fs, start, count, 0);
            r = f < 0 ? f : r;
        }
    } else if(m.state == E4_UNWRITTEN && r == 0) {
        r = e4_ext_written(in, lblk, count);
    }
    return r < 0 ? r : (int64_t) k;
}

// Writes into the blocks of the file, new ones where it has none
static int64_t write_now(ext4_inode_t *in, const uint8_t *data, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    in->ra_len = 0;
    int r = e4_op_begin(fs, (n >> fs->bs_bits) + 2);
    if(r < 0)
        return r;
    uint64_t done = 0;
    while(done < n) {
        int64_t k = write_piece(in, data + done, off + done, n - done);
        if(k < 0) {
            r = (int) k;
            break;
        }
        done += k;
        if(off + done > e4_isize(in))
            e4_set_isize(in, off + done);
        if(done < n) {
            // A lot of pieces: what is written so far may be committed
            if((r = e4_store(in)) == 0)
                r = e4_op_split(fs);
            if(r < 0)
                break;
        }
    }
    if(done || fs->op_dirtied) {
        // (a gathered write has the time of its ext4_write, or a later ext4_utime)
        if(done && !fs->promised)
            e4_touch(in, 1);
        int s = e4_store(in);
        if(r == 0 || s < 0)
            r = s;
    }
    r = e4_op_end(fs, r);
    // A short write is a success, like everywhere
    return done && !fs->failed ? (int64_t) done : r;
}

int e4_wb_flush(ext4_inode_t *in) {
    int r = in->wb_error;
    in->wb_error = 0;
    if(in->wb_len == 0)
        return r;
    uint32_t n = in->wb_len, done = 0;
    in->wb_len = 0;
    in->fs->reserved -= in->wb_blocks;
    in->wb_blocks = 0;
    while(done < n) {
        in->fs->promised = 1;
        int64_t k = write_now(in, in->wb + done, in->wb_off + done, n - done);
        in->fs->promised = 0;
        if(k <= 0) {
            e4_log(in->fs, EXT4_LOG_ERR, "inode %u: %u bytes not written (error %d)", in->ino, n - done, (int) -k);
            return k < 0 ? (int) k : -EIO;
        }
        done += (uint32_t) k;
    }
    return r;
}

void e4_wb_drop(ext4_inode_t *in) {
    ext4_fs_t *fs = in->fs;
    fs->reserved -= in->wb_blocks;
    fs->buffered -= in->wb_cap + (in->ra ? RA_BYTES : 0);
    if(in->wb)
        fs->env.free(in->wb);
    if(in->ra)
        fs->env.free(in->ra);
    in->wb = in->ra = NULL;
    in->wb_cap = in->wb_len = in->wb_blocks = in->ra_len = 0;
}

// The buffer can have size bytes
static int wb_grow(ext4_inode_t *in, uint32_t size) {
    ext4_fs_t *fs = in->fs;
    if(size <= in->wb_cap)
        return 1;
    uint32_t cap = in->wb_cap ? in->wb_cap : 4096;
    while(cap < size)
        cap *= 2;
    if(fs->buffered - in->wb_cap + cap > BUFFERED_MAX)
        return 0;
    uint8_t *p = fs->env.alloc(cap);
    if(p == NULL)
        return 0;
    if(in->wb) {
        memcpy(p, in->wb, in->wb_len);
        fs->env.free(in->wb);
    }
    fs->buffered += cap - in->wb_cap;
    in->wb = p;
    in->wb_cap = cap;
    return 1;
}

/**
 * Gathers a small write. How many bytes were taken (0: write them now), or < 0
 */
static int64_t wb_add(ext4_inode_t *in, const uint8_t *data, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    uint32_t in_block = (uint32_t) in->wb_off & (fs->bs - 1);
    // Full at the end of a block: no block is written in two parts
    if(in->wb_len && (off < in->wb_off || off > in->wb_off + in->wb_len || off - in->wb_off >= WB_MAX - in_block)) {
        int r = e4_wb_flush(in);
        if(r < 0)
            return r;
    }
    if(in->wb_len == 0) {
        in->wb_off = off;
        in_block = (uint32_t) off & (fs->bs - 1);
    }
    uint32_t at = (uint32_t) (off - in->wb_off);
    if(n > WB_MAX - in_block - at)
        n = WB_MAX - in_block - at;
    uint32_t len = at + (uint32_t) n > in->wb_len ? at + (uint32_t) n : in->wb_len;
    uint32_t blocks = (in_block + len + fs->bs - 1) >> fs->bs_bits;
    if((blocks > in->wb_blocks && e4_room(fs, 1) < blocks - in->wb_blocks) || !wb_grow(in, len)) {
        int r = e4_wb_flush(in);
        return r < 0 ? r : 0;
    }
    memcpy(in->wb + at, data, n);
    in->wb_len = len;
    if(blocks > in->wb_blocks) {
        fs->reserved += blocks - in->wb_blocks;
        in->wb_blocks = blocks;
    }
    return (int64_t) n;
}

int64_t ext4_write(ext4_inode_t *in, const void *buf, uint64_t off, uint64_t n) {
    ext4_fs_t *fs = in->fs;
    if(!e4_is(in, E4_MODE_REG))
        return -EINVAL;
    int r = e4_may_change(in);
    if(r < 0)
        return r;
    ext4_stat_t st;
    ext4_stat(in, &st);
    if((in->d->flags & E4_APPEND_FL) && off < st.size)
        return -EPERM;
    uint64_t max = 0xFFFFFFFEULL << fs->bs_bits;
    if(off >= max)
        return -EFBIG;
    if(n > max - off)
        n = max - off;
    uint64_t done = 0;
    while(done < n) {
        const uint8_t *data = (const uint8_t *) buf + done;
        int64_t k = 0;
        if(n - done < WB_DIRECT)
            k = wb_add(in, data, off + done, n - done);
        else
            k = e4_wb_flush(in);
        if(k == 0)
            k = write_now(in, data, off + done, n - done);
        if(k < 0)
            return done ? (int64_t) done : k;
        done += k;
    }
    if(n)
        e4_touch(in, 1);
    return done;
}
