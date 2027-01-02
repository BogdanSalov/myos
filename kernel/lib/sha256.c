/*
 * SHA-256, HMAC and key derivation (include/crypto/sha256.h)
 */

#include <crypto/sha256.h>
#include <crypto/blake2s.h>
#include <shared/string.h>

static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t ror32(uint32_t v, unsigned n) {
    return (v >> n) | (v << (32 - n));
}

static uint32_t get_be32(const uint8_t *p) {
    return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t) (v >> 24);
    p[1] = (uint8_t) (v >> 16);
    p[2] = (uint8_t) (v >> 8);
    p[3] = (uint8_t) v;
}

static void sha256_block(sha256_state_t *s, const uint8_t *in) {
    uint32_t w[64], v[8];
    for(unsigned i = 0; i < 16; i++)
        w[i] = get_be32(in + i * 4);
    for(unsigned i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (ror32(a, 7) ^ ror32(a, 18) ^ (a >> 3)) +
               (ror32(b, 17) ^ ror32(b, 19) ^ (b >> 10));
    }
    memcpy(v, s->h, sizeof(v));
    for(unsigned i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ror32(v[4], 6) ^ ror32(v[4], 11) ^ ror32(v[4], 25)) +
                      ((v[4] & v[5]) ^ (~v[4] & v[6])) + sha256_k[i] + w[i];
        uint32_t t2 = (ror32(v[0], 2) ^ ror32(v[0], 13) ^ ror32(v[0], 22)) +
                      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        for(unsigned j = 7; j > 0; j--)
            v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for(unsigned i = 0; i < 8; i++)
        s->h[i] += v[i];
    memzero_explicit(w, sizeof(w));
    memzero_explicit(v, sizeof(v));
}

void sha256_init(sha256_state_t *s) {
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    memcpy(s->h, iv, sizeof(iv));
    s->bytes = 0;
}

void sha256_update(sha256_state_t *s, const void *in, size_t len) {
    const uint8_t *p = in;
    while(len) {
        size_t used = s->bytes % SHA256_BLOCK_SIZE, n = SHA256_BLOCK_SIZE - used;
        if(n > len)
            n = len;
        memcpy(s->buf + used, p, n);
        s->bytes += n;
        p += n;
        len -= n;
        if(used + n == SHA256_BLOCK_SIZE)
            sha256_block(s, s->buf);
    }
}

void sha256_final(sha256_state_t *s, uint8_t out[SHA256_HASH_SIZE]) {
    static const uint8_t pad[SHA256_BLOCK_SIZE] = { 0x80 };
    uint64_t bits = s->bytes * 8;
    uint8_t length[8];
    put_be32(length, (uint32_t) (bits >> 32));
    put_be32(length + 4, (uint32_t) bits);
    size_t used = s->bytes % SHA256_BLOCK_SIZE;
    sha256_update(s, pad, (used < 56 ? 56 : 120) - used);
    sha256_update(s, length, 8);
    for(unsigned i = 0; i < 8; i++)
        put_be32(out + i * 4, s->h[i]);
    memzero_explicit(s, sizeof(*s));
}

void hmac_sha256_init(hmac_sha256_state_t *s, const void *key, size_t key_len) {
    uint8_t pad[SHA256_BLOCK_SIZE] = { 0 };
    if(key_len > sizeof(pad)) {
        sha256_init(&s->inner);
        sha256_update(&s->inner, key, key_len);
        sha256_final(&s->inner, pad);
    } else if(key_len) {
        memcpy(pad, key, key_len);
    }
    for(unsigned i = 0; i < sizeof(pad); i++)
        pad[i] ^= 0x36;
    sha256_init(&s->inner);
    sha256_update(&s->inner, pad, sizeof(pad));
    for(unsigned i = 0; i < sizeof(pad); i++)
        pad[i] ^= 0x36 ^ 0x5c;
    sha256_init(&s->outer);
    sha256_update(&s->outer, pad, sizeof(pad));
    memzero_explicit(pad, sizeof(pad));
}

void hmac_sha256_update(hmac_sha256_state_t *s, const void *in, size_t len) {
    sha256_update(&s->inner, in, len);
}

void hmac_sha256_final(hmac_sha256_state_t *s, uint8_t out[SHA256_HASH_SIZE]) {
    uint8_t digest[SHA256_HASH_SIZE];
    sha256_final(&s->inner, digest);
    sha256_update(&s->outer, digest, sizeof(digest));
    sha256_final(&s->outer, out);
    memzero_explicit(digest, sizeof(digest));
}

void hmac_sha256(const void *key, size_t key_len, const void *in, size_t len,
                 uint8_t out[SHA256_HASH_SIZE]) {
    hmac_sha256_state_t s;
    hmac_sha256_init(&s, key, key_len);
    hmac_sha256_update(&s, in, len);
    hmac_sha256_final(&s, out);
}

void kdf_sha256(const void *key, size_t key_len, const char *label,
                const void *context, size_t context_len, uint8_t *out, size_t len) {
    uint8_t digest[SHA256_HASH_SIZE];
    uint8_t bits[2] = { (uint8_t) (len * 8), (uint8_t) ((len * 8) >> 8) };
    for(unsigned i = 1; len; i++) {
        uint8_t counter[2] = { (uint8_t) i, (uint8_t) (i >> 8) };
        hmac_sha256_state_t s;
        hmac_sha256_init(&s, key, key_len);
        hmac_sha256_update(&s, counter, sizeof(counter));
        hmac_sha256_update(&s, label, strlen(label));
        hmac_sha256_update(&s, context, context_len);
        hmac_sha256_update(&s, bits, sizeof(bits));
        hmac_sha256_final(&s, digest);
        size_t n = len < sizeof(digest) ? len : sizeof(digest);
        memcpy(out, digest, n);
        out += n;
        len -= n;
    }
    memzero_explicit(digest, sizeof(digest));
}

void hkdf_expand_sha256(const uint8_t key[SHA256_HASH_SIZE], const char *info,
                        uint8_t *out, size_t len) {
    uint8_t digest[SHA256_HASH_SIZE];
    for(uint8_t i = 1; len; i++) {
        hmac_sha256_state_t s;
        hmac_sha256_init(&s, key, SHA256_HASH_SIZE);
        if(i > 1)
            hmac_sha256_update(&s, digest, sizeof(digest));
        hmac_sha256_update(&s, info, strlen(info));
        hmac_sha256_update(&s, &i, 1);
        hmac_sha256_final(&s, digest);
        size_t n = len < sizeof(digest) ? len : sizeof(digest);
        memcpy(out, digest, n);
        out += n;
        len -= n;
    }
    memzero_explicit(digest, sizeof(digest));
}
