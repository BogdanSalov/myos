/*
 * MyOS-native Connac2 BSS and station-record payload construction.
 * The byte layouts follow the MT7921 unified MCU interface. Resource indices
 * are validated against the MyOS MT7921 station resource manager.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_mcu_sta.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_crypto.h>

/* The distance of the center from the primary channel fits the width. */
static int valid_channel(uint8_t band, uint8_t channel, uint8_t center, uint8_t width) {
    int distance = center > channel ? center - channel : channel - center;
    if(band == 1U ? channel < 1U || channel > 14U : band != 2U || channel < 32U || channel > 177U)
        return 0;
    return width == MT7921E_WIDTH_20 ? distance == 0 :
           width == MT7921E_WIDTH_40 ? distance == 2 :
           width == MT7921E_WIDTH_80 && band == 2U && (distance == 2 || distance == 6);
}

/* Connac2 CHANNEL_SWITCH: EXT_CID 0xed / ext command 0x08, single-band PHY. */
int mt7921e_mcu_build_channel_switch(void *output, size_t capacity, const mt7921e_mcu_channel_t *c) {
    if(output == NULL || capacity < MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE ||
       c->spatial_streams == 0U || c->spatial_streams > 4U ||
       !valid_channel(c->band, c->channel, c->center, c->width))
        return -1;
    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE);
    p[0] = c->channel;          /* control_ch */
    p[1] = c->center;
    p[2] = c->width;            /* CMD_CBW_20MHZ, 40, 80 */
    p[3] = c->spatial_streams;  /* tx_streams_num */
    p[4] = c->spatial_streams;  /* rx_streams: stream count for CHANNEL_SWITCH */
    p[5] = c->listen_only ? 5U : 0U;    /* CH_SWITCH_DFS, CH_SWITCH_NORMAL */
    p[10] = (uint8_t)(c->band - 1U);    /* MT7921 channel_band: 0=2GHz, 1=5GHz */
    return (int)MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE;
}

#define STA_KEY_ENTRY_SIZE 36U

#define BSS_HEADER_SIZE 4U
#define STA_HEADER_SIZE 8U
#define TLV_HEADER_SIZE 4U
#define CONN_TYPE_INFRA_STA 0x00010001U
#define CONN_TYPE_INFRA_AP  0x00010002U
#define EXTRA_INFO_VERSION  0x0001U
#define EXTRA_INFO_NEW      0x0002U

static void put_le16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

/* Separate UNI BSS_INFO_RLM command: keep firmware BSS width in sync with RF. */
int mt7921e_mcu_build_rlm(void *output, size_t capacity, const mt7921e_mcu_bss_config_t *c) {
    if(!output || !c || capacity < MT7921E_MCU_RLM_SIZE || !c->spatial_streams ||
       c->spatial_streams > 2U ||
       !valid_channel(c->channel_band, c->primary_channel, c->center_channel, c->channel_width))
        return -1;
    int wide = c->channel_width != MT7921E_WIDTH_20;
    uint8_t *p = output;
    memset(p, 0, MT7921E_MCU_RLM_SIZE);
    p[0] = c->bss_index;
    put_le16(p + 4, 2U);
    put_le16(p + 6, 16U);
    p[8] = c->primary_channel;
    p[9] = c->center_channel;
    p[11] = c->channel_width;
    p[12] = c->spatial_streams;
    p[13] = (uint8_t) ((1U << c->spatial_streams) - 1U);
    p[14] = 1U;                             /* short slots */
    p[15] = wide ? 4U : 0U;                 /* HT operation: any width */
    p[16] = !wide ? 0U : c->primary_channel < c->center_channel ? 1U : 3U;
    p[17] = c->channel_band - 1U;
    return MT7921E_MCU_RLM_SIZE;
}

/* UNI_BSS_INFO_HE_BASIC (5) and UNI_BSS_INFO_BSS_COLOR (4). */
int mt7921e_mcu_build_bss_he(void *output, size_t capacity, const mt7921e_mcu_bss_config_t *c) {
    if(capacity < MT7921E_MCU_BSS_HE_SIZE)
        return -1;
    uint8_t *p = output;
    memset(p, 0, MT7921E_MCU_BSS_HE_SIZE);
    p[0] = c->bss_index;
    put_le16(p + 4, 5U);
    put_le16(p + 6, 16U);
    put_le16(p + 8, 1023U);                 /* RTS by duration: off */
    p[10] = 4U;                             /* packet extension of 16 us */
    put_le16(p + 12, c->he_tx_mcs);
    put_le16(p + 20, 4U);
    put_le16(p + 22, 8U);
    p[24] = !(c->he_color & 0x80U) && (c->he_color & 63U);
    p[25] = c->he_color & 63U;
    return MT7921E_MCU_BSS_HE_SIZE;
}

/* The firmware's order of the access categories: VI, VO, BE, BK. */
static const uint8_t edca_slot[4] = { 2U, 3U, 0U, 1U };

/* CE SET_MU_EDCA_PARMS. The contention windows stay exponents here. */
int mt7921e_mcu_build_mu_edca(void *output, size_t capacity, uint8_t bss, uint8_t wmm,
                              const mt7921e_mu_edca_t mu[4]) {
    if(capacity < MT7921E_MCU_MU_EDCA_SIZE)
        return -1;
    uint8_t *p = output;
    memset(p, 0, MT7921E_MCU_MU_EDCA_SIZE);
    p[4] = bss;
    p[5] = 1U;
    p[6] = wmm;
    for(unsigned i = 0; i < 4U; i++) {
        uint8_t *e = p + 8U + 8U * edca_slot[i];
        e[0] = mu[i].ecw & 15U;
        e[1] = mu[i].ecw >> 4;
        e[2] = mu[i].aifsn_aci & 15U;
        e[3] = (mu[i].aifsn_aci >> 4) & 1U;
        e[4] = mu[i].timer;
    }
    return MT7921E_MCU_MU_EDCA_SIZE;
}

/* CE SET_EDCA uses firmware slot order VI, VO, BE, BK. */
int mt7921e_mcu_build_edca(void *output,size_t capacity,uint8_t bss,uint8_t wmm,
                           const mt7921e_edca_ac_t ac[4]) {
    if(!output||!ac||capacity<MT7921E_MCU_EDCA_SIZE)return -1;
    uint8_t *p=output;memset(p,0,MT7921E_MCU_EDCA_SIZE);
    for(unsigned i=0;i<4;i++) {
        if(ac[i].cw_min>ac[i].cw_max||ac[i].aifsn<2U||ac[i].aifsn>15U||ac[i].acm>1U)return -1;
        uint8_t *e=p+10U*edca_slot[i];
        put_le16(e,ac[i].cw_min);put_le16(e+2,ac[i].cw_max);
        put_le16(e+4,ac[i].txop);put_le16(e+6,ac[i].aifsn);e[9]=ac[i].acm;
    }
    p[40]=bss;p[41]=1U;p[42]=wmm;return MT7921E_MCU_EDCA_SIZE;
}

static int valid_unicast(const uint8_t address[6]) {
    if(address == NULL || (address[0] & 1U) != 0)
        return 0;
    uint8_t any = 0;
    for(size_t i = 0; i < 6U; i++)
        any |= address[i];
    return any != 0;
}

static int valid_wlan_index(uint16_t index) {
    return index <= 0x03ffU;
}

int mt7921e_mcu_build_bss_basic(void *output, size_t capacity,
                                const mt7921e_mcu_bss_config_t *config) {
    if(output == NULL || config == NULL ||
       capacity < MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE)
        return -1;

    /* Firmware starts an unassociated station with a zero BSSID and interval. */
    static const uint8_t no_bssid[6];
    int idle = config->connection_state == MT7921E_MCU_BSS_STATE_DISCONNECTED &&
               config->beacon_interval == 0U &&
               memcmp(config->bssid, no_bssid, sizeof(no_bssid)) == 0;
    if((!idle && (!valid_unicast(config->bssid) || config->beacon_interval == 0U)) ||
       !valid_wlan_index(config->wlan_index) ||
       config->omac_index > 63U || config->band_index > 1U ||
       config->active > 1U || config->connection_state > MT7921E_MCU_BSS_STATE_DISCONNECTED ||
       config->phy_mode_ext > 1U)
        return -1;

    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE);

    /* UNI BSS_INFO_UPDATE starts with bss_idx and three reserved bytes. */
    p[0] = config->bss_index;

    /* UNI_BSS_INFO_BASIC length includes the TLV header. */
    put_le16(p + BSS_HEADER_SIZE, MT7921E_MCU_UNI_BSS_INFO_BASIC);
    put_le16(p + BSS_HEADER_SIZE + 2U, MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE - BSS_HEADER_SIZE);
    uint8_t *b = p + BSS_HEADER_SIZE + TLV_HEADER_SIZE;
    b[0] = config->active;
    b[1] = config->omac_index;
    b[2] = config->hardware_bss_index;
    b[3] = config->band_index;
    put_le32(b + 4U, CONN_TYPE_INFRA_STA);
    b[8] = config->connection_state;
    b[9] = config->wmm_index;
    memcpy(b + 10U, config->bssid, 6U);
    put_le16(b + 16U, config->wlan_index); /* BMC TX WLAN index. */
    put_le16(b + 18U, config->beacon_interval);
    b[20] = config->dtim_period;
    b[21] = config->phy_mode;
    put_le16(b + 22U, config->wlan_index); /* Station WLAN index. */
    put_le16(b + 24U, config->non_ht_basic_phy);
    b[26] = config->phy_mode_ext;
    b[27] = config->link_index;
    return (int)MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE;
}

int mt7921e_mcu_build_sta_basic(void *output, size_t capacity,
                                const mt7921e_mcu_station_config_t *config) {
    if(output == NULL || config == NULL ||
       capacity < MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE ||
       !valid_unicast(config->peer_address) ||
       !valid_wlan_index(config->wlan_index) ||
       config->omac_index > 63U || config->qos > 1U ||
       config->newly_created > 1U ||
       config->connection_state > MT7921E_MCU_CONN_STATE_PORT_SECURE ||
       (config->connection_state != MT7921E_MCU_CONN_STATE_DISCONNECT &&
        (config->association_id == 0U || config->association_id > 2007U)))
        return -1;

    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE);

    /* sta_req_hdr: BSS, split 11-bit WLAN index, one TLV, append, MUAR. */
    p[0] = config->bss_index;
    p[1] = (uint8_t)config->wlan_index;
    put_le16(p + 2U, 1U);
    p[4] = 1U; /* is_tlv_append */
    p[5] = config->omac_index;
    p[6] = (uint8_t)((config->wlan_index >> 8) & 0x07U);

    /* STA_REC_BASIC, 16-byte body. */
    put_le16(p + STA_HEADER_SIZE, MT7921E_MCU_STA_REC_BASIC);
    put_le16(p + STA_HEADER_SIZE + 2U, MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE - STA_HEADER_SIZE);
    uint8_t *s = p + STA_HEADER_SIZE + TLV_HEADER_SIZE;
    put_le32(s, CONN_TYPE_INFRA_AP);
    s[4] = config->connection_state;
    s[5] = config->qos;
    put_le16(s + 6U, config->association_id);
    memcpy(s + 8U, config->peer_address, 6U);
    uint16_t extra = EXTRA_INFO_VERSION;
    if(config->newly_created &&
       config->connection_state != MT7921E_MCU_CONN_STATE_DISCONNECT)
        extra |= EXTRA_INFO_NEW;
    put_le16(s + 14U, extra);
    return (int)MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE;
}

#define WTBL_HEADER_SIZE     8U
#define WTBL_GENERIC         0U
#define WTBL_HT              2U
#define WTBL_SMPS            13U
#define WTBL_HT_SIZE         12U
#define WTBL_VHT             3U
#define WTBL_VHT_SIZE        12U
#define WTBL_BA              8U
#define WTBL_BA_SIZE         28U
#define WTBL_SET             2U
#define WTBL_SMPS_SIZE       8U
#define WTBL_RX              1U
#define WTBL_HDR_TRANS       6U
#define WTBL_GENERIC_SIZE    20U
#define WTBL_RX_SIZE         12U
#define WTBL_HDR_TRANS_SIZE  8U
#define STA_WTBL_SIZE(enable) (TLV_HEADER_SIZE + WTBL_HEADER_SIZE + \
    ((enable) ? WTBL_GENERIC_SIZE + WTBL_RX_SIZE + WTBL_HDR_TRANS_SIZE : 0U))

/*
 * STA_REC_WTBL as mt76_connac_mcu_sta_cmd() builds it: WTBL_RESET_AND_SET,
 * then (enabled peers) WTBL_GENERIC with the peer address and MUAR, WTBL_RX
 * with RCA1/RCA2/RV so received frames match the entry (and its keys), and
 * WTBL_HDR_TRANS with RX translation off: MyOS parses 802.11 MPDUs itself.
 */
static size_t put_sta_wtbl(uint8_t *t, uint16_t wlan_index,
                           const uint8_t peer[6], uint8_t muar_index,
                           uint8_t qos, uint16_t aid, int enable) {
    size_t length = STA_WTBL_SIZE(enable);
    memset(t, 0, length);
    put_le16(t, MT7921E_MCU_STA_REC_WTBL);
    put_le16(t + 2U, (uint16_t)length);

    uint8_t *w = t + TLV_HEADER_SIZE;  /* wtbl_req_hdr */
    w[0] = (uint8_t)wlan_index;
    w[1] = MT7921E_MCU_WTBL_RESET_AND_SET;
    put_le16(w + 2U, enable ? 3U : 0U);
    w[4] = (uint8_t)((wlan_index >> 8) & 0x07U);
    if(!enable)
        return length;

    uint8_t *g = w + WTBL_HEADER_SIZE;
    put_le16(g, WTBL_GENERIC);
    put_le16(g + 2U, WTBL_GENERIC_SIZE);
    memcpy(g + 4U, peer, 6U);
    g[10] = muar_index;
    g[13] = qos;
    put_le16(g + 16U, aid);            /* partial AID: our AID in station mode */

    uint8_t *r = g + WTBL_GENERIC_SIZE;
    put_le16(r, WTBL_RX);
    put_le16(r + 2U, WTBL_RX_SIZE);
    r[5] = 1U;                         /* rca1 */
    r[6] = 1U;                         /* rca2 */
    r[7] = 1U;                         /* rv */

    uint8_t *h = r + WTBL_RX_SIZE;
    put_le16(h, WTBL_HDR_TRANS);
    put_le16(h + 2U, WTBL_HDR_TRANS_SIZE);
    h[4] = 1U;                         /* to_ds: we are the station */
    h[6] = 1U;                         /* no_rx_trans */
    return length;
}

static uint8_t *put_tlv(uint8_t **p, uint16_t tag, uint16_t length) {
    uint8_t *tlv = *p;
    memset(tlv, 0, length);
    put_le16(tlv, tag);
    put_le16(tlv + 2, length);
    *p += length;
    return tlv;
}

/* Capability bits of STA_REC_HE from those of the HE element. */
static uint32_t he_record_capability(const mt7921e_he_info_t *he) {
    static const struct {
        uint8_t byte, mask, bit;    /* byte: 0-5 MAC, from 6 on PHY */
    } map[] = {
        { 0, 0x01, 0 },             /* HE variant of HT control */
        { 4, 0x04, 1 },             /* bandwidth query reports */
        { 2, 0x08, 2 },             /* buffer status reports */
        { 3, 0x02, 3 },             /* operating mode control */
        { 4, 0x40, 4 },             /* A-MSDU in A-MPDU */
        { 6 + 1, 0x20, 6 },         /* LDPC */
        { 6 + 9, 0x02, 7 },         /* CQI feedback without trigger */
        { 6 + 6, 0x20, 8 },         /* partial bandwidth, extended range */
        { 6 + 2, 0x04, 9 },         /* STBC up to 80 MHz: TX, RX */
        { 6 + 2, 0x08, 10 },
        { 6 + 1, 0x40, 13 },        /* LTF and guard interval combinations */
        { 6 + 7, 0x04, 14 },
        { 6 + 8, 0x10, 15 },
        { 6 + 8, 0x01, 16 },
        { 6 + 2, 0x02, 17 },
        { 6 + 0, 0x60, 18 },        /* 242-tone RU for 20 MHz */
        { 6 + 9, 0x04, 19 },        /* 1024-QAM below 242 tones: TX, RX */
        { 6 + 9, 0x08, 20 },
    };
    uint32_t capability = 0;
    for(unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        uint8_t byte = map[i].byte < 6U ? he->mac[map[i].byte] : he->phy[map[i].byte - 6U];
        if(byte & map[i].mask)
            capability |= 1U << map[i].bit;
    }
    return capability;
}

/* STA_REC_HE (14) and STA_REC_HE_V2 (25). */
static void put_he(uint8_t **p, const mt7921e_he_info_t *he) {
    uint8_t *t = put_tlv(p, 14U, 28U);
    put_le32(t + 4, he_record_capability(he));
    t[8] = (he->mac[1] >> 2) & 3U;          /* padding after a trigger frame */
    t[9] = (he->mac[3] >> 3) & 3U;          /* longer A-MPDUs */
    t[10] = he->phy[0] >> 1;                /* channel widths */
    t[11] = (he->phy[1] >> 4) & 1U;         /* class A */
    t[12] = he->phy[3] & 3U;                /* DCM: TX, RX, largest RU */
    t[13] = (he->phy[3] >> 2) & 1U;
    t[14] = (he->phy[3] >> 3) & 3U;
    t[15] = (he->phy[3] >> 5) & 1U;
    t[16] = he->phy[8] >> 6;
    t[17] = he->phy[1] & 15U;               /* punctured preambles */
    t[18] = 2U;                             /* packet extension of 16 us */
    put_le16(t + 20, he->rx_mcs);

    t = put_tlv(p, 25U, 28U);
    memcpy(t + 4, he->mac, sizeof(he->mac));
    memcpy(t + 10, he->phy, sizeof(he->phy));
    t[21] = 2U;
    put_le16(t + 22, he->rx_mcs);
}

int mt7921e_mcu_build_sta_rec(void *output, size_t capacity,
                              const mt7921e_mcu_station_config_t *config) {
    if(!config || capacity < MT7921E_MCU_STA_REC_PAYLOAD_MAX)
        return -1;
    const mt7921e_ht_info_t *ht_info = &config->phy.ht;
    const mt7921e_vht_info_t *vht = &config->phy.vht;
    int ht = ht_info->present && config->connection_state == MT7921E_MCU_CONN_STATE_CONNECT;
    if(ht && (!config->qos || (config->band != 1U && config->band != 2U) || !ht_info->mcs[0]))
        return -1;
    int length = mt7921e_mcu_build_sta_basic(output, capacity, config);
    if(length < 0 ||
       config->connection_state == MT7921E_MCU_CONN_STATE_PORT_SECURE)
        return length;

    uint8_t *start = (uint8_t *)output, *p = start + length, *t;
    unsigned tlvs = 2U;
    if(ht) {
        t = put_tlv(&p, 9U, 8U);                            /* STA_REC_HT */
        put_le16(t + 4, ht_info->capability);
        if(vht->present) {
            t = put_tlv(&p, 10U, 16U);                      /* STA_REC_VHT */
            put_le32(t + 4, vht->capability);
            put_le16(t + 8, vht->rx_mcs);
            put_le16(t + 10, vht->tx_mcs);
            tlvs++;
        }
        if(config->phy.he.present) {
            put_he(&p, &config->phy.he);
            tlvs += 2U;
        }
        t = put_tlv(&p, 21U, 12U);                          /* STA_REC_PHY */
        put_le16(t + 4, config->basic_rates);
        t[6] = (config->band == 1U ? 0x03U : 0x08U) | 0x10U |
               (vht->present ? 0x20U : 0U) | (config->phy.he.present ? 0x40U : 0U);
        t[7] = ht_info->ampdu;
        t[9] = config->rcpi;
        t = put_tlv(&p, 1U, 16U);                           /* STA_REC_RA */
        put_le16(t + 4, config->legacy_rates);
        memcpy(t + 6, ht_info->mcs, sizeof(ht_info->mcs));
        t = put_tlv(&p, 7U, 12U);                           /* STA_REC_STATE */
        t[8] = 2U;                                          /* associated */
        t[9] = (uint8_t) (config->width | (ht_info->mcs[1] ? 1U : 0U) << 4);
        tlvs += 4U;
    }
    uint8_t *wtbl = p;
    p += put_sta_wtbl(wtbl, config->wlan_index,
                      config->peer_address, config->omac_index,
                      config->qos, config->association_id,
                      config->connection_state !=
                      MT7921E_MCU_CONN_STATE_DISCONNECT);
    if(ht) {
        unsigned nested = 5U;
        uint8_t ampdu = ht_info->ampdu & 3U;
        if(vht->present) {
            uint8_t exponent = (uint8_t) ((vht->capability & MT7921E_VHT_CAP_AMPDU) >>
                                          MT7921E_VHT_CAP_AMPDU_SHIFT);
            ampdu = exponent > ampdu ? exponent : ampdu;
        }
        t = put_tlv(&p, WTBL_HT, WTBL_HT_SIZE);
        t[4] = 1U;
        t[5] = !!(ht_info->capability & MT7921E_HT_CAP_LDPC);
        t[6] = ampdu;
        t[7] = (ht_info->ampdu >> 2) & 7U;
        if(vht->present) {
            t = put_tlv(&p, WTBL_VHT, WTBL_VHT_SIZE);
            t[4] = !!(vht->capability & MT7921E_VHT_CAP_RXLDPC);
            t[6] = 1U;
            nested++;
        }
        t = put_tlv(&p, WTBL_SMPS, WTBL_SMPS_SIZE);
        t[4] = (ht_info->capability & MT7921E_HT_CAP_SMPS) == 0x0004U;
        put_le16(wtbl + 2, (uint16_t) (p - wtbl));
        put_le16(wtbl + 6, (uint16_t) nested);
    }
    put_le16(start + 2U, (uint16_t)tlvs);
    return (int) (p - start);
}

int mt7921e_mcu_build_block_ack(void *output, size_t capacity,
                                const mt7921e_mcu_ba_config_t *c, int record) {
    if(capacity < MT7921E_MCU_BA_MAX || !valid_wlan_index(c->wlan_index) || c->tid > 7U ||
       c->window > 256U || c->start > 0x0fffU)
        return -1;
    uint8_t *start = output, *p = start + STA_HEADER_SIZE;
    uint8_t type = c->transmit ? 1U : 2U;
    memset(start, 0, STA_HEADER_SIZE);
    start[0] = c->bss_index;
    start[1] = (uint8_t) c->wlan_index;
    put_le16(start + 2, 1U);
    start[4] = 1U;
    start[5] = c->omac_index;
    start[6] = (uint8_t) ((c->wlan_index >> 8) & 7U);
    if(record) {
        uint8_t *t = put_tlv(&p, 6U, 12U);                  /* STA_REC_BA */
        t[4] = c->tid;
        t[5] = type;
        t[6] = c->amsdu;
        t[7] = (uint8_t) (c->enable ? 1U << c->tid : 0U);
        put_le16(t + 8, c->start);
        put_le16(t + 10, c->window);
        return (int) (p - start);
    }
    uint8_t *t = put_tlv(&p, MT7921E_MCU_STA_REC_WTBL,
                         TLV_HEADER_SIZE + WTBL_HEADER_SIZE + WTBL_BA_SIZE);
    t[4] = (uint8_t) c->wlan_index;
    t[5] = WTBL_SET;
    put_le16(t + 6, 1U);
    t[8] = (uint8_t) ((c->wlan_index >> 8) & 7U);
    t += TLV_HEADER_SIZE + WTBL_HEADER_SIZE;
    put_le16(t, WTBL_BA);
    put_le16(t + 2, WTBL_BA_SIZE);
    t[4] = c->tid;
    t[5] = type;
    if(c->transmit) {
        put_le16(t + 8, c->enable ? c->start : 0U);
        t[10] = c->enable;
    } else {
        memcpy(t + 14, c->peer, 6U);
        t[20] = c->tid;
        t[22] = 1U;                                         /* reset the scoreboard */
    }
    put_le16(t + 12, c->enable ? c->window : 0U);
    return (int) (p - start);
}

int mt7921e_mcu_build_bmc_wtbl(void *output, size_t capacity,
                               uint8_t bss_index, uint16_t wlan_index,
                               const uint8_t bssid[6]) {
    if(output == NULL || capacity < MT7921E_MCU_BMC_WTBL_PAYLOAD_SIZE ||
       !valid_unicast(bssid) || wlan_index == 0U ||
       !valid_wlan_index(wlan_index))
        return -1;

    /* No STA_REC_BASIC: firmware owns the broadcast entry's record. */
    uint8_t *p = (uint8_t *)output;
    memset(p, 0, STA_HEADER_SIZE);
    p[0] = bss_index;
    p[1] = (uint8_t)wlan_index;
    put_le16(p + 2U, 1U);
    p[4] = 1U;
    p[5] = MT7921E_MCU_MUAR_BMC;
    p[6] = (uint8_t)((wlan_index >> 8) & 0x07U);
    /* Connac2 station mode: the BMC entry's peer is the BSSID. */
    return (int)(STA_HEADER_SIZE +
                 put_sta_wtbl(p + STA_HEADER_SIZE, wlan_index, bssid,
                              MT7921E_MCU_MUAR_BMC, 0U, 0U, 1));
}


int mt7921e_mcu_build_ccmp_key(void *output, size_t capacity,
                               uint8_t bss_index, uint16_t wlan_index,
                               uint8_t omac_index, uint8_t key_id,
                               const uint8_t key[16]) {
    if(output == NULL || key == NULL ||
       capacity < MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE ||
       wlan_index == 0U || !valid_wlan_index(wlan_index) ||
       omac_index > 63U || key_id > 3U)
        return -1;

    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE);

    /* sta_req_hdr: peer WTBL index split across bytes 1 and 6. */
    p[0] = bss_index;
    p[1] = (uint8_t)wlan_index;
    put_le16(p + 2U, 1U); /* exactly one STA_REC_KEY_V2 TLV */
    p[4] = 1U;             /* append TLV */
    p[5] = omac_index;
    p[6] = (uint8_t)((wlan_index >> 8) & 0x07U);

    /* STA_REC_KEY_V2: 40-byte body with one 36-byte sec_key entry. */
    put_le16(p + STA_HEADER_SIZE, MT7921E_MCU_STA_KEY_V2);
    put_le16(p + STA_HEADER_SIZE + 2U, MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE - STA_HEADER_SIZE);
    uint8_t *sec = p + STA_HEADER_SIZE + TLV_HEADER_SIZE;
    sec[0] = MT7921E_MCU_KEY_ACTION_SET;
    sec[1] = 1U; /* one cipher */
    uint8_t *entry = sec + 4U;
    entry[0] = MT7921E_MCU_CIPHER_AES_CCMP;
    entry[1] = STA_KEY_ENTRY_SIZE;
    entry[2] = key_id;
    entry[3] = 16U;
    memcpy(entry + 4U, key, 16U);
    return (int)MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE;
}

int mt7921e_mcu_install_ccmp_key(uint8_t bss_index, uint16_t wlan_index,
                                 uint8_t omac_index, uint8_t key_id,
                                 const uint8_t key[16], uint32_t timeout_ms) {
    uint8_t payload[MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE];
    int result = mt7921e_mcu_build_ccmp_key(
        payload, sizeof(payload), bss_index, wlan_index,
        omac_index, key_id, key);
    if(result < 0) {
        mt7921e_crypto_wipe(payload, sizeof(payload));
        return -1;
    }
    result = mt7921e_mcu_send_uni(MT7921E_MCU_UNI_STA_REC_UPDATE,
                                  MT7921E_MCU_F_SET, payload,
                                  (size_t)result, timeout_ms);
    mt7921e_crypto_wipe(payload, sizeof(payload));
    return result;
}
/*
 * BSS basic references the interface WTBL entry; STA_REC references the AP peer WTBL entry. A stale resource
 * handle, mismatched BSS, or peer MAC mismatch must never reach the MCU.
 */
int mt7921e_mcu_association_validate(
    const mt7921e_resource_handle_t *resources,
    const mt7921e_mcu_bss_config_t *bss,
    const mt7921e_mcu_station_config_t *station) {
    if(resources == NULL || bss == NULL || station == NULL ||
       !mt7921e_resources_valid(resources))
        return -1;
    if(bss->bss_index != resources->bss_index ||
       bss->omac_index != resources->omac_index ||
       bss->hardware_bss_index != resources->bss_index ||
       bss->wmm_index != (uint8_t)(resources->bss_index % MT7921E_RESOURCE_BSS_SPACE) ||
       bss->wlan_index != resources->interface_wlan_index ||
       station->bss_index != resources->bss_index ||
       station->omac_index != resources->omac_index ||
       station->wlan_index != resources->station_wlan_index ||
       station->connection_state != MT7921E_MCU_CONN_STATE_CONNECT ||
       !bss->active ||
       bss->connection_state != MT7921E_MCU_BSS_STATE_CONNECTED ||
       memcmp(bss->bssid, station->peer_address, 6U) != 0)
        return -1;
    return 0;
}
