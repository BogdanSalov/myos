#ifndef DRIVERS_NET_MT7921E_ASSOC_H
#define DRIVERS_NET_MT7921E_ASSOC_H
#include <types.h>
#define MT7921E_ASSOC_MAX_RATES 16U
#define MT7921E_ASSOC_RSN_IE_SIZE 22U
typedef struct {
    uint16_t capability;
    uint16_t association_id;
    uint16_t status_code;
    uint8_t has_rsn;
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
int mt7921e_auth_parse_response(const void *frame, size_t frame_length,
                                const uint8_t local[6],
                                const uint8_t bssid[6],
                                uint16_t *status_code);
int mt7921e_assoc_parse_response(const void *frame, size_t frame_length,
                                 const uint8_t local[6],
                                 const uint8_t bssid[6],
                                 int require_wpa2,
                                 mt7921e_assoc_response_t *response);
#endif
