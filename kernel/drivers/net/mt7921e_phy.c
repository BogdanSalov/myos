/*
 * HT, VHT and HE elements, the choice of the channel width and announced
 * channel switches (mt7921e_phy.h). The capabilities are those Linux sends for
 * this card, except for the longest frames: a receive buffer has 4 KiB.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_phy.h>
#include <drivers/net/mt7921e_regdom.h>

enum {
    EID_CHANNEL_SWITCH = 37, EID_HT_CAP = 45, EID_EXT_CHANNEL_SWITCH = 60, EID_HT_OPERATION = 61,
    EID_VHT_CAP = 191, EID_VHT_OPERATION = 192, EID_EXTENSION = 255,
    EXT_HE_CAP = 35, EXT_HE_OPERATION = 36, EXT_MU_EDCA = 38,
};

static uint16_t phy_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

static void phy_put16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
}

/* ------------------------------------------------------------------------- */
/* Parsing                                                                   */
/* ------------------------------------------------------------------------- */

static int parse_extension(mt7921e_he_info_t *he, const uint8_t *p, size_t n) {
    if(n < 1U)
        return 0;
    uint8_t id = *p++;
    n--;
    if(id == EXT_HE_CAP && n >= 21U) {
        memcpy(he->mac, p, sizeof(he->mac));
        memcpy(he->phy, p + 6, sizeof(he->phy));
        he->rx_mcs = phy_le16(p + 17);
        he->tx_mcs = phy_le16(p + 19);
        he->present = 1;
        return 1;
    }
    if(id == EXT_HE_OPERATION && n >= 6U) {
        he->operation = p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16;
        he->color = p[3];
        he->operating = 1;
        return 1;
    }
    if(id == EXT_MU_EDCA && n >= 13U) {
        for(unsigned i = 0; i < 4U; i++, p += 3) {
            unsigned aci = (p[1] >> 5) & 3U;
            he->mu_edca[aci] = (mt7921e_mu_edca_t) { p[1], p[2], p[3] };
        }
        he->has_mu_edca = 1;
        return 1;
    }
    return 0;
}

int mt7921e_phy_parse(mt7921e_phy_info_t *info, uint8_t id, const uint8_t *p, size_t n) {
    switch(id) {
    case EID_HT_CAP:
        if(n != MT7921E_HT_CAP_SIZE)
            return 0;
        info->ht.capability = phy_le16(p);
        info->ht.ampdu = p[2] & 31U;
        memcpy(info->ht.mcs, p + 3, sizeof(info->ht.mcs));
        info->ht.present = 1;
        return 1;
    case EID_HT_OPERATION:
        if(n != 22U)
            return 0;
        info->ht.primary_channel = p[0];
        info->ht.operation = p[1];
        return 1;
    case EID_VHT_CAP:
        if(n != MT7921E_VHT_CAP_SIZE)
            return 0;
        info->vht.capability = phy_le16(p) | (uint32_t) phy_le16(p + 2) << 16;
        info->vht.rx_mcs = phy_le16(p + 4);
        info->vht.tx_mcs = phy_le16(p + 8);
        info->vht.present = 1;
        return 1;
    case EID_VHT_OPERATION:
        if(n != 5U)
            return 0;
        info->vht.width = p[0];
        return 1;
    case EID_CHANNEL_SWITCH:
        if(n != 3U)
            return 0;
        info->csa = (mt7921e_csa_t) { 1, p[0] == 1U, p[1], p[2] };
        return 1;
    case EID_EXT_CHANNEL_SWITCH:
        if(n != 4U)
            return 0;
        info->csa = (mt7921e_csa_t) { 1, p[0] == 1U, p[2], p[3] };
        return 1;
    case EID_EXTENSION:
        return parse_extension(&info->he, p, n);
    default:
        return 0;
    }
}

int mt7921e_phy_parse_all(mt7921e_phy_info_t *info, const uint8_t *p, size_t length) {
    while(length) {
        if(length < 2U || p[1] + 2U > length)
            return -1;
        mt7921e_phy_parse(info, p[0], p + 2, p[1]);
        length -= p[1] + 2U;
        p += p[1] + 2U;
    }
    return 0;
}

uint8_t mt7921e_phy_generation(const mt7921e_phy_info_t *info) {
    return info->he.present ? 6U : info->vht.present ? 5U : info->ht.present ? 4U : 0U;
}

/* ------------------------------------------------------------------------- */
/* What both sides can                                                       */
/* ------------------------------------------------------------------------- */

static int uses_vht(const mt7921e_phy_limits_t *l, uint8_t band) {
    return l->generation >= 5U && l->vht && band == 2U;
}

static int uses_he(const mt7921e_phy_limits_t *l) {
    return l->generation >= 6U && l->he;
}

/* The map without the streams we don't have; 0 when none is left. */
static uint16_t limit_mcs(uint16_t map, unsigned streams) {
    for(unsigned i = streams; i < 8U; i++)
        map |= (uint16_t) (MT7921E_MCS_NONE << (2U * i));
    return (map & 3U) == MT7921E_MCS_NONE ? 0U : map;
}

void mt7921e_phy_negotiate(mt7921e_phy_info_t *out, const mt7921e_phy_info_t *peer,
                           const mt7921e_phy_limits_t *l, uint8_t band, uint8_t width) {
    memset(out, 0, sizeof(*out));
    unsigned streams = l->streams;
    if(!l->ht || !peer->ht.present || !peer->ht.mcs[0])
        return;
    out->ht = peer->ht;
    if((peer->ht.capability & MT7921E_HT_CAP_SMPS) == 0U)
        streams = 1U;                       /* static spatial multiplexing power save */
    for(unsigned i = streams; i < MT7921E_HT_MCS_MASK_SIZE; i++)
        out->ht.mcs[i] = 0U;
    uint16_t cap = MT7921E_HT_CAP_SMPS | MT7921E_HT_CAP_SGI20;
    if(l->tx_ldpc)
        cap |= MT7921E_HT_CAP_LDPC;
    if(l->tx_stbc)
        cap |= MT7921E_HT_CAP_RX_STBC;      /* what the peer receives, we send */
    if(l->rx_stbc)
        cap |= MT7921E_HT_CAP_TX_STBC;
    if(width != MT7921E_WIDTH_20)
        cap |= MT7921E_HT_CAP_40MHZ | MT7921E_HT_CAP_SGI40;
    out->ht.capability &= cap;

    uint16_t map = limit_mcs(peer->vht.rx_mcs, streams);
    if(uses_vht(l, band) && peer->vht.present && map) {
        out->vht = peer->vht;
        out->vht.rx_mcs = map;
        out->vht.tx_mcs = limit_mcs(peer->vht.tx_mcs, streams);
        uint32_t vht_cap = MT7921E_VHT_CAP_MAX_MPDU | MT7921E_VHT_CAP_AMPDU | MT7921E_VHT_CAP_ANTENNAS;
        if(l->tx_ldpc)
            vht_cap |= MT7921E_VHT_CAP_RXLDPC;
        if(l->tx_stbc)
            vht_cap |= MT7921E_VHT_CAP_RXSTBC;
        if(l->rx_stbc)
            vht_cap |= MT7921E_VHT_CAP_TXSTBC;
        if(width == MT7921E_WIDTH_80)
            vht_cap |= MT7921E_VHT_CAP_SGI80;
        out->vht.capability &= vht_cap;
    }
    map = limit_mcs(peer->he.rx_mcs, streams);
    if(uses_he(l) && peer->he.present && peer->he.operating &&
       (peer->he.rx_mcs & 3U) != MT7921E_MCS_NONE) {
        /* Map 0 is valid here: MCS 0-7 on every stream that is left. */
        out->he = peer->he;
        out->he.rx_mcs = map;
        out->he.tx_mcs = limit_mcs(peer->he.tx_mcs, streams);
    }
}

static int block_allowed(const char country[2], uint8_t band, int first, int last) {
    for(int channel = first; channel <= last; channel += 4)
        if(channel < 1 || mt7921e_reg_channel(country, 1, (mt7921e_scan_channel_t) {
               band, (uint8_t) channel }) < 0)
            return 0;
    return 1;
}

mt7921e_layout_t mt7921e_phy_layout(const mt7921e_phy_info_t *peer, const mt7921e_phy_limits_t *l,
                                    const char country[2], uint8_t band, uint8_t channel) {
    mt7921e_layout_t layout = { MT7921E_WIDTH_20, channel };
    if(!l->ht || l->max_width < MT7921E_WIDTH_40 || !peer->ht.present ||
       !(peer->ht.capability & MT7921E_HT_CAP_40MHZ) || peer->ht.primary_channel != channel ||
       !(peer->ht.operation & 4U))
        return layout;
    int offset = (peer->ht.operation & 3U) == 1U ? 4 : (peer->ht.operation & 3U) == 3U ? -4 : 0;
    int lower = offset < 0 ? channel - 4 : channel;
    if(!offset || !block_allowed(country, band, lower, lower + 4))
        return layout;
    if(band == 2U) {
        /* Pairs and blocks of four are counted from 36 and from 149. */
        int base = channel >= 149 ? 149 : 36, block = (channel - base) / 16 * 16 + base;
        if((lower - base) % 8)
            return layout;
        if(uses_vht(l, band) && l->max_width >= MT7921E_WIDTH_80 && peer->vht.present &&
           peer->vht.width && block_allowed(country, band, block, block + 12))
            return (mt7921e_layout_t) { MT7921E_WIDTH_80, (uint8_t) (block + 6) };
    }
    return (mt7921e_layout_t) { MT7921E_WIDTH_40, (uint8_t) (lower + 2) };
}

/* ------------------------------------------------------------------------- */
/* Our capabilities                                                          */
/* ------------------------------------------------------------------------- */

static void build_ht(uint8_t *p, const mt7921e_phy_limits_t *l) {
    /* No SMPS, short guard intervals, A-MSDUs up to 3839 bytes. */
    uint16_t cap = MT7921E_HT_CAP_SMPS | MT7921E_HT_CAP_SGI20;
    if(l->rx_ldpc)
        cap |= MT7921E_HT_CAP_LDPC;
    if(l->max_width >= MT7921E_WIDTH_40)
        cap |= MT7921E_HT_CAP_40MHZ | MT7921E_HT_CAP_SGI40;
    if(l->tx_stbc && l->streams > 1U)
        cap |= MT7921E_HT_CAP_TX_STBC;
    if(l->rx_stbc)
        cap |= 0x0100U;
    memset(p, 0, MT7921E_HT_CAP_SIZE);
    phy_put16(p, cap);
    p[2] = 3U;                              /* A-MPDUs up to 64 KiB, no gaps needed */
    for(unsigned i = 0; i < l->streams; i++)
        p[3U + i] = 0xffU;
    p[15] = 1U;                             /* the MCS set for sending is the same */
}

static void build_vht(uint8_t *p, const mt7921e_phy_limits_t *l) {
    uint32_t cap = (7U << MT7921E_VHT_CAP_AMPDU_SHIFT) | MT7921E_VHT_CAP_ANTENNAS;
    if(l->rx_ldpc)
        cap |= MT7921E_VHT_CAP_RXLDPC;
    if(l->max_width >= MT7921E_WIDTH_80)
        cap |= MT7921E_VHT_CAP_SGI80;
    cap |= 0x00107000U;                     /* SU and MU beamformee, 4 space-time streams */
    if(l->tx_stbc && l->streams > 1U)
        cap |= MT7921E_VHT_CAP_TXSTBC;
    if(l->rx_stbc)
        cap |= 0x0100U;
    uint16_t map = limit_mcs(0xaaaaU, l->streams);      /* MCS 0-9 */
    memset(p, 0, MT7921E_VHT_CAP_SIZE);
    phy_put16(p, (uint16_t) cap);
    phy_put16(p + 2, (uint16_t) (cap >> 16));
    phy_put16(p + 4, map);
    phy_put16(p + 8, map);
}

/* Returns the length with the extension id. */
static size_t build_he(uint8_t *p, const mt7921e_phy_limits_t *l, uint8_t band) {
    static const uint8_t mac[6] = {
        0x01,       /* HE variant of the HT control field */
        0x08,       /* 16 us of padding after a trigger frame */
        0x00,
        0x1a,       /* operating mode control, longest A-MPDU */
        0x40,       /* A-MSDUs in A-MPDUs */
        0x00,
    };
    /* With the firmware answering sounding frames as a beamformee. */
    uint8_t phy[11] = {
        0x00,       /* width, below */
        0x50,       /* class A device, 1x LTF with 0.8 us */
        0xc2,       /* NDP with 4x LTF, uplink MU-MIMO; STBC below */
        0x12,       /* DCM with QPSK in both directions */
        0x0d,       /* SU beamformee, 4 space-time streams */
        0xc0,       /* feedback for groups of 16 tones */
        0xb3,       /* codebooks, CQI feedback, extended range, PPE thresholds */
        0x06,       /* power boost factor, 4x LTF with 0.8 us */
        0x40,       /* DCM in RUs up to 484 tones */
        0x3f,       /* 1024-QAM in small RUs, full bandwidth SU in MU PPDUs */
        0x00,
    };
    phy[0] = band == 1U ? 0x20U : 0x40U;    /* 242-tone RUs in the wide channels */
    if(l->max_width >= MT7921E_WIDTH_40) {
        phy[0] |= band == 1U ? 0x02U : 0x04U;
        phy[8] |= band == 1U ? 0x02U : 0x00U;
    }
    if(l->rx_ldpc)
        phy[1] |= 0x20U;
    if(l->tx_stbc && l->streams > 1U)
        phy[2] |= 0x04U;
    if(l->rx_stbc)
        phy[2] |= 0x08U;
    uint16_t map = limit_mcs(0xaaaaU, l->streams);      /* MCS 0-11 */
    p[0] = EXT_HE_CAP;
    memcpy(p + 1, mac, sizeof(mac));
    memcpy(p + 7, phy, sizeof(phy));
    phy_put16(p + 18, map);
    phy_put16(p + 20, map);

    /* Padding of 16 us at every size of RU: 6 bits for each of 3 RUs per stream. */
    static const uint8_t pattern[3] = { 0x1c, 0xc7, 0x71 };
    unsigned bits = 7U + 18U * l->streams, bytes = (bits + 7U) / 8U;
    p[22] = (uint8_t) ((l->streams - 1U) | 7U << 3);
    for(unsigned i = 1; i < bytes; i++)
        p[22U + i] = pattern[(i - 1U) % 3U];
    p[22U + bytes - 1U] &= (uint8_t) (0xffU >> (7U - (bits - 1U) % 8U));
    return 22U + bytes;
}

int mt7921e_phy_build(uint8_t *out, size_t capacity, const mt7921e_phy_info_t *peer,
                      const mt7921e_phy_limits_t *l, uint8_t band) {
    size_t n = 0;
    if(!l->ht || !peer->ht.present)
        return 0;
    if(capacity < 2U + MT7921E_HT_CAP_SIZE + 2U + MT7921E_VHT_CAP_SIZE + 2U + 32U)
        return -1;
    out[n++] = EID_HT_CAP;
    out[n++] = MT7921E_HT_CAP_SIZE;
    build_ht(out + n, l);
    n += MT7921E_HT_CAP_SIZE;
    if(uses_vht(l, band) && peer->vht.present) {
        out[n++] = EID_VHT_CAP;
        out[n++] = MT7921E_VHT_CAP_SIZE;
        build_vht(out + n, l);
        n += MT7921E_VHT_CAP_SIZE;
    }
    if(uses_he(l) && peer->he.present) {
        out[n++] = EID_EXTENSION;
        out[n] = (uint8_t) build_he(out + n + 1, l, band);
        n += out[n] + 1U;
    }
    return (int) n;
}
