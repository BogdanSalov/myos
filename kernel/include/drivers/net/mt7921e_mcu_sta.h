#ifndef DRIVERS_NET_MT7921E_MCU_STA_H
#define DRIVERS_NET_MT7921E_MCU_STA_H

#include <types.h>
#include <drivers/net/mt7921e_assoc.h>
#include <drivers/net/mt7921e_resources.h>

#define MT7921E_MCU_UNI_BSS_INFO_UPDATE 0x02U
#define MT7921E_MCU_UNI_STA_REC_UPDATE  0x03U

#define MT7921E_MCU_CONN_STATE_DISCONNECT 0U
#define MT7921E_MCU_CONN_STATE_CONNECT 1U
#define MT7921E_MCU_CONN_STATE_PORT_SECURE 2U

/* BSS basic conn_state is inverse of the BSS enable request. */
#define MT7921E_MCU_BSS_STATE_CONNECTED    0U
#define MT7921E_MCU_BSS_STATE_DISCONNECTED 1U

#define MT7921E_MCU_STA_REC_BASIC 0U
#define MT7921E_MCU_UNI_BSS_INFO_BASIC 0U

#define MT7921E_MCU_BSS_BASIC_PAYLOAD_SIZE 36U
#define MT7921E_MCU_STA_BASIC_PAYLOAD_SIZE  28U
#define MT7921E_MCU_STA_KEY_V2 17U
#define MT7921E_MCU_STA_KEY_V2_PAYLOAD_SIZE 52U
#define MT7921E_MCU_CIPHER_AES_CCMP 5U
#define MT7921E_MCU_KEY_ACTION_SET 0U

/*
 * STA_REC_WTBL carries a nested WTBL update (generic, RX, header translation
 * TLVs). Without it the hardware WTBL entry has no peer address and no RX
 * valid bit, so protected frames from the AP are never matched to the entry
 * and never decrypted. MUAR 0x0e selects the BSS broadcast/multicast entry.
 */
#define MT7921E_MCU_STA_REC_WTBL 13U
#define MT7921E_MCU_WTBL_RESET_AND_SET 1U
#define MT7921E_MCU_MUAR_BMC 0x0eU
#define MT7921E_MCU_STA_REC_PAYLOAD_MAX 240U
#define MT7921E_MCU_BMC_WTBL_PAYLOAD_SIZE 60U

/* The resource manager supplies firmware-visible identifiers. */
typedef struct {
    uint8_t bss_index;
    uint8_t omac_index;
    uint8_t band_index;
    uint8_t hardware_bss_index;
    uint8_t wmm_index;
    uint8_t active;
    uint8_t connection_state;
    uint8_t dtim_period;
    uint8_t qos;
    uint8_t phy_mode;
    uint8_t phy_mode_ext;
    uint8_t link_index;
    uint8_t channel_band, primary_channel, center_channel, channel_width, spatial_streams;
    uint8_t he;
    uint8_t he_color;       /* BSS color; bit 7 as in the element: disabled */
    uint16_t he_tx_mcs;
    uint16_t wlan_index; /* Interface WTBL entry; used for BMC TX and STA idx. */
    uint16_t beacon_interval;
    uint16_t non_ht_basic_phy;
    uint8_t bssid[6];
} mt7921e_mcu_bss_config_t;

typedef struct {
    uint8_t bss_index;
    uint8_t omac_index;
    uint16_t wlan_index; /* AP peer WTBL entry. */
    uint16_t association_id;
    uint8_t qos;
    uint8_t peer_address[6];
    uint8_t connection_state;
    uint8_t newly_created;
    mt7921e_phy_info_t phy;    /* what both sides can (mt7921e_phy_negotiate) */
    uint8_t band, width;
    uint8_t rcpi;
    uint16_t basic_rates;
    uint16_t legacy_rates;
} mt7921e_mcu_station_config_t;

/* Build complete UNI command payloads, excluding the 48-byte MCU TX header. */
int mt7921e_mcu_build_bss_basic(void *output, size_t capacity,
                                const mt7921e_mcu_bss_config_t *config);
int mt7921e_mcu_build_sta_basic(void *output, size_t capacity,
                                const mt7921e_mcu_station_config_t *config);
/*
 * Full peer STA_REC update: STA_REC_BASIC plus STA_REC_WTBL (reset and set)
 * for CONNECT/DISCONNECT. PORT_SECURE sends STA_REC_BASIC only: a WTBL reset
 * at that point would drop the keys installed after CONNECT.
 */
int mt7921e_mcu_build_sta_rec(void *output, size_t capacity,
                              const mt7921e_mcu_station_config_t *config);
/* WTBL of the interface's broadcast/multicast entry (group key, group RX). */
int mt7921e_mcu_build_bmc_wtbl(void *output, size_t capacity,
                               uint8_t bss_index, uint16_t wlan_index,
                               const uint8_t bssid[6]);
/* Build/install a WPA2 CCMP-128 key for an already-created peer WTBL entry. */
int mt7921e_mcu_build_ccmp_key(void *output, size_t capacity,
                               uint8_t bss_index, uint16_t wlan_index,
                               uint8_t omac_index, uint8_t key_id,
                               const uint8_t key[16]);
int mt7921e_mcu_install_ccmp_key(uint8_t bss_index, uint16_t wlan_index,
                                 uint8_t omac_index, uint8_t key_id,
                                 const uint8_t key[16], uint32_t timeout_ms);

/* Send BSS_INFO_UPDATE / STA_REC_UPDATE and wait for firmware acknowledgement. */
#define MT7921E_MCU_RLM_SIZE 20U
int mt7921e_mcu_build_rlm(void *,size_t,const mt7921e_mcu_bss_config_t *);
/* Only the channel of a connected BSS: after a switch or a change of width. */
int mt7921e_mcu_set_bss_channel(const mt7921e_mcu_bss_config_t *config, uint32_t timeout_ms);
#define MT7921E_MCU_BSS_HE_SIZE 28U
int mt7921e_mcu_build_bss_he(void *output, size_t capacity, const mt7921e_mcu_bss_config_t *config);
#define MT7921E_MCU_MU_EDCA_SIZE 72U
int mt7921e_mcu_build_mu_edca(void *output, size_t capacity, uint8_t bss, uint8_t wmm,
                              const mt7921e_mu_edca_t mu[4]);
int mt7921e_mcu_set_mu_edca(uint8_t bss, uint8_t wmm, const mt7921e_mu_edca_t mu[4],
                            uint32_t timeout_ms);

/* One direction of a Block Ack agreement with the peer. */
typedef struct {
    uint8_t bss_index, omac_index;
    uint16_t wlan_index;
    uint8_t peer[6];
    uint8_t tid;
    uint8_t transmit;       /* we send the A-MPDUs */
    uint8_t enable;
    uint8_t amsdu;
    uint16_t start, window;
} mt7921e_mcu_ba_config_t;
#define MT7921E_MCU_BA_MAX 48U
/* record = 0: the hardware table (WTBL), 1: the station record. */
int mt7921e_mcu_build_block_ack(void *output, size_t capacity,
                                const mt7921e_mcu_ba_config_t *config, int record);
int mt7921e_mcu_set_block_ack(const mt7921e_mcu_ba_config_t *config, uint32_t timeout_ms);
#define MT7921E_MCU_EDCA_SIZE 44U
int mt7921e_mcu_build_edca(void *,size_t,uint8_t,uint8_t,const mt7921e_edca_ac_t[4]);
int mt7921e_mcu_set_edca(uint8_t bss,uint8_t wmm,const mt7921e_edca_ac_t ac[4],uint32_t timeout_ms);
int mt7921e_mcu_configure_bss(const mt7921e_mcu_bss_config_t *config,
                              uint32_t timeout_ms);
int mt7921e_mcu_update_station(const mt7921e_mcu_station_config_t *config,
                               uint32_t timeout_ms);
int mt7921e_mcu_update_bmc(uint8_t bss_index, uint16_t wlan_index,
                           const uint8_t bssid[6], uint32_t timeout_ms);

/* Pure consistency check; it performs no MCU I/O. */
int mt7921e_mcu_association_validate(
    const mt7921e_resource_handle_t *resources,
    const mt7921e_mcu_bss_config_t *bss,
    const mt7921e_mcu_station_config_t *station);

/* Configure BSS then peer STA record; rolls back best-effort on failure. */
int mt7921e_mcu_configure_association(
    const mt7921e_resource_handle_t *resources,
    const mt7921e_mcu_bss_config_t *bss,
    const mt7921e_mcu_station_config_t *station,
    uint32_t timeout_ms);

#endif
