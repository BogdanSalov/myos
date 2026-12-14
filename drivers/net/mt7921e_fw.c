/*
 * MT7921E firmware file loader and format validation.
 *
 * Firmware binaries are supplied by the system integrator; they are not
 * redistributed with MyOS. Validated images are retained for the later
 * WFDMA firmware-download stage.
 */
#include <types.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <lib/string.h>
#include <drivers/net/mt7921e_fw.h>
#include <kmsg.h>

#define MT7921E_FW_PATCH_PATH "/config/firmware/mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin"
#define MT7921E_FW_RAM_PATH   "/config/firmware/mediatek/WIFI_RAM_CODE_MT7961_1.bin"
#define MT7921E_FW_MAX_SIZE   (8U * 1024U * 1024U)
#define MT7921E_FW_MAX_REGIONS 8U

typedef struct __attribute__((packed)) {
    char build_date[16];
    char platform[4];
    uint32_t hw_sw_ver;
    uint32_t patch_ver;
    uint16_t checksum;
    uint16_t reserved;
    struct {
        uint32_t patch_ver;
        uint32_t subsystem;
        uint32_t feature;
        uint32_t n_region;
        uint32_t crc;
        uint32_t reserved[11];
    } desc;
} mt7921e_patch_header_t;

typedef struct __attribute__((packed)) {
    uint32_t type;
    uint32_t offset;
    uint32_t size;
    uint8_t spec[52];
} mt7921e_patch_section_t;

typedef struct __attribute__((packed)) {
    uint8_t chip_id;
    uint8_t eco_code;
    uint8_t n_region;
    uint8_t format_ver;
    uint8_t format_flag;
    uint8_t reserved[2];
    char fw_ver[10];
    char build_date[15];
    uint32_t crc;
} mt7921e_fw_trailer_t;

typedef struct __attribute__((packed)) {
    uint32_t decomp_crc;
    uint32_t decomp_len;
    uint32_t decomp_blk_sz;
    uint8_t reserved[4];
    uint32_t addr;
    uint32_t len;
    uint8_t feature_set;
    uint8_t type;
    uint8_t reserved1[14];
} mt7921e_fw_region_t;

static mt7921e_firmware_t firmware;
static int firmware_loaded;

static uint32_t read_be32(const void *ptr) {
    const uint8_t *p = (const uint8_t *) ptr;
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
           ((uint32_t) p[2] << 8) | p[3];
}

static uint32_t read_le32(const void *ptr) {
    const uint8_t *p = (const uint8_t *) ptr;
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

static int load_file(const char *path, mt7921e_fw_image_t *image) {
    char filename[VFS_PATH_LEN];
    int err = 0;
    vfile_t *file;
    uint64_t size, done = 0;

    if(path == NULL || image == NULL)
        return -1;

    memset(image, 0, sizeof(*image));
    strncpy(filename, path, sizeof(filename) - 1);
    filename[sizeof(filename) - 1] = 0;

    file = vfs_open(filename, "r", &err);
    if(file == NULL) {
        printk(KERN_WARNING "mt7921e: cannot open firmware %s (%d)\n",
               path, err);
        return -1;
    }

    size = vfs_fsize(file);
    if(size == 0 || size > MT7921E_FW_MAX_SIZE) {
        printk(KERN_ERR "mt7921e: invalid firmware size for %s: %lu bytes\n",
               path, (unsigned long) size);
        vfs_close(file);
        return -1;
    }

    image->data = (uint8_t *) kmalloc((size_t) size);
    if(image->data == NULL) {
        vfs_close(file);
        return -1;
    }

    while(done < size) {
        int64_t n = vfs_read(file, image->data + done, size - done);
        if(n <= 0) {
            printk(KERN_ERR "mt7921e: short read of firmware %s\n", path);
            kfree(image->data);
            memset(image, 0, sizeof(*image));
            vfs_close(file);
            return -1;
        }
        done += (uint64_t) n;
    }

    vfs_close(file);
    image->size = (size_t) size;
    return 0;
}

static int validate_patch(const mt7921e_fw_image_t *image) {
    const mt7921e_patch_header_t *header;
    uint32_t sections;
    uint64_t table_end;

    if(image == NULL || image->data == NULL ||
       image->size < sizeof(*header))
        return -1;

    header = (const mt7921e_patch_header_t *) image->data;
    sections = read_be32(&header->desc.n_region);
    if(sections == 0 || sections > MT7921E_FW_MAX_REGIONS)
        return -1;

    table_end = sizeof(*header) +
                (uint64_t) sections * sizeof(mt7921e_patch_section_t);
    if(table_end > image->size)
        return -1;

    for(uint32_t i = 0; i < sections; i++) {
        const mt7921e_patch_section_t *section =
            (const mt7921e_patch_section_t *)
            (image->data + sizeof(*header) +
             (size_t) i * sizeof(mt7921e_patch_section_t));
        uint32_t offset = read_be32(&section->offset);
        uint32_t size = read_be32(&section->size);
        uint32_t data_len = read_be32(section->spec + 4);

        if(size == 0 || data_len == 0 ||
           offset < table_end || offset > image->size ||
           size > image->size - offset || data_len > size)
            return -1;
    }

    return 0;
}

static int validate_ram(const mt7921e_fw_image_t *image) {
    const mt7921e_fw_trailer_t *trailer;
    const mt7921e_fw_region_t *regions;
    uint64_t table_size, payload_size, total = 0;

    if(image == NULL || image->data == NULL ||
       image->size < sizeof(*trailer))
        return -1;

    trailer = (const mt7921e_fw_trailer_t *)
              (image->data + image->size - sizeof(*trailer));
    if(trailer->n_region == 0 ||
       trailer->n_region > MT7921E_FW_MAX_REGIONS)
        return -1;

    table_size = (uint64_t) trailer->n_region * sizeof(mt7921e_fw_region_t);
    if(table_size + sizeof(*trailer) > image->size)
        return -1;

    regions = (const mt7921e_fw_region_t *)
              (image->data + image->size - sizeof(*trailer) - table_size);
    payload_size = image->size - sizeof(*trailer) - table_size;

    for(uint32_t i = 0; i < trailer->n_region; i++) {
        uint32_t len = read_le32(&regions[i].len);
        if(len == 0 || total > payload_size ||
           len > payload_size - total)
            return -1;
        total += len;
    }

    return total == 0 ? -1 : 0;
}

int mt7921e_firmware_load(void) {
    if(firmware_loaded)
        return 0;

    if(load_file(MT7921E_FW_PATCH_PATH, &firmware.patch) < 0)
        goto fail;
    if(validate_patch(&firmware.patch) < 0) {
        printk(KERN_ERR "mt7921e: invalid MT7961 patch image\n");
        goto fail;
    }

    if(load_file(MT7921E_FW_RAM_PATH, &firmware.ram) < 0)
        goto fail;
    if(validate_ram(&firmware.ram) < 0) {
        printk(KERN_ERR "mt7921e: invalid MT7961 RAM image\n");
        goto fail;
    }

    firmware_loaded = 1;
    printk(KERN_INFO "mt7921e: validated firmware patch (%lu bytes) and RAM image (%lu bytes)\n",
           (unsigned long) firmware.patch.size,
           (unsigned long) firmware.ram.size);
    return 0;

fail:
    mt7921e_firmware_release();
    return -1;
}

void mt7921e_firmware_release(void) {
    if(firmware.patch.data)
        kfree(firmware.patch.data);
    if(firmware.ram.data)
        kfree(firmware.ram.data);
    memset(&firmware, 0, sizeof(firmware));
    firmware_loaded = 0;
}

const mt7921e_firmware_t *mt7921e_firmware_get(void) {
    return firmware_loaded ? &firmware : NULL;
}
