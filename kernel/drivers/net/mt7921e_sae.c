/*
 * SAE for WPA3-Personal: the numbers of the exchange (mt7921e_sae.h). The
 * frames around them and the retries are in mt7921e.c.
 */
#include <types.h>
#include <shared/string.h>
#include <crypto/blake2s.h>
#include <crypto/p256.h>
#include <crypto/sha256.h>
#include <drivers/net/mt7921e_sae.h>

/* The loop never ends earlier: its length would tell about the password. */
#define SAE_PECKING_ROUNDS 40U
#define SAE_TOKEN_CONTAINER 93U

static uint16_t sae_le16(const uint8_t *p) {
    return (uint16_t) (p[0] | (uint16_t) p[1] << 8);
}

/* The larger address first, then the other one. */
static void sae_addresses(uint8_t out[12], const uint8_t a[6], const uint8_t b[6]) {
    int a_first = memcmp(a, b, 6U) > 0;
    memcpy(out, a_first ? a : b, 6U);
    memcpy(out + 6, a_first ? b : a, 6U);
}

static int sae_hunt_and_peck(p256_point_t *pwe, const uint8_t addresses[12],
                             const void *password, size_t password_length) {
    uint8_t found_x[P256_SIZE] = { 0 }, seed[32], x[P256_SIZE], p[P256_SIZE];
    uint8_t found = 0, odd = 0;
    /* The context of the KDF is the prime of the curve. */
    memset(p, 0xff, sizeof(p));
    memset(p + 4, 0, 16U);
    p[7] = 1U;
    for(unsigned counter = 1; counter <= SAE_PECKING_ROUNDS; counter++) {
        uint8_t number = (uint8_t) counter;
        hmac_sha256_state_t hmac;
        hmac_sha256_init(&hmac, addresses, 12U);
        hmac_sha256_update(&hmac, password, password_length);
        hmac_sha256_update(&hmac, &number, 1U);
        hmac_sha256_final(&hmac, seed);
        kdf_sha256(seed, sizeof(seed), "SAE Hunting and Pecking", p, sizeof(p), x, sizeof(x));
        /* The first hit stays; later ones are computed and dropped. */
        uint8_t take = (uint8_t) (0U - (unsigned) p256_x_valid(x)) & (uint8_t) ~found;
        for(unsigned i = 0; i < P256_SIZE; i++)
            found_x[i] |= x[i] & take;
        odd |= seed[31] & 1U & take;
        found |= take;
    }
    int result = found ? p256_point_from_x(pwe, found_x, odd) : -1;
    memzero_explicit(seed, sizeof(seed));
    memzero_explicit(x, sizeof(x));
    memzero_explicit(found_x, sizeof(found_x));
    return result;
}

static void sae_hash_to_element(p256_point_t *pwe, const uint8_t addresses[12],
                                const void *ssid, size_t ssid_length,
                                const void *password, size_t password_length) {
    static const uint8_t zero[32] = { 0 };
    uint8_t seed[32], value[48], scalar[P256_SIZE];
    p256_point_t p1, p2;
    hmac_sha256(ssid, ssid_length, password, password_length, seed);
    hkdf_expand_sha256(seed, "SAE Hash to Element u1 P1", value, sizeof(value));
    p256_point_from_hash(&p1, value);
    hkdf_expand_sha256(seed, "SAE Hash to Element u2 P2", value, sizeof(value));
    p256_point_from_hash(&p2, value);
    p256_point_add(&p1, &p1, &p2);

    hmac_sha256(zero, sizeof(zero), addresses, 12U, value);
    p256_scalar_from_hash(scalar, value);
    p256_point_mul(pwe, scalar, &p1);
    memzero_explicit(seed, sizeof(seed));
    memzero_explicit(value, sizeof(value));
    memzero_explicit(&p1, sizeof(p1));
    memzero_explicit(&p2, sizeof(p2));
}

int mt7921e_sae_init(mt7921e_sae_t *sae, const uint8_t own[6], const uint8_t peer[6],
                     const void *ssid, size_t ssid_length,
                     const void *password, size_t password_length, int h2e) {
    uint8_t addresses[12];
    memset(sae, 0, sizeof(*sae));
    if(password_length == 0U || ssid_length == 0U || ssid_length > 32U)
        return -1;
    sae->h2e = h2e != 0;
    sae_addresses(addresses, own, peer);
    if(!h2e)
        return sae_hunt_and_peck(&sae->pwe, addresses, password, password_length);
    sae_hash_to_element(&sae->pwe, addresses, ssid, ssid_length, password, password_length);
    return 0;
}

int mt7921e_sae_commit(mt7921e_sae_t *sae, const uint8_t rand[P256_SIZE],
                       const uint8_t mask[P256_SIZE]) {
    p256_point_t element;
    if(!p256_scalar_valid(rand) || !p256_scalar_valid(mask))
        return -1;
    memcpy(sae->rand, rand, P256_SIZE);
    p256_scalar_add(sae->scalar, rand, mask);
    p256_point_mul(&element, mask, &sae->pwe);
    p256_point_negate(&element);
    return p256_scalar_valid(sae->scalar) ? p256_point_store(&element, sae->element) : -1;
}

int mt7921e_sae_build_commit(const mt7921e_sae_t *sae, const uint8_t *token, size_t token_length,
                             uint8_t *body, size_t capacity) {
    size_t length = MT7921E_SAE_COMMIT_SIZE;
    if(token != NULL && token_length != 0U) {
        /* The container's own length byte also counts the extension id. */
        if(token_length > MT7921E_SAE_TOKEN_MAX - (sae->h2e ? 1U : 0U))
            return -1;
        length += token_length + (sae->h2e ? 3U : 0U);
    } else {
        token_length = 0U;
    }
    if(capacity < length)
        return -1;
    uint8_t *p = body;
    *p++ = MT7921E_SAE_GROUP;
    *p++ = 0U;
    if(token_length && !sae->h2e) {
        memcpy(p, token, token_length);
        p += token_length;
    }
    memcpy(p, sae->scalar, P256_SIZE);
    memcpy(p + P256_SIZE, sae->element, 2U * P256_SIZE);
    p += 3U * P256_SIZE;
    if(token_length && sae->h2e) {
        *p++ = 255U;
        *p++ = (uint8_t) (token_length + 1U);
        *p++ = SAE_TOKEN_CONTAINER;
        memcpy(p, token, token_length);
    }
    return (int) length;
}

const uint8_t *mt7921e_sae_find_token(const mt7921e_sae_t *sae, const uint8_t *body,
                                      size_t length, size_t *token_length) {
    if(length < 2U || sae_le16(body) != MT7921E_SAE_GROUP)
        return NULL;
    body += 2;
    length -= 2U;
    if(sae->h2e) {
        if(length < 3U || body[0] != 255U || body[2] != SAE_TOKEN_CONTAINER ||
           body[1] < 2U || body[1] + 2U > length)
            return NULL;
        *token_length = body[1] - 1U;
        return body + 3;
    }
    if(length == 0U || length > MT7921E_SAE_TOKEN_MAX)
        return NULL;
    *token_length = length;
    return body;
}

int mt7921e_sae_process_commit(mt7921e_sae_t *sae, const uint8_t *body, size_t length) {
    static const uint8_t zero[32] = { 0 };
    p256_point_t element, k;
    uint8_t shared[2 * P256_SIZE], seed[32], sum[P256_SIZE], keys[64];
    if(length < MT7921E_SAE_COMMIT_SIZE || sae_le16(body) != MT7921E_SAE_GROUP)
        return -1;
    const uint8_t *peer_scalar = body + 2, *peer_element = peer_scalar + P256_SIZE;
    /* A copy of our own Commit is an attacker's mirror. */
    if(!p256_scalar_valid(peer_scalar) || p256_point_load(&element, peer_element) < 0 ||
       (memcmp(peer_scalar, sae->scalar, P256_SIZE) == 0 &&
        memcmp(peer_element, sae->element, 2U * P256_SIZE) == 0))
        return -1;
    memcpy(sae->peer_scalar, peer_scalar, P256_SIZE);
    memcpy(sae->peer_element, peer_element, 2U * P256_SIZE);

    /* K = rand * (peer scalar * PWE + peer element) */
    p256_point_mul(&k, sae->peer_scalar, &sae->pwe);
    p256_point_add(&k, &k, &element);
    p256_point_mul(&k, sae->rand, &k);
    int result = p256_point_store(&k, shared);
    if(result == 0) {
        hmac_sha256(zero, sizeof(zero), shared, P256_SIZE, seed);
        p256_scalar_add(sum, sae->scalar, sae->peer_scalar);
        kdf_sha256(seed, sizeof(seed), "SAE KCK and PMK", sum, sizeof(sum), keys, sizeof(keys));
        memcpy(sae->kck, keys, sizeof(sae->kck));
        memcpy(sae->pmk, keys + sizeof(sae->kck), sizeof(sae->pmk));
        memcpy(sae->pmkid, sum, sizeof(sae->pmkid));
    }
    memzero_explicit(&k, sizeof(k));
    memzero_explicit(shared, sizeof(shared));
    memzero_explicit(seed, sizeof(seed));
    memzero_explicit(keys, sizeof(keys));
    return result;
}

static void sae_confirm(const mt7921e_sae_t *sae, const uint8_t counter[2], int of_peer,
                        uint8_t out[32]) {
    hmac_sha256_state_t hmac;
    hmac_sha256_init(&hmac, sae->kck, sizeof(sae->kck));
    hmac_sha256_update(&hmac, counter, 2U);
    for(int i = 0; i < 2; i++) {
        int peer = of_peer != i;
        hmac_sha256_update(&hmac, peer ? sae->peer_scalar : sae->scalar, P256_SIZE);
        hmac_sha256_update(&hmac, peer ? sae->peer_element : sae->element, 2U * P256_SIZE);
    }
    hmac_sha256_final(&hmac, out);
}

int mt7921e_sae_build_confirm(const mt7921e_sae_t *sae, uint16_t send_confirm,
                              uint8_t body[MT7921E_SAE_CONFIRM_SIZE]) {
    body[0] = (uint8_t) send_confirm;
    body[1] = (uint8_t) (send_confirm >> 8);
    sae_confirm(sae, body, 0, body + 2);
    return (int) MT7921E_SAE_CONFIRM_SIZE;
}

int mt7921e_sae_check_confirm(const mt7921e_sae_t *sae, const uint8_t *body, size_t length) {
    uint8_t expected[32], difference = 0;
    if(length < MT7921E_SAE_CONFIRM_SIZE)
        return -1;
    sae_confirm(sae, body, 1, expected);
    for(unsigned i = 0; i < sizeof(expected); i++)
        difference |= expected[i] ^ body[2 + i];
    return difference == 0 ? 0 : -1;
}
