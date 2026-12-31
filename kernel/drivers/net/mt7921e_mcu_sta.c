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

/*
 * Connac2 channel-switch request. For the station join path MyOS currently
 * uses 20 MHz, one primary/center channel, and the single-band PHY (band_idx 0).
 * CHANNEL_SWITCH is EXT_CID 0xed / ext command 0x08.
 */
int mt7921e_mcu_build_channel_width(
    void *output, size_t capacity, uint8_t band, uint8_t channel,
    uint8_t center,uint8_t spatial_streams) {
    if(output == NULL || capacity < MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE ||
       (band != 1U && band != 2U) || spatial_streams == 0U ||
       spatial_streams > 4U)
        return -1;
    if((band == 1U && (channel < 1U || channel > 14U)) ||
       (band == 2U && (channel < 32U || channel > 177U)))
        return -1;

    int wide=center!=channel;
    if(wide && (band!=2U || ((int)center-(int)channel!=2 && (int)channel-(int)center!=2)))
        return -1;
    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE);
    p[0] = channel;             /* control_ch */
    p[1] = center;
    p[2] = wide?1U:0U;          /* CMD_CBW_40MHZ or CMD_CBW_20MHZ */
    p[3] = spatial_streams;     /* tx_streams_num */
    p[4] = spatial_streams;     /* rx_streams: stream count for CHANNEL_SWITCH */
    p[5] = 0U;                  /* CH_SWITCH_NORMAL */
    p[6] = 0U;                  /* primary PHY band index */
    p[8] = 0U;                  /* CAC case */
    p[9] = 0U;
    p[10] = (uint8_t)(band - 1U); /* MT7921 channel_band: 0=2GHz, 1=5GHz */
    return (int)MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE;
}

int mt7921e_mcu_build_channel_switch(void *output,size_t capacity,uint8_t band,
                                       uint8_t channel,uint8_t streams) {
    return mt7921e_mcu_build_channel_width(output,capacity,band,channel,channel,streams);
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
int mt7921e_mcu_build_rlm(void *output,size_t capacity,const mt7921e_mcu_bss_config_t *c) {
    if(!output||!c||capacity<MT7921E_MCU_RLM_SIZE||
       (c->channel_band!=1U&&c->channel_band!=2U)||!c->primary_channel||
       !c->spatial_streams||c->spatial_streams>2U)return -1;
    int delta=(int)c->center_channel-c->primary_channel;
    if(delta && (c->channel_band!=2U||(delta!=2&&delta!=-2)))return -1;
    uint8_t *p=output;memset(p,0,MT7921E_MCU_RLM_SIZE);
    p[0]=c->bss_index;put_le16(p+4,2U);put_le16(p+6,16U);
    p[8]=c->primary_channel;p[9]=c->center_channel;p[11]=delta?1U:0U;
    p[12]=c->spatial_streams;p[13]=(uint8_t)((1U<<c->spatial_streams)-1U);
    p[14]=1U;p[15]=delta?4U:0U;p[16]=delta>0?1U:delta<0?3U:0U;
    p[17]=c->channel_band-1U;return MT7921E_MCU_RLM_SIZE;
}

/* CE SET_EDCA uses firmware slot order VI, VO, BE, BK. */
int mt7921e_mcu_build_edca(void *output,size_t capacity,uint8_t bss,uint8_t wmm,
                           const mt7921e_edca_ac_t ac[4]) {
    if(!output||!ac||capacity<MT7921E_MCU_EDCA_SIZE)return -1;
    static const uint8_t map[]={2U,3U,0U,1U};
    uint8_t *p=output;memset(p,0,MT7921E_MCU_EDCA_SIZE);
    for(unsigned i=0;i<4;i++) {
        if(ac[i].cw_min>ac[i].cw_max||ac[i].aifsn<2U||ac[i].aifsn>15U||ac[i].acm>1U)return -1;
        uint8_t *e=p+10U*map[i];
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

int mt7921e_mcu_build_sta_rec(void *output, size_t capacity,
                              const mt7921e_mcu_station_config_t *config) {
    if(!config || capacity < MT7921E_MCU_STA_REC_PAYLOAD_MAX)
        return -1;
    int ht = config->ht.present && config->connection_state == MT7921E_MCU_CONN_STATE_CONNECT;
    if(ht && (!config->qos || (config->band!=1U && config->band!=2U) || !config->ht.mcs[0]))
        return -1;
    int length = mt7921e_mcu_build_sta_basic(output, capacity, config);
    if(length < 0 ||
       config->connection_state == MT7921E_MCU_CONN_STATE_PORT_SECURE)
        return length;

    uint8_t *p = (uint8_t *)output;
    unsigned tlvs=2U;
    if(ht) {
        /* Connac2 STA_REC_HT (9), PHY (21), RA (1), STATE (7). */
        uint8_t *t=p+length;memset(t,0,48U);
        put_le16(t,9U);put_le16(t+2,8U);put_le16(t+4,config->ht.capability);
        t+=8U;put_le16(t,21U);put_le16(t+2,12U);
        put_le16(t+4,config->basic_rates);
        t[6]=(config->band==1U?0x03U:0x08U)|0x10U;
        t[7]=config->ht.ampdu;t[9]=config->rcpi;
        t+=12U;put_le16(t,1U);put_le16(t+2,16U);
        put_le16(t+4,config->legacy_rates);memcpy(t+6,config->ht.mcs,10U);
        t+=16U;put_le16(t,7U);put_le16(t+2,12U);t[8]=2U; /* ASSOC */
        length+=48U;tlvs+=4U;
    }
    uint8_t *wtbl=p+length;
    length += (int)put_sta_wtbl(wtbl, config->wlan_index,
                                config->peer_address, config->omac_index,
                                config->qos, config->association_id,
                                config->connection_state !=
                                MT7921E_MCU_CONN_STATE_DISCONNECT);
    if(ht) {
        uint8_t *t=p+length;memset(t,0,WTBL_HT_SIZE+WTBL_SMPS_SIZE);
        put_le16(t,WTBL_HT);put_le16(t+2,WTBL_HT_SIZE);
        t[4]=1U;t[5]=!!(config->ht.capability&MT7921E_HT_CAP_LDPC);
        t[6]=config->ht.ampdu&3U;t[7]=(config->ht.ampdu>>2)&7U;
        t+=WTBL_HT_SIZE;put_le16(t,WTBL_SMPS);put_le16(t+2,WTBL_SMPS_SIZE);
        t[4]=(config->ht.capability&0x000cU)==0x0004U;
        length+=WTBL_HT_SIZE+WTBL_SMPS_SIZE;
        put_le16(wtbl+2,52U+WTBL_HT_SIZE+WTBL_SMPS_SIZE);
        put_le16(wtbl+6,5U); /* nested count */
    }
    put_le16(p + 2U, (uint16_t)tlvs);
    return length;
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
