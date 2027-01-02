/*
 * NIST P-256 (include/crypto/p256.h). Field elements are four 64-bit limbs in
 * Montgomery form; points use the complete formulas of Renes, Costello and
 * Batina (2015, algorithm 4), which have no special cases to leak
 */

#include <crypto/p256.h>
#include <crypto/blake2s.h>
#include <shared/string.h>

typedef uint64_t fe_t[4];

static const fe_t field_p = {
    0xffffffffffffffffULL, 0x00000000ffffffffULL, 0, 0xffffffff00000001ULL
};
static const fe_t order_n = {
    0xf3b9cac2fc632551ULL, 0xbce6faada7179e84ULL, 0xffffffffffffffffULL, 0xffffffff00000000ULL
};
// R mod p and R^2 mod p, with R = 2^256
static const fe_t fe_one = {
    0x0000000000000001ULL, 0xffffffff00000000ULL, 0xffffffffffffffffULL, 0x00000000fffffffeULL
};
static const fe_t fe_r2 = {
    0x0000000000000003ULL, 0xfffffffbffffffffULL, 0xfffffffffffffffeULL, 0x00000004fffffffdULL
};
static const fe_t curve_b = {       // plain form
    0x3bce3c3e27d2604bULL, 0x651d06b0cc53b0f6ULL, 0xb3ebbd55769886bcULL, 0x5ac635d8aa3a93e7ULL
};

static void limbs_load(uint64_t r[4], const uint8_t in[32]) {
    for(unsigned i = 0; i < 4; i++) {
        r[3 - i] = 0;
        for(unsigned j = 0; j < 8; j++)
            r[3 - i] = r[3 - i] << 8 | in[i * 8 + j];
    }
}

static void limbs_store(uint8_t out[32], const uint64_t a[4]) {
    for(unsigned i = 0; i < 32; i++)
        out[i] = (uint8_t) (a[3 - i / 8] >> (56 - i % 8 * 8));
}

static uint64_t limbs_add(uint64_t r[4], const uint64_t a[4], const uint64_t b[4]) {
    unsigned __int128 c = 0;
    for(unsigned i = 0; i < 4; i++) {
        c += (unsigned __int128) a[i] + b[i];
        r[i] = (uint64_t) c;
        c >>= 64;
    }
    return (uint64_t) c;
}

// Returns 1 when a < b
static uint64_t limbs_sub(uint64_t r[4], const uint64_t a[4], const uint64_t b[4]) {
    uint64_t borrow = 0;
    for(unsigned i = 0; i < 4; i++) {
        unsigned __int128 d = (unsigned __int128) a[i] - b[i] - borrow;
        r[i] = (uint64_t) d;
        borrow = (uint64_t) (d >> 64) & 1;
    }
    return borrow;
}

// r = choose ? a : b, without a branch
static void limbs_select(uint64_t r[4], uint64_t choose, const uint64_t a[4], const uint64_t b[4]) {
    uint64_t mask = 0 - choose;
    for(unsigned i = 0; i < 4; i++)
        r[i] = (a[i] & mask) | (b[i] & ~mask);
}

static uint64_t limbs_is_zero(const uint64_t a[4]) {
    uint64_t v = a[0] | a[1] | a[2] | a[3];
    return 1 ^ ((v | (0 - v)) >> 63);
}

// carry:a modulo m, for a value below 2m
static void limbs_reduce(uint64_t r[4], uint64_t carry, const uint64_t a[4], const uint64_t m[4]) {
    uint64_t t[4];
    uint64_t below = limbs_sub(t, a, m);
    limbs_select(r, carry | (below ^ 1), t, a);
}

static void fe_add(fe_t r, const fe_t a, const fe_t b) {
    uint64_t carry = limbs_add(r, a, b);
    limbs_reduce(r, carry, r, field_p);
}

static void fe_sub(fe_t r, const fe_t a, const fe_t b) {
    fe_t t;
    uint64_t below = limbs_sub(r, a, b);
    limbs_add(t, r, field_p);
    limbs_select(r, below, t, r);
}

// a * b / R. p is -1 modulo 2^64, so the factor of each step is the low limb
static void fe_mul(fe_t r, const fe_t a, const fe_t b) {
    uint64_t t[6] = { 0 };
    for(unsigned i = 0; i < 4; i++) {
        unsigned __int128 c = 0;
        for(unsigned j = 0; j < 4; j++) {
            c += (unsigned __int128) a[j] * b[i] + t[j];
            t[j] = (uint64_t) c;
            c >>= 64;
        }
        c += t[4];
        t[4] = (uint64_t) c;
        t[5] = (uint64_t) (c >> 64);

        uint64_t q = t[0];
        c = (unsigned __int128) q * field_p[0] + t[0];
        c >>= 64;
        for(unsigned j = 1; j < 4; j++) {
            c += (unsigned __int128) q * field_p[j] + t[j];
            t[j - 1] = (uint64_t) c;
            c >>= 64;
        }
        c += t[4];
        t[3] = (uint64_t) c;
        t[4] = t[5] + (uint64_t) (c >> 64);
    }
    limbs_reduce(r, t[4], t, field_p);
}

static void fe_from_limbs(fe_t r, const uint64_t a[4]) {
    fe_mul(r, a, fe_r2);
}

static void fe_to_limbs(uint64_t r[4], const fe_t a) {
    static const fe_t one = { 1 };
    fe_mul(r, a, one);
}

// The exponents are constants of the curve: only the base is secret
static void fe_pow(fe_t r, const fe_t a, const uint64_t e[4]) {
    fe_t t;
    memcpy(t, fe_one, sizeof(t));
    for(int i = 255; i >= 0; i--) {
        fe_mul(t, t, t);
        if(e[i / 64] >> (i % 64) & 1)
            fe_mul(t, t, a);
    }
    memcpy(r, t, sizeof(t));
}

static void fe_invert(fe_t r, const fe_t a) {       // a^(p - 2); 0 stays 0
    static const uint64_t e[4] = {
        0xfffffffffffffffdULL, 0x00000000ffffffffULL, 0, 0xffffffff00000001ULL
    };
    fe_pow(r, a, e);
}

static void fe_sqrt(fe_t r, const fe_t a) {         // a^((p + 1) / 4)
    static const uint64_t e[4] = {
        0, 0x0000000040000000ULL, 0x4000000000000000ULL, 0x3fffffffc0000000ULL
    };
    fe_pow(r, a, e);
}

static uint64_t fe_is_square(const fe_t a) {        // 0 counts as one
    fe_t t, d;
    fe_sqrt(t, a);
    fe_mul(t, t, t);
    fe_sub(d, t, a);
    return limbs_is_zero(d);
}

static uint64_t fe_is_odd(const fe_t a) {
    uint64_t t[4];
    fe_to_limbs(t, a);
    return t[0] & 1;
}

static void fe_curve_b(fe_t r) {
    fe_from_limbs(r, curve_b);
}

// x^3 - 3x + b
static void curve_equation(fe_t r, const fe_t x) {
    fe_t t, b;
    fe_mul(t, x, x);
    fe_mul(t, t, x);
    fe_sub(t, t, x);
    fe_sub(t, t, x);
    fe_sub(t, t, x);
    fe_curve_b(b);
    fe_add(r, t, b);
}

static int fe_load(fe_t r, const uint8_t in[32]) {
    uint64_t t[4], d[4];
    limbs_load(t, in);
    uint64_t below = limbs_sub(d, t, field_p);
    fe_from_limbs(r, t);
    return below ? 0 : -1;
}

int p256_point_load(p256_point_t *p, const uint8_t xy[64]) {
    fe_t left, right, d;
    if(fe_load(p->x, xy) < 0 || fe_load(p->y, xy + 32) < 0)
        return -1;
    memcpy(p->z, fe_one, sizeof(fe_t));
    fe_mul(left, p->y, p->y);
    curve_equation(right, p->x);
    fe_sub(d, left, right);
    return limbs_is_zero(d) ? 0 : -1;
}

int p256_point_store(const p256_point_t *p, uint8_t xy[64]) {
    fe_t inverse, t;
    uint64_t plain[4];
    if(limbs_is_zero(p->z))
        return -1;
    fe_invert(inverse, p->z);
    fe_mul(t, p->x, inverse);
    fe_to_limbs(plain, t);
    limbs_store(xy, plain);
    fe_mul(t, p->y, inverse);
    fe_to_limbs(plain, t);
    limbs_store(xy + 32, plain);
    memzero_explicit(inverse, sizeof(inverse));
    memzero_explicit(t, sizeof(t));
    memzero_explicit(plain, sizeof(plain));
    return 0;
}

void p256_point_negate(p256_point_t *p) {
    static const fe_t zero = { 0 };
    fe_sub(p->y, zero, p->y);
}

static void point_add(p256_point_t *r, const p256_point_t *p, const p256_point_t *q, const fe_t b) {
    fe_t t0, t1, t2, t3, t4, x, y, z;
    fe_mul(t0, p->x, q->x);
    fe_mul(t1, p->y, q->y);
    fe_mul(t2, p->z, q->z);
    fe_add(t3, p->x, p->y);
    fe_add(t4, q->x, q->y);
    fe_mul(t3, t3, t4);
    fe_add(t4, t0, t1);
    fe_sub(t3, t3, t4);
    fe_add(t4, p->y, p->z);
    fe_add(x, q->y, q->z);
    fe_mul(t4, t4, x);
    fe_add(x, t1, t2);
    fe_sub(t4, t4, x);
    fe_add(x, p->x, p->z);
    fe_add(y, q->x, q->z);
    fe_mul(x, x, y);
    fe_add(y, t0, t2);
    fe_sub(y, x, y);
    fe_mul(z, b, t2);
    fe_sub(x, y, z);
    fe_add(z, x, x);
    fe_add(x, x, z);
    fe_sub(z, t1, x);
    fe_add(x, t1, x);
    fe_mul(y, b, y);
    fe_add(t1, t2, t2);
    fe_add(t2, t1, t2);
    fe_sub(y, y, t2);
    fe_sub(y, y, t0);
    fe_add(t1, y, y);
    fe_add(y, t1, y);
    fe_add(t1, t0, t0);
    fe_add(t0, t1, t0);
    fe_sub(t0, t0, t2);
    fe_mul(t1, t4, y);
    fe_mul(t2, t0, y);
    fe_mul(y, x, z);
    fe_add(y, y, t2);
    fe_mul(x, t3, x);
    fe_sub(x, x, t1);
    fe_mul(z, z, t4);
    fe_mul(t1, t3, t0);
    fe_add(z, z, t1);
    memcpy(r->x, x, sizeof(x));
    memcpy(r->y, y, sizeof(y));
    memcpy(r->z, z, sizeof(z));
}

void p256_point_add(p256_point_t *r, const p256_point_t *a, const p256_point_t *b) {
    fe_t curve;
    fe_curve_b(curve);
    point_add(r, a, b, curve);
}

// Montgomery ladder: the same two additions for every bit
void p256_point_mul(p256_point_t *r, const uint8_t scalar[32], const p256_point_t *p) {
    p256_point_t a = { { 0 }, { 0 }, { 0 } }, b = *p;
    uint64_t *pa = (uint64_t *) &a, *pb = (uint64_t *) &b;
    fe_t curve;
    fe_curve_b(curve);
    memcpy(a.y, fe_one, sizeof(fe_t));
    for(unsigned i = 0; i < 256; i++) {
        uint64_t swap = 0 - (uint64_t) (scalar[i / 8] >> (7 - i % 8) & 1);
        for(unsigned round = 0; round < 2; round++) {
            for(unsigned j = 0; j < sizeof(a) / 8; j++) {
                uint64_t d = (pa[j] ^ pb[j]) & swap;
                pa[j] ^= d;
                pb[j] ^= d;
            }
            if(round == 0) {
                point_add(&b, &a, &b, curve);
                point_add(&a, &a, &a, curve);
            }
        }
    }
    *r = a;
    memzero_explicit(&a, sizeof(a));
    memzero_explicit(&b, sizeof(b));
}

int p256_x_valid(const uint8_t x[32]) {
    fe_t a, y2;
    int in_field = fe_load(a, x) == 0;
    curve_equation(y2, a);
    return (int) fe_is_square(y2) & in_field;
}

int p256_point_from_x(p256_point_t *p, const uint8_t x[32], unsigned odd) {
    static const fe_t zero = { 0 };
    fe_t y2, negative;
    if(fe_load(p->x, x) < 0)
        return -1;
    curve_equation(y2, p->x);
    if(!fe_is_square(y2))
        return -1;
    fe_sqrt(p->y, y2);
    fe_sub(negative, zero, p->y);
    limbs_select(p->y, fe_is_odd(p->y) ^ (odd & 1), negative, p->y);
    memcpy(p->z, fe_one, sizeof(fe_t));
    return 0;
}

void p256_point_from_hash(p256_point_t *p, const uint8_t hash[48]) {
    static const fe_t zero = { 0 }, three_plain = { 3 }, ten_plain = { 10 };
    uint8_t part[32] = { 0 };
    uint64_t limbs[4];
    fe_t u, t, z, a, b, zu2, m, x1a, x1b, x1, x2, y1, y2, v;

    // u = hash mod p: high * 2^256 + low, where 2^256 is the R of this form
    memcpy(part + 16, hash, 16);
    limbs_load(limbs, part);
    fe_from_limbs(u, limbs);
    fe_from_limbs(u, u);
    limbs_load(limbs, hash + 16);
    limbs_reduce(limbs, 0, limbs, field_p);
    fe_from_limbs(t, limbs);
    fe_add(u, u, t);

    fe_from_limbs(t, ten_plain);                // Z = -10, a = -3
    fe_sub(z, zero, t);
    fe_from_limbs(t, three_plain);
    fe_sub(a, zero, t);
    fe_curve_b(b);

    fe_mul(zu2, u, u);
    fe_mul(zu2, z, zu2);
    fe_mul(m, zu2, zu2);
    fe_add(m, m, zu2);
    fe_mul(t, z, a);
    fe_invert(t, t);
    fe_mul(x1a, b, t);                          // b / (Z a), for m = 0
    fe_invert(t, m);
    fe_add(t, t, fe_one);
    fe_invert(v, a);
    fe_mul(v, v, b);
    fe_sub(v, zero, v);
    fe_mul(x1b, v, t);                          // (-b / a)(1 + 1/m)
    limbs_select(x1, limbs_is_zero(m), x1a, x1b);
    fe_mul(x2, zu2, x1);
    curve_equation(y1, x1);
    curve_equation(y2, x2);
    uint64_t first = fe_is_square(y1);
    limbs_select(p->x, first, x1, x2);
    limbs_select(v, first, y1, y2);
    fe_sqrt(p->y, v);
    fe_sub(t, zero, p->y);
    limbs_select(p->y, fe_is_odd(u) ^ fe_is_odd(p->y), t, p->y);
    memcpy(p->z, fe_one, sizeof(fe_t));
    memzero_explicit(part, sizeof(part));
    memzero_explicit(limbs, sizeof(limbs));
    memzero_explicit(u, sizeof(u));
}

int p256_scalar_valid(const uint8_t s[32]) {
    static const uint64_t two[4] = { 2 };
    uint64_t a[4], t[4];
    limbs_load(a, s);
    return (int) (limbs_sub(t, a, order_n) & (1 ^ limbs_sub(t, a, two)));
}

void p256_scalar_add(uint8_t r[32], const uint8_t a[32], const uint8_t b[32]) {
    uint64_t x[4], y[4];
    limbs_load(x, a);
    limbs_load(y, b);
    uint64_t carry = limbs_add(x, x, y);
    limbs_reduce(x, carry, x, order_n);
    limbs_store(r, x);
    memzero_explicit(x, sizeof(x));
    memzero_explicit(y, sizeof(y));
}

void p256_scalar_from_hash(uint8_t r[32], const uint8_t hash[32]) {
    static const uint64_t one[4] = { 1 };
    uint64_t x[4], m[4];
    limbs_load(x, hash);
    limbs_sub(m, order_n, one);
    limbs_reduce(x, 0, x, m);
    limbs_add(x, x, one);
    limbs_store(r, x);
    memzero_explicit(x, sizeof(x));
}
