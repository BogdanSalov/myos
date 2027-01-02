/*
 * Connac2 TX descriptors (mt7921e_tx.h): management frames and station-to-AP
 * data, with the constants of the wire format. Which frame may leave without
 * encryption is checked here once more.
 */
#include <types.h>
#include <drivers/net/mt7921e_tx.h>

#define TXD0_TX_BYTES_MASK       0x0000ffffU
#define TXD0_Q_IDX_SHIFT         25U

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

#define TXD5_ADD_BA              (1U << 14)

#define TXD6_FIXED_BW            (1U << 2)
#define TXD6_TX_RATE_SHIFT       16U

#define TXD7_TYPE_SHIFT          20U
#define TXD7_SUB_TYPE_SHIFT      16U

#define IEEE80211_FCTL_TODS      (1U << 8)
#define IEEE80211_FCTL_FROMDS    (1U << 9)
#define IEEE80211_FCTL_PROTECTED (1U << 14)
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

/* IEEE 802.1X packets, also those of the handshake. */
static int is_eapol(const uint8_t *frame, size_t length, size_t header) {
    static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x88, 0x8e };
    if(length < header + sizeof(snap))
        return 0;
    for(size_t i = 0; i < sizeof(snap); i++)
        if(frame[header + i] != snap[i])
            return 0;
    return 1;
}

/* The hardware queues of a WMM set: BK, BE, VI, VO. */
static uint32_t data_queue(uint8_t wmm, uint8_t tid) {
    static const uint8_t queue[8] = { 1, 0, 0, 1, 2, 2, 3, 3 };
    return wmm * 4U + queue[tid & 7U];
}

int mt7921e_txwi_build(uint8_t txd[MT7921E_TXD_SIZE], const void *mpdu, size_t mpdu_length,
                       const mt7921e_tx_info_t *info) {
    if(txd == NULL || mpdu == NULL || info == NULL || mpdu_length < 24U ||
       mpdu_length > TXD0_TX_BYTES_MASK - MT7921E_TXD_SIZE ||
       info->wlan_index > TXD1_WLAN_IDX_MASK || info->own_mac_index > 63U ||
       info->wmm > 3U || info->fixed_rate > 0x3fffU)
        return -1;

    const uint8_t *frame = (const uint8_t *) mpdu;
    uint16_t fc = (uint16_t) frame[0] | ((uint16_t) frame[1] << 8);
    uint8_t type = (uint8_t) ((fc >> 2) & 3U);
    uint8_t subtype = (uint8_t) ((fc >> 4) & 15U);
    size_t header_length = 0;
    uint8_t tid = 0;
    if(tx_frame_header_length(fc, &header_length, &tid) < 0 || header_length > mpdu_length)
        return -1;

    /* A1 is the immediate receiver and determines whether an ACK is needed. */
    int multicast = (frame[4U] & 1U) != 0;
    /* The firmware's WTBL key inserts the CCMP IV and the MIC. */
    int protect = (fc & IEEE80211_FCTL_PROTECTED) != 0U;
    int fixed = type == 0U || multicast;
    int add_block_ack = 0;

    if(type == 2U) {
        if((fc & (IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) != IEEE80211_FCTL_TODS ||
           mpdu_length <= header_length)
            return -1;
        if(!protect && !info->open_network && !is_eapol(frame, mpdu_length, header_length))
            return -1;
        if(tid == 0xffU)
            tid = frame[24U] & 7U;
    } else {
        if(protect && (multicast || info->open_network))
            return -1;
        /* The hardware looks at the agreement of this TID. */
        add_block_ack = subtype == 13U && mpdu_length >= 33U && frame[24U] == 3U && frame[25U] == 0U;
        if(add_block_ack)
            tid = (frame[27U] >> 2) & 7U;
    }

    uint32_t txd_words[8] = {0};
    uint32_t queue = type == 0U ? MT7921E_TX_QUEUE_ALTX0 : data_queue(info->wmm, tid);
    txd_words[0] = (uint32_t)(mpdu_length + MT7921E_TXD_SIZE) |
                   (queue << TXD0_Q_IDX_SHIFT);
    txd_words[1] = TXD1_LONG_FORMAT |
                   ((uint32_t) info->own_mac_index << TXD1_OWN_MAC_SHIFT) |
                   ((uint32_t) tid << TXD1_TID_SHIFT) |
                   TXD1_HDR_FORMAT_80211 |
                   ((uint32_t) (header_length / 2U) << TXD1_HDR_INFO_SHIFT) |
                   info->wlan_index;
    txd_words[2] = ((uint32_t) type << TXD2_FRAME_TYPE_SHIFT) | subtype;
    txd_words[3] = TXD3_REM_TX_COUNT;
    if(fixed) {
        txd_words[2] |= TXD2_FIX_RATE | TXD2_HTC_VALID;
        txd_words[3] |= TXD3_BA_DISABLE;
        txd_words[6] = TXD6_FIXED_BW | ((uint32_t) info->fixed_rate << TXD6_TX_RATE_SHIFT);
    }
    if(multicast)
        txd_words[2] |= TXD2_MULTICAST;
    if(protect)
        txd_words[3] |= TXD3_PROTECT_FRAME;
    if(multicast)
        txd_words[3] |= TXD3_NO_ACK;
    if(add_block_ack)
        txd_words[5] = TXD5_ADD_BA;
    txd_words[7] = ((uint32_t) type << TXD7_TYPE_SHIFT) |
                   ((uint32_t) subtype << TXD7_SUB_TYPE_SHIFT);

    for(unsigned i = 0; i < 8U; i++)
        store_le32(txd + i * 4U, txd_words[i]);
    return 0;
}
