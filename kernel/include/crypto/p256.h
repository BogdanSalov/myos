#ifndef CRYPTO_P256_H
#define CRYPTO_P256_H

/*
 * The elliptic curve NIST P-256, as far as SAE (the key exchange of WPA3) needs
 * it. Every operation takes the same time for every value: all of them are
 * derived from the password. Numbers outside are 32 bytes, big-endian
 */

#include <types.h>

#define P256_SIZE 32U

// Projective coordinates in Montgomery form; only p256.c looks inside
typedef struct {
    uint64_t x[4], y[4], z[4];
} p256_point_t;

// x and y from outside; -1 when it isn't a point of the curve
int p256_point_load(p256_point_t *p, const uint8_t xy[2 * P256_SIZE]);
// -1 for the point at infinity, which has no coordinates
int p256_point_store(const p256_point_t *p, uint8_t xy[2 * P256_SIZE]);
void p256_point_add(p256_point_t *r, const p256_point_t *a, const p256_point_t *b);
void p256_point_negate(p256_point_t *p);
void p256_point_mul(p256_point_t *r, const uint8_t scalar[P256_SIZE], const p256_point_t *p);

// 1 when x < p and the curve has a point with this x
int p256_x_valid(const uint8_t x[P256_SIZE]);
// The point with this x and a y of this parity
int p256_point_from_x(p256_point_t *p, const uint8_t x[P256_SIZE], unsigned odd);
// "Simplified SWU" of 802.11 (12.4.4.2.3): any 384-bit number to a point
void p256_point_from_hash(p256_point_t *p, const uint8_t hash[48]);

// Scalars are numbers modulo the order of the curve. SAE allows only 1 < s < order
int p256_scalar_valid(const uint8_t s[P256_SIZE]);
void p256_scalar_add(uint8_t r[P256_SIZE], const uint8_t a[P256_SIZE], const uint8_t b[P256_SIZE]);
// Any 256-bit number to 1 .. order - 1
void p256_scalar_from_hash(uint8_t r[P256_SIZE], const uint8_t hash[P256_SIZE]);

#endif
