#ifndef PARTITION_H
#define PARTITION_H

#include <drivers/device.h>

/*
 * A disk or one partition of it, for filesystems that are mounted by partition
 * (ext4; FAT looks for its partition itself, kernel/fs/fat.c).
 * Names: "sda" the whole disk, "sda2" its second partition, "nvme0p2" and
 * "usb0p1" where the name of the disk ends in a digit. Numbers as in Linux: 1-4 of
 * an MBR, 5 and more the logical ones, the index of the entry in a GPT
 */
typedef struct {
    device_t *dev;
    int part;                   // 0: the whole disk
    uint64_t first, sectors;    // of 512 bytes
    char name[24];
} volume_t;

// Volume number part: 1 found, 0 there is no such partition, but maybe a later
// one, -1 none from here on
int volume_get(device_t *dev, int part, volume_t *v);
int volume_by_name(const char *name, volume_t *v);  // 1 found, 0 not

#endif
