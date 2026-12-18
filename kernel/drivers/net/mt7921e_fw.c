/*
 * MT7921E firmware validation and download.
 *
 * Firmware formats follow the Connac2 binary layout. Hardware command IDs
 * and bit fields are protocol constants; the loader and transfer sequencing
 * are MyOS implementations.
 */
#include <types.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_fw.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_dma.h>
#include <arch/x86_64/clock.h>
#include <kmsg.h>

#define MT7921E_FW_PATCH_PATH "/config/firmware/mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin"
#define MT7921E_FW_RAM_PATH   "/config/firmware/mediatek/WIFI_RAM_CODE_MT7961_1.bin"
#define MT7921E_FW_MAX_SIZE   (8U * 1024U * 1024U)
#define MT7921E_FW_MAX_REGIONS 8U
#define MT7921E_FW_CHUNK_SIZE 4096U

#define MCU_CMD_TARGET_ADDRESS_LEN 0x01U
#define MCU_CMD_FW_START            0x02U
#define MCU_CMD_PATCH_START         0x05U
#define MCU_CMD_PATCH_FINISH        0x07U
#define MCU_CMD_PATCH_SEMAPHORE     0x10U

#define PATCH_SEC_TYPE_MASK         0xffffU
#define PATCH_SEC_TYPE_INFO         0x0002U

#define PATCH_SEM_GET               1U
#define PATCH_SEM_RELEASE           0U
#define PATCH_IS_DOWNLOADED         1U
#define PATCH_SEM_ACQUIRED          2U
#define PATCH_SEM_RELEASED          3U

#define DL_MODE_NEED_RSP            (1U << 31)
#define DL_MODE_ENCRYPT             (1U << 0)
#define DL_MODE_KEY_SHIFT           1U
#define DL_MODE_RESET_SEC_IV        (1U << 3)
#define DL_CONFIG_ENCRY_MODE_SEL    (1U << 6)

#define FW_FEATURE_SET_ENCRYPT      (1U << 0)
#define FW_FEATURE_SET_KEY_MASK     (3U << 1)
#define FW_FEATURE_ENCRYPT_MODE     (1U << 4)
#define FW_FEATURE_OVERRIDE_ADDR    (1U << 5)
#define FW_FEATURE_NON_DL           (1U << 6)
#define FW_START_OVERRIDE           (1U << 0)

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
static int firmware_downloaded;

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

static void write_le32(void *ptr, uint32_t value) {
    uint8_t *p = (uint8_t *) ptr;
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
    p[2] = (uint8_t) (value >> 16);
    p[3] = (uint8_t) (value >> 24);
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
        printk(KERN_WARNING "mt7921e: cannot open firmware %s (%d)\n", path, err);
        return -1;
    }
    size = vfs_fsize(file);
    if(size == 0 || size > MT7921E_FW_MAX_SIZE) {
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
        const mt7921e_patch_section_t *sec =
            (const mt7921e_patch_section_t *)
            (image->data + sizeof(*header) +
             (size_t) i * sizeof(mt7921e_patch_section_t));
        uint32_t type = read_be32(&sec->type);
        uint32_t offset = read_be32(&sec->offset);
        uint32_t size = read_be32(&sec->size);
        uint32_t data_len = read_be32(sec->spec + 4);
        if((type & PATCH_SEC_TYPE_MASK) != PATCH_SEC_TYPE_INFO ||
           size == 0 || data_len == 0 || data_len > size ||
           offset < table_end || offset > image->size ||
           size > image->size - offset)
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
        if(len == 0 || total > payload_size || len > payload_size - total)
            return -1;
        total += len;
    }
    return total != 0 && total <= payload_size ? 0 : -1;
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
    printk(KERN_INFO "mt7921e: validated patch (%lu) and RAM (%lu) bytes\n",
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
    firmware_downloaded = 0;
}

const mt7921e_firmware_t *mt7921e_firmware_get(void) {
    return firmware_loaded ? &firmware : NULL;
}

/* FW_SCATTER is a raw data stream: no Connac2 MCU TXD is prepended. */
static int send_firmware_data(const uint8_t *data, size_t length) {
    if(data == NULL || length == 0)
        return -1;
    size_t offset = 0;
    while(offset < length) {
        size_t chunk = length - offset;
        if(chunk > MT7921E_FW_CHUNK_SIZE)
            chunk = MT7921E_FW_CHUNK_SIZE;
        if(mt7921e_dma_tx_submit(1, data + offset, chunk) < 0) {
            printk(KERN_ERR "mt7921e: firmware DMA submit failed at offset=%lu\n",
                   (unsigned long)offset);
            mt7921e_dma_debug_dump(1);
            return -1;
        }

        int complete = 0;
        for(uint32_t elapsed = 0; elapsed < 5000U; elapsed++) {
            if(mt7921e_dma_tx_reclaim(1) != 0) {
                complete = 1;
                break;
            }
            mdelay(1);
        }
        if(!complete) {
            printk(KERN_ERR "mt7921e: firmware DMA chunk timed out at %lu\n",
                   (unsigned long) offset);
            mt7921e_dma_debug_dump(1);
            return -1;
        }
        offset += chunk;
    }
    return 0;
}

static int send_mcu_request(uint8_t command, const void *payload,
                            size_t payload_length, uint8_t *status,
                            int require_status) {
    uint8_t response[4096];
    size_t response_length = 0;
    int ret = mt7921e_mcu_send(command, 0, 0, payload, payload_length,
                               response, sizeof(response), &response_length,
                               3000U);
    if(ret < 0)
        return ret;

    /*
     * Linux parses a status byte at RXD offset 32 only for PATCH_SEM_CONTROL.
     * TARGET_ADDRESS_LEN, PATCH_START, PATCH_FINISH and FW_START use the
     * ordinary MCU response path; their generic response is transport ACK,
     * not a one-byte status field.
     */
    if(command == MCU_CMD_PATCH_SEMAPHORE) {
        if(response_length < 1U)
            return require_status ? -1 : 0;
        if(status)
            *status = response[0];
        return 0;
    }

    if(status)
        *status = 0;
    return 0;
}

static int patch_semaphore(uint32_t operation, uint8_t *status) {
    uint8_t request[4] = {0};
    write_le32(request, operation);
    return send_mcu_request(MCU_CMD_PATCH_SEMAPHORE, request,
                            sizeof(request), status, 1);
}

static int init_download(uint32_t address, uint32_t length, uint32_t mode) {
    uint8_t request[12];
    uint8_t status;
    write_le32(request, address);
    write_le32(request + 4, length);
    write_le32(request + 8, mode);
    uint8_t command = (address == 0x200000U || address == 0x900000U) ?
                      MCU_CMD_PATCH_START : MCU_CMD_TARGET_ADDRESS_LEN;
    if(send_mcu_request(command, request, sizeof(request), &status, 0) < 0)
        return -1;
    return status == 0 ? 0 : -1;
}

static int finish_patch(void) {
    uint8_t request[4] = {0};
    uint8_t status;
    if(send_mcu_request(MCU_CMD_PATCH_FINISH, request, sizeof(request),
                        &status, 0) < 0)
        return -1;
    return 0;
}

static int download_patch(void) {
    const mt7921e_patch_header_t *header =
        (const mt7921e_patch_header_t *) firmware.patch.data;
    uint32_t sections = read_be32(&header->desc.n_region);
    uint8_t sem_status = 0;

    printk(KERN_INFO "mt7921e: patch download: requesting semaphore (%u section(s))\n",
           sections);
    if(patch_semaphore(PATCH_SEM_GET, &sem_status) < 0) {
        printk(KERN_ERR "mt7921e: patch semaphore GET failed\n");
        return -1;
    }
    printk(KERN_INFO "mt7921e: patch semaphore status=%u\n", sem_status);
    if(sem_status == PATCH_IS_DOWNLOADED) {
        printk(KERN_INFO "mt7921e: patch already present; skipping transfer\n");
        return 0;
    }
    if(sem_status != PATCH_SEM_ACQUIRED) {
        printk(KERN_ERR "mt7921e: unexpected patch semaphore status=%u\n",
               sem_status);
        return -1;
    }

    int result = -1;
    for(uint32_t i = 0; i < sections; i++) {
        const mt7921e_patch_section_t *sec =
            (const mt7921e_patch_section_t *)
            (firmware.patch.data + sizeof(*header) +
             (size_t) i * sizeof(*sec));
        uint32_t offset = read_be32(&sec->offset);
        uint32_t size = read_be32(&sec->size);
        uint32_t address = read_be32(sec->spec);
        uint32_t length = read_be32(sec->spec + 4);
        /*
         * Patch section spec[2] is sec_key_idx, not the RAM firmware
         * feature_set encryption field. Linux sends patch sections with
         * DL_MODE_NEED_RSP unconditionally.
         */
        uint32_t mode = DL_MODE_NEED_RSP;
        printk(KERN_INFO "mt7921e: patch section %u/%u addr=0x%08x len=%u offset=%u\n",
               i + 1U, sections, address, length, offset);
        if(length > size ||
           init_download(address, length, mode) < 0) {
            printk(KERN_ERR "mt7921e: patch section %u address setup failed\n",
                   i + 1U);
            goto release;
        }
        if(send_firmware_data(firmware.patch.data + offset, length) < 0) {
            printk(KERN_ERR "mt7921e: patch section %u data transfer failed\n",
                   i + 1U);
            goto release;
        }
    }
    printk(KERN_INFO "mt7921e: all patch sections transferred; sending PATCH_FINISH\n");
    if(finish_patch() < 0) {
        printk(KERN_ERR "mt7921e: PATCH_FINISH failed\n");
        goto release;
    }
    result = 0;

release:
    if(patch_semaphore(PATCH_SEM_RELEASE, &sem_status) < 0 ||
       sem_status != PATCH_SEM_RELEASED) {
        printk(KERN_ERR "mt7921e: patch semaphore RELEASE failed (status=%u)\n",
               sem_status);
        result = -1;
    } else {
        printk(KERN_INFO "mt7921e: patch semaphore released\n");
    }
    return result;
}

static int download_ram(void) {
    const mt7921e_fw_trailer_t *trailer =
        (const mt7921e_fw_trailer_t *)
        (firmware.ram.data + firmware.ram.size - sizeof(*trailer));
    const mt7921e_fw_region_t *regions =
        (const mt7921e_fw_region_t *)
        (firmware.ram.data + firmware.ram.size - sizeof(*trailer) -
         (size_t) trailer->n_region * sizeof(*regions));
    size_t offset = 0;
    uint32_t override_address = 0;

    for(uint32_t i = 0; i < trailer->n_region; i++) {
        uint32_t length = read_le32(&regions[i].len);
        uint32_t address = read_le32(&regions[i].addr);
        uint32_t mode = DL_MODE_NEED_RSP;
        uint8_t feature = regions[i].feature_set;
        if(feature & FW_FEATURE_SET_ENCRYPT)
            mode |= DL_MODE_ENCRYPT | DL_MODE_RESET_SEC_IV;
        mode |= ((uint32_t) (feature & FW_FEATURE_SET_KEY_MASK) >> 1)
                << DL_MODE_KEY_SHIFT;
        if(feature & FW_FEATURE_ENCRYPT_MODE)
            mode |= DL_CONFIG_ENCRY_MODE_SEL;

        if(feature & FW_FEATURE_NON_DL) {
            printk(KERN_INFO "mt7921e: RAM region %u/%u is non-download (type=%u); skipping %u bytes\n",
                   i + 1U, (unsigned)trailer->n_region,
                   regions[i].type, length);
            offset += length;
            continue;
        }

        if(feature & FW_FEATURE_OVERRIDE_ADDR)
            override_address = address;
        printk(KERN_INFO "mt7921e: RAM region %u/%u addr=0x%08x len=%u feature=0x%02x mode=0x%08x\n",
               i + 1U, (unsigned)trailer->n_region, address, length,
               feature, mode);
        if(init_download(address, length, mode) < 0) {
            printk(KERN_ERR "mt7921e: RAM region %u address setup failed\n",
                   i + 1U);
            return -1;
        }
        if(send_firmware_data(firmware.ram.data + offset, length) < 0) {
            printk(KERN_ERR "mt7921e: RAM region %u data transfer failed\n",
                   i + 1U);
            return -1;
        }
        offset += length;
    }

    uint8_t request[8] = {0};
    uint8_t status;
    uint32_t option = override_address ? FW_START_OVERRIDE : 0;
    write_le32(request, option);
    write_le32(request + 4, override_address);
    printk(KERN_INFO "mt7921e: starting RAM firmware option=0x%08x override=0x%08x\n",
           option, override_address);
    if(send_mcu_request(MCU_CMD_FW_START, request, sizeof(request),
                        &status, 0) < 0) {
        printk(KERN_ERR "mt7921e: FW_START command failed\n");
        return -1;
    }
    printk(KERN_INFO "mt7921e: FW_START acknowledged; waiting for N9 readiness\n");
    return 0;
}


/*
 * Apply the non-download CLC region from the RAM image before exposing the
 * device. The record/rule layout and SET_CLC request follow mt7921/mcu.c.
 * MyOS uses the world ("00") indoor rule until a regulatory database exists.
 */
#define MT7921E_FW_FEATURE_NON_DL  (1U << 6)
#define MT7921E_FW_TYPE_CLC        2U
#define MT7921E_MCU_CMD_SET_CLC    0x5cU
#define MT7921E_CLC_POWER          0U
#define MT7921E_CLC_CHANNEL        1U
#define MT7921E_CLC_RECORD_HEADER  16U
#define MT7921E_CLC_RULE_HEADER    6U
#define MT7921E_CLC_REQUEST_HEADER 76U
#define MT7921E_CLC_ENV_INDOOR     1U

static uint16_t read_le16(const void *ptr) {
    const uint8_t *p = (const uint8_t *)ptr;
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int mt7921e_read_hw_encap(uint8_t *hw_encap) {
    if(hw_encap == NULL)
        return -1;
    /*
     * Linux mt7921_mcu_read_eeprom(): EFUSE_ACCESS query returns
     * {addr, valid, 16-byte data}; HW_TYPE is EEPROM offset 0x55b.
     */
    const uint32_t eeprom_offset = 0x55bU;
    const uint32_t block_address = eeprom_offset & ~15U;
    uint8_t request[4] = {
        (uint8_t)block_address,
        (uint8_t)(block_address >> 8),
        (uint8_t)(block_address >> 16),
        (uint8_t)(block_address >> 24)
    };
    uint8_t response[24];
    size_t response_length = 0U;
    if(mt7921e_mcu_send(0xedU, 0x01U, MT7921E_MCU_F_QUERY,
                        request, sizeof(request), response,
                        sizeof(response), &response_length, 3000U) < 0 ||
       response_length < sizeof(response)) {
        printk(KERN_ERR "mt7921e: EFUSE_ACCESS read of HW_TYPE failed (len=%lu)\n",
               (unsigned long)response_length);
        return -1;
    }
    *hw_encap = response[8U + (eeprom_offset & 15U)] & 1U;
    printk(KERN_INFO "mt7921e: EEPROM HW_TYPE encap=%u\n", *hw_encap);
    return 0;
}

static int mt7921e_apply_clc_record(const uint8_t *record,
                                    size_t record_length,
                                    uint8_t expected_index,
                                    uint8_t hw_encap,
                                    uint64_t chip_cap, const char country[2]) {
    if(record == NULL || record_length < MT7921E_CLC_RECORD_HEADER)
        return -1;

    uint32_t declared_length = read_le32(record);
    uint8_t index = record[4];
    if(declared_length != record_length ||
       declared_length < MT7921E_CLC_RECORD_HEADER ||
       index != expected_index)
        return -1;
    if(index == MT7921E_CLC_POWER && (record[7] & 1U) != hw_encap) {
        printk(KERN_INFO "mt7921e: skip CLC power record for HW encap=%u (adapter=%u)\n",
               record[7] & 1U, hw_encap);
        return 1;
    }

    /*
     * Linux walks CLC rules while more than the trailing 16-byte record
     * trailer remains. Do not assume nr_country consumes the whole record.
     */
    size_t offset = MT7921E_CLC_RECORD_HEADER;
    size_t remaining = record_length - MT7921E_CLC_RECORD_HEADER;
    uint32_t submitted = 0U;
    while(remaining > 16U) {
        if(remaining < MT7921E_CLC_RULE_HEADER)
            return -1;
        const uint8_t *rule = record + offset;
        uint16_t data_length = read_le16(rule + 4U);
        size_t rule_length = MT7921E_CLC_RULE_HEADER +
                             (size_t)data_length;
        if(rule_length > remaining)
            return -1;

        if(memcmp(rule, country, 2U) == 0) {
            size_t payload_length = MT7921E_CLC_REQUEST_HEADER +
                                    (size_t)data_length;
            if(payload_length > MT7921E_MCU_MAX_PAYLOAD ||
               payload_length > 0xffffU)
                return -1;

            uint8_t *payload = (uint8_t *)kmalloc(payload_length);
            if(payload == NULL)
                return -1;
            memset(payload, 0, payload_length);
            payload[0] = 1U;
            payload[2] = (uint8_t)payload_length;
            payload[3] = (uint8_t)(payload_length >> 8);
            payload[4] = index;
            payload[5] = MT7921E_CLC_ENV_INDOOR;
            payload[7] = (chip_cap & 1U) ? 1U : 0U; /* CLC_CAP_EVT_EN */
            memcpy(payload + 8U, country, 2U);
            payload[10] = rule[2];
            payload[11] = rule[3];
            if(data_length != 0U)
                memcpy(payload + MT7921E_CLC_REQUEST_HEADER,
                       rule + MT7921E_CLC_RULE_HEADER, data_length);

            printk(KERN_INFO
                   "mt7921e: CLC submit index=%u country=%c%c type=%02x%02x data=%u\n",
                   index, country[0], country[1], rule[2], rule[3], data_length);
            int result;
            if(payload[7] & 1U) {
                uint8_t response[128];
                size_t response_length = 0U;
                result = mt7921e_mcu_send(
                    MT7921E_MCU_CMD_SET_CLC, 0U, MT7921E_MCU_F_SET,
                    payload, payload_length, response, sizeof(response),
                    &response_length, 3000U);
            } else {
                result = mt7921e_mcu_send_no_response(
                    MT7921E_MCU_CMD_SET_CLC, 0U, MT7921E_MCU_F_SET,
                    payload, payload_length, 3000U);
            }
            memset(payload, 0, payload_length);
            kfree(payload);
            if(result < 0) {
                printk(KERN_ERR
                       "mt7921e: SET_CLC failed index=%u country=%c%c\n",
                       index, country[0], country[1]);
                return -1;
            }
            submitted++;
        }
        offset += rule_length;
        remaining -= rule_length;
    }

    return submitted ? 0 : 2;
}

int mt7921e_firmware_apply_clc(uint64_t chip_cap, const char country[2]) {
    int world = memcmp(country, "00", 2U) == 0;
    if(!firmware_loaded || !firmware_downloaded ||
       firmware.ram.data == NULL)
        return -1;

    const mt7921e_fw_trailer_t *trailer =
        (const mt7921e_fw_trailer_t *)
        (firmware.ram.data + firmware.ram.size - sizeof(*trailer));
    const mt7921e_fw_region_t *regions =
        (const mt7921e_fw_region_t *)
        (firmware.ram.data + firmware.ram.size - sizeof(*trailer) -
         (size_t)trailer->n_region * sizeof(*regions));

    size_t offset = 0U;
    const uint8_t *clc_region = NULL;
    size_t clc_length = 0U;
    for(uint32_t i = 0; i < trailer->n_region; i++) {
        uint32_t length = read_le32(&regions[i].len);
        if((regions[i].feature_set & MT7921E_FW_FEATURE_NON_DL) != 0U &&
           regions[i].type == MT7921E_FW_TYPE_CLC) {
            clc_region = firmware.ram.data + offset;
            clc_length = length;
            break;
        }
        offset += length;
    }

    if(clc_region == NULL) {
        printk(KERN_WARNING
               "mt7921e: RAM firmware has no CLC region; skipping CLC application\n");
        return world ? 0 : 1;
    }

    uint8_t hw_encap = 0U;
    if(mt7921e_read_hw_encap(&hw_encap) < 0)
        return -1;

    printk(KERN_INFO "mt7921e: applying CLC region (%lu bytes)\n",
           (unsigned long)clc_length);
    offset = 0U;
    uint8_t seen = 0U, missing = 0U;
    while(offset < clc_length) {
        if(clc_length - offset < MT7921E_CLC_RECORD_HEADER)
            return -1;
        uint32_t record_length = read_le32(clc_region + offset);
        if(record_length < MT7921E_CLC_RECORD_HEADER ||
           record_length > clc_length - offset)
            return -1;
        uint8_t index = clc_region[offset + 4U];
        printk(KERN_INFO
               "mt7921e: CLC firmware record index=%u version=%u countries=%u type=0x%02x length=%u\\n",
               index, clc_region[offset + 5U], clc_region[offset + 6U],
               clc_region[offset + 7U], record_length);
        if(index == MT7921E_CLC_POWER ||
           index == MT7921E_CLC_CHANNEL) {
            uint8_t bit = (uint8_t)(1U << index);
            if(seen & bit) {
                offset += record_length;
                continue;
            }
            int apply_result = mt7921e_apply_clc_record(
                clc_region + offset, record_length, index, hw_encap,
                chip_cap, country);
            if(apply_result < 0)
                return -1;
            if(apply_result == 0)
                seen |= bit;
            else if(apply_result == 2)
                missing |= bit;
        }
        offset += record_length;
    }

    /*
     * CLC records are firmware/chip dependent. Linux retains the records
     * that exist and lets regulatory initialization decide whether the
     * optional channel database is supported. Some MT7961 images contain
     * CLC_POWER (idx 0) without CLC_CHAN (idx 1).
     */
    if(!world && ((missing & ~seen) || !(seen & (1U << MT7921E_CLC_POWER))))
        return 1;
    if((seen & (1U << MT7921E_CLC_POWER)) == 0U) {
        printk(KERN_ERR
               "mt7921e: CLC firmware has no applicable power record (seen=0x%02x)\\n",
               seen);
        return -1;
    }
    if((seen & (1U << MT7921E_CLC_CHANNEL)) == 0U)
        printk(KERN_WARNING
               "mt7921e: CLC_CHAN record absent; continuing with world regulatory fallback\\n");
    printk(KERN_INFO "mt7921e: CLC configuration applied (records=0x%02x)\\n",
           seen);
    return 0;
}

int mt7921e_firmware_download(void) {
    if(!firmware_loaded || firmware_downloaded ||
       !mt7921e_dma_is_prepared())
        return -1;
    /*
     * Linux mt76_connac_mcu_restart() sends NIC_POWER_CTRL with power_mode=1
     * without waiting for an MCU response, then checks FW_PWR_ON. This is a
     * fire-and-forget control message, not a request/ACK transaction.
     */
    const uint8_t restart_request[4] = {1U, 0U, 0U, 0U};
    printk(KERN_INFO "mt7921e: restarting ROM MCU before firmware download\n");
    if(mt7921e_mcu_send_no_response(0x04U, 0U, 0U,
                                    restart_request,
                                    sizeof(restart_request), 3000U) < 0) {
        printk(KERN_ERR "mt7921e: NIC_POWER_CTRL restart TX failed\n");
        return -1;
    }
    if(mt7921e_wait_firmware_power(1000U) < 0)
        printk(KERN_WARNING "mt7921e: ROM MCU power-on not confirmed; continuing with patch semaphore\n");
    else
        printk(KERN_INFO "mt7921e: ROM MCU firmware-download power state confirmed\n");

    if(download_patch() < 0) {
        printk(KERN_ERR "mt7921e: patch download failed\n");
        return -1;
    }
    if(download_ram() < 0) {
        printk(KERN_ERR "mt7921e: RAM firmware download failed\n");
        return -1;
    }
    printk(KERN_INFO "mt7921e: firmware transferred; polling N9 readiness\n");
    if(mt7921e_wait_firmware_ready(1500U) < 0) {
        printk(KERN_ERR "mt7921e: firmware image transferred but N9 is not ready\n");
        return -1;
    }
    firmware_downloaded = 1;
    printk(KERN_INFO "mt7921e: patch and RAM firmware download completed; N9 ready\n");
    return 0;
}
