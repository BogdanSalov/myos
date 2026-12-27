#ifndef FAT_H
#define FAT_H

#include <types.h>
#include <drivers/device.h>

/*
 * FAT12 / FAT16 / FAT32 (kernel/fs/fat.c)
 */

// Mounts the first FAT volume of the disk, or the one with the serial number *serial
int fat_mount_device(const char *path, device_t *dev, const uint32_t *serial);

#endif
