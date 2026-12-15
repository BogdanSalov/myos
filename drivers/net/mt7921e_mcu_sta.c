/*
 * MyOS-native Connac2 BSS and station-record payload construction.
 * The byte layouts follow the MT7921 unified MCU interface. Resource indices
 * are validated against the MyOS MT7921 station resource manager.
 */
#include <types.h>
#include <lib/string.h>
#include <drivers/net/mt7921e_mcu_sta.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_crypto.h>

/*
 * Connac2 channel-switch request. For the station join path MyOS currently
 * uses 20 MHz, one primary/center channel, and the single-band PHY (band_idx 0).
 * CHANNEL_SWITCH is EXT_CID 0xed / ext command 0x08.
 */
int mt7921e_mcu_build_channel_switch(
    void *output, size_t capacity, uint8_t band, uint8_t channel,
    uint8_t spatial_streams) {
    if(output == NULL || capacity < MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE ||
       (band != 1U && band != 2U) || spatial_streams == 0U ||
       spatial_streams > 4U)
        return -1;
    if((band == 1U && (channel < 1U || channel > 14U)) ||
       (band == 2U && (channel < 32U || channel > 177U)))
        return -1;

    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE);
    p[0] = channel;             /* control_ch */
    p[1] = channel;             /* center_ch: 20 MHz */
    p[2] = 0U;                  /* CMD_CBW_20MHZ */
    p[3] = spatial_streams;     /* tx_streams_num */
    p[4] = spatial_streams;     /* rx_streams: stream count for CHANNEL_SWITCH */
    p[5] = 0U;                  /* CH_SWITCH_NORMAL */
    p[6] = 0U;                  /* primary PHY band index */
    p[8] = 0U;                  /* CAC case */
    p[9] = 0U;
    p[10] = (uint8_t)(band - 1U); /* MT7921 channel_band: 0=2GHz, 1=5GHz */
    return (int)MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE;
}

int mt7921e_mcu_set_channel(uint8_t band, uint8_t channel,
                            uint8_t spatial_streams, uint32_t timeout_ms) {
    uint8_t payload[MT7921E_MCU_CHANNEL_SWITCH_PAYLOAD_SIZE];
    int length = mt7921e_mcu_build_channel_switch(
        payload, sizeof(payload), band, channel, spatial_streams);
    if(length < 0)
        return -1;
    size_t response_length = 0U;
    int result = mt7921e_mcu_send(0xedU, 0x08U, MT7921E_MCU_F_SET,
                                  payload, (size_t)length, NULL, 0U,
                                  &response_length, timeout_ms);
    memset(payload, 0, sizeof(payload));
    return result;
}

#define STA_KEY_ENTRY_SIZE 36U
#define STA_KEY_TLV_BODY_SIZE 40U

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
       capacity < MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE ||
       !valid_unicast(config->bssid) ||
       !valid_wlan_index(config->wlan_index) ||
       config->omac_index > 63U || config->band_index > 1U ||
       config->active > 1U || config->connection_state > MT7921E_MCU_BSS_STATE_DISCONNECTED ||
       config->phy_mode_ext > 1U ||
       config->beacon_interval == 0U)
        return -1;

    uint8_t *p = (uint8_t *)output;
    memset(p, 0, MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE);

    /* UNI BSS_INFO_UPDATE starts with bss_idx and three reserved bytes. */
    p[0] = config->bss_index;

    /* UNI_BSS_INFO_BASIC (tag 0), length excludes its 4-byte TLV header. */
    put_le16(p + BSS_HEADER_SIZE, MT7921E_MCU_UNI_BSS_INFO_BASIC);
    put_le16(p + BSS_HEADER_SIZE + 2U, 28U);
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
    put_le16(p + STA_HEADER_SIZE + 2U, 16U);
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
    put_le16(p + STA_HEADER_SIZE + 2U, STA_KEY_TLV_BODY_SIZE);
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

#ifdef __MYOS_KERNEL__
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
#endif /* __MYOS_KERNEL__ */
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
