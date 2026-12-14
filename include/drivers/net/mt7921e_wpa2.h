#ifndef DRIVERS_NET_MT7921E_WPA2_H
#define DRIVERS_NET_MT7921E_WPA2_H

#include <types.h>

/* A borrowed view into an unencrypted station-side 802.11 EAPOL-Key MPDU. */
typedef struct {
    const uint8_t *eapol;
    size_t eapol_length;
    const uint8_t *key_data;
    size_t key_data_length;
    uint8_t eapol_version;
    uint8_t descriptor_type;
    uint16_t key_info;
    uint16_t key_length;
    uint64_t replay_counter;
    const uint8_t *nonce;
    const uint8_t *key_iv;
    const uint8_t *key_rsc;
    const uint8_t *key_id;
    const uint8_t *mic;
} mt7921e_eapol_key_t;

/*
 * Extract an EAPOL-Key packet from an AP-to-station 802.11 data MPDU.
 * Supports ordinary and QoS data headers, with or without Address 4.
 * Returns 1 for EAPOL-Key, 0 for other valid data traffic, -1 malformed or
 * unsupported frames. All returned pointers borrow the input MPDU.
 */
int mt7921e_wpa2_parse_rx_key(const void *mpdu, size_t mpdu_length,
                              mt7921e_eapol_key_t *key);

#define MT7921E_EAPOL_KEY_INFO_VERSION_MASK 0x0007U
#define MT7921E_EAPOL_KEY_INFO_PAIRWISE     0x0008U
#define MT7921E_EAPOL_KEY_INFO_INSTALL      0x0040U
#define MT7921E_EAPOL_KEY_INFO_ACK          0x0080U
#define MT7921E_EAPOL_KEY_INFO_MIC          0x0100U
#define MT7921E_EAPOL_KEY_INFO_SECURE       0x0200U
#define MT7921E_EAPOL_KEY_INFO_ENCRYPTED    0x1000U

#endif
