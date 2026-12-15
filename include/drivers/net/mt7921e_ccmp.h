#ifndef DRIVERS_NET_MT7921E_CCMP_H
#define DRIVERS_NET_MT7921E_CCMP_H

#include <types.h>
#include <drivers/net/mt7921e_crypto.h>

#define MT7921E_CCMP_HEADER_SIZE 8U
#define MT7921E_CCMP_PN_MAX 0x0000ffffffffffffULL
#define MT7921E_CCMP_TID_COUNT 17U
#define MT7921E_CCMP_NON_QOS_TID 16U

typedef struct {
    uint64_t tx_pn;
    uint64_t rx_pn[MT7921E_CCMP_TID_COUNT];
} mt7921e_ccmp_pn_state_t;

/*
 * Caller serializes access to a PN state. TX PN starts at zero and is
 * incremented before use. RX accepts only strictly increasing PNs per TID.
 */
void mt7921e_ccmp_pn_init(mt7921e_ccmp_pn_state_t *state);
int mt7921e_ccmp_pn_next(mt7921e_ccmp_pn_state_t *state, uint64_t *pn);
int mt7921e_ccmp_pn_accept(mt7921e_ccmp_pn_state_t *state,
                           uint8_t tid, uint64_t pn);

/* Construct/parse the 8-byte ExtIV CCMP-128 header. */
int mt7921e_ccmp_header_build(uint8_t header[MT7921E_CCMP_HEADER_SIZE],
                              uint64_t pn, uint8_t key_id);
int mt7921e_ccmp_header_parse(const uint8_t header[MT7921E_CCMP_HEADER_SIZE],
                              uint64_t *pn, uint8_t *key_id);

/*
 * Derive canonical CCMP nonce and AAD from an unencrypted 802.11 data header.
 * Supports three/four-address data frames and QoS/non-QoS data frames.
 * The frame argument must contain the complete MAC header, not the CCMP body.
 */
int mt7921e_ccmp_frame_parameters(
    const void *frame, size_t frame_length, uint64_t pn,
    uint8_t nonce[MT7921E_CCMP128_NONCE_SIZE],
    uint8_t aad[32], size_t *aad_length, uint8_t *tid);

#endif
