#ifndef BLOCK_H
#define BLOCK_H

#include <drivers/device.h>

/*
 * Block layer: reads and writes of 512 byte sectors of a device.
 *  - one request at a time per device (dev->io_lock), unless its driver takes several
 *    (dev->parallel)
 *  - block_read: through a cache of recently used blocks (all devices), for metadata.
 *    Reads of many sectors don't go through it, block_read_direct never does (data that
 *    the caller caches)
 *  - block_write goes to the disk at once and updates the cache. It is on the medium
 *    only after the next block_flush (the disk may have a cache of its own)
 *  - requests of many sectors use the multi-sector command of the driver
 * Return 0 on success, a negative errno on failure
 */
int block_read(device_t *dev, uint64_t lba, uint32_t count, void *buf);
int block_read_direct(device_t *dev, uint64_t lba, uint32_t count, void *buf);
int block_write(device_t *dev, uint64_t lba, uint32_t count, const void *buf);
int block_flush(device_t *dev);
// Forgets the cached blocks of a device (media change, unmount)
void block_invalidate(device_t *dev);
void block_init();

// MX_INFO_DISK_CACHE
struct info_buf;
void disk_cache_info(struct info_buf *b);

#endif
