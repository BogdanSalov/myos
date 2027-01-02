#ifndef DRIVERS_NET_MT7921E_TX_H
#define DRIVERS_NET_MT7921E_TX_H

#include <types.h>

#define MT7921E_TXD_SIZE 32U
#define MT7921E_TXP_SIZE 32U

/* One segment, with a 15-bit ring token and a 12-bit length. */
void mt7921e_txp_build(uint8_t txp[MT7921E_TXP_SIZE], uint16_t token,
                       uint32_t frame_dma, uint16_t frame_length);

#define MT7921E_TX_QUEUE_ALTX0 0x10U

/* What the frame itself doesn't say. */
typedef struct {
    uint16_t wlan_index;        /* station and BSS records of the firmware */
    uint8_t own_mac_index;
    uint8_t wmm;                /* WMM set of the BSS */
    uint8_t open_network;       /* data may leave without encryption */
    /* Connac2 MT_TX_RATE (NSS, mode, index) of management frames; data uses
     * the rate control of the firmware. */
    uint16_t fixed_rate;
} mt7921e_tx_info_t;

/*
 * The 32-byte descriptor of a management frame or of station-to-AP data. The
 * Protected bit of the frame asks for CCMP by the hardware: the body stays
 * plain here, without IV and MIC. -1: the frame is not allowed; above all
 * plain data other than EAPOL outside of an open network.
 */
int mt7921e_txwi_build(uint8_t txd[MT7921E_TXD_SIZE], const void *mpdu, size_t mpdu_length,
                       const mt7921e_tx_info_t *info);

#endif
