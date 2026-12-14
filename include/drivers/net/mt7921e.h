#ifndef DRIVERS_NET_MT7921E_H
#define DRIVERS_NET_MT7921E_H

#include <drivers/net/mt7921e_mcu.h>

/* Register the MediaTek MT7921E PCIe device driver. */
void mt7921e_init(void);
/* Called after vfs_mount_boot(), when firmware files can be opened. */
void mt7921e_firmware_init(void);
/* True only after firmware is running and NIC capabilities were validated. */
int mt7921e_is_ready(void);
int mt7921e_get_capabilities(mt7921e_mcu_capabilities_t *capabilities);

#define MT7921E_SCAN_MAX_CHANNELS 64U
#define MT7921E_SCAN_MAX_SSIDS     4U
#define MT7921E_SCAN_MAX_SSID_LEN  32U

typedef struct {
    uint8_t band;       /* 1 = 2.4 GHz, 2 = 5 GHz */
    uint8_t channel;
} mt7921e_scan_channel_t;

typedef struct {
    uint8_t length;
    uint8_t data[MT7921E_SCAN_MAX_SSID_LEN];
} mt7921e_scan_ssid_t;

typedef struct {
    uint8_t passive;
    uint8_t ssid_count;
    mt7921e_scan_ssid_t ssids[MT7921E_SCAN_MAX_SSIDS];
    uint8_t channel_count; /* zero selects all firmware/regulatory channels */
    mt7921e_scan_channel_t channels[MT7921E_SCAN_MAX_CHANNELS];
} mt7921e_scan_request_t;

typedef enum {
    MT7921E_SCAN_IDLE = 0,
    MT7921E_SCAN_ACTIVE,
    MT7921E_SCAN_COMPLETE,
    MT7921E_SCAN_FAILED
} mt7921e_scan_status_t;

/* Submit one hardware scan; scan completion is reported asynchronously. */
int mt7921e_scan_start(const mt7921e_scan_request_t *request);
mt7921e_scan_status_t mt7921e_scan_status(void);
uint8_t mt7921e_scan_sequence(void);


#endif
