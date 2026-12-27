/*
 * Block layer: requests to the disks and a cache of their blocks
 * (kernel/include/drivers/block.h)
 *
 * The cache is for the metadata of FAT and for partition tables: small places that are
 * read again and again. A miss reads the whole 4 KB block: the neighbours of a FAT or
 * directory sector are wanted next. The contents of files are in the page cache and ext4
 * keeps its metadata itself, they go past it.
 */

#include <arch/x86_64/clock.h>
#include <proc/spinlock.h>
#include <drivers/block.h>
#include <mm/kheap.h>
#include <proc/info.h>
#include <proc/sched.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define SECTOR          512
#define BLOCK_SECTORS   8           // of a cached block
#define BLOCK           (BLOCK_SECTORS * SECTOR)
#define CACHE_BLOCKS    512         // 2 MB
#define HASH_SIZE       1024
#define BYPASS_COUNT    32          // reads of more sectors don't go through the cache

typedef struct centry {
    int dev;                        // -1: free
    uint64_t block;                 // sector / BLOCK_SECTORS
    int next;                       // hash chain (-1: end)
    uint8_t used;                   // clock: recently used
    uint8_t *data;
} centry_t;

static centry_t *cache = NULL;
static int hash[HASH_SIZE];
static int clock_hand = 0;
static mx_disk_cache_info_t stats;
/*
 * Writes that a disk has finished. A read that began before one of them may have the old
 * bytes: it doesn't put them into the cache (a disk with several requests at a time)
 */
static uint32_t written[MAX_DEVICES];

static spinlock_t bcache_lock = SPINLOCK_INIT("block cache");

static inline int hash_of(int dev, uint64_t block) {
    return (int) ((block * 31 + (uint64_t) dev * 7919) % HASH_SIZE);
}

void block_init() {
    cache = kmalloc(sizeof(centry_t) * CACHE_BLOCKS);
    uint8_t *data = kmalloc(CACHE_BLOCKS * BLOCK);
    if(cache == NULL || data == NULL) {
        printk(KERN_WARNING "block: no memory for the block cache\n");
        kfree(cache);
        kfree(data);
        cache = NULL;
        return;
    }
    for(int i = 0; i < HASH_SIZE; i++)
        hash[i] = -1;
    for(int i = 0; i < CACHE_BLOCKS; i++)
        cache[i] = (centry_t) {.dev = -1, .next = -1, .data = data + i * BLOCK};
    stats.sectors = CACHE_BLOCKS * BLOCK_SECTORS;
}

static int cache_find(int dev, uint64_t block) {
    for(int i = hash[hash_of(dev, block)]; i >= 0; i = cache[i].next)
        if(cache[i].dev == dev && cache[i].block == block)
            return i;
    return -1;
}

static void cache_unlink(int i) {
    int *p = &hash[hash_of(cache[i].dev, cache[i].block)];
    while(*p >= 0 && *p != i)
        p = &cache[*p].next;
    if(*p == i)
        *p = cache[i].next;
    cache[i].dev = -1;
    cache[i].next = -1;
    stats.used -= BLOCK_SECTORS;
}

// Copies count sectors of a cached block, from sector at in it; 1 if it was there
static int cache_get(int dev, uint64_t block, uint32_t at, uint32_t count, void *buf) {
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    int i = cache_find(dev, block);
    if(i >= 0) {
        memcpy(buf, cache[i].data + at * SECTOR, count * SECTOR);
        cache[i].used = 1;
        stats.hits += count;
    } else {
        stats.misses += count;
    }
    spin_unlock_irqrestore(&bcache_lock, flags);
    return i >= 0;
}

static int is_cached(int dev, uint64_t block) {
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    int i = cache_find(dev, block);
    spin_unlock_irqrestore(&bcache_lock, flags);
    return i >= 0;
}

static uint32_t writes_of(int dev) {
    return __atomic_load_n(&written[dev], __ATOMIC_ACQUIRE);
}

// A whole block that was read after the write number seen
static void cache_put(int dev, uint64_t block, const void *buf, uint32_t seen) {
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    if(written[dev] == seen && cache_find(dev, block) < 0) {
        // Clock: the first entry not used since the hand passed
        while(cache[clock_hand].dev >= 0 && cache[clock_hand].used) {
            cache[clock_hand].used = 0;
            clock_hand = (clock_hand + 1) % CACHE_BLOCKS;
        }
        int i = clock_hand, h = hash_of(dev, block);
        clock_hand = (clock_hand + 1) % CACHE_BLOCKS;
        if(cache[i].dev >= 0)
            cache_unlink(i);
        cache[i].dev = dev;
        cache[i].block = block;
        cache[i].next = hash[h];
        cache[i].used = 1;
        hash[h] = i;
        memcpy(cache[i].data, buf, BLOCK);
        stats.used += BLOCK_SECTORS;
    }
    spin_unlock_irqrestore(&bcache_lock, flags);
}

// The disk has finished a write. What is cached of it changes too, or after an error
// (NULL: nobody knows what is there now) it goes
static void cache_written(int dev, uint64_t lba, uint32_t count, const uint8_t *buf) {
    if(cache == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    __atomic_fetch_add(&written[dev], 1, __ATOMIC_RELEASE);
    for(uint32_t done = 0, k; done < count && stats.used; done += k) {
        uint32_t at = (lba + done) % BLOCK_SECTORS;
        k = count - done < BLOCK_SECTORS - at ? count - done : BLOCK_SECTORS - at;
        int i = cache_find(dev, (lba + done) / BLOCK_SECTORS);
        if(i >= 0 && buf)
            memcpy(cache[i].data + at * SECTOR, buf + done * SECTOR, k * SECTOR);
        else if(i >= 0)
            cache_unlink(i);
    }
    spin_unlock_irqrestore(&bcache_lock, flags);
}

void block_invalidate(device_t *dev) {
    if(cache == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    __atomic_fetch_add(&written[dev->id], 1, __ATOMIC_RELEASE);
    for(int i = 0; i < CACHE_BLOCKS; i++)
        if(cache[i].dev == dev->id)
            cache_unlink(i);
    spin_unlock_irqrestore(&bcache_lock, flags);
}

/* ------------------------------------------------------------------------- */
/* Requests to the driver                                                    */
/* ------------------------------------------------------------------------- */

static void count_request(uint64_t *counter) {
    __atomic_fetch_add(counter, 1, __ATOMIC_RELAXED);
}

// One sector, for a disk without read_multi or write_multi
static int single(device_t *dev, uint64_t lba, uint8_t *in, const uint8_t *out) {
    if(out && (dev->write == NULL || dev->iobuf == NULL))
        return -EROFS;
    if(lba > 0xFFFFFFFFULL)
        return -EIO;
    if(out) {
        memcpy(dev->iobuf, out, SECTOR);
        return dev->write(dev, (uint32_t) lba) > 0 ? 0 : -EIO;
    }
    char *data = dev->read(dev, (uint32_t) lba);
    if(data == NULL)
        return -EIO;
    memcpy(in, data, SECTOR);
    return 0;
}

static void count_time(device_t *dev, int write, uint64_t start, uint64_t lba) {
    uint64_t now = clock_ns();
    thread_t *t = get_cur_thread();
    uint64_t f = spin_lock_irqsave(&dev->latency_lock);
    latency_add(&dev->latency[write], now - start, now, t ? t->pid : 0, lba);
    spin_unlock_irqrestore(&dev->latency_lock, f);
}

/**
 * Reads into in or writes from out (the other one is NULL)
 */
static int transfer(device_t *dev, uint64_t lba, uint32_t count, uint8_t *in, const uint8_t *out) {
    int multi = out ? dev->write_multi != NULL : dev->read_multi != NULL, r = 0;
    if(!dev->parallel)
        mutex_lock(dev->io_lock);
    while(count > 0 && r == 0) {
        uint32_t n = 1;
        uint64_t start = clock_ns();
        count_request(out ? &stats.writes : &stats.reads);
        if(multi) {
            n = dev->max_multi && count > dev->max_multi ? dev->max_multi : count;
            int ok = out ? dev->write_multi(dev, lba, n, out) : dev->read_multi(dev, lba, n, in);
            r = ok > 0 ? 0 : -EIO;
        } else {
            r = single(dev, lba, in, out);
        }
        count_time(dev, out != NULL, start, lba);
        lba += n;
        count -= n;
        if(out)
            out += n * SECTOR;
        else
            in += n * SECTOR;
    }
    if(!dev->parallel)
        mutex_unlock(dev->io_lock);
    return r;
}

/* ------------------------------------------------------------------------- */
/* Block layer                                                               */
/* ------------------------------------------------------------------------- */

static int check_range(device_t *dev, uint64_t lba, uint32_t count) {
    return dev->sectors && (lba >= dev->sectors || count > dev->sectors - lba) ? -EIO : 0;
}

int block_read_direct(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if(dev == NULL || (dev->read == NULL && dev->read_multi == NULL))
        return -ENODEV;
    int r = check_range(dev, lba, count);
    return r < 0 ? r : transfer(dev, lba, count, buf, NULL);
}

// count sectors at lba, the start or a part of a block that isn't cached. How many were
// read (whole blocks that follow and miss too go with one request), or -errno
static int read_missing(device_t *dev, uint64_t lba, uint32_t count, uint8_t *out) {
    uint64_t block = lba / BLOCK_SECTORS;
    uint32_t at = lba % BLOCK_SECTORS, seen = writes_of(dev->id);
    int r;
    if(at == 0 && count >= BLOCK_SECTORS) {
        uint32_t n = 1;
        while((n + 1) * BLOCK_SECTORS <= count && !is_cached(dev->id, block + n))
            n++;
        if((r = transfer(dev, lba, n * BLOCK_SECTORS, out, NULL)) < 0)
            return r;
        for(uint32_t i = 0; i < n; i++)
            cache_put(dev->id, block + i, out + i * BLOCK, seen);
        return (int) (n * BLOCK_SECTORS);
    }
    uint32_t k = count < BLOCK_SECTORS - at ? count : BLOCK_SECTORS - at;
    // (the end of the disk may cut the block)
    uint8_t *whole = dev->sectors >= (block + 1) * BLOCK_SECTORS ? kmalloc(BLOCK) : NULL;
    r = whole ? transfer(dev, block * BLOCK_SECTORS, BLOCK_SECTORS, whole, NULL) : -ENOMEM;
    if(r == 0) {
        memcpy(out, whole + at * SECTOR, k * SECTOR);
        cache_put(dev->id, block, whole, seen);
    } else {
        // Without memory, or a neighbour can't be read: only what was asked for
        r = transfer(dev, lba, k, out, NULL);
    }
    kfree(whole);
    return r < 0 ? r : (int) k;
}

int block_read(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if(cache == NULL || count > BYPASS_COUNT)
        return block_read_direct(dev, lba, count, buf);
    if(dev == NULL || (dev->read == NULL && dev->read_multi == NULL))
        return -ENODEV;
    int r = check_range(dev, lba, count);
    uint8_t *out = buf;
    while(count > 0 && r >= 0) {
        uint32_t at = lba % BLOCK_SECTORS, k = BLOCK_SECTORS - at;
        if(k > count)
            k = count;
        if(!cache_get(dev->id, lba / BLOCK_SECTORS, at, k, out)) {
            if((r = read_missing(dev, lba, count, out)) < 0)
                break;
            k = (uint32_t) r;
        }
        lba += k;
        count -= k;
        out += k * SECTOR;
    }
    return r < 0 ? r : 0;
}

int block_write(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    if(dev == NULL || (dev->write == NULL && dev->write_multi == NULL))
        return -EROFS;
    int r = check_range(dev, lba, count);
    if(r < 0)
        return r;
    r = transfer(dev, lba, count, NULL, buf);
    cache_written(dev->id, lba, count, r == 0 ? buf : NULL);
    return r;
}

int block_flush(device_t *dev) {
    if(dev == NULL || dev->flush == NULL)
        return 0;
    if(!dev->parallel)
        mutex_lock(dev->io_lock);
    int r = dev->flush(dev);
    if(!dev->parallel)
        mutex_unlock(dev->io_lock);
    return r;
}

void disk_cache_info(info_buf_t *b) {
    mx_disk_cache_info_t *i = info_next(b);
    if(i == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    *i = stats;
    spin_unlock_irqrestore(&bcache_lock, flags);
}
