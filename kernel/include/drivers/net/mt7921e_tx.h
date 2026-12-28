#ifndef DRIVERS_NET_MT7921E_TX_H
#define DRIVERS_NET_MT7921E_TX_H

#include <types.h>

#define MT7921E_TXD_SIZE 32U
#define MT7921E_TXP_SIZE 32U

/* One segment, with a 15-bit ring token and a 12-bit length. */
void mt7921e_txp_build(uint8_t txp[MT7921E_TXP_SIZE], uint16_t token,
                       uint32_t frame_dma, uint16_t frame_length);

#define MT7921E_TX_QUEUE_ALTX0 0x10U

/*
 * Build an MT7921 Connac2 802.11 TXD for management frames or station-to-AP
 * EAPOL data frames. Other data payloads and control frames are rejected.
 *
 * wlan_index and own_mac_index come from validated firmware station/BSS
 * records; fixed_rate is the Connac2 MT_TX_RATE encoding (NSS/mode/index).
 * Management and multicast frames require a caller-selected fixed_rate.
 */
int mt7921e_txwi_build_80211(uint8_t txd[MT7921E_TXD_SIZE],
                             const void *mpdu, size_t mpdu_length,
                             uint16_t wlan_index, uint8_t own_mac_index,
                             uint16_t fixed_rate, int no_ack);

/*
 * Build a TXD for a station-to-AP plaintext data MPDU whose Protected bit is
 * set. The firmware-installed WTBL key performs CCMP insertion/encryption;
 * the caller must choose the pairwise or BMC WLAN index from the destination.
 */
int mt7921e_txwi_build_protected_80211(
    uint8_t txd[MT7921E_TXD_SIZE], const void *mpdu, size_t mpdu_length,
    uint16_t wlan_index, uint8_t own_mac_index);

/* Unencrypted data for an explicitly open station association. */
int mt7921e_txwi_build_open_80211(uint8_t txd[MT7921E_TXD_SIZE],
    const void *mpdu, size_t mpdu_length, uint16_t wlan_index, uint8_t own_mac_index);

#endif
