#ifndef DRIVERS_NET_MT7921E_FW_H
#define DRIVERS_NET_MT7921E_FW_H

#include <types.h>

typedef struct {
    uint8_t *data;
    size_t size;
} mt7921e_fw_image_t;

typedef struct {
    mt7921e_fw_image_t patch;
    mt7921e_fw_image_t ram;
} mt7921e_firmware_t;

/* Load and validate MT7961 images from /config/firmware/mediatek. */
int mt7921e_firmware_load(void);
/* Requires initialized MCU transport and active WFDMA engines. */
int mt7921e_firmware_download(void);
/* Apply non-download CLC power/channel tables from the loaded RAM image. */
/* 1 when the requested country is missing, 0 when applied, -1 on failure. */
int mt7921e_firmware_apply_clc(uint64_t chip_cap, const char country[2]);
void mt7921e_firmware_release(void);
const mt7921e_firmware_t *mt7921e_firmware_get(void);

#endif
