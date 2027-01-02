#ifndef DRIVERS_NET_MT7921E_H
#define DRIVERS_NET_MT7921E_H

#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_dma.h>
#include <drivers/net/mt7921e_phy.h>
#include <drivers/net/mt7921e_rsn.h>
#include <shared/net/wireless.h>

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


#define MT7921E_SECURITY_WEP  (1U << 0)
#define MT7921E_SECURITY_WPA  (1U << 1)
#define MT7921E_SECURITY_WPA2 (1U << 2)
#define MT7921E_SECURITY_WPA3    (1U << 3)
#define MT7921E_SECURITY_UNKNOWN (1U << 4)

typedef struct {
    uint8_t valid;
    uint8_t bssid[6];
    uint8_t ssid_length;
    uint8_t ssid[MT7921E_SCAN_MAX_SSID_LEN];
    uint8_t band;
    uint8_t channel;
    int8_t rssi_dbm;
    uint8_t security;
    uint16_t beacon_interval;
    uint8_t dtim_period;
    uint16_t capability;
    uint8_t supported_rates[16];
    uint8_t supported_rates_length;
    uint8_t qos;
    mt7921e_rsn_info_t rsn;
    mt7921e_phy_info_t phy;
} mt7921e_scan_result_t;

/*
 * Feed a complete 802.11 Beacon or Probe Response MPDU from the data RX path.
 * rx_channel is the channel reported by the RX descriptor (0 if unavailable).
 * Returns 1 when a BSS was recorded, 0 for an unrelated frame, -1 if malformed.
 */
int mt7921e_scan_rx_frame(const void *frame, size_t frame_length,
                          int8_t rssi_dbm, uint8_t rx_channel);
/* security: of the RX descriptor */
void mt7921e_mgmt_receive(const uint8_t *frame, size_t length, int8_t rssi_dbm, uint8_t channel,
                          const mt7921e_dma_rx_security_t *security);
/* The firmware misses beacons of the BSS with this index. */
void mt7921e_beacon_loss(uint8_t bss_index);
uint32_t mt7921e_scan_result_count(void);
int mt7921e_scan_result_get(uint32_t index, mt7921e_scan_result_t *result);
void mt7921e_scan_results_clear(void);

/* Submit one hardware scan; scan completion is reported asynchronously. */
int mt7921e_scan_start(const mt7921e_scan_request_t *request);
mt7921e_scan_status_t mt7921e_scan_status(void);


#endif
