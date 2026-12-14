#ifndef DRIVERS_NET_MT7921E_CRYPTO_H
#define DRIVERS_NET_MT7921E_CRYPTO_H

#include <types.h>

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

/* Erase secret material without allowing the compiler to remove the writes. */
void mt7921e_crypto_wipe(void *buffer, size_t length);

#endif
