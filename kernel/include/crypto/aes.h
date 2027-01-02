#ifndef CRYPTO_AES_H
#define CRYPTO_AES_H

/*
 * AES-128 on single blocks (FIPS 197) and AES-CMAC (RFC 4493), for Wi-Fi:
 * CCMP, unwrapping of group keys, the MIC of EAPOL-Key frames and of broadcast
 * management frames. Table based: for keys of this machine's own traffic only
 */

#include <types.h>

#define AES128_KEY_SIZE   16U
#define AES_BLOCK_SIZE    16U
#define AES128_ROUND_KEYS 176U

void aes128_expand_key(const uint8_t key[AES128_KEY_SIZE], uint8_t round_keys[AES128_ROUND_KEYS]);
void aes128_encrypt_block(const uint8_t round_keys[AES128_ROUND_KEYS],
                          const uint8_t in[AES_BLOCK_SIZE], uint8_t out[AES_BLOCK_SIZE]);
void aes128_decrypt_block(const uint8_t round_keys[AES128_ROUND_KEYS],
                          const uint8_t in[AES_BLOCK_SIZE], uint8_t out[AES_BLOCK_SIZE]);

typedef struct {
    const void *data;
    size_t length;
} aes_cmac_part_t;
// The MAC of the parts one after another
void aes128_cmac(const uint8_t key[AES128_KEY_SIZE], const aes_cmac_part_t *parts,
                 unsigned count, uint8_t mac[AES_BLOCK_SIZE]);

#endif
