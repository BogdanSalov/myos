#ifndef CRYPTO_SHA256_H
#define CRYPTO_SHA256_H

/*
 * SHA-256 (FIPS 180-4), HMAC (RFC 2104) and the key derivations of Wi-Fi: the
 * KDF of IEEE 802.11 (12.7.1.7.2) and HKDF-Expand (RFC 5869). HKDF-Extract is
 * HMAC with the salt as the key
 */

#include <types.h>

#define SHA256_BLOCK_SIZE 64U
#define SHA256_HASH_SIZE  32U

typedef struct {
    uint32_t h[8];
    uint64_t bytes;
    uint8_t buf[SHA256_BLOCK_SIZE];
} sha256_state_t;

void sha256_init(sha256_state_t *s);
void sha256_update(sha256_state_t *s, const void *in, size_t len);
// Writes the digest and wipes the state
void sha256_final(sha256_state_t *s, uint8_t out[SHA256_HASH_SIZE]);

typedef struct {
    sha256_state_t inner, outer;
} hmac_sha256_state_t;

void hmac_sha256_init(hmac_sha256_state_t *s, const void *key, size_t key_len);
void hmac_sha256_update(hmac_sha256_state_t *s, const void *in, size_t len);
void hmac_sha256_final(hmac_sha256_state_t *s, uint8_t out[SHA256_HASH_SIZE]);
void hmac_sha256(const void *key, size_t key_len, const void *in, size_t len,
                 uint8_t out[SHA256_HASH_SIZE]);

void kdf_sha256(const void *key, size_t key_len, const char *label,
                const void *context, size_t context_len, uint8_t *out, size_t len);
void hkdf_expand_sha256(const uint8_t key[SHA256_HASH_SIZE], const char *info,
                        uint8_t *out, size_t len);

#endif
