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
#include <lib/string.h>
#include <drivers/net/mt7921e_fw.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_dma.h>
#include <hal/clock.h>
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
#define MCU_CMD_NIC_POWER_CTRL       0x04U

#define PATCH_SEM_GET               1U
#define PATCH_SEM_RELEASE           0U
#define PATCH_IS_DOWNLOADED         1U
#define PATCH_SEM_ACQUIRED          2U
#define PATCH_SEM_RELEASED          3U

#define PATCH_SEC_TYPE_MASK         0xffffU
#define PATCH_SEC_TYPE_INFO         0x0002U
#define PATCH_SEC_NOT_SUPPORT       0xffffffffU
#define PATCH_SEC_ENC_TYPE_MASK     0xff000000U
#define PATCH_SEC_ENC_AES           0x01000000U
#define PATCH_SEC_ENC_SCRAMBLE      0x02000000U
#define PATCH_SEC_AES_KEY_MASK      0x000000ffU
#define DL_MODE_ENCRYPT             (1U << 0)
#define DL_MODE_KEY_SHIFT           1U
#define DL_MODE_RESET_SEC_IV        (1U << 3)
#define DL_CONFIG_ENCRY_MODE_SEL    (1U << 6)
#define DL_MODE_NEED_RSP            (1U << 31)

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
        if(mt7921e_dma_tx_submit(1, data + offset, chunk) < 0)
            return -1;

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
            return -1;
        }
        offset += chunk;
    }
    return 0;
}

static int send_mcu_request(uint8_t command, const void *payload,
                            size_t payload_length, uint8_t *status,
                            int require_status) {
    uint8_t response[16];
    size_t response_length = 0;
    int ret = mt7921e_mcu_send(command, 0, 0, payload, payload_length,
                               response, sizeof(response), &response_length,
                               3000U);
    if(ret < 0)
        return ret;
    if(response_length == 0) {
        if(status)
            *status = 0;
        return require_status ? -1 : 0;
    }
    if(status)
        *status = response[0];
    return 0;
}

static int patch_semaphore(uint32_t operation, uint8_t *status) {
    uint8_t request[4] = {0};
    write_le32(request, operation);
    return send_mcu_request(MCU_CMD_PATCH_SEMAPHORE, request,
                            sizeof(request), status, 1);
}

static int init_download(uint32_t address, uint32_t length, uint32_t mode,
                         int patch) {
    uint8_t request[12];
    uint8_t status;
    write_le32(request, address);
    write_le32(request + 4, length);
    write_le32(request + 8, mode);
    if(send_mcu_request(patch ? MCU_CMD_PATCH_START :
                               MCU_CMD_TARGET_ADDRESS_LEN,
                        request, sizeof(request), &status, 0) < 0)
        return -1;
    return status == 0 ? 0 : -1;
}

static int finish_patch(void) {
    uint8_t request[4] = {0};
    uint8_t status;
    if(send_mcu_request(MCU_CMD_PATCH_FINISH, request, sizeof(request),
                        &status, 1) < 0)
        return -1;
    return status == 0 ? 0 : -1;
}

static int download_patch(void) {
    const mt7921e_patch_header_t *header =
        (const mt7921e_patch_header_t *) firmware.patch.data;
    uint32_t sections = read_be32(&header->desc.n_region);
    uint8_t sem_status = 0;

    if(patch_semaphore(PATCH_SEM_GET, &sem_status) < 0)
        return -1;
    if(sem_status == PATCH_IS_DOWNLOADED)
        return 0;
    if(sem_status != PATCH_SEM_ACQUIRED)
        return -1;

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
        uint32_t security = read_be32(sec->spec + 8);
        uint32_t mode = DL_MODE_NEED_RSP;
        uint32_t encryption = security & PATCH_SEC_ENC_TYPE_MASK;

        if(security == PATCH_SEC_NOT_SUPPORT) {
            mode = DL_MODE_NEED_RSP;
        } else if(encryption == PATCH_SEC_ENC_AES) {
            mode |= DL_MODE_ENCRYPT |
                    (((security & PATCH_SEC_AES_KEY_MASK) << DL_MODE_KEY_SHIFT) & 0x6U) |
                    DL_MODE_RESET_SEC_IV;
        } else if(encryption == PATCH_SEC_ENC_SCRAMBLE) {
            mode |= DL_MODE_ENCRYPT | DL_CONFIG_ENCRY_MODE_SEL |
                    DL_MODE_RESET_SEC_IV;
        } else if(encryption != 0) {
            goto release;
        }
        if(length > size ||
           init_download(address, length, mode, 1) < 0 ||
           send_firmware_data(firmware.patch.data + offset, length) < 0)
            goto release;
    }
    if(finish_patch() < 0)
        goto release;
    result = 0;

release:
    if(patch_semaphore(PATCH_SEM_RELEASE, &sem_status) < 0 ||
       sem_status != PATCH_SEM_RELEASED)
        result = -1;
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

        if(!(feature & FW_FEATURE_NON_DL)) {
            if(feature & FW_FEATURE_OVERRIDE_ADDR)
                override_address = address;
            if(init_download(address, length, mode,
                             address == 0x200000U || address == 0x900000U) < 0 ||
               send_firmware_data(firmware.ram.data + offset, length) < 0)
                return -1;
        }
        offset += length;
    }

    uint8_t request[8] = {0};
    uint8_t status;
    uint32_t option = override_address ? FW_START_OVERRIDE : 0;
    write_le32(request, option);
    write_le32(request + 4, override_address);
    if(send_mcu_request(MCU_CMD_FW_START, request, sizeof(request),
                        &status, 0) < 0)
        return -1;
    return status == 0 ? 0 : -1;
}

int mt7921e_firmware_download(void) {
    if(!firmware_loaded || firmware_downloaded ||
       !mt7921e_dma_is_prepared())
        return -1;
    /* Restart the ROM MCU into firmware-download mode before polling it. */
    const uint8_t restart_request[4] = {1U, 0U, 0U, 0U};
    if(mt7921e_mcu_send_no_response(MCU_CMD_NIC_POWER_CTRL, 0, 0,
                                    restart_request,
                                    sizeof(restart_request), 1000U) < 0) {
        printk(KERN_ERR "mt7921e: failed to submit NIC power-control restart\n");
        return -1;
    }
    if(mt7921e_wait_firmware_power(1000U) < 0)
        printk(KERN_WARNING "mt7921e: ROM MCU power-on state not observed; attempting patch download\n");
    if(download_patch() < 0) {
        printk(KERN_ERR "mt7921e: patch download failed\n");
        return -1;
    }
    if(download_ram() < 0) {
        printk(KERN_ERR "mt7921e: RAM firmware download failed\n");
        return -1;
    }
    if(mt7921e_wait_firmware_ready(1500U) < 0) {
        printk(KERN_ERR "mt7921e: firmware image transferred but N9 is not ready\n");
        return -1;
    }
    firmware_downloaded = 1;
    printk(KERN_INFO "mt7921e: patch and RAM firmware download completed; N9 ready\n");
    return 0;
}
