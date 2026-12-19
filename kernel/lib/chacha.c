/*
 * ChaCha20 block function (include/crypto/chacha.h)
 */

#include <crypto/chacha.h>

static inline uint32_t rol32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

static inline uint32_t load32(const uint8_t *p) {
    return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

#define QR(a, b, c, d) do { \
        a += b; d = rol32(d ^ a, 16); \
        c += d; b = rol32(b ^ c, 12); \
        a += b; d = rol32(d ^ a, 8); \
        c += d; b = rol32(b ^ c, 7); \
    } while(0)

void chacha20_block(const uint8_t key[CHACHA_KEY_SIZE], uint64_t counter, uint64_t nonce,
                    uint8_t out[CHACHA_BLOCK_SIZE]) {
    uint32_t in[16], x[16];
    in[0] = 0x61707865;     // "expand 32-byte k"
    in[1] = 0x3320646e;
    in[2] = 0x79622d32;
    in[3] = 0x6b206574;
    for(int i = 0; i < 8; i++)
        in[4 + i] = load32(key + i * 4);
    in[12] = (uint32_t) counter;
    in[13] = (uint32_t) (counter >> 32);
    in[14] = (uint32_t) nonce;
    in[15] = (uint32_t) (nonce >> 32);
    for(int i = 0; i < 16; i++)
        x[i] = in[i];
    for(int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for(int i = 0; i < 16; i++) {
        uint32_t v = x[i] + in[i];
        out[i * 4] = (uint8_t) v;
        out[i * 4 + 1] = (uint8_t) (v >> 8);
        out[i * 4 + 2] = (uint8_t) (v >> 16);
        out[i * 4 + 3] = (uint8_t) (v >> 24);
    }
    // The state holds the key
    volatile uint32_t *w = in;
    for(int i = 0; i < 16; i++)
        w[i] = 0;
    w = x;
    for(int i = 0; i < 16; i++)
        w[i] = 0;
}
