/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef DEVICE_H
#define DEVICE_H

#include <fs/vfs.h>
#include <proc/mutex.h>

// Kinds of block devices
#define DEV_FLOPPY  0
#define DEV_ATA     1       // IDE (PIO)
#define DEV_AHCI    2       // SATA
#define DEV_NVME    3
#define DEV_USB     4       // USB mass storage

// Device ids (index in the device table): ATA 0-3, floppies 4-5, AHCI 8-19, NVMe 20-31, USB 32-39
#define DEV_ID_AHCI     8
#define DEV_ID_NVME     20
#define DEV_ID_USB      32
#define MAX_DEVICES     40

/*
 * A disk, addressed in 512 byte sectors. Use the block layer (kernel/include/drivers/block.h), not
 * these functions: it caches sectors and takes the I/O lock of the device.
 *   read:  reads sector lba into iobuf and returns iobuf (NULL on error)
 *   write: writes iobuf to sector lba, returns > 0 on success
 *   read_multi / write_multi (optional): count sectors from / to buf, > 0 on success,
 *          at most max_multi sectors per call
 */
typedef struct device {
    int id;
    int type;                   // DEV_*
    char mount[16];             // name: "hda", "fda", "sda", "nvme0", "usb0" (/dev/<name>, /mnt/<name>)
    char *(*read) (struct device *dev, uint32_t lba);
    int (*write) (struct device *dev, uint32_t lba);
    int (*read_multi) (struct device *dev, uint64_t lba, uint32_t count, void *buf);
    int (*write_multi) (struct device *dev, uint64_t lba, uint32_t count, const void *buf);
    uint32_t max_multi;
    // Written sectors may be in the disk's own cache until this returns. 0 or -errno.
    // Optional: a write is on the medium when it returns
    int (*flush) (struct device *dev);
    int flush_asked;            // only block_flush does it, not every block_write
    char *iobuf;
    void *priv;                 // data of the driver
    uint64_t sectors;           // size in 512 byte sectors (0: unknown)
    uint32_t block_size;        // sector size of the hardware (512, 4096)
    char model[48];
    // One request at a time; disks that share a controller share the lock
    // (NULL: device_register uses own_lock)
    mutex_t *io_lock;
    mutex_t own_lock;
    // Its FAT filesystem is mounted (at most one, at most once)
    int mounted;
    int volumes;                // ext4 volumes of it that are mounted (kernel/fs/ext4_vfs.c)
    char fsname[16];            // "fat32", "fat16*" (* in a partition)
    uint32_t fs_id;             // volume serial number (root=UUID=XXXX-XXXX)
} device_t;

// Adds the device to the table, /dev/<name> (read only) and the disks mounted at boot
void device_register(device_t *dev);
int device_count();     // MAX_DEVICES (ids may be empty)
device_t *get_dev_by_name(char *name);
device_t *get_dev_by_id(int id);
int get_dev_id_by_name(char *name);
struct info_buf;
void disks_list(struct info_buf *b);        // MX_INFO_DISKS

#endif

