#ifndef CRYPTO_CHACHA_H
#define CRYPTO_CHACHA_H

/*
 * ChaCha20 block function (Bernstein's original layout: 64-bit block counter in
 * words 12-13, 64-bit nonce in words 14-15). The kernel's CRNG output
 */

#include <types.h>

#define CHACHA_KEY_SIZE     32
#define CHACHA_BLOCK_SIZE   64

// out = ChaCha20(key, counter, nonce): 64 bytes of key stream
void chacha20_block(const uint8_t key[CHACHA_KEY_SIZE], uint64_t counter, uint64_t nonce,
                    uint8_t out[CHACHA_BLOCK_SIZE]);

#endif
