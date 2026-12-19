#ifndef CRYPTO_BLAKE2S_H
#define CRYPTO_BLAKE2S_H

/*
 * BLAKE2s (RFC 7693): 32-bit words, digests of 1..32 bytes, optional key of up
 * to 32 bytes (keyed = a PRF/MAC). The kernel's entropy pool is one of these
 */

#include <types.h>

#define BLAKE2S_BLOCK_SIZE  64
#define BLAKE2S_HASH_SIZE   32
#define BLAKE2S_KEY_SIZE    32

typedef struct blake2s_state {
    uint32_t h[8];
    uint32_t t[2];
    uint32_t f[2];
    uint8_t buf[BLAKE2S_BLOCK_SIZE];
    uint32_t buflen;
    uint32_t outlen;
} blake2s_state_t;

void blake2s_init(blake2s_state_t *s, size_t outlen);
void blake2s_init_key(blake2s_state_t *s, size_t outlen, const void *key, size_t keylen);
void blake2s_update(blake2s_state_t *s, const void *in, size_t inlen);
// Writes outlen bytes (from init) and wipes the state
void blake2s_final(blake2s_state_t *s, uint8_t *out);
// One call: out = BLAKE2s-outlen(key, in)
void blake2s(uint8_t *out, const void *in, const void *key, size_t outlen, size_t inlen, size_t keylen);

// Zeros that the compiler may not drop (secrets on the stack)
static inline void memzero_explicit(void *p, size_t n) {
    volatile uint8_t *v = (volatile uint8_t *) p;
    while(n--)
        *v++ = 0;
}

#endif
