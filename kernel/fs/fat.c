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

/*
 * FAT12 / FAT16 / FAT32 driver
 *
 *  - disks without partition table (floppies) and MBR partitions
 *  - subdirectories at any depth, "." and ".." in paths
 *  - long file names (VFAT): read, and created for names that do not fit in 8.3
 *  - files of any size: reading cluster chains, writing allocates and frees clusters
 *  - mkdir, delete (files and empty directories, the clusters are released)
 *
 * The VFS walks the paths: this driver gets a directory vnode and one name.
 * The driver is not reentrant: it uses static buffers, so all FAT mounts share one
 * lock (fat_fs_type.lock), held by the VFS during every call.
 */

#include <arch/x86_64/hal.h>
#include <fs/fat.h>
#include <fs/fat_mount.h>
#include <fs/mbr.h>
#include <drivers/video.h>
#include <drivers/rtc.h>
#include <mm/kheap.h>
#include <proc/mutex.h>
#include <drivers/block.h>

#define SECTOR_SIZE 512

typedef struct fat_fs fat_fs_t;
#define DIR_ENTRIES_PER_SECTOR (SECTOR_SIZE / sizeof(directory_t))

// First byte of a directory entry
#define DIR_ENTRY_END       0x00    // no more entries after this one
#define DIR_ENTRY_DELETED   0xE5    // free entry
#define DIR_ATTR_LFN        0x0F    // long file name entry
#define LFN_LAST            0x40    // sequence number flag of the last LFN entry
#define LFN_CHARS           13      // characters in one LFN entry
#define LFN_MAX_ENTRIES     20      // 20 * 13 = 260 >= 255 characters

// Buffer size for 8.3 names: 8 + '.' + 3 + '\0'
#define NORMAL_NAME_LEN     13

// Date and time of new and changed entries: from the real time clock
#define FAT_DATE            rtc_fat_date()
#define FAT_TIME            rtc_fat_time()

/* ------------------------------------------------------------------------- */
/* Sector I/O                                                                */
/* ------------------------------------------------------------------------- */

/*
 * State of one mounted FAT filesystem (mount_t.priv). Every mount has its own
 * buffers and lock: two disks are used at the same time, and the block layer
 * serializes the requests to one device.
 */
typedef struct dir_entry dir_entry_t;
struct fat_fs {
    device_t *dev;
    fat_mount_info_t minfo;
    uint8_t sector_buf[SECTOR_SIZE];        // general purpose
    uint8_t dir_buf[SECTOR_SIZE];           // directory walking
    // One sector of the first FAT is cached. Changes are written to every copy of
    // the FAT when another sector is needed or when fat_flush() is called (at the
    // end of every operation that changes the FAT)
    uint8_t fat_cache[SECTOR_SIZE];
    uint32_t fat_cache_sector;              // index inside the FAT, 0xFFFFFFFF: none
    int fat_cache_dirty;
    int fat_io_error;
    dir_entry_t *walk_entry;                // dir_walk
    dir_entry_t *lookup_entry;              // fat_lookup
};

/**
 * Reads sectors (relative to the start of the FAT partition) into buf
 */
static int sec_read_n(fat_fs_t *fs, uint32_t lba, uint32_t count, void *buf) {
    return block_read(fs->dev, (uint64_t) fs->minfo.part_offset + lba, count, buf) == 0;
}

static int sec_read(fat_fs_t *fs, uint32_t lba, void *buf) {
    return sec_read_n(fs, lba, 1, buf);
}

/**
 * Writes buf to sectors (relative to the start of the FAT partition)
 */
static int sec_write_n(fat_fs_t *fs, uint32_t lba, uint32_t count, const void *buf) {
    return block_write(fs->dev, (uint64_t) fs->minfo.part_offset + lba, count, buf) == 0;
}

static int sec_write(fat_fs_t *fs, uint32_t lba, void *buf) {
    return sec_write_n(fs, lba, 1, buf);
}

static int fat_writable(fat_fs_t *fs) {
    return (fs->dev->write != NULL && fs->dev->iobuf != NULL) || fs->dev->write_multi != NULL;
}

static uint32_t cluster_to_sector(fat_fs_t *fs, uint32_t cluster) {
    return fs->minfo.first_data_sector + (cluster - 2) * fs->minfo.cluster_sectors;
}

/* ------------------------------------------------------------------------- */
/* File allocation table                                                     */
/* ------------------------------------------------------------------------- */

static int fat_flush(fat_fs_t *fs) {
    if(!fs->fat_cache_dirty || fs->fat_cache_sector == 0xFFFFFFFF)
        return 1;
    int ok = 1;
    for(uint32_t i = 0; i < fs->minfo.n_fats; i++) {
        uint32_t lba = fs->minfo.fat_offset + i * fs->minfo.fat_size + fs->fat_cache_sector;
        if(!sec_write(fs, lba, fs->fat_cache))
            ok = 0;
    }
    fs->fat_cache_dirty = 0;
    if(!ok)
        fs->fat_io_error = 1;
    return ok;
}

static uint8_t *fat_load(fat_fs_t *fs, uint32_t sector) {
    if(fs->fat_cache_sector == sector)
        return fs->fat_cache;
    fat_flush(fs);
    if(!sec_read(fs, fs->minfo.fat_offset + sector, fs->fat_cache)) {
        fs->fat_cache_sector = 0xFFFFFFFF;
        fs->fat_io_error = 1;
        return NULL;
    }
    fs->fat_cache_sector = sector;
    return fs->fat_cache;
}

/**
 * Writes and forgets the cached FAT sector
 */
static void fat_invalidate(fat_fs_t *fs) {
    fat_flush(fs);
    fs->fat_cache_sector = 0xFFFFFFFF;
}

static int fat_byte_get(fat_fs_t *fs, uint32_t offset, uint8_t *val) {
    uint8_t *s = fat_load(fs, offset / SECTOR_SIZE);
    if(s == NULL)
        return 0;
    *val = s[offset % SECTOR_SIZE];
    return 1;
}

static int fat_byte_set(fat_fs_t *fs, uint32_t offset, uint8_t val) {
    uint8_t *s = fat_load(fs, offset / SECTOR_SIZE);
    if(s == NULL)
        return 0;
    s[offset % SECTOR_SIZE] = val;
    fs->fat_cache_dirty = 1;
    return 1;
}

static uint32_t fat_eoc(fat_fs_t *fs) {
    switch(fs->minfo.type) {
        case FAT12: return 0xFFF;
        case FAT16: return 0xFFFF;
        default:    return 0x0FFFFFFF;
    }
}

static uint32_t fat_max_cluster(fat_fs_t *fs) {
    return fs->minfo.total_clusters + 1;
}

/**
 * Checks if a value read from the FAT ends the chain
 * (end of chain marks, bad clusters, free or out of range clusters)
 */
static int fat_is_end(fat_fs_t *fs, uint32_t value) {
    if(value < 2 || value > fat_max_cluster(fs))
        return 1;
    return 0;
}

/**
 * Reads the FAT entry of a cluster. Returns 0xFFFFFFFF on error
 */
static uint32_t fat_get(fat_fs_t *fs, uint32_t cluster) {
    uint8_t b[4];
    switch(fs->minfo.type) {
        case FAT12: {
            uint32_t off = cluster + cluster / 2;
            if(!fat_byte_get(fs, off, &b[0]) || !fat_byte_get(fs, off + 1, &b[1]))
                return 0xFFFFFFFF;
            uint16_t v = b[0] | (b[1] << 8);
            return (cluster & 1) ? (v >> 4) : (v & 0x0FFF);
        }
        case FAT16: {
            uint32_t off = cluster * 2;
            if(!fat_byte_get(fs, off, &b[0]) || !fat_byte_get(fs, off + 1, &b[1]))
                return 0xFFFFFFFF;
            return b[0] | (b[1] << 8);
        }
        default: {
            uint32_t off = cluster * 4;
            for(int i = 0; i < 4; i++)
                if(!fat_byte_get(fs, off + i, &b[i]))
                    return 0xFFFFFFFF;
            return (b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t) b[3] << 24)) & 0x0FFFFFFF;
        }
    }
}

/**
 * Writes the FAT entry of a cluster
 */
static int fat_set(fat_fs_t *fs, uint32_t cluster, uint32_t value) {
    switch(fs->minfo.type) {
        case FAT12: {
            uint32_t off = cluster + cluster / 2;
            uint8_t b0, b1;
            if(!fat_byte_get(fs, off, &b0) || !fat_byte_get(fs, off + 1, &b1))
                return 0;
            uint16_t v = b0 | (b1 << 8);
            if(cluster & 1)
                v = (v & 0x000F) | ((value & 0x0FFF) << 4);
            else
                v = (v & 0xF000) | (value & 0x0FFF);
            return fat_byte_set(fs, off, v & 0xFF) && fat_byte_set(fs, off + 1, v >> 8);
        }
        case FAT16: {
            uint32_t off = cluster * 2;
            return fat_byte_set(fs, off, value & 0xFF) && fat_byte_set(fs, off + 1, (value >> 8) & 0xFF);
        }
        default: {
            uint32_t off = cluster * 4;
            uint8_t top;
            // The 4 high bits are reserved and must be kept
            if(!fat_byte_get(fs, off + 3, &top))
                return 0;
            value = (value & 0x0FFFFFFF) | ((uint32_t) (top & 0xF0) << 24);
            for(int i = 0; i < 4; i++)
                if(!fat_byte_set(fs, off + i, (value >> (i * 8)) & 0xFF))
                    return 0;
            return 1;
        }
    }
}

/*
 * FAT32 keeps the number of free clusters and a hint for the next free cluster in
 * the FSInfo sector: they are updated in memory and written by fat_sync()
 */
static void fat_count_free(fat_fs_t *fs, int delta) {
    if(fs->minfo.type != FAT32 || fs->minfo.fsinfo_sector == 0)
        return;
    if(fs->minfo.free_count != 0xFFFFFFFF)
        fs->minfo.free_count += delta;
    fs->minfo.fsinfo_dirty = 1;
}

/**
 * Writes the cached FAT sector and the FSInfo sector: called at the end of every
 * operation that changes the disk
 */
static int fat_sync(fat_fs_t *fs) {
    int ok = fat_flush(fs);
    if(fs->minfo.fsinfo_dirty) {
        fs->minfo.fsinfo_dirty = 0;
        // Signatures "RRaA", "rrAa" and 0xAA550000
        if(sec_read(fs, fs->minfo.fsinfo_sector, fs->sector_buf) &&
           *(uint32_t *) &fs->sector_buf[0] == 0x41615252 && *(uint32_t *) &fs->sector_buf[484] == 0x61417272) {
            *(uint32_t *) &fs->sector_buf[488] = fs->minfo.free_count;
            *(uint32_t *) &fs->sector_buf[492] = fs->minfo.next_free;
            if(!sec_write(fs, fs->minfo.fsinfo_sector, fs->sector_buf))
                ok = 0;
        }
    }
    if(!ok)
        fs->fat_io_error = 1;
    return ok;
}

/**
 * Fills a cluster with zeros
 */
static int fat_zero_cluster(fat_fs_t *fs, uint32_t cluster) {
    memset(fs->sector_buf, 0, SECTOR_SIZE);
    uint32_t first = cluster_to_sector(fs, cluster);
    for(uint32_t i = 0; i < fs->minfo.cluster_sectors; i++) {
        if(!sec_write(fs, first + i, fs->sector_buf))
            return 0;
    }
    return 1;
}

/**
 * Allocates a free cluster, marks it as the end of a chain and links it after prev
 * (if prev is not 0). Returns 0 if the disk is full
 */
static uint32_t fat_alloc(fat_fs_t *fs, uint32_t prev, int zero) {
    uint32_t max = fat_max_cluster(fs);
    uint32_t start = fs->minfo.next_free;
    if(start < 2 || start > max)
        start = 2;

    uint32_t c = start;
    do {
        uint32_t v = fat_get(fs, c);
        if(v == 0xFFFFFFFF)
            return 0;
        if(v == 0) {
            if(!fat_set(fs, c, fat_eoc(fs)))
                return 0;
            fat_count_free(fs, -1);
            if(prev != 0 && !fat_set(fs, prev, c))
                return 0;
            fs->minfo.next_free = c + 1;
            if(zero && !fat_zero_cluster(fs, c))
                return 0;
            return c;
        }
        c++;
        if(c > max)
            c = 2;
    } while(c != start);
    return 0;
}

/**
 * Releases all the clusters of a chain
 */
static void fat_free_chain(fat_fs_t *fs, uint32_t cluster) {
    uint32_t max = fat_max_cluster(fs);
    uint32_t count = 0;
    // count protects against loops in a damaged FAT
    while(cluster >= 2 && cluster <= max && count++ <= max) {
        uint32_t next = fat_get(fs, cluster);
        if(next == 0xFFFFFFFF)
            return;
        if(fat_set(fs, cluster, 0))
            fat_count_free(fs, 1);
        if(cluster < fs->minfo.next_free)
            fs->minfo.next_free = cluster;
        if(fat_is_end(fs, next))
            break;
        cluster = next;
    }
}

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

/**
 * Checks that a sector looks like a FAT boot sector we can use
 */
static int fat_bs_valid(bootsector_t *bs) {
    if(!((bs->ignore[0] == 0xEB && bs->ignore[2] == 0x90) || bs->ignore[0] == 0xE9))
        return 0;
    // Avoid divisions by zero with garbage boot sectors (an MBR also starts with a jump)
    if(bs->bpb.sector_bytes != SECTOR_SIZE || bs->bpb.cluster_sectors == 0 || bs->bpb.n_fats == 0)
        return 0;
    if(bs->bpb.reserved_sectors == 0)
        return 0;
    return 1;
}

static int fat_partition_type(uint8_t type) {
    switch(type) {
        case 0x01:  // FAT12
        case 0x04:  // FAT16 < 32 MB
        case 0x06:  // FAT16
        case 0x0B:  // FAT32 CHS
        case 0x0C:  // FAT32 LBA
        case 0x0E:  // FAT16 LBA
        case 0xEF:  // EFI system partition
            return 1;
    }
    return 0;
}

// GPT partition types that may hold FAT (GUIDs as stored on the disk)
static const uint8_t gpt_basic_data[16] = {0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
                                           0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
static const uint8_t gpt_esp[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};

static uint32_t fat_volume_id(const bootsector_t *bs) {
    const uint8_t *raw = (const uint8_t *)bs;
    unsigned offset = bs->bpb.fat_sectors == 0 ? 67 : 39;
    return raw[offset] | (uint32_t)raw[offset + 1] << 8 |
           (uint32_t)raw[offset + 2] << 16 | (uint32_t)raw[offset + 3] << 24;
}

/**
 * Tries a partition: leaves its boot sector in bs and sets part_offset if it holds FAT
 */
static int try_partition(fat_fs_t *fs, uint64_t start, bootsector_t *bs, const uint32_t *uuid) {
    if(start == 0 || start > 0xFFFFFFFFULL)
        return 0;
    fs->minfo.part_offset = (uint32_t) start;
    if(sec_read(fs, 0, bs) && fat_bs_valid(bs) && (!uuid || fat_volume_id(bs) == *uuid))
        return 1;
    fs->minfo.part_offset = 0;
    return 0;
}

/**
 * GUID partition table (behind a protective MBR): basic data and EFI system
 * partitions are tried in order
 */
static int find_gpt_partition(fat_fs_t *fs, bootsector_t *bs, const uint32_t *uuid) {
    uint8_t header[SECTOR_SIZE];
    // Partition tables count in blocks of the disk (4KB on "4Kn" disks)
    uint32_t scale = (fs->dev->block_size > SECTOR_SIZE) ? fs->dev->block_size / SECTOR_SIZE : 1;
    fs->minfo.part_offset = 0;
    if(!sec_read(fs, scale, header) || memcmp(header, "EFI PART", 8) != 0)
        return 0;
    uint64_t entries = *(uint64_t *) (header + 72) * scale;
    uint32_t count = *(uint32_t *) (header + 80);
    uint32_t size = *(uint32_t *) (header + 84);
    if(size < 128 || size > SECTOR_SIZE || (SECTOR_SIZE % size) || count > 1024 || entries > 0xFFFFFFFFULL)
        return 0;
    for(uint32_t i = 0; i < count; i++) {
        uint32_t byte = i * size;
        fs->minfo.part_offset = 0;
        if(!sec_read(fs, (uint32_t) entries + byte / SECTOR_SIZE, header))
            return 0;
        uint8_t *e = header + byte % SECTOR_SIZE;
        if(memcmp(e, gpt_basic_data, 16) != 0 && memcmp(e, gpt_esp, 16) != 0)
            continue;
        if(try_partition(fs, *(uint64_t *) (e + 32) * scale, bs, uuid))
            return 1;
    }
    fs->minfo.part_offset = 0;
    return 0;
}

/**
 * MBR partition table: the FAT partitions are tried in order; a protective MBR
 * (type 0xEE) means the disk uses GPT
 */
static int find_partition(fat_fs_t *fs, bootsector_t *bs, const uint32_t *uuid) {
    uint8_t mbr[SECTOR_SIZE];
    memcpy(mbr, bs, SECTOR_SIZE);
    if(mbr[510] != 0x55 || mbr[511] != 0xAA)
        return 0;
    int gpt = 0;
    for(int i = 0; i < 4; i++) {
        uint8_t *entry = mbr + 446 + (i * 16);
        uint32_t lba = entry[8] | (entry[9] << 8) | (entry[10] << 16) | ((uint32_t) entry[11] << 24);
        uint32_t scale = (fs->dev->block_size > SECTOR_SIZE) ? fs->dev->block_size / SECTOR_SIZE : 1;
        if(entry[4] == 0xEE)
            gpt = 1;
        else if(fat_partition_type(entry[4]) && try_partition(fs, (uint64_t) lba * scale, bs, uuid))
            return 1;
    }
    return gpt && find_gpt_partition(fs, bs, uuid);
}

static void fat_read_bpb(fat_fs_t *fs, const uint32_t *uuid) {
    fat_invalidate(fs);
    memset(&fs->minfo, 0, sizeof(fs->minfo));     // cluster_sectors 0: not mounted

    // Disk without partition table (floppy, "superfloppy" disk): FAT starts at sector 0
    bootsector_t *bs = (bootsector_t *) fs->sector_buf;
    if(!sec_read(fs, 0, bs))
        return;

    if(!fat_bs_valid(bs)) {
        // Hard disk with a partition table: the first partition with a FAT filesystem
        if(!find_partition(fs, bs, uuid))
            return;
    } else if(uuid && fat_volume_id(bs) != *uuid) {
        return;
    }

    fat_mount_info_t *m = &fs->minfo;
    m->volume_id = fat_volume_id(bs);
    m->n_sectors = (bs->bpb.n_sectors == 0) ? bs->bpb.long_sectors : bs->bpb.n_sectors;
    m->fat_offset = bs->bpb.reserved_sectors;
    m->fat_size = (bs->bpb.fat_sectors == 0) ? bs->bpb_ext.fat_sectors : bs->bpb.fat_sectors;
    m->n_fats = bs->bpb.n_fats;
    m->fat_entry_size = 8;
    m->n_root_entries = bs->bpb.n_dir_entries;
    // The root directory comes after the reserved sectors and the FATs (FAT12/16 only)
    m->root_offset = bs->bpb.reserved_sectors + (m->n_fats * m->fat_size);
    m->root_size = ((bs->bpb.n_dir_entries * 32) + (SECTOR_SIZE - 1)) / SECTOR_SIZE;
    m->first_data_sector = m->root_offset + m->root_size;
    if(m->fat_size == 0 || m->n_sectors <= m->first_data_sector)
        return;
    m->data_sectors = m->n_sectors - m->first_data_sector;
    m->total_clusters = m->data_sectors / bs->bpb.cluster_sectors;

    // FAT32 has no 16 bit FAT size (like Linux, this also accepts small FAT32
    // volumes made by mkfs.fat); otherwise the number of clusters decides
    if(bs->bpb.fat_sectors == 0)
        m->type = FAT32;
    else if(m->total_clusters < 4085)
        m->type = FAT12;
    else
        m->type = FAT16;

    // Clusters that do not fit in the FAT cannot be used
    uint32_t bits = (m->type == FAT12) ? 12 : (m->type == FAT16) ? 16 : 32;
    uint32_t fat_entries = (uint32_t) (((uint64_t) m->fat_size * SECTOR_SIZE * 8) / bits);
    if(fat_entries < 2)
        return;
    if(m->total_clusters > fat_entries - 2)
        m->total_clusters = fat_entries - 2;

    if(m->type == FAT32) {
        if(bs->bpb_ext.version != 0) {
            printk(KERN_WARNING "%s: unsupported FAT32 version\n", fs->dev->mount);
            return;
        }
        m->root_cluster = bs->bpb_ext.root_cluster;
        m->fsinfo_sector = bs->bpb_ext.info_cluster;
        if(m->fsinfo_sector == 0xFFFF || m->fsinfo_sector >= bs->bpb.reserved_sectors)
            m->fsinfo_sector = 0;
        if(m->root_cluster < 2 || m->root_cluster > m->total_clusters + 1)
            return;
        m->free_count = 0xFFFFFFFF;
        m->next_free = 2;
        uint32_t spc = bs->bpb.cluster_sectors;    // bs is overwritten by the next read
        if(m->fsinfo_sector && sec_read(fs, m->fsinfo_sector, fs->sector_buf) &&
           *(uint32_t *) &fs->sector_buf[0] == 0x41615252 && *(uint32_t *) &fs->sector_buf[484] == 0x61417272) {
            m->free_count = *(uint32_t *) &fs->sector_buf[488];
            if(m->free_count > m->total_clusters)
                m->free_count = 0xFFFFFFFF;
            uint32_t hint = *(uint32_t *) &fs->sector_buf[492];
            if(hint >= 2 && hint <= m->total_clusters + 1)
                m->next_free = hint;
        } else {
            m->fsinfo_sector = 0;
        }
        m->cluster_sectors = spc;  // mounted
        return;
    } else if(m->root_size == 0) {
        return;
    }

    m->next_free = 2;
    m->cluster_sectors = bs->bpb.cluster_sectors;  // mounted
}

/* ------------------------------------------------------------------------- */
/* Names                                                                     */
/* ------------------------------------------------------------------------- */

static int lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int upper(int c) {
    return (c >= 'a' && c <= 'z') ? c - 32 : c;
}

static int name_equal(char *a, char *b) {
    while(*a && *b) {
        if(lower((uint8_t) *a) != lower((uint8_t) *b))
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

/**
 * Converts "name.ext" to the 11 characters "NAME    EXT" (str must hold NAME_LEN + 1 bytes)
 */
void to_dos_file_name(char *name, char *str) {
    if((!name) || (!str))
        return;

    memset(str, ' ', NAME_LEN);
    int i;
    int len = strlen(name);
    for(i = 0; i < len && i < 8; i++) {
        if(name[i] == '.')
            break;
        str[i] = upper(name[i]);
    }

    // Skip the rest of a name longer than 8 characters
    while(i < len && name[i] != '.')
        i++;

    if(i < len && name[i] == '.') {
        i++;
        for(int j = 0; j < 3 && i < len; j++, i++)
            str[8 + j] = upper(name[i]);
    }
    str[NAME_LEN] = 0;
}

/**
 * Converts the 11 characters "NAME    EXT" to "name.ext" (str must hold NORMAL_NAME_LEN bytes)
 * name is not null terminated
 */
void to_normal_file_name(char *name, char *str) {
    int j = 0;

    if((!name) || (!str))
        return;

    for(int i = 0; i < 8; i++) {
        if(name[i] != ' ')
            str[j++] = lower((uint8_t) name[i]);
    }
    // 0x05 in the first byte stands for 0xE5 (a valid character in some code pages)
    if(j > 0 && (uint8_t) str[0] == 0x05)
        str[0] = (char) 0xE5;
    // name[8] is the first character of the extension
    if(name[8] != ' ') {
        str[j++] = '.';
        for(int i = 8; i < NAME_LEN; i++) {
            if(name[i] != ' ')
                str[j++] = lower((uint8_t) name[i]);
        }
    }
    str[j] = 0;
}

/**
 * Characters allowed in 8.3 names (besides letters and digits)
 */
static int short_char_valid(char c) {
    if((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
        return 1;
    return strchr("!#$%&'()-@^_`{}~", c) != NULL && c != 0;
}

/**
 * Characters allowed in long names
 */
static int long_char_valid(char c) {
    if((uint8_t) c < 32 || (uint8_t) c > 126)
        return 0;
    return strchr("\"*/:<>?\\|", c) == NULL;
}

/**
 * Checks if a name can be stored as a 8.3 name without a long name
 */
static int fits_short_name(char *name) {
    int len = strlen(name);
    if(len == 0 || name[0] == '.')
        return 0;
    char *dot = strchr(name, '.');
    int base = dot ? (int) (dot - name) : len;
    int ext = dot ? len - base - 1 : 0;
    if(base < 1 || base > 8 || ext > 3 || (dot && ext == 0))
        return 0;
    if(dot && strchr(dot + 1, '.'))
        return 0;
    for(int i = 0; i < len; i++) {
        if(name + i == dot)
            continue;
        if(!short_char_valid(name[i]))
            return 0;
    }
    return 1;
}

static int name_valid(char *name) {
    int len = strlen(name);
    if(len == 0 || len > 255)
        return 0;
    if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return 0;
    for(int i = 0; i < len; i++) {
        if(!long_char_valid(name[i]))
            return 0;
    }
    // Names cannot end with a space or a dot
    if(name[len - 1] == ' ' || name[len - 1] == '.')
        return 0;
    return 1;
}

static uint8_t lfn_checksum(const uint8_t *short_name) {
    uint8_t sum = 0;
    for(int i = 0; i < NAME_LEN; i++)
        sum = ((sum & 1) << 7) + (sum >> 1) + short_name[i];
    return sum;
}

// Byte offsets of the 13 UTF-16 characters inside a LFN entry
static const uint8_t lfn_offsets[LFN_CHARS] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

/* ------------------------------------------------------------------------- */
/* Directories                                                               */
/* ------------------------------------------------------------------------- */

/*
 * A directory is identified by its first cluster; 0 is the root directory
 * (a fixed area on FAT12/16, the root_cluster chain on FAT32). ".." entries
 * that point to the root also contain 0.
 */
typedef struct {
    fat_fs_t *fs;
    int fixed;          // FAT12/16 root directory
    uint32_t cluster;   // current cluster (chains)
    uint32_t index;     // sector index inside the cluster or the fixed root
    uint32_t sector;    // current sector
} dir_iter_t;

typedef struct {
    uint32_t sector;
    uint32_t index;
} dir_pos_t;

struct dir_entry {
    directory_t entry;                      // copy of the 8.3 entry
    dir_pos_t pos;                          // where the 8.3 entry is
    dir_pos_t lfn_pos[LFN_MAX_ENTRIES];     // where the long name entries are
    int n_lfn;
    uint32_t number;                        // its place in the directory, deleted ones count
    char name[FAT_NAME_MAX];                // long name, or the 8.3 name in lowercase
};

static uint32_t dir_start_cluster(fat_fs_t *fs, uint32_t dir) {
    if(dir == 0 && fs->minfo.type == FAT32)
        return fs->minfo.root_cluster;
    return dir;
}

static int dir_iter_start(dir_iter_t *it, fat_fs_t *fs, uint32_t dir) {
    it->fs = fs;
    it->index = 0;
    it->cluster = dir_start_cluster(fs, dir);
    it->fixed = (it->cluster == 0);
    if(it->fixed) {
        it->sector = fs->minfo.root_offset;
        return fs->minfo.root_size > 0;
    }
    if(it->cluster < 2 || it->cluster > fat_max_cluster(fs))
        return 0;
    it->sector = cluster_to_sector(fs, it->cluster);
    return 1;
}

/**
 * Moves to the next sector of the directory. Returns 0 at the end
 */
static int dir_iter_next(dir_iter_t *it) {
    fat_fs_t *fs = it->fs;
    it->index++;
    if(it->fixed) {
        if(it->index >= fs->minfo.root_size)
            return 0;
        it->sector = fs->minfo.root_offset + it->index;
        return 1;
    }
    if(it->index < fs->minfo.cluster_sectors) {
        it->sector++;
        return 1;
    }
    uint32_t next = fat_get(fs, it->cluster);
    if(next == 0xFFFFFFFF || fat_is_end(fs, next))
        return 0;
    it->cluster = next;
    it->index = 0;
    it->sector = cluster_to_sector(fs, next);
    return 1;
}

/*
 * Walks a directory calling cb for every valid entry (with its long name).
 * Stops when cb returns non zero and returns that value; returns 0 at the end
 * of the directory, -1 on read errors.
 */
typedef int (*dir_cb_t)(dir_entry_t *e, void *arg);


static int dir_walk(fat_fs_t *fs, uint32_t dir, dir_cb_t cb, void *arg) {
    dir_iter_t it;
    if(!dir_iter_start(&it, fs, dir))
        return -1;

    dir_entry_t *e = fs->walk_entry;
    int lfn_count = 0;      // long name entries collected
    int lfn_expected = 0;   // next expected sequence number (0: no long name)
    uint8_t lfn_sum = 0;
    char lfn[FAT_NAME_MAX];
    uint32_t number = 0;

    do {
        if(!sec_read(fs, it.sector, fs->dir_buf))
            return -1;
        directory_t *d = (directory_t *) fs->dir_buf;
        for(uint32_t i = 0; i < DIR_ENTRIES_PER_SECTOR; i++, d++, number++) {
            uint8_t first = d->filename[0];
            if(first == DIR_ENTRY_END)
                return 0;
            if(first == DIR_ENTRY_DELETED) {
                lfn_count = lfn_expected = 0;
                continue;
            }
            if(d->attrs == DIR_ATTR_LFN) {
                uint8_t *raw = (uint8_t *) d;
                int seq = raw[0] & 0x1F;
                if(raw[0] & LFN_LAST) {
                    // First physical entry: holds the end of the name
                    if(seq == 0 || seq > LFN_MAX_ENTRIES) {
                        lfn_count = lfn_expected = 0;
                        continue;
                    }
                    lfn_count = 0;
                    lfn_sum = raw[13];
                    memset(lfn, 0, sizeof(lfn));
                } else if(lfn_expected == 0 || seq != lfn_expected || raw[13] != lfn_sum) {
                    lfn_count = lfn_expected = 0;
                    continue;
                }
                for(int k = 0; k < LFN_CHARS; k++) {
                    uint16_t ch = raw[lfn_offsets[k]] | (raw[lfn_offsets[k] + 1] << 8);
                    int pos = (seq - 1) * LFN_CHARS + k;
                    if(ch == 0 || ch == 0xFFFF || pos >= FAT_NAME_MAX - 1)
                        break;
                    lfn[pos] = (ch < 128) ? (char) ch : '?';
                }
                e->lfn_pos[lfn_count].sector = it.sector;
                e->lfn_pos[lfn_count].index = i;
                lfn_count++;
                lfn_expected = seq - 1;
                continue;
            }
            if(d->attrs & DIR_VOL_LABEL) {
                lfn_count = lfn_expected = 0;
                continue;
            }

            // A 8.3 entry: the long name belongs to it if all the parts were found
            // (all the parts found, in order, with the checksum of this entry)
            int has_lfn = (lfn_count > 0 && lfn_expected == 0 && lfn_sum == lfn_checksum(d->filename));
            memcpy(&e->entry, d, sizeof(directory_t));
            e->pos.sector = it.sector;
            e->pos.index = i;
            e->number = number;
            if(has_lfn && lfn[0]) {
                strcpy(e->name, lfn);
                e->n_lfn = lfn_count;
            } else {
                to_normal_file_name((char *) d->filename, e->name);
                e->n_lfn = 0;
            }
            lfn_count = 0;
            lfn_expected = 0;

            // Callbacks must not use fs->dir_buf
            int ret = cb(e, arg);
            if(ret)
                return ret;
        }
    } while(dir_iter_next(&it));
    return 0;
}

static uint32_t entry_cluster(fat_fs_t *fs, directory_t *d) {
    uint32_t c = d->first_cluster;
    if(fs->minfo.type == FAT32)
        c |= (uint32_t) d->first_cluster_high_bytes << 16;
    return c;
}

static void entry_set_cluster(fat_fs_t *fs, directory_t *d, uint32_t c) {
    d->first_cluster = c & 0xFFFF;
    d->first_cluster_high_bytes = (fs->minfo.type == FAT32) ? (c >> 16) : 0;
}

/* Lookup by name */
typedef struct {
    char *name;
    dir_entry_t *out;
} find_arg_t;

static int find_cb(dir_entry_t *e, void *arg) {
    find_arg_t *a = (find_arg_t *) arg;
    char short_name[NORMAL_NAME_LEN];
    to_normal_file_name((char *) e->entry.filename, short_name);
    // Match the long name or the 8.3 alias, ignoring case
    if(name_equal(e->name, a->name) || name_equal(short_name, a->name)) {
        memcpy(a->out, e, sizeof(dir_entry_t));
        return 1;
    }
    return 0;
}

static int dir_find(fat_fs_t *fs, uint32_t dir, char *name, dir_entry_t *out) {
    find_arg_t a = {name, out};
    return dir_walk(fs, dir, &find_cb, &a) == 1;
}

/* Lookup by 8.3 name (to generate unique aliases) */
static int short_find_cb(dir_entry_t *e, void *arg) {
    return strncmp((char *) e->entry.filename, (char *) arg, NAME_LEN) == 0;
}

static int short_name_exists(fat_fs_t *fs, uint32_t dir, uint8_t *short_name) {
    return dir_walk(fs, dir, &short_find_cb, short_name) != 0;
}

/* Empty directory check */
static int not_dot_cb(dir_entry_t *e, void *arg) {
    (void) arg;
    if(e->entry.filename[0] == '.' && (e->entry.filename[1] == ' ' || e->entry.filename[1] == '.'))
        return 0;
    return 1;
}

static int dir_is_empty(fat_fs_t *fs, uint32_t dir) {
    return dir_walk(fs, dir, &not_dot_cb, NULL) == 0;
}

/**
 * Finds count consecutive free entries in a directory, extending it with a new
 * cluster if needed (not possible for the FAT12/16 root directory)
 */
static int dir_alloc_entries(fat_fs_t *fs, uint32_t dir, int count, dir_pos_t *pos) {
    dir_iter_t it;
    if(!dir_iter_start(&it, fs, dir))
        return 0;
    int run = 0;
    while(1) {
        if(!sec_read(fs, it.sector, fs->dir_buf))
            return 0;
        directory_t *d = (directory_t *) fs->dir_buf;
        for(uint32_t i = 0; i < DIR_ENTRIES_PER_SECTOR; i++, d++) {
            if(d->filename[0] == DIR_ENTRY_END || d->filename[0] == DIR_ENTRY_DELETED) {
                pos[run].sector = it.sector;
                pos[run].index = i;
                if(++run == count)
                    return 1;
            } else {
                run = 0;
            }
        }
        if(!dir_iter_next(&it)) {
            if(it.fixed)
                return 0;   // the root directory is full
            // The cluster is zeroed: its entries are all free
            uint32_t c = fat_alloc(fs, it.cluster, 1);
            if(c == 0)
                return 0;
            if(!dir_iter_next(&it))
                return 0;
        }
    }
}

/**
 * Reads a sector, changes one directory entry and writes it back
 */
static int dir_entry_update(fat_fs_t *fs, dir_pos_t pos, void *entry) {
    if(!sec_read(fs, pos.sector, fs->sector_buf))
        return 0;
    memcpy(fs->sector_buf + pos.index * sizeof(directory_t), entry, sizeof(directory_t));
    return sec_write(fs, pos.sector, fs->sector_buf);
}

static int dir_entry_mark_deleted(fat_fs_t *fs, dir_pos_t pos) {
    if(!sec_read(fs, pos.sector, fs->sector_buf))
        return 0;
    fs->sector_buf[pos.index * sizeof(directory_t)] = DIR_ENTRY_DELETED;
    return sec_write(fs, pos.sector, fs->sector_buf);
}

/**
 * Makes the 8.3 alias of a long name: "Long File Name.text" -> "LONGFI~1TEX"
 */
static int make_alias(fat_fs_t *fs, uint32_t dir, char *name, uint8_t *out) {
    char base[9];
    char ext[4];
    int nb = 0, ne = 0;
    char *dot = NULL;
    for(char *p = name; *p; p++)
        if(*p == '.')
            dot = p;
    if(dot == name)
        dot = NULL;     // ".hidden": no extension

    for(char *p = name; *p && p != dot && nb < 8; p++) {
        char c = upper(*p);
        if(c == ' ' || c == '.')
            continue;
        base[nb++] = short_char_valid(c) ? c : '_';
    }
    if(dot) {
        for(char *p = dot + 1; *p && ne < 3; p++) {
            char c = upper(*p);
            if(c == ' ' || c == '.')
                continue;
            ext[ne++] = short_char_valid(c) ? c : '_';
        }
    }
    if(nb == 0)
        base[nb++] = '_';

    for(int n = 1; n < 1000000; n++) {
        char num[8];
        int nl = 0;
        for(int v = n; v > 0; v /= 10)
            num[nl++] = '0' + (v % 10);
        int keep = 8 - 1 - nl;
        if(keep > nb)
            keep = nb;
        memset(out, ' ', NAME_LEN);
        memcpy(out, base, keep);
        out[keep] = '~';
        for(int i = 0; i < nl; i++)
            out[keep + 1 + i] = num[nl - 1 - i];
        memcpy(out + 8, ext, ne);
        if(!short_name_exists(fs, dir, out))
            return 1;
    }
    return 0;
}

/**
 * Creates a directory entry (with long name entries if needed)
 * Returns the position of the 8.3 entry in pos_out
 */
static int dir_add_entry(fat_fs_t *fs, uint32_t dir, char *name, uint8_t attrs,
                         uint32_t cluster, dir_pos_t *pos_out) {
    directory_t d;
    memset(&d, 0, sizeof(d));
    int n_lfn = 0;

    if(fits_short_name(name)) {
        // The 8.3 entry has no case and reads as lower case: a name with capital
        // letters gets a long one too. No "~1" then: the two are the same name for
        // the path rules of a subject (kernel/proc/subject.c), which ignore the case
        to_dos_file_name((char *) name, (char *) d.filename);
        for(char *c = name; *c; c++)
            if(lower((uint8_t) *c) != (uint8_t) *c)
                n_lfn = (strlen(name) + LFN_CHARS - 1) / LFN_CHARS;
    } else {
        if(!make_alias(fs, dir, name, d.filename))
            return 0;
        n_lfn = (strlen(name) + LFN_CHARS - 1) / LFN_CHARS;
    }
    d.attrs = attrs;
    d.time_created = FAT_TIME;
    d.date_created = FAT_DATE;
    d.date_last_accessed = FAT_DATE;
    d.last_mod_time = FAT_TIME;
    d.last_mod_date = FAT_DATE;
    entry_set_cluster(fs, &d, cluster);
    d.file_size = 0;

    dir_pos_t pos[LFN_MAX_ENTRIES + 1];
    if(!dir_alloc_entries(fs, dir, n_lfn + 1, pos))
        return 0;

    // Long name entries are stored in reverse order before the 8.3 entry
    uint8_t sum = lfn_checksum(d.filename);
    int len = strlen(name);
    for(int k = 0; k < n_lfn; k++) {
        int seq = n_lfn - k;
        uint8_t raw[32];
        memset(raw, 0, sizeof(raw));
        raw[0] = seq | ((k == 0) ? LFN_LAST : 0);
        raw[11] = DIR_ATTR_LFN;
        raw[13] = sum;
        for(int c = 0; c < LFN_CHARS; c++) {
            int p = (seq - 1) * LFN_CHARS + c;
            uint16_t ch;
            if(p < len)
                ch = (uint8_t) name[p];
            else if(p == len)
                ch = 0;
            else
                ch = 0xFFFF;
            raw[lfn_offsets[c]] = ch & 0xFF;
            raw[lfn_offsets[c] + 1] = ch >> 8;
        }
        if(!dir_entry_update(fs, pos[k], raw))
            return 0;
    }
    if(!dir_entry_update(fs, pos[n_lfn], &d))
        return 0;
    *pos_out = pos[n_lfn];
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Vnodes                                                                    */
/* ------------------------------------------------------------------------- */

/*
 * Data of a FAT vnode. The VFS keeps the size and the date in the vnode.
 * Inode numbers: 1 for the root, otherwise 2 + the position of the 8.3 entry
 * (unique while the file exists).
 */
typedef struct {
    fat_fs_t *fs;
    uint32_t cluster;       // first cluster (0: empty file; for directories 0 = root)
    dir_pos_t pos;          // 8.3 entry (not for the root)
    int is_root;
    // Reads: cluster number rd_cluster is the rd_index-th cluster of the chain
    uint32_t rd_index;
    uint32_t rd_cluster;
} fat_node_t;

static const vnode_ops_t fat_vnode_ops;
static const file_ops_t fat_file_ops;


static uint64_t entry_ino(dir_pos_t pos) {
    return 2 + (uint64_t) pos.sector * DIR_ENTRIES_PER_SECTOR + pos.index;
}

/**
 * Vnode of a directory entry (the live one if it exists)
 */
static int node_from_entry(mount_t *m, fat_fs_t *fs, dir_entry_t *e, vnode_t **out) {
    uint64_t ino = entry_ino(e->pos);
    vnode_t *vn = vnode_find(m, ino);
    if(vn) {
        *out = vn;
        return VFS_OK;
    }
    fat_node_t *n = kmalloc(sizeof(fat_node_t));
    if(n == NULL)
        return VFS_ENOMEM;
    memset(n, 0, sizeof(fat_node_t));
    n->fs = fs;
    n->cluster = entry_cluster(fs, &e->entry);
    n->pos = e->pos;
    int type = (e->entry.attrs & DIR_SUBDIR) ? FS_DIR : FS_FILE;
    if(type == FS_DIR && fs->minfo.type == FAT32 && n->cluster == fs->minfo.root_cluster)
        n->cluster = 0;
    vn = vnode_new(m, ino, type, &fat_vnode_ops, &fat_file_ops, n);
    if(vn == NULL) {
        kfree(n);
        return VFS_ENOMEM;
    }
    vn->size = (type == FS_FILE) ? e->entry.file_size : 0;
    vn->date = e->entry.last_mod_date;
    vn->time = e->entry.last_mod_time;
    *out = vn;
    return VFS_OK;
}

static void fat_release(vnode_t *vn) {
    kfree(vn->priv);
}


static int fat_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    fat_node_t *d = (fat_node_t *) dir->priv;
    fat_fs_t *fs = d->fs;
    if(strlen(name) >= FAT_NAME_MAX)
        return VFS_ENOENT;
    char comp[FAT_NAME_MAX];
    strcpy(comp, name);
    if(!dir_find(d->fs, d->cluster, comp, fs->lookup_entry))
        return VFS_ENOENT;
    // "." and ".." never come from the VFS (paths are normalized)
    if(fs->lookup_entry->entry.filename[0] == '.')
        return VFS_ENOENT;
    return node_from_entry(dir->mnt, d->fs, fs->lookup_entry, out);
}

/* readdir */
typedef struct {
    uint64_t pos;
    vfs_dirent_t *out;
} readdir_arg_t;

static int readdir_cb(dir_entry_t *e, void *arg) {
    readdir_arg_t *a = (readdir_arg_t *) arg;
    if(e->entry.filename[0] == '.' || (e->entry.attrs & DIR_HIDDEN))
        return 0;
    if(e->number < a->pos)
        return 0;
    a->out->next = (uint64_t) e->number + 1;
    strncpy(a->out->name, e->name, sizeof(a->out->name) - 1);
    a->out->name[sizeof(a->out->name) - 1] = 0;
    a->out->is_dir = (e->entry.attrs & DIR_SUBDIR) ? 1 : 0;
    a->out->size = a->out->is_dir ? 0 : e->entry.file_size;
    a->out->date = e->entry.last_mod_date;
    a->out->time = e->entry.last_mod_time;
    a->out->ino = entry_ino(e->pos);
    return 1;
}

/**
 * The first entry at or after place pos of a directory ("." and ".." are skipped).
 * Deleted entries leave their places empty, so the others keep theirs
 */
static int fat_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    fat_node_t *d = (fat_node_t *) dir->priv;
    memset(out, 0, sizeof(*out));
    readdir_arg_t a = {pos, out};
    int r = dir_walk(d->fs, d->cluster, &readdir_cb, &a);
    return (r < 0) ? VFS_EIO : (r == 1);
}

/**
 * Creates an empty file or directory
 */
static int fat_create(vnode_t *dir, const char *cname, int type, uint32_t mode, vnode_t **out) {
    (void) mode;
    fat_node_t *d = (fat_node_t *) dir->priv;
    fat_fs_t *fs = d->fs;
    uint32_t parent = d->cluster;
    int directory = (type == FS_DIR);
    char name[FAT_NAME_MAX];

    if(strlen(cname) >= FAT_NAME_MAX)
        return VFS_EINVAL;
    strcpy(name, cname);
    if(dir_find(fs, parent, name, fs->lookup_entry))
        return VFS_EEXIST;
    if(!fat_writable(fs))
        return VFS_EROFS;
    if(!name_valid(name))
        return VFS_EINVAL;

    fs->fat_io_error = 0;
    uint32_t cluster = 0;
    if(directory) {
        cluster = fat_alloc(fs, 0, 1);
        if(cluster == 0) {
            fat_sync(fs);
            return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
        }
    }

    dir_pos_t pos;
    if(!dir_add_entry(fs, parent, name, directory ? DIR_SUBDIR : DIR_ARCHIVE, cluster, &pos)) {
        if(cluster)
            fat_free_chain(fs, cluster);
        fat_sync(fs);
        return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
    }

    if(directory) {
        // "." and ".." entries
        directory_t dd[2];
        memset(dd, 0, sizeof(dd));
        memset(dd[0].filename, ' ', NAME_LEN);
        memset(dd[1].filename, ' ', NAME_LEN);
        dd[0].filename[0] = '.';
        dd[1].filename[0] = '.';
        dd[1].filename[1] = '.';
        for(int i = 0; i < 2; i++) {
            dd[i].attrs = DIR_SUBDIR;
            dd[i].time_created = FAT_TIME;
            dd[i].date_created = FAT_DATE;
            dd[i].date_last_accessed = FAT_DATE;
            dd[i].last_mod_time = FAT_TIME;
            dd[i].last_mod_date = FAT_DATE;
        }
        entry_set_cluster(fs, &dd[0], cluster);
        entry_set_cluster(fs, &dd[1], parent);     // 0 for the root, also on FAT32
        memset(fs->sector_buf, 0, SECTOR_SIZE);
        memcpy(fs->sector_buf, dd, sizeof(dd));
        if(!sec_write(fs, cluster_to_sector(fs, cluster), fs->sector_buf))
            fs->fat_io_error = 1;
    }
    fat_sync(fs);
    if(fs->fat_io_error)
        return VFS_EIO;
    return fat_lookup(dir, name, out);
}

/**
 * Deletes a file or an empty directory and releases its clusters
 */
static int fat_unlink(vnode_t *dir, const char *cname, vnode_t *vn) {
    fat_node_t *d = (fat_node_t *) dir->priv;
    fat_fs_t *fs = d->fs;
    char name[FAT_NAME_MAX];
    dir_entry_t *e = fs->lookup_entry;
    (void) vn;

    if(strlen(cname) >= FAT_NAME_MAX)
        return VFS_ENOENT;
    strcpy(name, cname);
    if(!dir_find(fs, d->cluster, name, e))
        return VFS_ENOENT;
    if(e->entry.filename[0] == '.')
        return VFS_EINVAL;     // "." or ".."
    if(!fat_writable(fs))
        return VFS_EROFS;

    uint32_t cluster = entry_cluster(fs, &e->entry);
    if((e->entry.attrs & DIR_SUBDIR) && !dir_is_empty(fs, cluster))
        return VFS_ENOTEMPTY;

    fs->fat_io_error = 0;
    int ok = dir_entry_mark_deleted(fs, e->pos);
    for(int i = 0; i < e->n_lfn; i++)
        ok &= dir_entry_mark_deleted(fs, e->lfn_pos[i]);
    if(ok && cluster >= 2)
        fat_free_chain(fs, cluster);
    fat_sync(fs);
    return (ok && !fs->fat_io_error) ? VFS_OK : VFS_EIO;
}

/**
 * rename: a new entry with the data of the old one in ndir, then the old entry
 * is deleted (target first, if the name exists: the VFS checked its type).
 * Open files can't be renamed: their vnode keeps the place of the entry, which
 * is also the inode number
 */
static int fat_rename(vnode_t *dir, const char *cname, vnode_t *vn, vnode_t *ndir,
                      const char *cnname, vnode_t *target) {
    fat_node_t *d = (fat_node_t *) dir->priv;
    fat_node_t *nd = (fat_node_t *) ndir->priv;
    fat_fs_t *fs = d->fs;
    char name[FAT_NAME_MAX], nname[FAT_NAME_MAX];
    if(strlen(cname) >= FAT_NAME_MAX)
        return VFS_ENOENT;
    if(strlen(cnname) >= FAT_NAME_MAX)
        return VFS_ENAMETOOLONG;
    strcpy(name, cname);
    strcpy(nname, cnname);
    if(!fat_writable(fs))
        return VFS_EROFS;
    if(!name_valid(nname))
        return VFS_EINVAL;
    if(vn->refs > 1)
        return VFS_EBUSY;
    dir_entry_t *old = kmalloc(sizeof(dir_entry_t));
    if(old == NULL)
        return VFS_ENOMEM;
    int r = VFS_OK;
    if(!dir_find(fs, d->cluster, name, old))
        r = VFS_ENOENT;
    else if(old->entry.filename[0] == '.')
        r = VFS_EINVAL;
    if(r == VFS_OK && target)
        r = fat_unlink(ndir, nname, target);
    if(r < 0) {
        kfree(old);
        return r;
    }

    fs->fat_io_error = 0;
    uint32_t cluster = entry_cluster(fs, &old->entry);
    dir_pos_t pos;
    if(!dir_add_entry(fs, nd->cluster, nname, old->entry.attrs, cluster, &pos)) {
        fat_sync(fs);
        kfree(old);
        return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
    }
    // The new 8.3 entry keeps its name (the long name entries have its checksum),
    // the rest comes from the old one: size, dates, attributes
    int ok = sec_read(fs, pos.sector, fs->sector_buf);
    if(ok) {
        directory_t e = old->entry;
        directory_t *cur = (directory_t *) fs->sector_buf + pos.index;
        memcpy(e.filename, cur->filename, sizeof(e.filename));
        memcpy(e.extension, cur->extension, sizeof(e.extension));
        ok = dir_entry_update(fs, pos, &e);
    }
    if(ok) {
        ok = dir_entry_mark_deleted(fs, old->pos);
        for(int i = 0; i < old->n_lfn; i++)
            ok &= dir_entry_mark_deleted(fs, old->lfn_pos[i]);
    }
    // A directory that moved: its ".." points to the new parent (0 for the root)
    if(ok && (old->entry.attrs & DIR_SUBDIR) && cluster >= 2 && nd->cluster != d->cluster) {
        uint32_t sector = cluster_to_sector(fs, cluster);
        ok = sec_read(fs, sector, fs->sector_buf);
        directory_t *dd = (directory_t *) fs->sector_buf;
        if(ok && dd[1].filename[0] == '.' && dd[1].filename[1] == '.') {
            entry_set_cluster(fs, &dd[1], nd->cluster);
            ok = sec_write(fs, sector, fs->sector_buf);
        }
    }
    kfree(old);
    fat_sync(fs);
    return (ok && !fs->fat_io_error) ? VFS_OK : VFS_EIO;
}

/* ------------------------------------------------------------------------- */
/* File data                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * Cluster number index of the chain of n (0 if the chain is shorter).
 * Remembers the last one: reading a file from the start to the end follows
 * the chain once
 */
static uint32_t node_cluster(fat_node_t *n, uint32_t index) {
    fat_fs_t *fs = n->fs;
    uint32_t c = n->cluster;
    uint32_t i = 0;
    if(n->rd_cluster >= 2 && n->rd_index <= index) {
        c = n->rd_cluster;
        i = n->rd_index;
    }
    while(i < index) {
        if(c < 2 || c > fat_max_cluster(fs))
            return 0;
        uint32_t next = fat_get(fs, c);
        if(next == 0xFFFFFFFF || fat_is_end(fs, next))
            return 0;
        c = next;
        i++;
    }
    if(c < 2 || c > fat_max_cluster(fs))
        return 0;
    n->rd_index = index;
    n->rd_cluster = c;
    return c;
}

static int64_t fat_read(vfile_t *f, void *buf, uint64_t off, uint64_t len) {
    vnode_t *vn = f->vn;
    fat_node_t *n = (fat_node_t *) vn->priv;
    fat_fs_t *fs = n->fs;
    if(off >= vn->size)
        return 0;
    if(len > vn->size - off)
        len = vn->size - off;

    uint32_t cluster_bytes = fs->minfo.cluster_sectors * SECTOR_SIZE;
    uint64_t done = 0;
    while(done < len) {
        uint64_t pos = off + done;
        uint32_t c = node_cluster(n, pos / cluster_bytes);
        if(c == 0)
            break;      // the chain is shorter than the size
        uint32_t in_cluster = pos % cluster_bytes;
        uint32_t lba = cluster_to_sector(fs, c) + in_cluster / SECTOR_SIZE;
        uint32_t in_sector = in_cluster % SECTOR_SIZE;
        uint32_t count = SECTOR_SIZE - in_sector;
        if(count > len - done)
            count = len - done;
        if(in_sector == 0 && count == SECTOR_SIZE) {
            // Whole sectors: one request for the rest of the cluster and the next
            // clusters that follow it on the disk
            uint32_t want = (uint32_t) ((len - done) / SECTOR_SIZE);
            uint32_t run = fs->minfo.cluster_sectors - in_cluster / SECTOR_SIZE;
            if(run > want)
                run = want;
            uint32_t index = pos / cluster_bytes, prev = c;
            while(run < want && run < 256) {
                uint32_t next = node_cluster(n, index + 1);
                if(next != prev + 1)
                    break;
                index++;
                prev = next;
                run += (want - run < fs->minfo.cluster_sectors) ? want - run : fs->minfo.cluster_sectors;
            }
            if(!sec_read_n(fs, lba, run, (uint8_t *) buf + done))
                return done ? (int64_t) done : VFS_EIO;
            count = run * SECTOR_SIZE;
        } else {
            if(!sec_read(fs, lba, fs->sector_buf))
                return done ? (int64_t) done : VFS_EIO;
            memcpy((uint8_t *) buf + done, fs->sector_buf + in_sector, count);
        }
        done += count;
    }
    return done;
}

/**
 * Writes n bytes of data at offset pos (pos <= size of the file).
 * truncate: the file ends after the data (its other clusters are released),
 * otherwise the size becomes max(size, pos + n).
 * Returns the number of bytes written (less than n if the disk is full).
 */
static uint32_t write_at(vnode_t *vn, const char *data, uint32_t n, uint32_t pos, int truncate) {
    // Whole sectors that follow each other on the disk, not written yet: one request
    // for all of them, since each one also waits for the disk's own cache
    struct { uint32_t lba, count, end; const char *data; } run = {0, 0, 0, NULL};
    fat_node_t *f = (fat_node_t *) vn->priv;
    fat_fs_t *fs = f->fs;

    fs->fat_io_error = 0;
    uint32_t old_len = vn->size;
    if(pos > old_len)
        pos = old_len;     // no holes
    uint32_t end = pos + n;
    if(end < pos)
        return 0;          // overflow
    uint32_t cluster_bytes = fs->minfo.cluster_sectors * SECTOR_SIZE;
    uint32_t max = fat_max_cluster(fs);

    // Clusters needed for the end of the data
    uint32_t needed = (end + cluster_bytes - 1) / cluster_bytes;
    uint32_t cluster = f->cluster;
    uint32_t prev = 0;
    uint32_t written = 0;
    int full = 0;

    // Not through the whole chain for every piece of a long file
    uint32_t k = 0;
    if(!truncate && pos > 0) {
        uint32_t c = node_cluster(f, (pos - 1) / cluster_bytes);
        if(c != 0) {
            k = (pos - 1) / cluster_bytes;
            cluster = c;
        }
    }
    uint32_t last = 0;      // index of the cluster prev
    for(; k < needed; k++) {
        if(cluster < 2 || cluster > max) {
            cluster = fat_alloc(fs, prev, 0);
            if(cluster == 0) {
                printk(KERN_WARNING "write: disk full\n");
                full = 1;
                break;
            }
            if(prev == 0)
                f->cluster = cluster;
        }

        // Write the part of [pos, end) that falls inside this cluster
        uint32_t cl_start = k * cluster_bytes;
        uint32_t cl_end = cl_start + cluster_bytes;
        if(cl_end > pos && cl_start < end) {
            uint32_t first_sector = cluster_to_sector(fs, cluster);
            for(uint32_t s = 0; s < fs->minfo.cluster_sectors; s++) {
                uint32_t s_start = cl_start + s * SECTOR_SIZE;
                uint32_t s_end = s_start + SECTOR_SIZE;
                if(s_end <= pos || s_start >= end)
                    continue;
                uint32_t from = (pos > s_start) ? pos : s_start;
                uint32_t to = (end < s_end) ? end : s_end;
                uint32_t lba = first_sector + s;
                int whole = to - from == SECTOR_SIZE;
                if(run.count && (!whole || run.lba + run.count != lba)) {
                    if(!sec_write_n(fs, run.lba, run.count, run.data)) {
                        fs->fat_io_error = 1;
                        break;
                    }
                    written = run.end - pos;
                    run.count = 0;
                }
                if(whole) {
                    if(run.count++ == 0) {
                        run.lba = lba;
                        run.data = data + (from - pos);
                    }
                    run.end = to;
                    continue;
                }
                // Keep the old data around the written part
                if(s_start < old_len) {
                    if(!sec_read(fs, lba, fs->sector_buf)) {
                        fs->fat_io_error = 1;
                        break;
                    }
                } else {
                    memset(fs->sector_buf, 0, SECTOR_SIZE);
                }
                memcpy(fs->sector_buf + (from - s_start), data + (from - pos), to - from);
                if(!sec_write(fs, lba, fs->sector_buf)) {
                    fs->fat_io_error = 1;
                    break;
                }
                written = to - pos;
            }
            if(fs->fat_io_error)
                break;
        }

        prev = cluster;
        last = k;
        uint32_t next = (k + 1 < needed) ? fat_get(fs, cluster) : 0;
        if(next == 0xFFFFFFFF)
            break;
        cluster = (k + 1 < needed && !fat_is_end(fs, next)) ? next : 0;
    }

    if(run.count && !fs->fat_io_error) {
        if(sec_write_n(fs, run.lba, run.count, run.data))
            written = run.end - pos;
        else
            fs->fat_io_error = 1;
    }

    uint32_t new_len = pos + written;
    if(!truncate && new_len < old_len)
        new_len = old_len;
    if(truncate && !full && !fs->fat_io_error) {
        uint32_t keep = (new_len + cluster_bytes - 1) / cluster_bytes;
        if(keep == 0) {
            // Empty file: release everything
            if(f->cluster >= 2)
                fat_free_chain(fs, f->cluster);
            f->cluster = 0;
        } else if(prev != 0) {
            // Release the clusters after the last one used
            uint32_t next = fat_get(fs, prev);
            if(next != 0xFFFFFFFF && !fat_is_end(fs, next)) {
                fat_set(fs, prev, fat_eoc(fs));
                fat_free_chain(fs, next);
            }
        }
    }
    fat_sync(fs);

    // Update the directory entry
    vn->size = new_len;
    if(sec_read(fs, f->pos.sector, fs->sector_buf)) {
        directory_t *d = (directory_t *) (fs->sector_buf + f->pos.index * sizeof(directory_t));
        d->file_size = new_len;
        entry_set_cluster(fs, d, f->cluster);
        d->last_mod_date = FAT_DATE;
        d->last_mod_time = FAT_TIME;
        d->date_last_accessed = d->last_mod_date;
        d->attrs |= DIR_ARCHIVE;
        vn->date = d->last_mod_date;
        vn->time = d->last_mod_time;
        if(!sec_write(fs, f->pos.sector, fs->sector_buf))
            fs->fat_io_error = 1;
    } else {
        fs->fat_io_error = 1;
    }

    if(fs->fat_io_error)
        printk(KERN_WARNING "write: disk I/O error\n");

    // The next write or read most likely goes on here. A chain that was cut is walked anew
    f->rd_index = truncate ? 0 : last;
    f->rd_cluster = truncate ? 0 : prev;
    return written;
}

static int64_t fat_write(vfile_t *file, const void *buf, uint64_t off, uint64_t n) {
    vnode_t *vn = file->vn;
    fat_node_t *f = (fat_node_t *) vn->priv;
    if(!fat_writable(f->fs))
        return VFS_EROFS;
    if(off > vn->size)
        return VFS_EINVAL;      // the VFS fills gaps first (FS_NO_HOLES)
    if(n > 0xFFFFFFFFULL - off)
        return -EFBIG;          // 4 GB - 1 at most
    if(n == 0)
        return 0;
    uint32_t w = write_at(vn, (const char *) buf, n, off, 0);
    if(w == 0)
        return f->fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
    return w;
}

static int fat_truncate(vnode_t *vn, uint64_t size) {
    fat_node_t *f = (fat_node_t *) vn->priv;
    if(vn->type != FS_FILE)
        return VFS_EISDIR;
    if(!fat_writable(f->fs))
        return VFS_EROFS;
    if(size > vn->size)
        return VFS_EINVAL;      // no holes
    write_at(vn, "", 0, size, 1);
    return f->fs->fat_io_error ? VFS_EIO : VFS_OK;
}

static int fat_utime(vnode_t *vn, int64_t sec, uint32_t nsec) {
    (void) nsec;
    fat_node_t *f = (fat_node_t *) vn->priv;
    fat_fs_t *fs = f->fs;
    if(!fat_writable(fs))
        return VFS_EROFS;
    if(f->is_root)
        return VFS_OK;          // has no entry that could keep it
    if(!sec_read(fs, f->pos.sector, fs->sector_buf))
        return VFS_EIO;
    directory_t *d = (directory_t *) (fs->sector_buf + f->pos.index * sizeof(directory_t));
    unix_to_fat(sec, &vn->date, &vn->time);
    d->last_mod_date = vn->date;
    d->last_mod_time = vn->time;
    return sec_write(fs, f->pos.sector, fs->sector_buf) ? VFS_OK : VFS_EIO;
}

static const vnode_ops_t fat_vnode_ops = {
    .lookup = fat_lookup,
    .readdir = fat_readdir,
    .create = fat_create,
    .unlink = fat_unlink,
    .rename = fat_rename,
    .truncate = fat_truncate,
    .utime = fat_utime,
    .release = fat_release,
};

static const file_ops_t fat_file_ops = {
    .read = fat_read,
    .write = fat_write,
};

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    device_t *device;
    const uint32_t *uuid;
} fat_mount_source_t;

static int fat_fs_mount(mount_t *m, void *source) {
    const fat_mount_source_t *selection = source;
    device_t *dev = selection ? selection->device : NULL;
    if(dev == NULL)
        return VFS_EINVAL;
    if(dev->mounted)
        return VFS_EBUSY;      // one mount per device: two would not see each other's changes
    fat_fs_t *fs = kmalloc(sizeof(fat_fs_t));
    if(fs == NULL)
        return VFS_ENOMEM;
    memset(fs, 0, sizeof(fat_fs_t));
    fs->dev = dev;
    fs->fat_cache_sector = 0xFFFFFFFF;
    fs->walk_entry = kmalloc(sizeof(dir_entry_t));
    fs->lookup_entry = kmalloc(sizeof(dir_entry_t));
    fat_node_t *n = kmalloc(sizeof(fat_node_t));
    if(fs->walk_entry == NULL || fs->lookup_entry == NULL || n == NULL)
        goto nomem;
    fat_read_bpb(fs, selection->uuid);
    if(fs->minfo.cluster_sectors == 0) {
        kfree(n);
        kfree(fs->walk_entry);
        kfree(fs->lookup_entry);
        kfree(fs);
        return VFS_EINVAL;     // no FAT filesystem on it
    }
    memset(n, 0, sizeof(fat_node_t));
    n->fs = fs;
    n->is_root = 1;
    m->root = vnode_new(m, 1, FS_DIR, &fat_vnode_ops, &fat_file_ops, n);
    if(m->root == NULL)
        goto nomem;
    m->priv = fs;
    m->readonly = m->readonly || !fat_writable(fs);
    static const char *names[] = {"fat12", "fat16", "fat32"};
    strcpy(m->fsname, names[fs->minfo.type]);
    snprintf(dev->fsname, sizeof(dev->fsname), "%s%s", names[fs->minfo.type], fs->minfo.part_offset ? "*" : "");
    dev->fs_id = fs->minfo.volume_id;
    dev->mounted = 1;
    return VFS_OK;
nomem:
    kfree(n);
    kfree(fs->walk_entry);
    kfree(fs->lookup_entry);
    kfree(fs);
    return VFS_ENOMEM;
}

static void fat_fs_unmount(mount_t *m) {
    fat_fs_t *fs = (fat_fs_t *) m->priv;
    fat_invalidate(fs);
    fat_sync(fs);
    fs->dev->fsname[0] = 0;
    fs->dev->mounted = 0;
    block_invalidate(fs->dev);
    kfree(fs->walk_entry);
    kfree(fs->lookup_entry);
    kfree(fs);
}

static fs_type_t fat_fs_type = {
    .name = "fat",
    .mount = fat_fs_mount,
    .unmount = fat_fs_unmount,
    .flags = FS_NO_HOLES | FS_PAGE_CACHE | FS_LONG_WRITES,
};

int fat_mount_device(const char *path, device_t *dev, const uint32_t *uuid) {
    if(dev == NULL)
        return VFS_EINVAL;
    fat_mount_source_t source = { .device = dev, .uuid = uuid };
    return vfs_mount(path, &fat_fs_type, dev->mount, &source);
}
