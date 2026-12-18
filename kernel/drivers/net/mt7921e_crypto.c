/*
 * Small, self-contained WPA2-Personal key derivation for MyOS.
 *
 * This implements only the PBKDF2-HMAC-SHA1 PMK derivation primitive. It does
 * not claim to implement the EAPOL four-way handshake or CCMP protection.
 */
#include <types.h>
#include <shared/string.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_assoc.h>

#define SHA1_BLOCK_SIZE 64U
#define SHA1_DIGEST_SIZE 20U
#define PBKDF2_ROUNDS 4096U

typedef struct {
    uint32_t state[5];
    uint64_t total_bytes;
    uint8_t block[SHA1_BLOCK_SIZE];
    size_t block_used;
} sha1_context_t;

static uint32_t rol32(uint32_t value, unsigned bits) {
    return (value << bits) | (value >> (32U - bits));
}

static uint32_t load_be32(const uint8_t *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
           ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}

static void store_be32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t) (value >> 24);
    p[1] = (uint8_t) (value >> 16);
    p[2] = (uint8_t) (value >> 8);
    p[3] = (uint8_t) value;
}

static void store_be64(uint8_t *p, uint64_t value) {
    for(unsigned i = 0; i < 8; i++)
        p[i] = (uint8_t) (value >> (56U - i * 8U));
}

void mt7921e_crypto_wipe(void *buffer, size_t length) {
    volatile uint8_t *p = (volatile uint8_t *) buffer;
    if(p == NULL)
        return;
    while(length--)
        *p++ = 0;
}

static void sha1_transform(sha1_context_t *ctx, const uint8_t block[64]) {
    uint32_t w[80];
    for(unsigned i = 0; i < 16; i++)
        w[i] = load_be32(block + i * 4U);
    for(unsigned i = 16; i < 80; i++)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];

    for(unsigned i = 0; i < 80; i++) {
        uint32_t f, k;
        if(i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999U;
        } else if(i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1U;
        } else if(i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcU;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6U;
        }
        uint32_t temp = rol32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol32(b, 30);
        b = a;
        a = temp;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    mt7921e_crypto_wipe(w, sizeof(w));
}

static void sha1_init(sha1_context_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->state[0] = 0x67452301U;
    ctx->state[1] = 0xefcdab89U;
    ctx->state[2] = 0x98badcfeU;
    ctx->state[3] = 0x10325476U;
    ctx->state[4] = 0xc3d2e1f0U;
}

static void sha1_update(sha1_context_t *ctx, const void *data, size_t length) {
    const uint8_t *p = (const uint8_t *) data;
    ctx->total_bytes += length;
    while(length) {
        size_t take = SHA1_BLOCK_SIZE - ctx->block_used;
        if(take > length)
            take = length;
        memcpy(ctx->block + ctx->block_used, p, take);
        ctx->block_used += take;
        p += take;
        length -= take;
        if(ctx->block_used == SHA1_BLOCK_SIZE) {
            sha1_transform(ctx, ctx->block);
            ctx->block_used = 0;
        }
    }
}

static void sha1_final(sha1_context_t *ctx, uint8_t digest[20]) {
    uint64_t bit_length = ctx->total_bytes * 8U;
    ctx->block[ctx->block_used++] = 0x80U;
    if(ctx->block_used > 56U) {
        memset(ctx->block + ctx->block_used, 0,
               SHA1_BLOCK_SIZE - ctx->block_used);
        sha1_transform(ctx, ctx->block);
        ctx->block_used = 0;
    }
    memset(ctx->block + ctx->block_used, 0, 56U - ctx->block_used);
    store_be64(ctx->block + 56U, bit_length);
    sha1_transform(ctx, ctx->block);
    for(unsigned i = 0; i < 5; i++)
        store_be32(digest + i * 4U, ctx->state[i]);
    mt7921e_crypto_wipe(ctx, sizeof(*ctx));
}

static void sha1_digest(const void *data, size_t length, uint8_t digest[20]) {
    sha1_context_t ctx;
    sha1_init(&ctx);
    sha1_update(&ctx, data, length);
    sha1_final(&ctx, digest);
}

static void hmac_sha1(const uint8_t *key, size_t key_length,
                      const void *data, size_t data_length,
                      uint8_t digest[20]) {
    uint8_t key_block[SHA1_BLOCK_SIZE];
    uint8_t inner[SHA1_DIGEST_SIZE];
    uint8_t pad[SHA1_BLOCK_SIZE];
    memset(key_block, 0, sizeof(key_block));
    if(key_length > sizeof(key_block))
        sha1_digest(key, key_length, key_block);
    else if(key_length)
        memcpy(key_block, key, key_length);

    for(unsigned i = 0; i < SHA1_BLOCK_SIZE; i++)
        pad[i] = key_block[i] ^ 0x36U;
    sha1_context_t ctx;
    sha1_init(&ctx);
    sha1_update(&ctx, pad, sizeof(pad));
    sha1_update(&ctx, data, data_length);
    sha1_final(&ctx, inner);

    for(unsigned i = 0; i < SHA1_BLOCK_SIZE; i++)
        pad[i] = key_block[i] ^ 0x5cU;
    sha1_init(&ctx);
    sha1_update(&ctx, pad, sizeof(pad));
    sha1_update(&ctx, inner, sizeof(inner));
    sha1_final(&ctx, digest);

    mt7921e_crypto_wipe(key_block, sizeof(key_block));
    mt7921e_crypto_wipe(inner, sizeof(inner));
    mt7921e_crypto_wipe(pad, sizeof(pad));
}

int mt7921e_wpa2_derive_pmk(const void *passphrase, size_t passphrase_length,
                            const void *ssid, size_t ssid_length,
                            uint8_t pmk[MT7921E_WPA2_PMK_SIZE]) {
    if(passphrase == NULL || ssid == NULL || pmk == NULL ||
       passphrase_length < MT7921E_WPA2_PASSPHRASE_MIN ||
       passphrase_length > MT7921E_WPA2_PASSPHRASE_MAX ||
       ssid_length == 0 || ssid_length > 32U) {
        if(pmk)
            mt7921e_crypto_wipe(pmk, MT7921E_WPA2_PMK_SIZE);
        return -1;
    }

    const uint8_t *password = (const uint8_t *) passphrase;
    const uint8_t *salt = (const uint8_t *) ssid;
    uint8_t salt_block[36];
    uint8_t u[SHA1_DIGEST_SIZE];
    uint8_t accumulator[SHA1_DIGEST_SIZE];
    memcpy(salt_block, salt, ssid_length);
    uint32_t block_index = 1U;
    for(unsigned block = 0; block < 2U; block++, block_index++) {
        store_be32(salt_block + ssid_length, block_index);
        hmac_sha1(password, passphrase_length, salt_block,
                  ssid_length + 4U, u);
        memcpy(accumulator, u, sizeof(accumulator));
        for(uint32_t round = 1; round < PBKDF2_ROUNDS; round++) {
            hmac_sha1(password, passphrase_length, u, sizeof(u), u);
            for(unsigned i = 0; i < sizeof(accumulator); i++)
                accumulator[i] ^= u[i];
        }
        size_t offset = (size_t) block * SHA1_DIGEST_SIZE;
        size_t copy = MT7921E_WPA2_PMK_SIZE - offset;
        if(copy > SHA1_DIGEST_SIZE)
            copy = SHA1_DIGEST_SIZE;
        memcpy(pmk + offset, accumulator, copy);
    }

    mt7921e_crypto_wipe(salt_block, sizeof(salt_block));
    mt7921e_crypto_wipe(u, sizeof(u));
    mt7921e_crypto_wipe(accumulator, sizeof(accumulator));
    return 0;
}


/*
 * WPA2 PRF-512. The context is ordered lexicographically as
 * min(AA, SPA) || max(AA, SPA) || min(ANonce, SNonce) || max(...).
 * The one-byte counter starts at zero as required by the WPA key expansion.
 */
int mt7921e_wpa2_derive_ptk(const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
                            const uint8_t authenticator[6],
                            const uint8_t supplicant[6],
                            const uint8_t anonce[32],
                            const uint8_t snonce[32],
                            uint8_t ptk[MT7921E_WPA2_PTK_SIZE]) {
    static const uint8_t label[] = "Pairwise key expansion";
    if(pmk == NULL || authenticator == NULL || supplicant == NULL ||
       anonce == NULL || snonce == NULL || ptk == NULL) {
        if(ptk)
            mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    uint8_t context[76];
    uint8_t input[sizeof(label) + sizeof(context)];
    uint8_t digest[SHA1_DIGEST_SIZE];
    const uint8_t *mac_first =
        memcmp(authenticator, supplicant, 6) <= 0 ? authenticator : supplicant;
    const uint8_t *mac_second =
        mac_first == authenticator ? supplicant : authenticator;
    const uint8_t *nonce_first =
        memcmp(anonce, snonce, 32) <= 0 ? anonce : snonce;
    const uint8_t *nonce_second =
        nonce_first == anonce ? snonce : anonce;

    memcpy(context, mac_first, 6);
    memcpy(context + 6, mac_second, 6);
    memcpy(context + 12, nonce_first, 32);
    memcpy(context + 44, nonce_second, 32);
    memcpy(input, label, sizeof(label)); /* includes the required 0x00 */
    memcpy(input + sizeof(label), context, sizeof(context));

    size_t produced = 0;
    uint8_t counter = 0;
    while(produced < MT7921E_WPA2_PTK_SIZE) {
        uint8_t prf_input[sizeof(input) + 1U];
        memcpy(prf_input, input, sizeof(input));
        prf_input[sizeof(input)] = counter++;
        hmac_sha1(pmk, MT7921E_WPA2_PMK_SIZE, prf_input,
                  sizeof(prf_input), digest);
        size_t take = MT7921E_WPA2_PTK_SIZE - produced;
        if(take > sizeof(digest))
            take = sizeof(digest);
        memcpy(ptk + produced, digest, take);
        produced += take;
        mt7921e_crypto_wipe(prf_input, sizeof(prf_input));
    }

    mt7921e_crypto_wipe(context, sizeof(context));
    mt7921e_crypto_wipe(input, sizeof(input));
    mt7921e_crypto_wipe(digest, sizeof(digest));
    return 0;
}


static void store_be16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t) (value >> 8);
    p[1] = (uint8_t) value;
}

/*
 * Construct WPA2-PSK message 2 with descriptor version 2 (HMAC-SHA1-128).
 * Message 1 flag/replay validation is intentionally the station layer's job.
 */
int mt7921e_wpa2_build_message2(
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    const uint8_t anonce[32], const uint8_t snonce[32],
    uint64_t replay_counter,
    uint8_t eapol[MT7921E_WPA2_EAPOL_M2_SIZE],
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE]) {
    if(pmk == NULL || authenticator == NULL || supplicant == NULL ||
       anonce == NULL || snonce == NULL || eapol == NULL || ptk == NULL) {
        if(eapol)
            mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_SIZE);
        if(ptk)
            mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    uint8_t anonce_bits = 0;
    uint8_t snonce_bits = 0;
    uint8_t authenticator_bits = 0;
    uint8_t supplicant_bits = 0;
    for(unsigned i = 0; i < 32U; i++) {
        anonce_bits |= anonce[i];
        snonce_bits |= snonce[i];
    }
    for(unsigned i = 0; i < 6U; i++) {
        authenticator_bits |= authenticator[i];
        supplicant_bits |= supplicant[i];
    }
    if(anonce_bits == 0U || snonce_bits == 0U ||
       authenticator_bits == 0U || supplicant_bits == 0U ||
       (authenticator[0] & 1U) != 0U || (supplicant[0] & 1U) != 0U ||
       memcmp(authenticator, supplicant, 6U) == 0) {
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_SIZE);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    if(mt7921e_wpa2_derive_ptk(pmk, authenticator, supplicant,
                               anonce, snonce, ptk) < 0) {
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_SIZE);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    memset(eapol, 0, MT7921E_WPA2_EAPOL_M2_SIZE);
    eapol[0] = 2U;
    eapol[1] = 3U;
    store_be16(eapol + 2U, (uint16_t)(MT7921E_WPA2_EAPOL_M2_SIZE - 4U));
    uint8_t *body = eapol + 4U;
    body[0] = 2U;
    store_be16(body + 1U, 0x010aU); /* descriptor v2 | pairwise | MIC */
    store_be16(body + 3U, 0U);      /* RSN: Key Length is 0 in message 2 */
    store_be64(body + 5U, replay_counter);
    memcpy(body + 13U, snonce, 32U);
    /*
     * Key Data = the RSNE of our association request. The authenticator
     * drops a message 2 without it (or with a different one), so the
     * handshake would stall in message 1 retries until it times out.
     */
    store_be16(body + 93U, MT7921E_ASSOC_RSN_IE_SIZE);
    memcpy(body + 95U, mt7921e_assoc_rsn_ie, MT7921E_ASSOC_RSN_IE_SIZE);

    if(mt7921e_wpa2_eapol_mic(ptk, eapol,
                              MT7921E_WPA2_EAPOL_M2_SIZE,
                              body + 77U) < 0) {
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_SIZE);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }
    return (int) MT7921E_WPA2_EAPOL_M2_SIZE;
}


int mt7921e_wpa2_eapol_mic(const uint8_t kck[MT7921E_WPA2_KCK_SIZE],
                           const void *eapol, size_t eapol_length,
                           uint8_t mic[16]) {
    if(kck == NULL || eapol == NULL || eapol_length == 0 || mic == NULL) {
        if(mic)
            mt7921e_crypto_wipe(mic, 16);
        return -1;
    }
    uint8_t digest[SHA1_DIGEST_SIZE];
    hmac_sha1(kck, MT7921E_WPA2_KCK_SIZE, eapol, eapol_length, digest);
    memcpy(mic, digest, 16);
    mt7921e_crypto_wipe(digest, sizeof(digest));
    return 0;
}

int mt7921e_wpa2_eapol_mic_verify(
    const uint8_t kck[MT7921E_WPA2_KCK_SIZE], const void *eapol,
    size_t eapol_length, const uint8_t expected_mic[16]) {
    if(kck == NULL || eapol == NULL || eapol_length == 0 ||
       expected_mic == NULL)
        return -1;

    uint8_t actual[16];
    if(mt7921e_wpa2_eapol_mic(kck, eapol, eapol_length, actual) < 0)
        return -1;
    uint8_t difference = 0;
    for(unsigned i = 0; i < sizeof(actual); i++)
        difference |= actual[i] ^ expected_mic[i];
    mt7921e_crypto_wipe(actual, sizeof(actual));
    return difference == 0 ? 0 : -1;
}


/* AES-128 inverse cipher used by RFC 3394 key unwrap. State is column-major. */
static const uint8_t aes_sbox[256] = {
    0x63U, 0x7cU, 0x77U, 0x7bU, 0xf2U, 0x6bU, 0x6fU, 0xc5U, 0x30U, 0x01U, 0x67U, 0x2bU, 0xfeU, 0xd7U, 0xabU, 0x76U,
    0xcaU, 0x82U, 0xc9U, 0x7dU, 0xfaU, 0x59U, 0x47U, 0xf0U, 0xadU, 0xd4U, 0xa2U, 0xafU, 0x9cU, 0xa4U, 0x72U, 0xc0U,
    0xb7U, 0xfdU, 0x93U, 0x26U, 0x36U, 0x3fU, 0xf7U, 0xccU, 0x34U, 0xa5U, 0xe5U, 0xf1U, 0x71U, 0xd8U, 0x31U, 0x15U,
    0x04U, 0xc7U, 0x23U, 0xc3U, 0x18U, 0x96U, 0x05U, 0x9aU, 0x07U, 0x12U, 0x80U, 0xe2U, 0xebU, 0x27U, 0xb2U, 0x75U,
    0x09U, 0x83U, 0x2cU, 0x1aU, 0x1bU, 0x6eU, 0x5aU, 0xa0U, 0x52U, 0x3bU, 0xd6U, 0xb3U, 0x29U, 0xe3U, 0x2fU, 0x84U,
    0x53U, 0xd1U, 0x00U, 0xedU, 0x20U, 0xfcU, 0xb1U, 0x5bU, 0x6aU, 0xcbU, 0xbeU, 0x39U, 0x4aU, 0x4cU, 0x58U, 0xcfU,
    0xd0U, 0xefU, 0xaaU, 0xfbU, 0x43U, 0x4dU, 0x33U, 0x85U, 0x45U, 0xf9U, 0x02U, 0x7fU, 0x50U, 0x3cU, 0x9fU, 0xa8U,
    0x51U, 0xa3U, 0x40U, 0x8fU, 0x92U, 0x9dU, 0x38U, 0xf5U, 0xbcU, 0xb6U, 0xdaU, 0x21U, 0x10U, 0xffU, 0xf3U, 0xd2U,
    0xcdU, 0x0cU, 0x13U, 0xecU, 0x5fU, 0x97U, 0x44U, 0x17U, 0xc4U, 0xa7U, 0x7eU, 0x3dU, 0x64U, 0x5dU, 0x19U, 0x73U,
    0x60U, 0x81U, 0x4fU, 0xdcU, 0x22U, 0x2aU, 0x90U, 0x88U, 0x46U, 0xeeU, 0xb8U, 0x14U, 0xdeU, 0x5eU, 0x0bU, 0xdbU,
    0xe0U, 0x32U, 0x3aU, 0x0aU, 0x49U, 0x06U, 0x24U, 0x5cU, 0xc2U, 0xd3U, 0xacU, 0x62U, 0x91U, 0x95U, 0xe4U, 0x79U,
    0xe7U, 0xc8U, 0x37U, 0x6dU, 0x8dU, 0xd5U, 0x4eU, 0xa9U, 0x6cU, 0x56U, 0xf4U, 0xeaU, 0x65U, 0x7aU, 0xaeU, 0x08U,
    0xbaU, 0x78U, 0x25U, 0x2eU, 0x1cU, 0xa6U, 0xb4U, 0xc6U, 0xe8U, 0xddU, 0x74U, 0x1fU, 0x4bU, 0xbdU, 0x8bU, 0x8aU,
    0x70U, 0x3eU, 0xb5U, 0x66U, 0x48U, 0x03U, 0xf6U, 0x0eU, 0x61U, 0x35U, 0x57U, 0xb9U, 0x86U, 0xc1U, 0x1dU, 0x9eU,
    0xe1U, 0xf8U, 0x98U, 0x11U, 0x69U, 0xd9U, 0x8eU, 0x94U, 0x9bU, 0x1eU, 0x87U, 0xe9U, 0xceU, 0x55U, 0x28U, 0xdfU,
    0x8cU, 0xa1U, 0x89U, 0x0dU, 0xbfU, 0xe6U, 0x42U, 0x68U, 0x41U, 0x99U, 0x2dU, 0x0fU, 0xb0U, 0x54U, 0xbbU, 0x16U
};
static const uint8_t aes_inv_sbox[256] = {
    0x52U, 0x09U, 0x6aU, 0xd5U, 0x30U, 0x36U, 0xa5U, 0x38U, 0xbfU, 0x40U, 0xa3U, 0x9eU, 0x81U, 0xf3U, 0xd7U, 0xfbU,
    0x7cU, 0xe3U, 0x39U, 0x82U, 0x9bU, 0x2fU, 0xffU, 0x87U, 0x34U, 0x8eU, 0x43U, 0x44U, 0xc4U, 0xdeU, 0xe9U, 0xcbU,
    0x54U, 0x7bU, 0x94U, 0x32U, 0xa6U, 0xc2U, 0x23U, 0x3dU, 0xeeU, 0x4cU, 0x95U, 0x0bU, 0x42U, 0xfaU, 0xc3U, 0x4eU,
    0x08U, 0x2eU, 0xa1U, 0x66U, 0x28U, 0xd9U, 0x24U, 0xb2U, 0x76U, 0x5bU, 0xa2U, 0x49U, 0x6dU, 0x8bU, 0xd1U, 0x25U,
    0x72U, 0xf8U, 0xf6U, 0x64U, 0x86U, 0x68U, 0x98U, 0x16U, 0xd4U, 0xa4U, 0x5cU, 0xccU, 0x5dU, 0x65U, 0xb6U, 0x92U,
    0x6cU, 0x70U, 0x48U, 0x50U, 0xfdU, 0xedU, 0xb9U, 0xdaU, 0x5eU, 0x15U, 0x46U, 0x57U, 0xa7U, 0x8dU, 0x9dU, 0x84U,
    0x90U, 0xd8U, 0xabU, 0x00U, 0x8cU, 0xbcU, 0xd3U, 0x0aU, 0xf7U, 0xe4U, 0x58U, 0x05U, 0xb8U, 0xb3U, 0x45U, 0x06U,
    0xd0U, 0x2cU, 0x1eU, 0x8fU, 0xcaU, 0x3fU, 0x0fU, 0x02U, 0xc1U, 0xafU, 0xbdU, 0x03U, 0x01U, 0x13U, 0x8aU, 0x6bU,
    0x3aU, 0x91U, 0x11U, 0x41U, 0x4fU, 0x67U, 0xdcU, 0xeaU, 0x97U, 0xf2U, 0xcfU, 0xceU, 0xf0U, 0xb4U, 0xe6U, 0x73U,
    0x96U, 0xacU, 0x74U, 0x22U, 0xe7U, 0xadU, 0x35U, 0x85U, 0xe2U, 0xf9U, 0x37U, 0xe8U, 0x1cU, 0x75U, 0xdfU, 0x6eU,
    0x47U, 0xf1U, 0x1aU, 0x71U, 0x1dU, 0x29U, 0xc5U, 0x89U, 0x6fU, 0xb7U, 0x62U, 0x0eU, 0xaaU, 0x18U, 0xbeU, 0x1bU,
    0xfcU, 0x56U, 0x3eU, 0x4bU, 0xc6U, 0xd2U, 0x79U, 0x20U, 0x9aU, 0xdbU, 0xc0U, 0xfeU, 0x78U, 0xcdU, 0x5aU, 0xf4U,
    0x1fU, 0xddU, 0xa8U, 0x33U, 0x88U, 0x07U, 0xc7U, 0x31U, 0xb1U, 0x12U, 0x10U, 0x59U, 0x27U, 0x80U, 0xecU, 0x5fU,
    0x60U, 0x51U, 0x7fU, 0xa9U, 0x19U, 0xb5U, 0x4aU, 0x0dU, 0x2dU, 0xe5U, 0x7aU, 0x9fU, 0x93U, 0xc9U, 0x9cU, 0xefU,
    0xa0U, 0xe0U, 0x3bU, 0x4dU, 0xaeU, 0x2aU, 0xf5U, 0xb0U, 0xc8U, 0xebU, 0xbbU, 0x3cU, 0x83U, 0x53U, 0x99U, 0x61U,
    0x17U, 0x2bU, 0x04U, 0x7eU, 0xbaU, 0x77U, 0xd6U, 0x26U, 0xe1U, 0x69U, 0x14U, 0x63U, 0x55U, 0x21U, 0x0cU, 0x7dU
};

static uint8_t aes_gf_mul(uint8_t a, uint8_t b) {
    uint8_t result = 0;
    for(unsigned i = 0; i < 8U; i++) {
        if(b & 1U) result ^= a;
        uint8_t high = a & 0x80U;
        a <<= 1;
        if(high) a ^= 0x1bU;
        b >>= 1;
    }
    return result;
}

static void aes128_expand_key(const uint8_t key[16], uint8_t round_keys[176]) {
    static const uint8_t rcon[10] =
        {1U,2U,4U,8U,16U,32U,64U,128U,27U,54U};
    memcpy(round_keys, key, 16U);
    unsigned generated = 16U, round = 0U;
    uint8_t temp[4];
    while(generated < 176U) {
        memcpy(temp, round_keys + generated - 4U, 4U);
        if((generated & 15U) == 0U) {
            uint8_t first = temp[0];
            temp[0] = aes_sbox[temp[1]] ^ rcon[round++];
            temp[1] = aes_sbox[temp[2]];
            temp[2] = aes_sbox[temp[3]];
            temp[3] = aes_sbox[first];
        }
        for(unsigned i = 0; i < 4U; i++) {
            round_keys[generated] = round_keys[generated - 16U] ^ temp[i];
            generated++;
        }
    }
    mt7921e_crypto_wipe(temp, sizeof(temp));
}

static void aes128_add_round_key(uint8_t state[16], const uint8_t *key) {
    for(unsigned i = 0; i < 16U; i++) state[i] ^= key[i];
}

static void aes128_inv_shift_rows(uint8_t state[16]) {
    uint8_t t;
    t=state[1]; state[1]=state[13]; state[13]=state[9]; state[9]=state[5]; state[5]=t;
    t=state[2]; state[2]=state[10]; state[10]=t;
    t=state[6]; state[6]=state[14]; state[14]=t;
    t=state[3]; state[3]=state[7]; state[7]=state[11]; state[11]=state[15]; state[15]=t;
}

static void aes128_inv_mix_columns(uint8_t state[16]) {
    for(unsigned c = 0; c < 4U; c++) {
        uint8_t *p = state + c * 4U;
        uint8_t a=p[0], b=p[1], d=p[2], e=p[3];
        p[0]=aes_gf_mul(a,14U)^aes_gf_mul(b,11U)^aes_gf_mul(d,13U)^aes_gf_mul(e,9U);
        p[1]=aes_gf_mul(a,9U)^aes_gf_mul(b,14U)^aes_gf_mul(d,11U)^aes_gf_mul(e,13U);
        p[2]=aes_gf_mul(a,13U)^aes_gf_mul(b,9U)^aes_gf_mul(d,14U)^aes_gf_mul(e,11U);
        p[3]=aes_gf_mul(a,11U)^aes_gf_mul(b,13U)^aes_gf_mul(d,9U)^aes_gf_mul(e,14U);
    }
}

static void aes128_decrypt_block(const uint8_t round_keys[176],
                                 const uint8_t input[16], uint8_t output[16]) {
    uint8_t state[16];
    memcpy(state, input, sizeof(state));
    aes128_add_round_key(state, round_keys + 160U);
    for(int round = 9; round > 0; round--) {
        aes128_inv_shift_rows(state);
        for(unsigned i = 0; i < 16U; i++) state[i] = aes_inv_sbox[state[i]];
        aes128_add_round_key(state, round_keys + (unsigned)round * 16U);
        aes128_inv_mix_columns(state);
    }
    aes128_inv_shift_rows(state);
    for(unsigned i = 0; i < 16U; i++) state[i] = aes_inv_sbox[state[i]];
    aes128_add_round_key(state, round_keys);
    memcpy(output, state, sizeof(state));
    mt7921e_crypto_wipe(state, sizeof(state));
}

int mt7921e_aes128_key_unwrap(const uint8_t kek[16],
                              const void *wrapped, size_t wrapped_length,
                              void *plaintext, size_t plaintext_capacity,
                              size_t *plaintext_length) {
    static const uint8_t default_iv[8] =
        {0xa6U,0xa6U,0xa6U,0xa6U,0xa6U,0xa6U,0xa6U,0xa6U};
    uint8_t round_keys[176], a[8], block[16], decrypted[16];
    uint8_t r[256];
    if(plaintext_length) *plaintext_length = 0U;
    if(plaintext == NULL || kek == NULL || wrapped == NULL ||
       plaintext_length == NULL || wrapped_length < 24U ||
       (wrapped_length & 7U) != 0U || wrapped_length > 256U ||
       plaintext_capacity < wrapped_length - 8U) {
        if(plaintext && plaintext_capacity) mt7921e_crypto_wipe(plaintext, plaintext_capacity);
        return -1;
    }

    size_t n = wrapped_length / 8U - 1U;
    memcpy(a, wrapped, 8U);
    memcpy(r, (const uint8_t *)wrapped + 8U, n * 8U);
    aes128_expand_key(kek, round_keys);

    for(int j = 5; j >= 0; j--) {
        for(size_t i = n; i > 0U; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            memcpy(block, a, 8U);
            for(unsigned k = 0; k < 8U; k++)
                block[k] ^= (uint8_t)(t >> (56U - 8U*k));
            memcpy(block + 8U, r + (i - 1U) * 8U, 8U);
            aes128_decrypt_block(round_keys, block, decrypted);
            memcpy(a, decrypted, 8U);
            memcpy(r + (i - 1U) * 8U, decrypted + 8U, 8U);
        }
    }

    uint8_t diff = 0U;
    for(unsigned i = 0; i < 8U; i++) diff |= a[i] ^ default_iv[i];
    int result = -1;
    if(diff == 0U) {
        memcpy(plaintext, r, n * 8U);
        *plaintext_length = n * 8U;
        result = 0;
    } else if(plaintext_capacity) {
        mt7921e_crypto_wipe(plaintext, plaintext_capacity);
    }

    mt7921e_crypto_wipe(round_keys, sizeof(round_keys));
    mt7921e_crypto_wipe(a, sizeof(a));
    mt7921e_crypto_wipe(block, sizeof(block));
    mt7921e_crypto_wipe(decrypted, sizeof(decrypted));
    mt7921e_crypto_wipe(r, sizeof(r));
    return result;
}

