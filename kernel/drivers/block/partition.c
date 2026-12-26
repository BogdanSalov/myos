/*
 * Partition tables: MBR with logical partitions, GPT (kernel/include/drivers/partition.h)
 */

#include <drivers/partition.h>
#include <drivers/block.h>
#include <shared/string.h>

#define SECTOR          512
#define GPT_MAX         1024
#define LOGICAL_MAX     64

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static uint64_t le64(const uint8_t *p) {
    return le32(p) | (uint64_t) le32(p + 4) << 32;
}

static int is_extended(uint8_t type) {
    return type == 0x05 || type == 0x0F || type == 0x85;
}

static int read_mbr(device_t *dev, uint64_t sector, uint8_t *buf) {
    return block_read(dev, sector, 1, buf) == 0 && buf[510] == 0x55 && buf[511] == 0xAA;
}

// scale: sectors in a block of the disk, which the tables count in
static int gpt_get(device_t *dev, uint32_t scale, int part, volume_t *v) {
    uint8_t buf[SECTOR];
    if(block_read(dev, scale, 1, buf) < 0 || memcmp(buf, "EFI PART", 8) != 0)
        return -1;
    uint64_t table = le64(buf + 72);
    uint32_t count = le32(buf + 80), size = le32(buf + 84);
    if(size < 128 || size > SECTOR || SECTOR % size || count > GPT_MAX || (uint32_t) part > count)
        return -1;
    uint32_t at = (part - 1) * size;
    if(block_read(dev, table * scale + at / SECTOR, 1, buf) < 0)
        return -1;
    const uint8_t *e = buf + at % SECTOR;
    uint64_t first = le64(e + 32), last = le64(e + 40);
    if((le64(e) | le64(e + 8)) == 0 || first == 0 || last < first)
        return 0;
    v->first = first * scale;
    v->sectors = (last - first + 1) * scale;
    return 1;
}

// A chain of tables, each with one partition and the place of the next table
static int logical_get(device_t *dev, uint32_t scale, uint32_t extended, int part, volume_t *v) {
    uint8_t buf[SECTOR];
    uint32_t table = extended;
    for(int n = 5; n < 5 + LOGICAL_MAX; n++) {
        if(!read_mbr(dev, (uint64_t) table * scale, buf))
            return -1;
        const uint8_t *e = buf + 446, *next = e + 16;
        if(n == part) {
            v->first = ((uint64_t) table + le32(e + 8)) * scale;
            v->sectors = (uint64_t) le32(e + 12) * scale;
            return e[4] != 0 && v->sectors > 0;
        }
        if(!is_extended(next[4]) || le32(next + 8) == 0)
            return -1;
        table = extended + le32(next + 8);
    }
    return -1;
}

static int table_get(device_t *dev, int part, volume_t *v) {
    uint8_t mbr[SECTOR];
    uint32_t scale = dev->block_size > SECTOR ? dev->block_size / SECTOR : 1;
    if(!read_mbr(dev, 0, mbr))
        return -1;
    uint32_t extended = 0;
    for(int i = 0; i < 4; i++) {
        const uint8_t *e = mbr + 446 + i * 16;
        if(e[4] == 0xEE)
            return gpt_get(dev, scale, part, v);
        if(e[0] & 0x7F)
            return -1;          // not a table: the code of a boot sector
        if(is_extended(e[4]) && extended == 0)
            extended = le32(e + 8);
    }
    if(part > 4)
        return extended ? logical_get(dev, scale, extended, part, v) : -1;
    const uint8_t *e = mbr + 446 + (part - 1) * 16;
    v->first = (uint64_t) le32(e + 8) * scale;
    v->sectors = (uint64_t) le32(e + 12) * scale;
    return e[4] != 0 && !is_extended(e[4]) && v->first > 0 && v->sectors > 0;
}

int volume_get(device_t *dev, int part, volume_t *v) {
    memset(v, 0, sizeof(*v));
    v->dev = dev;
    v->part = part;
    if(part < 0 || dev->type == DEV_FLOPPY)
        return -1;
    if(part == 0) {
        v->sectors = dev->sectors;
        strcpy(v->name, dev->mount);
        return 1;
    }
    int r = table_get(dev, part, v);
    if(r <= 0)
        return r;
    if(dev->sectors && (v->first >= dev->sectors || v->sectors > dev->sectors - v->first))
        return 0;
    char last = dev->mount[strlen(dev->mount) - 1];
    snprintf(v->name, sizeof(v->name), "%s%s%d", dev->mount, last >= '0' && last <= '9' ? "p" : "", part);
    return 1;
}

int volume_by_name(const char *name, volume_t *v) {
    for(int i = 0; i < device_count(); i++) {
        device_t *d = get_dev_by_id(i);
        if(d == NULL || strncmp(name, d->mount, strlen(d->mount)) != 0)
            continue;
        for(int part = 0, r; (r = volume_get(d, part, v)) >= 0; part++)
            if(r > 0 && strcmp(v->name, name) == 0)
                return 1;
    }
    return 0;
}
