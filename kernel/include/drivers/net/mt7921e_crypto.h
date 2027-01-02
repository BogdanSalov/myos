#ifndef DRIVERS_NET_MT7921E_CRYPTO_H
#define DRIVERS_NET_MT7921E_CRYPTO_H

#include <types.h>
#include <drivers/net/mt7921e_rsn.h>

/*
 * WPA2-Personal key derivation.
 *
 * Derives the 256-bit Pairwise Master Key from an 8..63 byte passphrase
 * and a 1..32 byte SSID using PBKDF2-HMAC-SHA1 with 4096 iterations.
 * The caller owns the output buffer and must erase it when no longer needed.
 */
#define MT7921E_WPA2_PMK_SIZE 32U
#define MT7921E_WPA2_PASSPHRASE_MIN 8U
#define MT7921E_WPA2_PASSPHRASE_MAX 63U

int mt7921e_wpa2_derive_pmk(const void *passphrase, size_t passphrase_length,
                            const void *ssid, size_t ssid_length,
                            uint8_t pmk[MT7921E_WPA2_PMK_SIZE]);

/*
 * Derive the pairwise transient key (KCK || KEK || TK, 48 bytes; WPA2 makes 64)
 * from the PMK and the authenticator/supplicant addresses and nonces. The
 * functions that take an mt7921e_rsn_t follow its AKM: SHA-1 for WPA2, SHA-256
 * and AES-CMAC for the others.
 */
#define MT7921E_WPA2_PTK_SIZE 64U
#define MT7921E_WPA2_KCK_SIZE 16U
int mt7921e_wpa2_derive_ptk(const mt7921e_rsn_t *rsn,
                            const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
                            const uint8_t authenticator[6],
                            const uint8_t supplicant[6],
                            const uint8_t anonce[32],
                            const uint8_t snonce[32],
                            uint8_t ptk[MT7921E_WPA2_PTK_SIZE]);

/*
 * Build an RSN/WPA2 message 2 (supplicant -> authenticator) after the caller
 * has validated message 1. The caller supplies a cryptographically random
 * SNonce. Returns the length of the EAPOL packet: 99 bytes and the elements of
 * rsn as Key Data.
 */
#define MT7921E_WPA2_EAPOL_M2_MAX (99U + 29U)
int mt7921e_wpa2_build_message2(
    const mt7921e_rsn_t *rsn,
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    const uint8_t anonce[32], const uint8_t snonce[32],
    uint64_t replay_counter,
    uint8_t eapol[MT7921E_WPA2_EAPOL_M2_MAX],
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE]);

uint16_t mt7921e_wpa2_key_version(const mt7921e_rsn_t *rsn);
/* EAPOL-Key MIC: HMAC-SHA1 cut to 16 bytes, or AES-CMAC. */
int mt7921e_wpa2_eapol_mic(const mt7921e_rsn_t *rsn,
                           const uint8_t kck[MT7921E_WPA2_KCK_SIZE],
                           const void *eapol, size_t eapol_length,
                           uint8_t mic[16]);
int mt7921e_wpa2_eapol_mic_verify(
    const mt7921e_rsn_t *rsn,
    const uint8_t kck[MT7921E_WPA2_KCK_SIZE], const void *eapol,
    size_t eapol_length, const uint8_t expected_mic[16]);

/* RFC 3394 AES-128 key unwrap; accepts 24..256-byte wrapped data. */
int mt7921e_aes128_key_unwrap(const uint8_t kek[16],
                              const void *wrapped, size_t wrapped_length,
                              void *plaintext, size_t plaintext_capacity,
                              size_t *plaintext_length);

/*
 * CCMP-128 AES-CCM primitive. The caller constructs the 13-byte CCMP nonce
 * and canonical 802.11 AAD; ciphertext output includes the 8-byte MIC.
 * Decrypt authenticates before returning plaintext and wipes it on failure.
 */
#define MT7921E_CCMP128_KEY_SIZE 16U
#define MT7921E_CCMP128_NONCE_SIZE 13U
#define MT7921E_CCMP128_MIC_SIZE 8U
int mt7921e_ccmp128_encrypt(const uint8_t key[MT7921E_CCMP128_KEY_SIZE],
                            const uint8_t nonce[MT7921E_CCMP128_NONCE_SIZE],
                            const void *aad, size_t aad_length,
                            const void *plaintext, size_t plaintext_length,
                            void *ciphertext, size_t ciphertext_capacity);
int mt7921e_ccmp128_decrypt(const uint8_t key[MT7921E_CCMP128_KEY_SIZE],
                            const uint8_t nonce[MT7921E_CCMP128_NONCE_SIZE],
                            const void *aad, size_t aad_length,
                            const void *ciphertext, size_t ciphertext_length,
                            void *plaintext, size_t plaintext_capacity);

/* Erase secret material without allowing the compiler to remove the writes. */
void mt7921e_crypto_wipe(void *buffer, size_t length);

#endif
