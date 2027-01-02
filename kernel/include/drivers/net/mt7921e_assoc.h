#ifndef DRIVERS_NET_MT7921E_ASSOC_H
#define DRIVERS_NET_MT7921E_ASSOC_H

#include <types.h>
#include <drivers/net/mt7921e_phy.h>
#include <drivers/net/mt7921e_rsn.h>

/* Management frames of an association: authentication, association, the probe
 * of a silent access point, leaving it, and SA Query of protected networks. */
#define MT7921E_ASSOC_MAX_RATES 16U
/* Everything of an association request, with a long SSID and HE. */
#define MT7921E_ASSOC_REQUEST_MAX 320U

enum { MT7921E_AUTH_OPEN = 0, MT7921E_AUTH_SAE = 3 };

enum {      /* status codes that the join handles */
    MT7921E_STATUS_OK = 0,
    MT7921E_STATUS_TRY_LATER = 30,
    MT7921E_STATUS_TOKEN_NEEDED = 76,
    MT7921E_STATUS_SAE_H2E = 126,
};

#define MT7921E_REASON_LEAVING 3U

typedef struct {
    uint16_t cw_min, cw_max, txop;
    uint8_t aifsn, acm;
} mt7921e_edca_ac_t;

int mt7921e_wmm_parse(const uint8_t *ie, size_t length, mt7921e_edca_ac_t out[4]);

/* An authentication frame; body = what follows the status code (SAE). */
typedef struct {
    uint16_t algorithm, transaction, status;
    const uint8_t *body;
    size_t body_length;
} mt7921e_auth_t;

int mt7921e_auth_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                       uint16_t sequence, const mt7921e_auth_t *auth);
int mt7921e_auth_parse(const void *frame, size_t length, const uint8_t local[6],
                       const uint8_t bssid[6], mt7921e_auth_t *auth);

typedef struct {
    const uint8_t *local, *bssid;
    uint16_t sequence;
    const void *ssid;
    size_t ssid_length;
    const uint8_t *rates;
    size_t rates_length;
    uint16_t capability, listen_interval;
    const mt7921e_rsn_t *rsn;       /* NULL for an open network */
    uint8_t qos;
    const uint8_t *phy;             /* HT, VHT and HE elements */
    size_t phy_length;
    /* Channels for the spectrum management of 5 GHz; may be NULL. */
    const uint8_t *channels;
    size_t channel_count;
} mt7921e_assoc_request_t;

int mt7921e_assoc_build_request(void *frame, size_t capacity, const mt7921e_assoc_request_t *request);

typedef struct {
    uint16_t capability;
    uint16_t association_id;
    uint16_t status_code;
    uint8_t has_rsn;
    uint8_t qos;
    uint32_t comeback;              /* with status 30: try again after so many TU */
    mt7921e_phy_info_t phy;
    mt7921e_edca_ac_t edca[4];
} mt7921e_assoc_response_t;

enum mt7921e_assoc_error {
    MT7921E_ASSOC_BAD_HEADER = -1,
    MT7921E_ASSOC_TRUNCATED_IE = -2,
    MT7921E_ASSOC_BAD_RSN = -3,
    MT7921E_ASSOC_BAD_AID = -4,
};

int mt7921e_assoc_parse_response(const void *frame, size_t length, const uint8_t local[6],
                                 const uint8_t bssid[6], mt7921e_assoc_response_t *response);

int mt7921e_probe_build_request(void *frame, size_t capacity, const uint8_t source[6],
                                const uint8_t bssid[6], uint16_t sequence,
                                const void *ssid, size_t ssid_length,
                                const uint8_t *rates, size_t rates_length);

#define MT7921E_DEAUTH_SIZE 26U
int mt7921e_deauth_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                         uint16_t sequence, uint16_t reason);
/* An action frame to the access point; the Protected bit is set if asked. */
int mt7921e_action_build(void *frame, size_t capacity, const uint8_t local[6], const uint8_t bssid[6],
                         uint16_t sequence, int protect, const uint8_t *body, size_t length);

#endif
