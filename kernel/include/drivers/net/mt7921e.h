#ifndef DRIVERS_NET_MT7921E_H
#define DRIVERS_NET_MT7921E_H

#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_assoc.h>
#include <drivers/net/mt7921e_tx.h>
#include <drivers/net/mt7921e_wpa2.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_resources.h>
#include <shared/net/wireless.h>

/* Register the MediaTek MT7921E PCIe device driver. */
void mt7921e_init(void);
/* Called after vfs_mount_boot(), when firmware files can be opened. */
void mt7921e_firmware_init(void);
/* True only after firmware is running and NIC capabilities were validated. */
int mt7921e_is_ready(void);
/* Submit management or station-to-AP EAPOL MPDU using firmware indices. */
int mt7921e_tx_submit_80211(const void *mpdu, size_t mpdu_length,
                            uint16_t wlan_index, uint8_t own_mac_index,
                            uint16_t fixed_rate, int no_ack);
/* Submit a plaintext Protected-bit station data MPDU; hardware applies CCMP. */
int mt7921e_tx_submit_protected_data(const void *mpdu, size_t mpdu_length);
/*
 * Validate AP M1, generate SNonce with the CPU RNG (or reuse snonce_io when
 * reuse_snonce, for a retransmitted M1 with the same ANonce), and transmit
 * M2 through TXQ0. On success the caller receives PTK, the SNonce used and
 * the accepted replay counter; it must protect and erase them appropriately.
 */
int mt7921e_wpa2_send_message2(
    const mt7921e_eapol_key_t *key,
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    uint16_t wlan_index, uint8_t own_mac_index, uint16_t sequence_number,
    int have_previous_replay, uint64_t previous_replay_counter,
    uint64_t *accepted_replay_counter,
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE],
    uint8_t snonce_io[32], int reuse_snonce);

/*
 * Configure the station-side WPA2 worker after 802.11 association has
 * allocated the peer WLAN index and BSS OMAC index. PMK is copied internally.
 */
typedef enum {
    MT7921E_WPA2_STATION_DISABLED = 0,
    MT7921E_WPA2_STATION_WAIT_M1,
    MT7921E_WPA2_STATION_WAIT_M3,
    MT7921E_WPA2_STATION_WAIT_PORT_SECURE,
    MT7921E_WPA2_STATION_SECURED
} mt7921e_wpa2_station_state_t;

int mt7921e_wpa2_station_configure(
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    const mt7921e_resource_handle_t *resources,
    uint16_t association_id, uint8_t qos);
void mt7921e_wpa2_station_reset(void);
mt7921e_wpa2_station_state_t mt7921e_wpa2_station_state(void);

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
    uint8_t wpa2_psk_ccmp;
    mt7921e_ht_info_t ht;
} mt7921e_scan_result_t;

/*
 * Feed a complete 802.11 Beacon or Probe Response MPDU from the data RX path.
 * rx_channel is the channel reported by the RX descriptor (0 if unavailable).
 * Returns 1 when a BSS was recorded, 0 for an unrelated frame, -1 if malformed.
 */
int mt7921e_scan_rx_frame(const void *frame, size_t frame_length,
                          int8_t rssi_dbm, uint8_t rx_channel);
void mt7921e_mgmt_receive(const uint8_t *frame, size_t length,
                          int8_t rssi_dbm, uint8_t channel);
/* The firmware misses beacons of the BSS with this index. */
void mt7921e_beacon_loss(uint8_t bss_index);
uint32_t mt7921e_scan_result_count(void);
int mt7921e_scan_result_get(uint32_t index, mt7921e_scan_result_t *result);
void mt7921e_scan_results_clear(void);

/* Bounded delivery queue for Open System auth and association responses. */
int mt7921e_assoc_rx_dequeue(void *frame, size_t capacity, size_t *frame_length);
uint32_t mt7921e_assoc_rx_dropped(void);

/* Submit one hardware scan; scan completion is reported asynchronously. */
int mt7921e_scan_start(const mt7921e_scan_request_t *request);
mt7921e_scan_status_t mt7921e_scan_status(void);


#endif
