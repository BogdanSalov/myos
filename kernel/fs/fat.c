/*
 * FAT12 / FAT16 / FAT32 driver
 *
 *  - the whole disk (USB sticks without a partition table), MBR and GPT partitions
 *  - subdirectories at any depth, "." and ".." in paths
 *  - long file names (VFAT): read, and created for names that do not fit in 8.3
 *  - files of any size: reading cluster chains, writing allocates and frees clusters
 *  - mkdir, delete (files and empty directories, the clusters are released)
 *
 * What a write to an open file changes besides its data (the FAT sector in memory, the
 * size in the directory entry) goes to the disk when the file is closed, at a sync and at
 * the latest with the next tick of the "sync" thread: with every write it cost four more
 * requests. Everything else (new names, deleting) is written at once. The disk is asked to
 * empty its own cache only by a sync.
 *
 * The VFS walks the paths: this driver gets a directory vnode and one name.
 * The driver is not reentrant: it uses static buffers, so all FAT mounts share one
 * lock (fat_fs_type.lock), held by the VFS during every call.
 */

#include <fs/fat.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include "fat_disk.h"
#include <drivers/video.h>
#include <drivers/rtc.h>
#include <mm/kheap.h>
#include <proc/mutex.h>
#include <drivers/block.h>

#define SECTOR_SIZE 512

typedef struct fat_fs fat_fs_t;
#define DIR_ENTRIES_PER_SECTOR (SECTOR_SIZE / sizeof(fat_dirent_t))

enum { FAT12, FAT16, FAT32 };

#define FAT_NAME_MAX        264     // long file names: up to 255 characters

// First byte of a directory entry
#define DIR_ENTRY_END       0x00    // no more entries after this one
#define DIR_ENTRY_DELETED   0xE5    // free entry
#define LFN_LAST            0x40    // sequence number flag of the last LFN entry
#define LFN_CHARS           13      // characters in one LFN entry
#define LFN_MAX_ENTRIES     20      // 20 * 13 = 260 >= 255 characters

// Buffer size for 8.3 names: 8 + '.' + 3 + '\0'
#define SHORT_TEXT_LEN     13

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

// Where things are, in sectors from the start of the volume
typedef struct fat_geometry {
    int type;                   // FAT12, FAT16, FAT32
    uint32_t part_offset;       // of the volume on the disk (0: no partition table)
    uint32_t volume_id;         // its serial number
    uint32_t fat_offset;        // the first FAT
    uint32_t fat_size;          // sectors of one FAT
    uint32_t n_fats;
    uint32_t root_offset;       // FAT12/16: the root directory
    uint32_t root_size;
    uint32_t root_cluster;      // FAT32: its first cluster
    uint32_t first_data_sector;
    uint32_t cluster_sectors;   // 0: not mounted
    uint32_t total_clusters;    // the valid ones are 2 .. total_clusters + 1
    uint32_t next_free;         // where to start looking for a free cluster
    uint32_t fsinfo_sector;     // FAT32 (0: none)
    uint32_t free_count;        // free clusters, from the FSInfo (0xFFFFFFFF: unknown)
    uint32_t fsinfo_dirty;      // the FSInfo must be written
} fat_geometry_t;

struct fat_fs {
    device_t *dev;
    fat_geometry_t geo;
    uint8_t sector_buf[SECTOR_SIZE];        // general purpose
    uint8_t dir_buf[SECTOR_SIZE];           // directory walking
    // One sector of the first FAT is cached. Changes are written to every copy of
    // the FAT when another sector is needed or when fat_flush() is called (at the
    // end of every operation that changes the FAT)
    uint8_t fat_cache[SECTOR_SIZE];
    uint32_t fat_cache_sector;              // index inside the FAT, 0xFFFFFFFF: none
    int fat_cache_dirty;
    int fat_io_error;
    int needs_flush;                        // written since the last block_flush
    struct fat_node *dirty;                 // files whose directory entry is old (next_dirty)
    dir_entry_t *walk_entry;                // dir_walk
    dir_entry_t *lookup_entry;              // fat_lookup
};

/**
 * Reads sectors (relative to the start of the FAT partition) into buf
 */
static int sec_read_n(fat_fs_t *fs, uint32_t lba, uint32_t count, void *buf) {
    return block_read(fs->dev, (uint64_t) fs->geo.part_offset + lba, count, buf) == 0;
}

// The contents of files: the page cache keeps them
static int data_read(fat_fs_t *fs, uint32_t lba, uint32_t count, void *buf) {
    return block_read_direct(fs->dev, (uint64_t) fs->geo.part_offset + lba, count, buf) == 0;
}

static int sec_read(fat_fs_t *fs, uint32_t lba, void *buf) {
    return sec_read_n(fs, lba, 1, buf);
}

/**
 * Writes buf to sectors (relative to the start of the FAT partition)
 */
static int sec_write_n(fat_fs_t *fs, uint32_t lba, uint32_t count, const void *buf) {
    fs->needs_flush = 1;
    return block_write(fs->dev, (uint64_t) fs->geo.part_offset + lba, count, buf) == 0;
}

static int sec_write(fat_fs_t *fs, uint32_t lba, void *buf) {
    return sec_write_n(fs, lba, 1, buf);
}

static int fat_writable(fat_fs_t *fs) {
    return (fs->dev->write != NULL && fs->dev->iobuf != NULL) || fs->dev->write_multi != NULL;
}

static uint32_t cluster_to_sector(fat_fs_t *fs, uint32_t cluster) {
    return fs->geo.first_data_sector + (cluster - 2) * fs->geo.cluster_sectors;
}

/* ------------------------------------------------------------------------- */
/* File allocation table                                                     */
/* ------------------------------------------------------------------------- */

static int fat_flush(fat_fs_t *fs) {
    if(!fs->fat_cache_dirty || fs->fat_cache_sector == 0xFFFFFFFF)
        return 1;
    int ok = 1;
    for(uint32_t i = 0; i < fs->geo.n_fats; i++) {
        uint32_t lba = fs->geo.fat_offset + i * fs->geo.fat_size + fs->fat_cache_sector;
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
    if(!sec_read(fs, fs->geo.fat_offset + sector, fs->fat_cache)) {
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
    switch(fs->geo.type) {
        case FAT12: return 0xFFF;
        case FAT16: return 0xFFFF;
        default:    return 0x0FFFFFFF;
    }
}

static uint32_t fat_max_cluster(fat_fs_t *fs) {
    return fs->geo.total_clusters + 1;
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
    uint8_t b[2];
    switch(fs->geo.type) {
        case FAT12: {
            uint32_t off = cluster + cluster / 2;
            if(!fat_byte_get(fs, off, &b[0]) || !fat_byte_get(fs, off + 1, &b[1]))
                return 0xFFFFFFFF;
            uint16_t v = b[0] | (b[1] << 8);
            return (cluster & 1) ? (v >> 4) : (v & 0x0FFF);
        }
        // (these never cross the end of a sector)
        case FAT16: {
            uint8_t *s = fat_load(fs, cluster / (SECTOR_SIZE / 2));
            return s ? ((uint16_t *) s)[cluster % (SECTOR_SIZE / 2)] : 0xFFFFFFFF;
        }
        default: {
            uint8_t *s = fat_load(fs, cluster / (SECTOR_SIZE / 4));
            return s ? ((uint32_t *) s)[cluster % (SECTOR_SIZE / 4)] & 0x0FFFFFFF : 0xFFFFFFFF;
        }
    }
}

/**
 * Writes the FAT entry of a cluster
 */
static int fat_set(fat_fs_t *fs, uint32_t cluster, uint32_t value) {
    switch(fs->geo.type) {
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
 * the FSInfo sector: they are updated in memory and written by a sync of the mount
 * (after a crash they are a little wrong, which the format allows)
 */
static void fat_count_free(fat_fs_t *fs, int delta) {
    if(fs->geo.type != FAT32 || fs->geo.fsinfo_sector == 0)
        return;
    if(fs->geo.free_count != 0xFFFFFFFF)
        fs->geo.free_count += delta;
    fs->geo.fsinfo_dirty = 1;
}

static int fsinfo_write(fat_fs_t *fs) {
    int ok = 1;
    if(fs->geo.fsinfo_dirty) {
        fs->geo.fsinfo_dirty = 0;
        // Signatures "RRaA", "rrAa" and 0xAA550000
        if(sec_read(fs, fs->geo.fsinfo_sector, fs->sector_buf) &&
           *(uint32_t *) &fs->sector_buf[0] == 0x41615252 && *(uint32_t *) &fs->sector_buf[484] == 0x61417272) {
            *(uint32_t *) &fs->sector_buf[488] = fs->geo.free_count;
            *(uint32_t *) &fs->sector_buf[492] = fs->geo.next_free;
            if(!sec_write(fs, fs->geo.fsinfo_sector, fs->sector_buf))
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
    static const uint8_t zeros[8 * SECTOR_SIZE];
    uint32_t first = cluster_to_sector(fs, cluster), count = fs->geo.cluster_sectors;
    for(uint32_t i = 0; i < count; i += 8) {
        if(!sec_write_n(fs, first + i, count - i < 8 ? count - i : 8, zeros))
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
    uint32_t start = fs->geo.next_free;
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
            fs->geo.next_free = c + 1;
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
        if(cluster < fs->geo.next_free)
            fs->geo.next_free = cluster;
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
static int fat_bs_valid(fat_boot_t *bs) {
    if(!((bs->jump[0] == 0xEB && bs->jump[2] == 0x90) || bs->jump[0] == 0xE9))
        return 0;
    // An MBR also starts with a jump: the numbers must make sense
    uint8_t spc = bs->sectors_per_cluster;
    if(bs->bytes_per_sector != SECTOR_SIZE || spc == 0 || (spc & (spc - 1)) || bs->fats == 0)
        return 0;
    if(bs->reserved_sectors == 0)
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

static uint32_t fat_volume_id(const fat_boot_t *bs) {
    const uint8_t *raw = (const uint8_t *)bs;
    unsigned offset = bs->fat_sectors16 == 0 ? 67 : 39;
    return raw[offset] | (uint32_t)raw[offset + 1] << 8 |
           (uint32_t)raw[offset + 2] << 16 | (uint32_t)raw[offset + 3] << 24;
}

/**
 * Tries a partition: leaves its boot sector in bs and sets part_offset if it holds FAT
 */
static int try_partition(fat_fs_t *fs, uint64_t start, fat_boot_t *bs, const uint32_t *uuid) {
    if(start == 0 || start > 0xFFFFFFFFULL)
        return 0;
    fs->geo.part_offset = (uint32_t) start;
    if(sec_read(fs, 0, bs) && fat_bs_valid(bs) && (!uuid || fat_volume_id(bs) == *uuid))
        return 1;
    fs->geo.part_offset = 0;
    return 0;
}

/**
 * GUID partition table (behind a protective MBR): basic data and EFI system
 * partitions are tried in order
 */
static int find_gpt_partition(fat_fs_t *fs, fat_boot_t *bs, const uint32_t *uuid) {
    uint8_t header[SECTOR_SIZE];
    // Partition tables count in blocks of the disk (4KB on "4Kn" disks)
    uint32_t scale = (fs->dev->block_size > SECTOR_SIZE) ? fs->dev->block_size / SECTOR_SIZE : 1;
    fs->geo.part_offset = 0;
    if(!sec_read(fs, scale, header) || memcmp(header, "EFI PART", 8) != 0)
        return 0;
    uint64_t entries = *(uint64_t *) (header + 72) * scale;
    uint32_t count = *(uint32_t *) (header + 80);
    uint32_t size = *(uint32_t *) (header + 84);
    if(size < 128 || size > SECTOR_SIZE || (SECTOR_SIZE % size) || count > 1024 || entries > 0xFFFFFFFFULL)
        return 0;
    for(uint32_t i = 0; i < count; i++) {
        uint32_t byte = i * size;
        fs->geo.part_offset = 0;
        if(!sec_read(fs, (uint32_t) entries + byte / SECTOR_SIZE, header))
            return 0;
        uint8_t *e = header + byte % SECTOR_SIZE;
        if(memcmp(e, gpt_basic_data, 16) != 0 && memcmp(e, gpt_esp, 16) != 0)
            continue;
        if(try_partition(fs, *(uint64_t *) (e + 32) * scale, bs, uuid))
            return 1;
    }
    fs->geo.part_offset = 0;
    return 0;
}

/**
 * MBR partition table: the FAT partitions are tried in order; a protective MBR
 * (type 0xEE) means the disk uses GPT
 */
static int find_partition(fat_fs_t *fs, fat_boot_t *bs, const uint32_t *uuid) {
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
    memset(&fs->geo, 0, sizeof(fs->geo));     // cluster_sectors 0: not mounted

    // Without a partition table the volume starts at sector 0
    fat_boot_t *bs = (fat_boot_t *) fs->sector_buf;
    if(!sec_read(fs, 0, bs))
        return;
    if(!fat_bs_valid(bs)) {
        if(!find_partition(fs, bs, uuid))
            return;
    } else if(uuid && fat_volume_id(bs) != *uuid) {
        return;
    }

    fat_geometry_t *m = &fs->geo;
    m->volume_id = fat_volume_id(bs);
    m->n_fats = bs->fats;
    m->fat_offset = bs->reserved_sectors;
    m->fat_size = bs->fat_sectors16 ? bs->fat_sectors16 : bs->fat_sectors32;
    // Reserved sectors, the FATs, the root directory (FAT12/16), the data. The sizes
    // come from the disk: their sum may not fit in 32 bits
    uint32_t sectors = bs->sectors16 ? bs->sectors16 : bs->sectors32;
    uint32_t root_size = (bs->root_entries * sizeof(fat_dirent_t) + SECTOR_SIZE - 1) / SECTOR_SIZE;
    uint64_t root = m->fat_offset + (uint64_t) m->n_fats * m->fat_size;
    if(m->fat_size == 0 || root + root_size >= sectors)
        return;
    m->root_offset = (uint32_t) root;
    m->root_size = root_size;
    m->first_data_sector = m->root_offset + root_size;
    m->total_clusters = (sectors - m->first_data_sector) / bs->sectors_per_cluster;

    // FAT32 has no 16 bit FAT size (like Linux, this also accepts small FAT32
    // volumes made by mkfs.fat); otherwise the number of clusters decides
    if(bs->fat_sectors16 == 0)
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
        if(bs->version != 0) {
            printk(KERN_WARNING "%s: unsupported FAT32 version\n", fs->dev->mount);
            return;
        }
        m->root_cluster = bs->root_cluster;
        m->fsinfo_sector = bs->fsinfo_sector;
        if(m->fsinfo_sector == 0xFFFF || m->fsinfo_sector >= bs->reserved_sectors)
            m->fsinfo_sector = 0;
        if(m->root_cluster < 2 || m->root_cluster > m->total_clusters + 1)
            return;
        m->free_count = 0xFFFFFFFF;
        m->next_free = 2;
        uint32_t spc = bs->sectors_per_cluster;    // bs is overwritten by the next read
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
    m->cluster_sectors = bs->sectors_per_cluster;  // mounted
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
 * "name.ext" as it is in a directory entry: "NAME    EXT". What doesn't fit is cut
 */
static void short_name_pack(const char *name, uint8_t *out) {
    memset(out, ' ', FAT_SHORT_LEN);
    const char *dot = strchr(name, '.');
    int base = dot ? (int) (dot - name) : (int) strlen(name);
    for(int i = 0; i < base && i < 8; i++)
        out[i] = upper(name[i]);
    for(int i = 0; dot && i < 3 && dot[1 + i]; i++)
        out[8 + i] = upper(dot[1 + i]);
}

/**
 * The name of a directory entry as "name.ext" (at most SHORT_TEXT_LEN bytes)
 */
static void short_name_text(const uint8_t *raw, char *out) {
    for(int i = 0; i < FAT_SHORT_LEN; i++) {
        if(raw[i] == ' ')
            continue;
        if(i >= 8 && raw[8] == ' ')
            break;          // no extension
        if(i == 8)
            *out++ = '.';
        // 0x05 in the first byte stands for 0xE5, which marks deleted entries there
        *out++ = i == 0 && raw[0] == 0x05 ? (char) 0xE5 : lower(raw[i]);
    }
    *out = 0;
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
    for(int i = 0; i < FAT_SHORT_LEN; i++)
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
    fat_dirent_t entry;                      // copy of the 8.3 entry
    dir_pos_t pos;                          // where the 8.3 entry is
    dir_pos_t lfn_pos[LFN_MAX_ENTRIES];     // where the long name entries are
    int n_lfn;
    uint32_t number;                        // its place in the directory, deleted ones count
    char name[FAT_NAME_MAX];                // long name, or the 8.3 name in lowercase
};

static uint32_t dir_start_cluster(fat_fs_t *fs, uint32_t dir) {
    if(dir == 0 && fs->geo.type == FAT32)
        return fs->geo.root_cluster;
    return dir;
}

static int dir_iter_start(dir_iter_t *it, fat_fs_t *fs, uint32_t dir) {
    it->fs = fs;
    it->index = 0;
    it->cluster = dir_start_cluster(fs, dir);
    it->fixed = (it->cluster == 0);
    if(it->fixed) {
        it->sector = fs->geo.root_offset;
        return fs->geo.root_size > 0;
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
        if(it->index >= fs->geo.root_size)
            return 0;
        it->sector = fs->geo.root_offset + it->index;
        return 1;
    }
    if(it->index < fs->geo.cluster_sectors) {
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


// From a sector of the directory on, whose first entry has that number
static int dir_walk_from(dir_iter_t it, uint32_t number, dir_cb_t cb, void *arg) {
    fat_fs_t *fs = it.fs;
    dir_entry_t *e = fs->walk_entry;
    int lfn_count = 0;      // long name entries collected
    int lfn_expected = 0;   // next expected sequence number (0: no long name)
    uint8_t lfn_sum = 0;
    char lfn[FAT_NAME_MAX];

    do {
        if(!sec_read(fs, it.sector, fs->dir_buf))
            return -1;
        fat_dirent_t *d = (fat_dirent_t *) fs->dir_buf;
        for(uint32_t i = 0; i < DIR_ENTRIES_PER_SECTOR; i++, d++, number++) {
            uint8_t first = d->name[0];
            if(first == DIR_ENTRY_END)
                return 0;
            if(first == DIR_ENTRY_DELETED) {
                lfn_count = lfn_expected = 0;
                continue;
            }
            if(d->attr == FAT_ATTR_LONG_NAME) {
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
            if(d->attr & FAT_ATTR_VOLUME) {
                lfn_count = lfn_expected = 0;
                continue;
            }

            // A 8.3 entry: the long name belongs to it if all the parts were found
            // (all the parts found, in order, with the checksum of this entry)
            int has_lfn = (lfn_count > 0 && lfn_expected == 0 && lfn_sum == lfn_checksum(d->name));
            memcpy(&e->entry, d, sizeof(fat_dirent_t));
            e->pos.sector = it.sector;
            e->pos.index = i;
            e->number = number;
            if(has_lfn && lfn[0]) {
                strcpy(e->name, lfn);
                e->n_lfn = lfn_count;
            } else {
                short_name_text(d->name, e->name);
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

static int dir_walk(fat_fs_t *fs, uint32_t dir, dir_cb_t cb, void *arg) {
    dir_iter_t it;
    return dir_iter_start(&it, fs, dir) ? dir_walk_from(it, 0, cb, arg) : -1;
}

static uint32_t entry_cluster(fat_fs_t *fs, fat_dirent_t *d) {
    uint32_t c = d->cluster_low;
    if(fs->geo.type == FAT32)
        c |= (uint32_t) d->cluster_high << 16;
    return c;
}

static void entry_set_cluster(fat_fs_t *fs, fat_dirent_t *d, uint32_t c) {
    d->cluster_low = c & 0xFFFF;
    d->cluster_high = (fs->geo.type == FAT32) ? (c >> 16) : 0;
}

/* Lookup by name */
typedef struct {
    char *name;
    dir_entry_t *out;
} find_arg_t;

static int find_cb(dir_entry_t *e, void *arg) {
    find_arg_t *a = (find_arg_t *) arg;
    char short_name[SHORT_TEXT_LEN];
    short_name_text(e->entry.name, short_name);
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
    return strncmp((char *) e->entry.name, (char *) arg, FAT_SHORT_LEN) == 0;
}

static int short_name_exists(fat_fs_t *fs, uint32_t dir, uint8_t *short_name) {
    return dir_walk(fs, dir, &short_find_cb, short_name) != 0;
}

/* Empty directory check */
static int not_dot_cb(dir_entry_t *e, void *arg) {
    (void) arg;
    if(e->entry.name[0] == '.' && (e->entry.name[1] == ' ' || e->entry.name[1] == '.'))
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
        fat_dirent_t *d = (fat_dirent_t *) fs->dir_buf;
        for(uint32_t i = 0; i < DIR_ENTRIES_PER_SECTOR; i++, d++) {
            if(d->name[0] == DIR_ENTRY_END || d->name[0] == DIR_ENTRY_DELETED) {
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
 * Writes n directory entries at pos (raw NULL: marks them deleted). Those that follow each
 * other in one sector, like a name and its long name, go with one request
 */
static int dir_entries_update(fat_fs_t *fs, const dir_pos_t *pos, int n, uint8_t (*raw)[32]) {
    for(int i = 0; i < n; i++) {
        if((i == 0 || pos[i].sector != pos[i - 1].sector) && !sec_read(fs, pos[i].sector, fs->sector_buf))
            return 0;
        uint8_t *e = fs->sector_buf + pos[i].index * sizeof(fat_dirent_t);
        if(raw)
            memcpy(e, raw[i], sizeof(fat_dirent_t));
        else
            e[0] = DIR_ENTRY_DELETED;
        if((i == n - 1 || pos[i].sector != pos[i + 1].sector) && !sec_write(fs, pos[i].sector, fs->sector_buf))
            return 0;
    }
    return 1;
}

/**
 * Deletes a name: the entry first, so the rest is at most a long name without an owner
 */
static int dir_entry_delete(fat_fs_t *fs, dir_entry_t *e) {
    dir_pos_t pos[LFN_MAX_ENTRIES + 1];
    pos[0] = e->pos;
    memcpy(pos + 1, e->lfn_pos, e->n_lfn * sizeof(dir_pos_t));
    return dir_entries_update(fs, pos, e->n_lfn + 1, NULL);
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
        memset(out, ' ', FAT_SHORT_LEN);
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
static int dir_add_entry(fat_fs_t *fs, uint32_t dir, char *name, uint8_t attr,
                         uint32_t cluster, dir_pos_t *pos_out) {
    fat_dirent_t d;
    memset(&d, 0, sizeof(d));
    int n_lfn = 0;

    if(fits_short_name(name)) {
        // The 8.3 entry has no case and reads as lower case: a name with capital
        // letters gets a long one too. No "~1" then: the two are the same name for
        // the path rules of a subject (kernel/proc/subject.c), which ignore the case
        short_name_pack(name, d.name);
        for(char *c = name; *c; c++)
            if(lower((uint8_t) *c) != (uint8_t) *c)
                n_lfn = (strlen(name) + LFN_CHARS - 1) / LFN_CHARS;
    } else {
        if(!make_alias(fs, dir, name, d.name))
            return 0;
        n_lfn = (strlen(name) + LFN_CHARS - 1) / LFN_CHARS;
    }
    d.attr = attr;
    d.created_time = FAT_TIME;
    d.created_date = FAT_DATE;
    d.accessed_date = FAT_DATE;
    d.modified_time = FAT_TIME;
    d.modified_date = FAT_DATE;
    entry_set_cluster(fs, &d, cluster);
    d.size = 0;

    dir_pos_t pos[LFN_MAX_ENTRIES + 1];
    if(!dir_alloc_entries(fs, dir, n_lfn + 1, pos))
        return 0;

    // Long name entries are stored in reverse order before the 8.3 entry
    uint8_t sum = lfn_checksum(d.name);
    int len = strlen(name);
    uint8_t entries[LFN_MAX_ENTRIES + 1][32];
    memset(entries, 0, sizeof(entries));
    for(int k = 0; k < n_lfn; k++) {
        int seq = n_lfn - k;
        uint8_t *raw = entries[k];
        raw[0] = seq | ((k == 0) ? LFN_LAST : 0);
        raw[11] = FAT_ATTR_LONG_NAME;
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
    }
    memcpy(entries[n_lfn], &d, sizeof(d));
    if(!dir_entries_update(fs, pos, n_lfn + 1, entries))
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
typedef struct fat_node {
    fat_fs_t *fs;
    vnode_t *vn;
    uint32_t cluster;       // first cluster (0: empty file; for directories 0 = root)
    dir_pos_t pos;          // 8.3 entry (not for the root)
    int is_root;
    // Reads: cluster number rd_cluster is the rd_index-th cluster of the chain
    uint32_t rd_index;
    uint32_t rd_cluster;
    // Every MARK_STEP-th cluster of the chain (marks[0]: the MARK_STEP-th), as far as it was
    // followed: a read in the middle doesn't start at the first one
    uint32_t *marks;
    uint32_t nmarks, marks_max;
    int dirty;              // on the list fs->dirty: the entry on the disk is old
    struct fat_node *next_dirty;
} fat_node_t;

#define MARK_STEP   64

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
    int type = (e->entry.attr & FAT_ATTR_DIR) ? FS_DIR : FS_FILE;
    if(type == FS_DIR && fs->geo.type == FAT32 && n->cluster == fs->geo.root_cluster)
        n->cluster = 0;
    vn = vnode_new(m, ino, type, &fat_vnode_ops, &fat_file_ops, n);
    if(vn == NULL) {
        kfree(n);
        return VFS_ENOMEM;
    }
    n->vn = vn;
    vn->size = (type == FS_FILE) ? e->entry.size : 0;
    vn->date = e->entry.modified_date;
    vn->time = e->entry.modified_time;
    *out = vn;
    return VFS_OK;
}

static void add_mark(fat_node_t *n, uint32_t k, uint32_t cluster) {
    if(k != n->nmarks + 1)
        return;
    if(n->nmarks == n->marks_max) {
        uint32_t max = n->marks_max ? n->marks_max * 2 : 16;
        uint32_t *p = kmalloc(max * sizeof(uint32_t));
        if(p == NULL)
            return;             // only slower
        if(n->marks)
            memcpy(p, n->marks, n->nmarks * sizeof(uint32_t));
        kfree(n->marks);
        n->marks = p;
        n->marks_max = max;
    }
    n->marks[n->nmarks++] = cluster;
}

/**
 * Cluster number index of the chain of n (0 if the chain is shorter).
 * Remembers the last one: reading a file from the start to the end follows
 * the chain once
 */
static uint32_t node_cluster(fat_node_t *n, uint32_t index) {
    fat_fs_t *fs = n->fs;
    uint32_t c = n->is_root ? dir_start_cluster(fs, n->cluster) : n->cluster;
    uint32_t i = 0;
    if(n->rd_cluster >= 2 && n->rd_index <= index) {
        c = n->rd_cluster;
        i = n->rd_index;
    }
    uint32_t k = index / MARK_STEP < n->nmarks ? index / MARK_STEP : n->nmarks;
    if(k * MARK_STEP > i) {
        c = n->marks[k - 1];
        i = k * MARK_STEP;
    }
    while(i < index) {
        if(c < 2 || c > fat_max_cluster(fs))
            return 0;
        uint32_t next = fat_get(fs, c);
        if(next == 0xFFFFFFFF || fat_is_end(fs, next))
            return 0;
        c = next;
        i++;
        if(i % MARK_STEP == 0)
            add_mark(n, i / MARK_STEP, c);
    }
    if(c < 2 || c > fat_max_cluster(fs))
        return 0;
    n->rd_index = index;
    n->rd_cluster = c;
    return c;
}

/**
 * The directory entry of a file gets what its writes changed. 0 or VFS_EIO
 */
static int node_commit(fat_node_t *n) {
    fat_fs_t *fs = n->fs;
    vnode_t *vn = n->vn;
    if(!n->dirty)
        return VFS_OK;
    fat_node_t **link = &fs->dirty;
    while(*link != n)
        link = &(*link)->next_dirty;
    *link = n->next_dirty;
    n->dirty = 0;
    // The chain first: an entry never leads to clusters that the FAT calls free
    int ok = fat_flush(fs) && sec_read(fs, n->pos.sector, fs->sector_buf);
    if(ok) {
        fat_dirent_t *d = (fat_dirent_t *) (fs->sector_buf + n->pos.index * sizeof(fat_dirent_t));
        d->size = vn->size;
        entry_set_cluster(fs, d, n->cluster);
        d->modified_date = vn->date;
        d->modified_time = vn->time;
        d->accessed_date = vn->date;
        d->attr |= FAT_ATTR_ARCHIVE;
        ok = sec_write(fs, n->pos.sector, fs->sector_buf);
    }
    if(!ok) {
        fs->fat_io_error = 1;
        printk(KERN_WARNING "write: disk I/O error\n");
    }
    return ok ? VFS_OK : VFS_EIO;
}

static void node_changed(fat_node_t *n) {
    if(n->dirty)
        return;
    n->dirty = 1;
    n->next_dirty = n->fs->dirty;
    n->fs->dirty = n;
}

static void fat_release(vnode_t *vn) {
    fat_node_t *n = (fat_node_t *) vn->priv;
    node_commit(n);
    kfree(n->marks);
    kfree(n);
}

static void fat_close(vfile_t *f) {
    node_commit((fat_node_t *) f->vn->priv);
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
    if(fs->lookup_entry->entry.name[0] == '.')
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
    if(e->entry.name[0] == '.' || (e->entry.attr & FAT_ATTR_HIDDEN))
        return 0;
    if(e->number < a->pos)
        return 0;
    a->out->next = (uint64_t) e->number + 1;
    strlcpy(a->out->name, e->name, sizeof(a->out->name));
    a->out->name[sizeof(a->out->name) - 1] = 0;
    a->out->is_dir = (e->entry.attr & FAT_ATTR_DIR) ? 1 : 0;
    a->out->size = a->out->is_dir ? 0 : e->entry.size;
    a->out->date = e->entry.modified_date;
    a->out->time = e->entry.modified_time;
    a->out->ino = entry_ino(e->pos);
    return 1;
}

/**
 * The first entry at or after place pos of a directory ("." and ".." are skipped).
 * Deleted entries leave their places empty, so the others keep theirs
 */
static int fat_readdir(vnode_t *dir, uint64_t pos, vfs_dirent_t *out) {
    fat_node_t *d = (fat_node_t *) dir->priv;
    fat_fs_t *fs = d->fs;
    memset(out, 0, sizeof(*out));
    readdir_arg_t a = {pos, out};
    // The sector with that place. A long name can begin before it, but not one that is
    // still wanted: pos is where an entry with its long name ended
    dir_iter_t it;
    if(!dir_iter_start(&it, fs, d->cluster))
        return VFS_EIO;
    uint64_t sector = pos / DIR_ENTRIES_PER_SECTOR;
    if(it.fixed) {
        if(sector >= fs->geo.root_size)
            return 0;
        it.index = sector;
        it.sector += sector;
    } else if(sector > 0) {
        if(sector / fs->geo.cluster_sectors > fat_max_cluster(fs))
            return 0;
        fs->fat_io_error = 0;
        it.cluster = node_cluster(d, sector / fs->geo.cluster_sectors);
        if(it.cluster == 0)
            return fs->fat_io_error ? VFS_EIO : 0;
        it.index = sector % fs->geo.cluster_sectors;
        it.sector = cluster_to_sector(fs, it.cluster) + it.index;
    }
    int r = dir_walk_from(it, sector * DIR_ENTRIES_PER_SECTOR, &readdir_cb, &a);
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
            fat_flush(fs);
            return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
        }
    }

    dir_pos_t pos;
    if(!dir_add_entry(fs, parent, name, directory ? FAT_ATTR_DIR : FAT_ATTR_ARCHIVE, cluster, &pos)) {
        if(cluster)
            fat_free_chain(fs, cluster);
        fat_flush(fs);
        return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
    }

    if(directory) {
        // "." and ".." entries
        fat_dirent_t dd[2];
        memset(dd, 0, sizeof(dd));
        memset(dd[0].name, ' ', FAT_SHORT_LEN);
        memset(dd[1].name, ' ', FAT_SHORT_LEN);
        dd[0].name[0] = '.';
        dd[1].name[0] = '.';
        dd[1].name[1] = '.';
        for(int i = 0; i < 2; i++) {
            dd[i].attr = FAT_ATTR_DIR;
            dd[i].created_time = FAT_TIME;
            dd[i].created_date = FAT_DATE;
            dd[i].accessed_date = FAT_DATE;
            dd[i].modified_time = FAT_TIME;
            dd[i].modified_date = FAT_DATE;
        }
        entry_set_cluster(fs, &dd[0], cluster);
        entry_set_cluster(fs, &dd[1], parent);     // 0 for the root, also on FAT32
        memset(fs->sector_buf, 0, SECTOR_SIZE);
        memcpy(fs->sector_buf, dd, sizeof(dd));
        if(!sec_write(fs, cluster_to_sector(fs, cluster), fs->sector_buf))
            fs->fat_io_error = 1;
    }
    fat_flush(fs);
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

    if(strlen(cname) >= FAT_NAME_MAX)
        return VFS_ENOENT;
    strcpy(name, cname);
    node_commit((fat_node_t *) vn->priv);
    if(!dir_find(fs, d->cluster, name, e))
        return VFS_ENOENT;
    if(e->entry.name[0] == '.')
        return VFS_EINVAL;     // "." or ".."
    if(!fat_writable(fs))
        return VFS_EROFS;

    uint32_t cluster = entry_cluster(fs, &e->entry);
    if((e->entry.attr & FAT_ATTR_DIR) && !dir_is_empty(fs, cluster))
        return VFS_ENOTEMPTY;

    fs->fat_io_error = 0;
    int ok = dir_entry_delete(fs, e);
    if(ok && cluster >= 2)
        fat_free_chain(fs, cluster);
    fat_flush(fs);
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
    node_commit((fat_node_t *) vn->priv);
    dir_entry_t *old = kmalloc(sizeof(dir_entry_t));
    if(old == NULL)
        return VFS_ENOMEM;
    int r = VFS_OK;
    if(!dir_find(fs, d->cluster, name, old))
        r = VFS_ENOENT;
    else if(old->entry.name[0] == '.')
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
    if(!dir_add_entry(fs, nd->cluster, nname, old->entry.attr, cluster, &pos)) {
        fat_flush(fs);
        kfree(old);
        return fs->fat_io_error ? VFS_EIO : VFS_ENOSPC;
    }
    // The new 8.3 entry keeps its name (the long name entries have its checksum),
    // the rest comes from the old one: size, dates, attributes
    int ok = sec_read(fs, pos.sector, fs->sector_buf);
    if(ok) {
        uint8_t e[1][32];
        memcpy(e[0], &old->entry, sizeof(e[0]));
        memcpy(e[0], ((fat_dirent_t *) fs->sector_buf + pos.index)->name, sizeof(old->entry.name));
        ok = dir_entries_update(fs, &pos, 1, e);
    }
    if(ok)
        ok = dir_entry_delete(fs, old);
    // A directory that moved: its ".." points to the new parent (0 for the root)
    if(ok && (old->entry.attr & FAT_ATTR_DIR) && cluster >= 2 && nd->cluster != d->cluster) {
        uint32_t sector = cluster_to_sector(fs, cluster);
        ok = sec_read(fs, sector, fs->sector_buf);
        fat_dirent_t *dd = (fat_dirent_t *) fs->sector_buf;
        if(ok && dd[1].name[0] == '.' && dd[1].name[1] == '.') {
            entry_set_cluster(fs, &dd[1], nd->cluster);
            ok = sec_write(fs, sector, fs->sector_buf);
        }
    }
    kfree(old);
    fat_flush(fs);
    return (ok && !fs->fat_io_error) ? VFS_OK : VFS_EIO;
}

/* ------------------------------------------------------------------------- */
/* File data                                                                 */
/* ------------------------------------------------------------------------- */

static int64_t fat_read(vfile_t *f, void *buf, uint64_t off, uint64_t len) {
    vnode_t *vn = f->vn;
    fat_node_t *n = (fat_node_t *) vn->priv;
    fat_fs_t *fs = n->fs;
    if(off >= vn->size)
        return 0;
    uint64_t room = len;        // the last sector goes there whole, if it fits
    if(len > vn->size - off)
        len = vn->size - off;

    uint32_t cluster_bytes = fs->geo.cluster_sectors * SECTOR_SIZE;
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
        // (rounded up to whole sectors where buf has the room)
        uint64_t left = len - done, whole = (left + SECTOR_SIZE - 1) & ~(uint64_t) (SECTOR_SIZE - 1);
        if(whole <= room - done)
            left = whole;
        if(in_sector == 0 && left >= SECTOR_SIZE) {
            // Whole sectors: one request for the rest of the cluster and the next
            // clusters that follow it on the disk
            uint32_t want = (uint32_t) (left / SECTOR_SIZE);
            uint32_t run = fs->geo.cluster_sectors - in_cluster / SECTOR_SIZE;
            if(run > want)
                run = want;
            uint32_t index = pos / cluster_bytes, prev = c;
            while(run < want && run < 1024) {
                uint32_t next = node_cluster(n, index + 1);
                if(next != prev + 1)
                    break;
                index++;
                prev = next;
                run += (want - run < fs->geo.cluster_sectors) ? want - run : fs->geo.cluster_sectors;
            }
            if(!data_read(fs, lba, run, (uint8_t *) buf + done))
                return done ? (int64_t) done : VFS_EIO;
            count = run * SECTOR_SIZE;
        } else {
            if(!sec_read(fs, lba, fs->sector_buf))
                return done ? (int64_t) done : VFS_EIO;
            memcpy((uint8_t *) buf + done, fs->sector_buf + in_sector, count);
        }
        done += count;
    }
    return done < len ? done : len;
}

static int64_t fat_map(vfile_t *f, uint64_t off, uint64_t n, struct device **dev, uint64_t *sector) {
    fat_node_t *node = (fat_node_t *) f->vn->priv;
    fat_fs_t *fs = node->fs;
    uint32_t cluster_bytes = fs->geo.cluster_sectors * SECTOR_SIZE, index = off / cluster_bytes;
    if(off % SECTOR_SIZE || off >= f->vn->size)
        return 0;
    uint32_t first = node_cluster(node, index), c = first;
    if(first == 0)
        return 0;
    uint64_t bytes = cluster_bytes - off % cluster_bytes;
    while(bytes < n && off + bytes < f->vn->size && node_cluster(node, ++index) == c + 1) {
        bytes += cluster_bytes;
        c++;
    }
    *dev = fs->dev;
    *sector = (uint64_t) fs->geo.part_offset + cluster_to_sector(fs, first) + off % cluster_bytes / SECTOR_SIZE;
    return bytes < n ? bytes : n;
}

/**
 * Writes n bytes of data at offset pos (pos <= size of the file).
 * truncate: the file ends after the data (its other clusters are released),
 * otherwise the size becomes max(size, pos + n).
 * Returns the number of bytes written (less than n if the disk is full).
 */
static uint32_t write_at(vnode_t *vn, const char *data, uint32_t n, uint32_t pos, int truncate) {
    // Whole sectors that follow each other on the disk, not written yet: one request
    // for all of them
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
    uint32_t cluster_bytes = fs->geo.cluster_sectors * SECTOR_SIZE;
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
            for(uint32_t s = 0; s < fs->geo.cluster_sectors; s++) {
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
    vn->size = new_len;
    vn->date = FAT_DATE;
    vn->time = FAT_TIME;
    node_changed(f);
    if(truncate)
        node_commit(f);
    if(fs->fat_io_error)
        printk(KERN_WARNING "write: disk I/O error\n");

    // The next write or read most likely goes on here. A chain that was cut is walked anew
    f->rd_index = truncate ? 0 : last;
    f->rd_cluster = truncate ? 0 : prev;
    if(truncate)
        f->nmarks = 0;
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
    if(node_commit(f) < 0)
        return VFS_EIO;
    if(!sec_read(fs, f->pos.sector, fs->sector_buf))
        return VFS_EIO;
    fat_dirent_t *d = (fat_dirent_t *) (fs->sector_buf + f->pos.index * sizeof(fat_dirent_t));
    unix_to_fat(sec, &vn->date, &vn->time);
    d->modified_date = vn->date;
    d->modified_time = vn->time;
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
    .map = fat_map,
    .write = fat_write,
    .close = fat_close,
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
    if(fs->geo.cluster_sectors == 0) {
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
    n->vn = m->root;
    m->priv = fs;
    m->readonly = m->readonly || !fat_writable(fs);
    static const char *names[] = {"fat12", "fat16", "fat32"};
    strcpy(m->fsname, names[fs->geo.type]);
    snprintf(dev->fsname, sizeof(dev->fsname), "%s%s", names[fs->geo.type], fs->geo.part_offset ? "*" : "");
    dev->fs_id = fs->geo.volume_id;
    dev->mounted = 1;
    return VFS_OK;
nomem:
    kfree(n);
    kfree(fs->walk_entry);
    kfree(fs->lookup_entry);
    kfree(fs);
    return VFS_ENOMEM;
}

static int fat_fs_sync(mount_t *m, int how) {
    (void) how;
    fat_fs_t *fs = (fat_fs_t *) m->priv;
    int ok = 1;
    while(fs->dirty)
        ok &= node_commit(fs->dirty) == VFS_OK;
    ok &= fat_flush(fs);
    ok &= fsinfo_write(fs);
    if(fs->needs_flush) {
        fs->needs_flush = 0;
        ok &= block_flush(fs->dev) == 0;
    }
    return ok ? VFS_OK : VFS_EIO;
}

static void fat_fs_unmount(mount_t *m) {
    fat_fs_t *fs = (fat_fs_t *) m->priv;
    fat_fs_sync(m, VFS_SYNC_CLEAN);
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
    .sync = fat_fs_sync,
    .flags = FS_NO_HOLES | FS_PAGE_CACHE | FS_NAME_CACHE | FS_LONG_WRITES | FS_NEWS,
};

int fat_mount_device(const char *path, device_t *dev, const uint32_t *uuid) {
    if(dev == NULL)
        return VFS_EINVAL;
    fat_mount_source_t source = { .device = dev, .uuid = uuid };
    return vfs_mount(path, &fat_fs_type, dev->mount, &source);
}
