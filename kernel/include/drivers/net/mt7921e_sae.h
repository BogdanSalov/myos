#ifndef DRIVERS_NET_MT7921E_SAE_H
#define DRIVERS_NET_MT7921E_SAE_H

#include <types.h>
#include <crypto/p256.h>

/*
 * SAE (802.11 12.4), the password authenticated key exchange of WPA3-Personal,
 * with group 19 (P-256), which every WPA3 device has to support. Both sides
 * send a Commit and a Confirm inside Authentication frames; the "body" below is
 * what follows the algorithm, transaction and status fields of such a frame.
 *
 * The password becomes a point of the curve (PWE) by "hunting and pecking" or,
 * when both sides announce it in the RSNXE, by "hash to element" (H2E).
 */
#define MT7921E_SAE_GROUP        19U
#define MT7921E_SAE_COMMIT_SIZE  (2U + 3U * P256_SIZE)
#define MT7921E_SAE_CONFIRM_SIZE (2U + 32U)
#define MT7921E_SAE_TOKEN_MAX    255U
#define MT7921E_SAE_PMK_SIZE     32U
#define MT7921E_SAE_PMKID_SIZE   16U

typedef struct {
    p256_point_t pwe;
    uint8_t h2e;
    uint8_t rand[P256_SIZE];
    uint8_t scalar[P256_SIZE];
    uint8_t element[2 * P256_SIZE];
    uint8_t peer_scalar[P256_SIZE];
    uint8_t peer_element[2 * P256_SIZE];
    uint8_t kck[32];
    uint8_t pmk[MT7921E_SAE_PMK_SIZE];
    uint8_t pmkid[MT7921E_SAE_PMKID_SIZE];
} mt7921e_sae_t;

/* Derive the PWE. Takes about a millisecond; the time does not depend on the password. */
int mt7921e_sae_init(mt7921e_sae_t *sae, const uint8_t own[6], const uint8_t peer[6],
                     const void *ssid, size_t ssid_length,
                     const void *password, size_t password_length, int h2e);
/* Choose our scalar and element from two random numbers; -1: try other ones. */
int mt7921e_sae_commit(mt7921e_sae_t *sae, const uint8_t rand[P256_SIZE],
                       const uint8_t mask[P256_SIZE]);
/* token: the anti-clogging token the AP asked for, or NULL. Returns the length. */
int mt7921e_sae_build_commit(const mt7921e_sae_t *sae, const uint8_t *token, size_t token_length,
                             uint8_t *body, size_t capacity);
/* The peer's Commit: checks it and derives KCK, PMK and PMKID. */
int mt7921e_sae_process_commit(mt7921e_sae_t *sae, const uint8_t *body, size_t length);
/* The token in the body of a refused Commit; NULL when there is none. */
const uint8_t *mt7921e_sae_find_token(const mt7921e_sae_t *sae, const uint8_t *body,
                                      size_t length, size_t *token_length);
int mt7921e_sae_build_confirm(const mt7921e_sae_t *sae, uint16_t send_confirm,
                              uint8_t body[MT7921E_SAE_CONFIRM_SIZE]);
/* 0: the peer knows the password. */
int mt7921e_sae_check_confirm(const mt7921e_sae_t *sae, const uint8_t *body, size_t length);

#endif
