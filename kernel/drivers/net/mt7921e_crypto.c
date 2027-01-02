/*
 * Small, self-contained WPA2-Personal key derivation for MyOS.
 *
 * This implements only the PBKDF2-HMAC-SHA1 PMK derivation primitive. It does
 * not claim to implement the EAPOL four-way handshake or CCMP protection.
 */
#include <types.h>
#include <shared/string.h>
#include <crypto/aes.h>
#include <crypto/sha256.h>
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
int mt7921e_wpa2_derive_ptk(const mt7921e_rsn_t *rsn,
                            const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
                            const uint8_t authenticator[6],
                            const uint8_t supplicant[6],
                            const uint8_t anonce[32],
                            const uint8_t snonce[32],
                            uint8_t ptk[MT7921E_WPA2_PTK_SIZE]) {
    static const uint8_t label[] = "Pairwise key expansion";
    if(rsn == NULL || pmk == NULL || authenticator == NULL || supplicant == NULL ||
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
    if(rsn->akm != MT7921E_AKM_PSK) {
        /* 384 bits: the length is a part of the input. */
        memset(ptk, 0, MT7921E_WPA2_PTK_SIZE);
        kdf_sha256(pmk, MT7921E_WPA2_PMK_SIZE, (const char *) label,
                   context, sizeof(context), ptk, 48U);
        mt7921e_crypto_wipe(context, sizeof(context));
        return 0;
    }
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

/* Key descriptor version: 2 HMAC-SHA1, 3 AES-CMAC, 0 whatever the AKM says. */
uint16_t mt7921e_wpa2_key_version(const mt7921e_rsn_t *rsn) {
    return rsn->akm == MT7921E_AKM_PSK ? 2U : rsn->akm == MT7921E_AKM_PSK_SHA256 ? 3U : 0U;
}

/*
 * Construct message 2 with the descriptor version of the AKM.
 * Message 1 flag/replay validation is intentionally the station layer's job.
 */
int mt7921e_wpa2_build_message2(
    const mt7921e_rsn_t *rsn,
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    const uint8_t anonce[32], const uint8_t snonce[32],
    uint64_t replay_counter,
    uint8_t eapol[MT7921E_WPA2_EAPOL_M2_MAX],
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE]) {
    if(rsn == NULL || rsn->ie_length > sizeof(rsn->ie) || pmk == NULL || authenticator == NULL || supplicant == NULL ||
       anonce == NULL || snonce == NULL || eapol == NULL || ptk == NULL) {
        if(eapol)
            mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_MAX);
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
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_MAX);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    if(mt7921e_wpa2_derive_ptk(rsn, pmk, authenticator, supplicant,
                               anonce, snonce, ptk) < 0) {
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_MAX);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }

    size_t length = 99U + rsn->ie_length;
    memset(eapol, 0, MT7921E_WPA2_EAPOL_M2_MAX);
    eapol[0] = 2U;
    eapol[1] = 3U;
    store_be16(eapol + 2U, (uint16_t)(length - 4U));
    uint8_t *body = eapol + 4U;
    body[0] = 2U;
    store_be16(body + 1U, (uint16_t)(0x0108U | mt7921e_wpa2_key_version(rsn))); /* pairwise | MIC */
    store_be16(body + 3U, 0U);      /* RSN: Key Length is 0 in message 2 */
    store_be64(body + 5U, replay_counter);
    memcpy(body + 13U, snonce, 32U);
    /*
     * Key Data = the RSNE (and RSNXE) of our association request. The authenticator
     * drops a message 2 without it (or with a different one), so the
     * handshake would stall in message 1 retries until it times out.
     */
    store_be16(body + 93U, rsn->ie_length);
    memcpy(body + 95U, rsn->ie, rsn->ie_length);

    if(mt7921e_wpa2_eapol_mic(rsn, ptk, eapol, length,
                              body + 77U) < 0) {
        mt7921e_crypto_wipe(eapol, MT7921E_WPA2_EAPOL_M2_MAX);
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
        return -1;
    }
    return (int) length;
}


int mt7921e_wpa2_eapol_mic(const mt7921e_rsn_t *rsn,
                           const uint8_t kck[MT7921E_WPA2_KCK_SIZE],
                           const void *eapol, size_t eapol_length,
                           uint8_t mic[16]) {
    if(rsn == NULL || kck == NULL || eapol == NULL || eapol_length == 0 || mic == NULL) {
        if(mic)
            mt7921e_crypto_wipe(mic, 16);
        return -1;
    }
    if(rsn->akm != MT7921E_AKM_PSK) {
        const aes_cmac_part_t whole = { eapol, eapol_length };
        aes128_cmac(kck, &whole, 1U, mic);
        return 0;
    }
    uint8_t digest[SHA1_DIGEST_SIZE];
    hmac_sha1(kck, MT7921E_WPA2_KCK_SIZE, eapol, eapol_length, digest);
    memcpy(mic, digest, 16);
    mt7921e_crypto_wipe(digest, sizeof(digest));
    return 0;
}

int mt7921e_wpa2_eapol_mic_verify(
    const mt7921e_rsn_t *rsn,
    const uint8_t kck[MT7921E_WPA2_KCK_SIZE], const void *eapol,
    size_t eapol_length, const uint8_t expected_mic[16]) {
    if(kck == NULL || eapol == NULL || eapol_length == 0 ||
       expected_mic == NULL)
        return -1;

    uint8_t actual[16];
    if(mt7921e_wpa2_eapol_mic(rsn, kck, eapol, eapol_length, actual) < 0)
        return -1;
    uint8_t difference = 0;
    for(unsigned i = 0; i < sizeof(actual); i++)
        difference |= actual[i] ^ expected_mic[i];
    mt7921e_crypto_wipe(actual, sizeof(actual));
    return difference == 0 ? 0 : -1;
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

