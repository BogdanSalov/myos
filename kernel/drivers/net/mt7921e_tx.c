/*
 * MyOS-owned Connac2 TXD construction for MT7921E.
 *
 * The constants describe the hardware wire format. This deliberately builds
 * only management frames and station-to-AP EAPOL data frames: it is not a
 * general 802.11 data path and does not select firmware station/BSS indices.
 */
#include <types.h>
#include <drivers/net/mt7921e_tx.h>

#define TXD0_TX_BYTES_MASK       0x0000ffffU
#define TXD0_Q_IDX_SHIFT         25U
#define TXD0_Q_IDX_DATA          0U

#define TXD1_LONG_FORMAT         (1U << 31)
#define TXD1_OWN_MAC_SHIFT       24U
#define TXD1_TID_SHIFT           20U
#define TXD1_HDR_FORMAT_80211    (2U << 16)
#define TXD1_HDR_INFO_SHIFT      11U
#define TXD1_WLAN_IDX_MASK       0x000003ffU

#define TXD2_FIX_RATE            (1U << 31)
#define TXD2_HTC_VALID           (1U << 13)
#define TXD2_MULTICAST           (1U << 10)
#define TXD2_FRAME_TYPE_SHIFT    4U

#define TXD3_BA_DISABLE          (1U << 28)
#define TXD3_REM_TX_COUNT        (15U << 11)
#define TXD3_PROTECT_FRAME       (1U << 1)
#define TXD3_NO_ACK              (1U << 0)

#define TXD6_FIXED_BW            (1U << 2)
#define TXD6_TX_RATE_SHIFT       16U

#define TXD7_TYPE_SHIFT          20U
#define TXD7_SUB_TYPE_SHIFT      16U

#define IEEE80211_FCTL_TODS      (1U << 8)
#define IEEE80211_FCTL_FROMDS    (1U << 9)
#define IEEE80211_FCTL_ORDER     (1U << 15)

static void store_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
    p[2] = (uint8_t) (value >> 16);
    p[3] = (uint8_t) (value >> 24);
}

/* Connac2 hardware TXP starts with four little-endian MSDU IDs.
 * Only the first pointer and its corresponding ID are used here. */
void mt7921e_txp_build(uint8_t txp[MT7921E_TXP_SIZE], uint16_t token,
                       uint32_t frame_dma, uint16_t frame_length) {
    for(unsigned i = 0; i < MT7921E_TXP_SIZE; i++)
        txp[i] = 0;
    store_le32(txp, token | (1U << 15)); /* MSDU_ID_VALID */
    store_le32(txp + 8U, frame_dma);
    store_le32(txp + 12U, frame_length | (1U << 15)); /* LEN_LAST */
}

static int tx_frame_header_length(uint16_t fc, size_t *header_length,
                                  uint8_t *tid) {
    uint8_t type = (uint8_t) ((fc >> 2) & 3U);
    uint8_t subtype = (uint8_t) ((fc >> 4) & 15U);
    size_t length = 24U;

    *tid = 0;
    if(type == 0U) {
        if(fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS))
            return -1;
        *header_length = length;
        return 0;
    }
    if(type != 2U)
        return -1; /* control frames are not accepted by this builder */

    if((fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) ==
       (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS))
        length += 6U;
    if(subtype & 8U) {
        length += 2U;
        /* QoS Control TID is extracted after the complete header is bounded. */
        *tid = 0xffU;
        if(fc & IEEE80211_FCTL_ORDER)
            length += 4U;
    }
    *header_length = length;
    return 0;
}

static int txwi_build_80211(uint8_t txd[MT7921E_TXD_SIZE],
                            const void *mpdu, size_t mpdu_length,
                            uint16_t wlan_index, uint8_t own_mac_index,
                            uint16_t fixed_rate, int no_ack,
                            int hardware_protect, int open_data) {
    if(txd == NULL || mpdu == NULL || mpdu_length < 24U ||
       mpdu_length > TXD0_TX_BYTES_MASK - MT7921E_TXD_SIZE ||
       wlan_index > TXD1_WLAN_IDX_MASK || own_mac_index > 63U ||
       fixed_rate > 0x3fffU || (no_ack != 0 && no_ack != 1))
        return -1;

    const uint8_t *frame = (const uint8_t *) mpdu;
    uint16_t fc = (uint16_t) frame[0] | ((uint16_t) frame[1] << 8);
    uint8_t type = (uint8_t) ((fc >> 2) & 3U);
    uint8_t subtype = (uint8_t) ((fc >> 4) & 15U);
    size_t header_length = 0;
    uint8_t tid = 0;
    if(tx_frame_header_length(fc, &header_length, &tid) < 0 ||
       header_length > mpdu_length || header_length / 2U > 31U)
        return -1;

    /* A1 is the immediate receiver and determines whether an ACK is needed. */
    int multicast = (frame[4U] & 1U) != 0;
    int fixed = (type == 0U) || multicast;

    if(type == 2U) {
        if((fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) !=
           IEEE80211_FCTL_TODS || mpdu_length <= header_length)
            return -1;
        static const uint8_t eapol_snap[8] = {
            0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e
        };
        int is_eapol = mpdu_length >= header_length + sizeof(eapol_snap);
        if(is_eapol) {
            is_eapol = 1;
            for(size_t i = 0; i < sizeof(eapol_snap); i++)
                if(frame[header_length + i] != eapol_snap[i]) {
                    is_eapol = 0;
                    break;
                }
        }
        if(hardware_protect) {
            /* Firmware WTBL key offload inserts CCMP IV and MIC itself. */
            if((fc & 0x4000U) == 0U || is_eapol)
                return -1;
        } else {
            if((fc & 0x4000U) != 0U || (!open_data && !is_eapol))
                return -1;
        }
        if(tid == 0xffU) {
            size_t qos_offset = 24U +
                (((fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) ==
                  (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) ? 6U : 0U);
            tid = (uint8_t)(frame[qos_offset] & 0x0fU);
        }
    } else if(hardware_protect || open_data || (fc & 0x4000U)) {
        return -1;
    }

    if(fixed && fixed_rate > 0x3fffU)
        return -1;

    uint32_t txd_words[8] = {0};
    uint32_t queue = type == 0U ? MT7921E_TX_QUEUE_ALTX0 :
                                  TXD0_Q_IDX_DATA;
    txd_words[0] = (uint32_t)(mpdu_length + MT7921E_TXD_SIZE) |
                   (queue << TXD0_Q_IDX_SHIFT);
    txd_words[1] = TXD1_LONG_FORMAT |
                   ((uint32_t) own_mac_index << TXD1_OWN_MAC_SHIFT) |
                   ((uint32_t) (tid & 7U) << TXD1_TID_SHIFT) |
                   TXD1_HDR_FORMAT_80211 |
                   ((uint32_t) (header_length / 2U) <<
                    TXD1_HDR_INFO_SHIFT) |
                   wlan_index;

    txd_words[2] = ((uint32_t) type << TXD2_FRAME_TYPE_SHIFT) |
                   subtype;
    if(fixed)
        txd_words[2] |= TXD2_FIX_RATE | TXD2_HTC_VALID;

    txd_words[3] = TXD3_REM_TX_COUNT;
    if(fixed)
        txd_words[3] |= TXD3_BA_DISABLE;
    if(multicast)
        txd_words[2] |= TXD2_MULTICAST;
    if(hardware_protect)
        txd_words[3] |= TXD3_PROTECT_FRAME;
    if(no_ack || multicast)
        txd_words[3] |= TXD3_NO_ACK;

    /* TXD4/TXD5 carry packet-number and status fields; both are zero here. */
    if(fixed)
        txd_words[6] = TXD6_FIXED_BW |
                       ((uint32_t) fixed_rate << TXD6_TX_RATE_SHIFT);
    txd_words[7] = ((uint32_t) type << TXD7_TYPE_SHIFT) |
                   ((uint32_t) subtype << TXD7_SUB_TYPE_SHIFT);

    for(unsigned i = 0; i < 8U; i++)
        store_le32(txd + i * 4U, txd_words[i]);
    return 0;
}

int mt7921e_txwi_build_80211(uint8_t txd[MT7921E_TXD_SIZE],
                             const void *mpdu, size_t mpdu_length,
                             uint16_t wlan_index, uint8_t own_mac_index,
                             uint16_t fixed_rate, int no_ack) {
    return txwi_build_80211(txd,mpdu,mpdu_length,wlan_index,own_mac_index,
                            fixed_rate,no_ack,0,0);
}

int mt7921e_txwi_build_protected_80211(
    uint8_t txd[MT7921E_TXD_SIZE], const void *mpdu, size_t mpdu_length,
    uint16_t wlan_index, uint8_t own_mac_index) {
    return txwi_build_80211(txd,mpdu,mpdu_length,wlan_index,own_mac_index,
                            0U,0,1,0);
}

/* Explicitly open station data; never used for a WPA2 association. */
int mt7921e_txwi_build_open_80211(uint8_t txd[MT7921E_TXD_SIZE],
    const void *mpdu, size_t mpdu_length, uint16_t wlan_index, uint8_t own_mac_index) {
    return txwi_build_80211(txd,mpdu,mpdu_length,wlan_index,own_mac_index,0U,0,0,1);
}
