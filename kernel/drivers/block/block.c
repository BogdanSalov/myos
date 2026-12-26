/*
 * Block layer: sector cache and serialized requests (kernel/include/drivers/block.h)
 */

#include <proc/spinlock.h>
#include <drivers/block.h>
#include <mm/kheap.h>
#include <proc/info.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <kmsg.h>

#define SECTOR          512
#define CACHE_ENTRIES   512         // 256 KB
#define HASH_SIZE       1024
#define BYPASS_COUNT    32          // reads of more sectors don't go through the cache

typedef struct centry {
    int dev;                        // -1: free
    uint64_t lba;
    int next;                       // hash chain (-1: end)
    uint8_t used;                   // clock: recently used
    uint8_t data[SECTOR];
} centry_t;

static centry_t *cache = NULL;
static int hash[HASH_SIZE];
static int clock_hand = 0;
static mx_disk_cache_info_t stats;

static inline int hash_of(int dev, uint64_t lba) {
    return (int) ((lba * 31 + (uint64_t) dev * 7919) % HASH_SIZE);
}

void block_init() {
    cache = kmalloc(sizeof(centry_t) * CACHE_ENTRIES);
    if(cache == NULL) {
        printk(KERN_WARNING "block: no memory for the sector cache\n");
        return;
    }
    for(int i = 0; i < HASH_SIZE; i++)
        hash[i] = -1;
    for(int i = 0; i < CACHE_ENTRIES; i++) {
        cache[i].dev = -1;
        cache[i].next = -1;
    }
    stats.sectors = CACHE_ENTRIES;
}

static int cache_find(int dev, uint64_t lba) {
    for(int i = hash[hash_of(dev, lba)]; i >= 0; i = cache[i].next)
        if(cache[i].dev == dev && cache[i].lba == lba)
            return i;
    return -1;
}

static void cache_unlink(int i) {
    int *p = &hash[hash_of(cache[i].dev, cache[i].lba)];
    while(*p >= 0 && *p != i)
        p = &cache[*p].next;
    if(*p == i)
        *p = cache[i].next;
    cache[i].dev = -1;
    cache[i].next = -1;
    stats.used--;
}

// Copies a cached sector to buf; 1 if it was there
static spinlock_t bcache_lock = SPINLOCK_INIT("block cache");

static int cache_get(int dev, uint64_t lba, void *buf) {
    if(cache == NULL)
        return 0;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    int i = cache_find(dev, lba);
    if(i >= 0) {
        memcpy(buf, cache[i].data, SECTOR);
        cache[i].used = 1;
        stats.hits++;
    }
    spin_unlock_irqrestore(&bcache_lock, flags);
    return i >= 0;
}

static void cache_put(int dev, uint64_t lba, const void *buf) {
    if(cache == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    int i = cache_find(dev, lba);
    if(i < 0) {
        // Clock: the first entry not used since the hand passed
        while(1) {
            centry_t *e = &cache[clock_hand];
            if(e->dev < 0 || !e->used)
                break;
            e->used = 0;
            clock_hand = (clock_hand + 1) % CACHE_ENTRIES;
        }
        i = clock_hand;
        clock_hand = (clock_hand + 1) % CACHE_ENTRIES;
        if(cache[i].dev >= 0)
            cache_unlink(i);
        cache[i].dev = dev;
        cache[i].lba = lba;
        int h = hash_of(dev, lba);
        cache[i].next = hash[h];
        hash[h] = i;
        stats.used++;
    }
    memcpy(cache[i].data, buf, SECTOR);
    cache[i].used = 1;
    spin_unlock_irqrestore(&bcache_lock, flags);
}

static void cache_drop(int dev, uint64_t lba) {
    if(cache == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    int i = cache_find(dev, lba);
    if(i >= 0)
        cache_unlink(i);
    spin_unlock_irqrestore(&bcache_lock, flags);
}

void block_invalidate(device_t *dev) {
    if(cache == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    for(int i = 0; i < CACHE_ENTRIES; i++)
        if(cache[i].dev == dev->id)
            cache_unlink(i);
    spin_unlock_irqrestore(&bcache_lock, flags);
}

/* ------------------------------------------------------------------------- */
/* Requests to the driver (the I/O lock is held)                             */
/* ------------------------------------------------------------------------- */

static int dev_read(device_t *dev, uint64_t lba, uint32_t count, uint8_t *buf) {
    while(count > 0) {
        if(dev->read_multi && count > 1) {
            uint32_t n = count;
            if(dev->max_multi && n > dev->max_multi)
                n = dev->max_multi;
            stats.reads++;
            if(dev->read_multi(dev, lba, n, buf) <= 0)
                return -EIO;
            lba += n;
            buf += n * SECTOR;
            count -= n;
            continue;
        }
        if(lba > 0xFFFFFFFFULL)
            return -EIO;
        stats.reads++;
        char *data = dev->read(dev, (uint32_t) lba);
        if(data == NULL)
            return -EIO;
        memcpy(buf, data, SECTOR);
        lba++;
        buf += SECTOR;
        count--;
    }
    return 0;
}

static int dev_write(device_t *dev, uint64_t lba, uint32_t count, const uint8_t *buf) {
    while(count > 0) {
        if(dev->write_multi && count > 1) {
            uint32_t n = count;
            if(dev->max_multi && n > dev->max_multi)
                n = dev->max_multi;
            stats.writes++;
            if(dev->write_multi(dev, lba, n, buf) <= 0)
                return -EIO;
            lba += n;
            buf += n * SECTOR;
            count -= n;
            continue;
        }
        if(dev->write == NULL || dev->iobuf == NULL)
            return -EROFS;
        if(lba > 0xFFFFFFFFULL)
            return -EIO;
        stats.writes++;
        memcpy(dev->iobuf, buf, SECTOR);
        if(dev->write(dev, (uint32_t) lba) <= 0)
            return -EIO;
        lba++;
        buf += SECTOR;
        count--;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Block layer                                                               */
/* ------------------------------------------------------------------------- */

int block_read(device_t *dev, uint64_t lba, uint32_t count, void *buf) {
    if(dev == NULL || dev->read == NULL)
        return -ENODEV;
    if(dev->sectors && (lba >= dev->sectors || count > dev->sectors - lba))
        return -EIO;
    uint8_t *out = (uint8_t *) buf;
    int r = 0;
    mutex_lock(dev->io_lock);
    if(count > BYPASS_COUNT) {
        // The cache may hold newer data only if a write skipped the disk: never
        stats.misses += count;
        r = dev_read(dev, lba, count, out);
    } else {
        uint32_t i = 0;
        while(i < count && r == 0) {
            if(cache_get(dev->id, lba + i, out + i * SECTOR)) {
                i++;
                continue;
            }
            // A run of sectors that are not cached: one request
            uint32_t j = i + 1;
            while(j < count && cache_find(dev->id, lba + j) < 0)
                j++;
            stats.misses += j - i;
            r = dev_read(dev, lba + i, j - i, out + i * SECTOR);
            if(r == 0)
                for(uint32_t k = i; k < j; k++)
                    cache_put(dev->id, lba + k, out + k * SECTOR);
            i = j;
        }
    }
    mutex_unlock(dev->io_lock);
    return r;
}

int block_write_cached(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    if(dev == NULL || (dev->write == NULL && dev->write_multi == NULL))
        return -EROFS;
    if(dev->sectors && (lba >= dev->sectors || count > dev->sectors - lba))
        return -EIO;
    const uint8_t *in = (const uint8_t *) buf;
    mutex_lock(dev->io_lock);
    int r = dev_write(dev, lba, count, in);
    for(uint32_t k = 0; k < count; k++) {
        if(r == 0 && count <= BYPASS_COUNT)
            cache_put(dev->id, lba + k, in + k * SECTOR);
        else
            cache_drop(dev->id, lba + k);   // large, or unknown content on the disk now
    }
    mutex_unlock(dev->io_lock);
    return r;
}

int block_flush(device_t *dev) {
    if(dev == NULL || dev->flush == NULL)
        return 0;
    mutex_lock(dev->io_lock);
    int r = dev->flush(dev);
    mutex_unlock(dev->io_lock);
    return r;
}

int block_write(device_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    int r = block_write_cached(dev, lba, count, buf);
    return r < 0 || dev->flush_asked ? r : block_flush(dev);
}

void disk_cache_info(info_buf_t *b) {
    mx_disk_cache_info_t *i = info_next(b);
    if(i == NULL)
        return;
    uint64_t flags = spin_lock_irqsave(&bcache_lock);
    *i = stats;
    spin_unlock_irqrestore(&bcache_lock, flags);
}
