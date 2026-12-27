#ifndef FAT_DISK_H
#define FAT_DISK_H

#include <types.h>

/*
 * FAT as it is on the disk (Microsoft's FAT specification), little endian
 */

// The first sector of a volume
typedef struct fat_boot {
    uint8_t jump[3];
    uint8_t oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sectors;      // before the first FAT, this sector included
    uint8_t fats;
    uint16_t root_entries;          // FAT32: 0, the root directory is a cluster chain
    uint16_t sectors16;             // 0: see sectors32
    uint8_t media;
    uint16_t fat_sectors16;         // size of one FAT; 0: FAT32, see fat_sectors32
    uint16_t sectors_per_track;
    uint16_t heads;
    uint32_t hidden_sectors;
    uint32_t sectors32;
    // FAT32 only (FAT12/16 have the volume serial number here)
    uint32_t fat_sectors32;
    uint16_t flags;
    uint16_t version;
    uint32_t root_cluster;
    uint16_t fsinfo_sector;
    uint16_t backup_sector;
    uint8_t rest[460];
} __attribute__((__packed__)) fat_boot_t;

_Static_assert(sizeof(fat_boot_t) == 512, "a FAT boot sector is one sector");

#define FAT_ATTR_READ_ONLY  0x01
#define FAT_ATTR_HIDDEN     0x02
#define FAT_ATTR_SYSTEM     0x04
#define FAT_ATTR_VOLUME     0x08    // the volume label, not a file
#define FAT_ATTR_DIR        0x10
#define FAT_ATTR_ARCHIVE    0x20
#define FAT_ATTR_LONG_NAME  0x0F    // all of the first four: a piece of a long name

#define FAT_SHORT_LEN       11      // 8 characters and the extension, padded with spaces

// An entry of a directory
typedef struct fat_dirent {
    uint8_t name[FAT_SHORT_LEN];
    uint8_t attr;
    uint8_t name_case;
    uint8_t created_10ms;
    uint16_t created_time;
    uint16_t created_date;
    uint16_t accessed_date;
    uint16_t cluster_high;          // FAT32
    uint16_t modified_time;
    uint16_t modified_date;
    uint16_t cluster_low;
    uint32_t size;                  // bytes, 0 for directories
} __attribute__((__packed__)) fat_dirent_t;

_Static_assert(sizeof(fat_dirent_t) == 32, "a FAT directory entry has 32 bytes");

#endif
