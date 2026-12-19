/*
 * BLAKE2s, RFC 7693 (include/crypto/blake2s.h). Plain C on 32-bit words: the
 * kernel has no SSE
 */

#include <crypto/blake2s.h>
#include <shared/string.h>

static const uint32_t blake2s_iv[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19
};

static const uint8_t blake2s_sigma[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

static inline uint32_t ror32(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

static inline uint32_t load32(const uint8_t *p) {
    return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

#define G(a, b, c, d, x, y) do { \
        a = a + b + x; d = ror32(d ^ a, 16); \
        c = c + d;     b = ror32(b ^ c, 12); \
        a = a + b + y; d = ror32(d ^ a, 8); \
        c = c + d;     b = ror32(b ^ c, 7); \
    } while(0)

static void compress(blake2s_state_t *s, const uint8_t block[BLAKE2S_BLOCK_SIZE]) {
    uint32_t m[16], v[16];
    for(int i = 0; i < 16; i++)
        m[i] = load32(block + i * 4);
    for(int i = 0; i < 8; i++) {
        v[i] = s->h[i];
        v[i + 8] = blake2s_iv[i];
    }
    v[12] ^= s->t[0];
    v[13] ^= s->t[1];
    v[14] ^= s->f[0];
    v[15] ^= s->f[1];
    for(int r = 0; r < 10; r++) {
        const uint8_t *z = blake2s_sigma[r];
        G(v[0], v[4], v[8], v[12], m[z[0]], m[z[1]]);
        G(v[1], v[5], v[9], v[13], m[z[2]], m[z[3]]);
        G(v[2], v[6], v[10], v[14], m[z[4]], m[z[5]]);
        G(v[3], v[7], v[11], v[15], m[z[6]], m[z[7]]);
        G(v[0], v[5], v[10], v[15], m[z[8]], m[z[9]]);
        G(v[1], v[6], v[11], v[12], m[z[10]], m[z[11]]);
        G(v[2], v[7], v[8], v[13], m[z[12]], m[z[13]]);
        G(v[3], v[4], v[9], v[14], m[z[14]], m[z[15]]);
    }
    for(int i = 0; i < 8; i++)
        s->h[i] ^= v[i] ^ v[i + 8];
    memzero_explicit(m, sizeof(m));
    memzero_explicit(v, sizeof(v));
}

static void add_counter(blake2s_state_t *s, uint32_t n) {
    s->t[0] += n;
    if(s->t[0] < n)
        s->t[1]++;
}

void blake2s_init_key(blake2s_state_t *s, size_t outlen, const void *key, size_t keylen) {
    if(outlen == 0 || outlen > BLAKE2S_HASH_SIZE)
        outlen = BLAKE2S_HASH_SIZE;
    if(keylen > BLAKE2S_KEY_SIZE)
        keylen = BLAKE2S_KEY_SIZE;
    memset(s, 0, sizeof(*s));
    memcpy(s->h, blake2s_iv, sizeof(s->h));
    // Parameter block: digest length, key length, fanout 1, depth 1
    s->h[0] ^= 0x01010000 ^ ((uint32_t) keylen << 8) ^ (uint32_t) outlen;
    s->outlen = (uint32_t) outlen;
    if(keylen) {
        // The key is the first block, zero padded
        memcpy(s->buf, key, keylen);
        s->buflen = BLAKE2S_BLOCK_SIZE;
    }
}

void blake2s_init(blake2s_state_t *s, size_t outlen) {
    blake2s_init_key(s, outlen, NULL, 0);
}

void blake2s_update(blake2s_state_t *s, const void *in, size_t inlen) {
    const uint8_t *p = (const uint8_t *) in;
    while(inlen) {
        // A full buffer is compressed only once more input comes: the last
        // block must go through final() with the last-block flag
        if(s->buflen == BLAKE2S_BLOCK_SIZE) {
            add_counter(s, BLAKE2S_BLOCK_SIZE);
            compress(s, s->buf);
            s->buflen = 0;
        }
        size_t n = BLAKE2S_BLOCK_SIZE - s->buflen;
        if(n > inlen)
            n = inlen;
        memcpy(s->buf + s->buflen, p, n);
        s->buflen += (uint32_t) n;
        p += n;
        inlen -= n;
    }
}

void blake2s_final(blake2s_state_t *s, uint8_t *out) {
    add_counter(s, s->buflen);
    memset(s->buf + s->buflen, 0, BLAKE2S_BLOCK_SIZE - s->buflen);
    s->f[0] = 0xFFFFFFFF;
    compress(s, s->buf);
    uint8_t full[BLAKE2S_HASH_SIZE];
    for(int i = 0; i < 8; i++) {
        full[i * 4] = (uint8_t) s->h[i];
        full[i * 4 + 1] = (uint8_t) (s->h[i] >> 8);
        full[i * 4 + 2] = (uint8_t) (s->h[i] >> 16);
        full[i * 4 + 3] = (uint8_t) (s->h[i] >> 24);
    }
    memcpy(out, full, s->outlen);
    memzero_explicit(full, sizeof(full));
    memzero_explicit(s, sizeof(*s));
}

void blake2s(uint8_t *out, const void *in, const void *key, size_t outlen, size_t inlen, size_t keylen) {
    blake2s_state_t s;
    blake2s_init_key(&s, outlen, key, key ? keylen : 0);
    blake2s_update(&s, in, inlen);
    blake2s_final(&s, out);
}
