#ifndef BLOCK_H
#define BLOCK_H

#include <drivers/device.h>

/*
 * Block layer: reads and writes of 512 byte sectors of a device.
 *  - one request at a time per device (dev->io_lock)
 *  - a cache of recently used sectors (all devices), written through: a write goes
 *    to the disk at once and updates the cache
 *  - requests of many sectors use the multi-sector command of the driver, and
 *    big reads bypass the cache (file data read once would only push out the
 *    directories and the FAT)
 * Return 0 on success, a negative errno on failure
 */
int block_read(device_t *dev, uint64_t lba, uint32_t count, void *buf);
int block_write(device_t *dev, uint64_t lba, uint32_t count, const void *buf);
// Forgets the cached sectors of a device (media change, unmount)
void block_invalidate(device_t *dev);
void block_init();

// Statistics (/proc/meminfo-like text in /proc/disks)
typedef struct {
    uint64_t hits, misses, reads, writes;   // reads/writes: requests to the drivers
    uint32_t entries, used;
} block_stats_t;
void block_get_stats(block_stats_t *s);

#endif
