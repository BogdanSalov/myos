#ifndef DRIVERS_NET_MT7921E_WPA2_H
#define DRIVERS_NET_MT7921E_WPA2_H

#include <types.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_rsn.h>

/* A borrowed view into an unencrypted station-side 802.11 EAPOL-Key MPDU. */
typedef struct {
    const uint8_t *eapol;
    size_t eapol_length;
    const uint8_t *key_data;
    size_t key_data_length;
    uint8_t eapol_version;
    uint8_t descriptor_type;
    uint16_t key_info;
    uint16_t key_length;
    uint64_t replay_counter;
    const uint8_t *nonce;
    const uint8_t *key_iv;
    const uint8_t *key_rsc;
    const uint8_t *key_id;
    const uint8_t *mic;
} mt7921e_eapol_key_t;


/*
 * Validate an AP-to-station WPA2 pairwise message 1 before generating M2.
 * When have_previous_replay is set, the new counter must be strictly greater.
 * The ANonce and replay counter are copied out only after all checks pass.
 */
int mt7921e_wpa2_validate_message1(
    const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key, int have_previous_replay,
    uint64_t previous_replay_counter, uint64_t *replay_counter,
    uint8_t anonce[32]);

/*
 * Encapsulate an EAPOL packet in a station-to-AP 802.11 data MPDU using
 * ToDS=1 and LLC/SNAP EtherType 0x888e. Sequence number is the 12-bit
 * 802.11 sequence number, not the sequence-control field.
 */
#define MT7921E_WPA2_80211_HEADER_SIZE 24U
#define MT7921E_WPA2_LLC_HEADER_SIZE 8U
int mt7921e_wpa2_build_eapol_mpdu(
    void *output, size_t capacity,
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    uint16_t sequence_number, const void *eapol, size_t eapol_length);

/*
 * Validate AP message 1, use the caller's fresh SNonce, derive PTK, and build
 * the station-to-AP EAPOL message 2 MPDU. The caller must transmit the
 * returned frame only after this function succeeds and retain PTK securely.
 * Returns MPDU length; all output buffers are wiped on failure.
 */
#define MT7921E_WPA2_M2_MPDU_MAX (MT7921E_WPA2_80211_HEADER_SIZE + MT7921E_WPA2_LLC_HEADER_SIZE + MT7921E_WPA2_EAPOL_M2_MAX)
int mt7921e_wpa2_process_message1(
    const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
    const uint8_t pmk[32], const uint8_t authenticator[6],
    const uint8_t supplicant[6], const uint8_t snonce[32],
    int have_previous_replay, uint64_t previous_replay_counter,
    uint16_t sequence_number,
    void *mpdu, size_t mpdu_capacity, uint64_t *replay_counter,
    uint8_t ptk[64]);

/*
 * Extract an EAPOL-Key packet from an AP-to-station 802.11 data MPDU.
 * Supports ordinary and QoS AP-to-station data headers.
 * Returns 1 for EAPOL-Key, 0 for other valid data traffic, -1 malformed or
 * unsupported frames. All returned pointers borrow the input MPDU.
 */
int mt7921e_wpa2_parse_rx_key(const void *mpdu, size_t mpdu_length,
                              mt7921e_eapol_key_t *key);

/*
 * Validate AP message 3: exact flags, replay progression,
 * EAPOL framing and MIC. previous_replay is the accepted M1.
 */
int mt7921e_wpa2_validate_message3(const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
                                  const uint8_t kck[16],
                                  const uint8_t expected_anonce[32],
                                  uint64_t previous_replay);

/* Message 1 of the group key handshake, after the four-way one. */
int mt7921e_wpa2_validate_group_message1(const mt7921e_rsn_t *rsn, const mt7921e_eapol_key_t *key,
                                         const uint8_t kck[16], uint64_t previous_replay);

typedef struct {
    uint8_t has_gtk, gtk_id;
    uint8_t gtk[16];
    uint64_t gtk_pn;            /* frames up to this one are old */
    uint8_t has_igtk, igtk_id;
    uint8_t igtk[16];
    uint64_t igtk_pn;
    uint8_t rsne_checked;
} mt7921e_wpa2_keys_t;

/*
 * The group keys out of the wrapped key data of a validated message. ap: what
 * the beacon said; message 3 has to repeat its RSNE and RSNXE. NULL for the
 * group key handshake, which has none.
 */
int mt7921e_wpa2_extract_keys(const mt7921e_eapol_key_t *key, const uint8_t kek[16],
                              const mt7921e_rsn_info_t *ap, mt7921e_wpa2_keys_t *keys);

/*
 * Build WPA2 message 4 after M3 MIC/replay validation and successful key
 * installation. M4 echoes the M3 replay counter and carries no key data.
 * Returns the station-to-AP MPDU length; output is wiped on failure.
 */
#define MT7921E_WPA2_M4_EAPOL_SIZE 99U
#define MT7921E_WPA2_M4_MPDU_MAX (MT7921E_WPA2_80211_HEADER_SIZE + MT7921E_WPA2_LLC_HEADER_SIZE + MT7921E_WPA2_M4_EAPOL_SIZE)
int mt7921e_wpa2_build_message4(
    const mt7921e_rsn_t *rsn, const uint8_t kck[16], const uint8_t authenticator[6],
    const uint8_t supplicant[6], uint64_t replay_counter,
    uint16_t sequence_number, void *mpdu, size_t mpdu_capacity);

/* The same for the group key handshake; its Protected bit is set. */
int mt7921e_wpa2_build_group_message2(
    const mt7921e_rsn_t *rsn, const uint8_t kck[16], const uint8_t authenticator[6],
    const uint8_t supplicant[6], uint64_t replay_counter,
    uint16_t sequence_number, void *mpdu, size_t mpdu_capacity);

/* Bounded handoff from the RX poller to the station-handshake worker. */
#define MT7921E_WPA2_RX_QUEUE_DEPTH 4U
#define MT7921E_WPA2_RX_FRAME_MAX 4096U
int mt7921e_wpa2_rx_enqueue(const void *mpdu, size_t mpdu_length);
/* 1 = frame copied, 0 = empty, -1 = invalid, -2 = capacity too small. */
int mt7921e_wpa2_rx_dequeue(void *mpdu, size_t capacity, size_t *mpdu_length);
void mt7921e_wpa2_rx_queue_clear(void);

#define MT7921E_EAPOL_KEY_INFO_VERSION_MASK 0x0007U
#define MT7921E_EAPOL_KEY_INFO_PAIRWISE     0x0008U
#define MT7921E_EAPOL_KEY_INFO_INSTALL      0x0040U
#define MT7921E_EAPOL_KEY_INFO_ACK          0x0080U
#define MT7921E_EAPOL_KEY_INFO_MIC          0x0100U
#define MT7921E_EAPOL_KEY_INFO_SECURE       0x0200U
#define MT7921E_EAPOL_KEY_INFO_ENCRYPTED    0x1000U

#endif
