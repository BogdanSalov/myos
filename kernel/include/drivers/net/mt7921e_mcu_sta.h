#ifndef DRIVERS_NET_MT7921E_MCU_STA_H
#define DRIVERS_NET_MT7921E_MCU_STA_H

#include <types.h>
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
    uint8_t phy_mode;
    uint8_t phy_mode_ext;
    uint8_t link_index;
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
} mt7921e_mcu_station_config_t;

/* Build complete UNI command payloads, excluding the 48-byte MCU TX header. */
int mt7921e_mcu_build_bss_basic(void *output, size_t capacity,
                                const mt7921e_mcu_bss_config_t *config);
int mt7921e_mcu_build_sta_basic(void *output, size_t capacity,
                                const mt7921e_mcu_station_config_t *config);
/* Build/install a WPA2 CCMP-128 key for an already-created peer WTBL entry. */
int mt7921e_mcu_build_ccmp_key(void *output, size_t capacity,
                               uint8_t bss_index, uint16_t wlan_index,
                               uint8_t omac_index, uint8_t key_id,
                               const uint8_t key[16]);
int mt7921e_mcu_install_ccmp_key(uint8_t bss_index, uint16_t wlan_index,
                                 uint8_t omac_index, uint8_t key_id,
                                 const uint8_t key[16], uint32_t timeout_ms);

/* Send BSS_INFO_UPDATE / STA_REC_UPDATE and wait for firmware acknowledgement. */
int mt7921e_mcu_configure_bss(const mt7921e_mcu_bss_config_t *config,
                              uint32_t timeout_ms);
int mt7921e_mcu_update_station(const mt7921e_mcu_station_config_t *config,
                               uint32_t timeout_ms);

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
