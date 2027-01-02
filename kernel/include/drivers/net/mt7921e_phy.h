#ifndef DRIVERS_NET_MT7921E_PHY_H
#define DRIVERS_NET_MT7921E_PHY_H

#include <types.h>

/*
 * The generations of Wi-Fi in the elements of management frames: HT (Wi-Fi 4),
 * VHT (Wi-Fi 5, only 5 GHz) and HE (Wi-Fi 6). What the access point says is
 * parsed into mt7921e_phy_info_t; the driver adds what the card can do and
 * gets the common part, which goes into the records of the firmware.
 */
#define MT7921E_HT_CAP_SIZE 26U
#define MT7921E_HT_MCS_MASK_SIZE 10U
#define MT7921E_HT_CAP_LDPC    0x0001U
#define MT7921E_HT_CAP_40MHZ   0x0002U
#define MT7921E_HT_CAP_SMPS    0x000cU
#define MT7921E_HT_CAP_SGI20   0x0020U
#define MT7921E_HT_CAP_SGI40   0x0040U
#define MT7921E_HT_CAP_TX_STBC 0x0080U
#define MT7921E_HT_CAP_RX_STBC 0x0300U

#define MT7921E_VHT_CAP_SIZE 12U
#define MT7921E_VHT_CAP_MAX_MPDU    0x00000003U
#define MT7921E_VHT_CAP_RXLDPC      0x00000010U
#define MT7921E_VHT_CAP_SGI80       0x00000020U
#define MT7921E_VHT_CAP_TXSTBC      0x00000080U
#define MT7921E_VHT_CAP_RXSTBC      0x00000700U
#define MT7921E_VHT_CAP_AMPDU_SHIFT 23U
#define MT7921E_VHT_CAP_AMPDU       0x03800000U
#define MT7921E_VHT_CAP_ANTENNAS    0x30000000U

/* MCS maps of VHT and HE: two bits per stream, 3 = not supported. */
#define MT7921E_MCS_NONE 3U

enum { MT7921E_WIDTH_20, MT7921E_WIDTH_40, MT7921E_WIDTH_80 };   /* as in the MCU */

typedef struct {
    uint8_t present;
    uint16_t capability;
    uint8_t ampdu;                  /* length exponent, density << 2 */
    uint8_t mcs[MT7921E_HT_MCS_MASK_SIZE];
    uint8_t primary_channel;        /* of the HT operation element; 0: none */
    uint8_t operation;
} mt7921e_ht_info_t;

typedef struct {
    uint8_t present;
    uint32_t capability;
    uint16_t rx_mcs, tx_mcs;
    uint8_t width;                  /* VHT operation: not 0 = 80 MHz and more */
} mt7921e_vht_info_t;

typedef struct {
    uint8_t aifsn_aci, ecw, timer;
} mt7921e_mu_edca_t;

typedef struct {
    uint8_t present;
    uint8_t mac[6], phy[11];
    uint16_t rx_mcs, tx_mcs;        /* up to 80 MHz */
    uint8_t operating;              /* the HE operation element was there */
    uint32_t operation;
    uint8_t color;                  /* as in the element: bit 7 = disabled */
    uint8_t has_mu_edca;
    mt7921e_mu_edca_t mu_edca[4];   /* BE, BK, VI, VO */
} mt7921e_he_info_t;

/* An announced move of the access point to another channel. */
typedef struct {
    uint8_t present, quiet, channel, count;
} mt7921e_csa_t;

typedef struct {
    mt7921e_ht_info_t ht;
    mt7921e_vht_info_t vht;
    mt7921e_he_info_t he;
    mt7921e_csa_t csa;
} mt7921e_phy_info_t;

/* The card and the settings. */
typedef struct {
    uint8_t generation;             /* 4, 5 or 6: nothing newer is used */
    uint8_t ht, vht, he;
    uint8_t max_width;              /* MT7921E_WIDTH_* */
    uint8_t streams;
    uint8_t tx_ldpc, rx_ldpc, tx_stbc, rx_stbc;
} mt7921e_phy_limits_t;

typedef struct {
    uint8_t width, center;
} mt7921e_layout_t;

/* One element; returns 1 when it was of interest and well formed. */
int mt7921e_phy_parse(mt7921e_phy_info_t *info, uint8_t id, const uint8_t *body, size_t length);
/* Everything in a row of elements; -1 when it is cut off. */
int mt7921e_phy_parse_all(mt7921e_phy_info_t *info, const uint8_t *elements, size_t length);

/* The common part of both sides for frames to the access point; generations
 * that one side lacks are not present. The widths of ht and vht follow width. */
void mt7921e_phy_negotiate(mt7921e_phy_info_t *out, const mt7921e_phy_info_t *peer,
                           const mt7921e_phy_limits_t *limits, uint8_t band, uint8_t width);
/*
 * The widest channel both sides use around the primary one, out of blocks that
 * the regulatory domain has completely.
 */
mt7921e_layout_t mt7921e_phy_layout(const mt7921e_phy_info_t *peer, const mt7921e_phy_limits_t *limits,
                                    const char country[2], uint8_t band, uint8_t channel);

/* Capability elements for the association request: HT, VHT, HE as far as the
 * access point has them. Returns the length, -1 when they don't fit. */
int mt7921e_phy_build(uint8_t *out, size_t capacity, const mt7921e_phy_info_t *peer,
                      const mt7921e_phy_limits_t *limits, uint8_t band);
/* 4, 5 or 6; 0 for 802.11a/b/g. */
uint8_t mt7921e_phy_generation(const mt7921e_phy_info_t *info);

#endif
