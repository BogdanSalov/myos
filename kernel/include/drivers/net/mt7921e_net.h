#ifndef DRIVERS_NET_MT7921E_NET_H
#define DRIVERS_NET_MT7921E_NET_H

#include <types.h>

#define MT7921E_NET_ETH_HEADER_SIZE 14U
#define MT7921E_NET_SNAP_SIZE 8U
#define MT7921E_NET_80211_HEADER_SIZE 26U

/*
 * Convert an Ethernet-II frame into a station-to-AP 802.11 MPDU.
 * The result has the Protected bit set; the caller must submit it through
 * the MT7921E hardware-key CCMP path. seq is the 12-bit 802.11 sequence.
 */
int mt7921e_net_ethernet_to_mpdu(
    const void *ethernet, size_t ethernet_length,
    const uint8_t bssid[6], const uint8_t station[6],
    uint8_t qos, uint16_t sequence,
    void *mpdu, size_t mpdu_capacity, size_t *mpdu_length);

/* Select Protected explicitly; zero is only for an open association. */
int mt7921e_net_ethernet_to_mpdu_mode(
    const void *ethernet, size_t ethernet_length,
    const uint8_t bssid[6], const uint8_t station[6],
    uint8_t qos, uint16_t sequence, int protected_frame,
    void *mpdu, size_t mpdu_capacity, size_t *mpdu_length);

/*
 * Convert a hardware-decrypted AP-to-station 802.11 data MPDU into Ethernet-II.
 * Protected must already be cleared after RXD confirms hardware decryption.
 * A-MSDU and fragmented frames are deliberately rejected.
 */
int mt7921e_net_mpdu_to_ethernet(
    const void *mpdu, size_t mpdu_length,
    const uint8_t bssid[6], const uint8_t station[6],
    void *ethernet, size_t ethernet_capacity, size_t *ethernet_length);

/* Parse an intact, decrypted A-MSDU. Validate every subframe before delivery.
 * The iterator returns 1 for one frame, 0 at end, -1 on invalid input. */
int mt7921e_net_amsdu_begin(const void *mpdu,size_t length,const uint8_t bssid[6],
                            const uint8_t station[6],size_t *offset);
int mt7921e_net_amsdu_next(const void *mpdu,size_t length,size_t *offset,
                           const uint8_t station[6],void *ethernet,size_t capacity,
                           size_t *ethernet_length);

#endif
