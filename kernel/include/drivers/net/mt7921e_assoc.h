#ifndef DRIVERS_NET_MT7921E_ASSOC_H
#define DRIVERS_NET_MT7921E_ASSOC_H
#include <types.h>
#define MT7921E_ASSOC_MAX_RATES 16U
#define MT7921E_ASSOC_RSN_IE_SIZE 22U
#define MT7921E_HT_CAP_SIZE 26U
#define MT7921E_HT_MCS_MASK_SIZE 10U
#define MT7921E_HT_CAP_LDPC 0x0001U
#define MT7921E_HT_CAP_40MHZ 0x0002U
#define MT7921E_HT_CAP_SGI20 0x0020U
#define MT7921E_HT_CAP_SGI40 0x0040U

typedef struct {
    uint8_t present;
    uint16_t capability;
    uint8_t ampdu;
    uint8_t mcs[MT7921E_HT_MCS_MASK_SIZE];
    uint8_t primary_channel;
    uint8_t operation;
} mt7921e_ht_info_t;
/* Parse HT IEs (45 and 61); invalid lengths are ignored by callers. */
int mt7921e_ht_parse_ie(mt7921e_ht_info_t *,uint8_t,const uint8_t *,size_t);
/* Build local, conservative HT capability body. Zero means unsupported. */
int mt7921e_ht_local_cap(uint8_t out[MT7921E_HT_CAP_SIZE],uint8_t streams,int rx_ldpc,int wide);
/* Intersect AP MCS and station streams; restrict unsupported capabilities. */
int mt7921e_ht_negotiate(mt7921e_ht_info_t *out,const mt7921e_ht_info_t *peer,
                         uint8_t streams,int tx_ldpc,int wide);
/* The RSNE sent in the association request and in EAPOL message 2. */
extern const uint8_t mt7921e_assoc_rsn_ie[MT7921E_ASSOC_RSN_IE_SIZE];
typedef struct {
    uint16_t cw_min,cw_max,txop;
    uint8_t aifsn,acm;
} mt7921e_edca_ac_t;
int mt7921e_wmm_parse(const uint8_t *ie,size_t length,mt7921e_edca_ac_t out[4]);

typedef struct {
    uint16_t capability;
    uint16_t association_id;
    uint16_t status_code;
    uint8_t has_rsn;
    uint8_t qos;
    mt7921e_ht_info_t ht;
    mt7921e_edca_ac_t edca[4];
} mt7921e_assoc_response_t;
int mt7921e_auth_build_request(void *frame, size_t capacity,
                               const uint8_t destination[6],
                               const uint8_t source[6],
                               const uint8_t bssid[6],
                               uint16_t sequence_number);
int mt7921e_assoc_build_request(void *frame, size_t capacity,
                                const uint8_t destination[6],
                                const uint8_t source[6],
                                const uint8_t bssid[6],
                                uint16_t sequence_number,
                                const void *ssid, size_t ssid_length,
                                const uint8_t *rates, size_t rates_length,
                                uint16_t capability, uint16_t listen_interval);
int mt7921e_assoc_build_request_ht(void *frame,size_t capacity,
    const uint8_t destination[6],const uint8_t source[6],const uint8_t bssid[6],
    uint16_t sequence_number,const void *ssid,size_t ssid_length,
    const uint8_t *rates,size_t rates_length,uint16_t capability,
    uint16_t listen_interval,uint8_t qos,const uint8_t *ht_cap);
int mt7921e_assoc_build_request_qos(void *frame, size_t capacity,
                                const uint8_t destination[6],
                                const uint8_t source[6],
                                const uint8_t bssid[6], uint16_t sequence_number,
                                const void *ssid, size_t ssid_length,
                                const uint8_t *rates, size_t rates_length,
                                uint16_t capability, uint16_t listen_interval,
                                uint8_t qos);
int mt7921e_probe_build_request(void *frame, size_t capacity,
                                const uint8_t source[6],
                                const uint8_t bssid[6],
                                uint16_t sequence_number,
                                const void *ssid, size_t ssid_length,
                                const uint8_t *rates, size_t rates_length);
int mt7921e_auth_parse_response(const void *frame, size_t frame_length,
                                const uint8_t local[6],
                                const uint8_t bssid[6],
                                uint16_t *status_code);
/* RSN element body, excluding the element ID and length. */
int mt7921e_rsn_supports_psk_ccmp(const uint8_t *body, size_t length);
enum mt7921e_assoc_error {
    MT7921E_ASSOC_BAD_HEADER = -1,
    MT7921E_ASSOC_TRUNCATED_IE = -2,
    MT7921E_ASSOC_BAD_RSN = -3,
    MT7921E_ASSOC_BAD_AID = -4,
};

int mt7921e_assoc_parse_response(const void *frame, size_t frame_length,
                                 const uint8_t local[6],
                                 const uint8_t bssid[6],
                                 mt7921e_assoc_response_t *response);
#endif
