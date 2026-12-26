/*
 * ext4: checksums (crc32c, crc16) and the hash of the directory index
 */

#include "ext4_int.h"

static uint32_t crc32c_table[256];
static uint16_t crc16_table[256];

#ifdef __x86_64__
// The CRC32 instruction (SSE4.2, but it works on general registers)
static int has_crc32(void) {
    static int known;           // 1: yes, 2: no
    if(known == 0) {
        uint32_t a = 1, b, c = 0, d;
        __asm__("cpuid" : "+a" (a), "=b" (b), "+c" (c), "=d" (d));
        known = (c >> 20 & 1) ? 1 : 2;
    }
    return known == 1;
}
#endif

static void make_tables(void) {
    for(uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        uint16_t d = i;
        for(int k = 0; k < 8; k++) {
            c = (c >> 1) ^ ((c & 1) ? 0x82F63B78 : 0);
            d = (d >> 1) ^ ((d & 1) ? 0xA001 : 0);
        }
        crc16_table[i] = d;
        crc32c_table[i] = c;        // [255] last: tells that both are ready
        __asm__ __volatile__("" ::: "memory");
    }
}

/**
 * CRC-32C without the final inversion (ext4 and jbd2 chain it from a seed)
 */
uint32_t e4_crc32c(uint32_t crc, const void *data, size_t n) {
    const uint8_t *p = data;
#ifdef __x86_64__
    if(has_crc32()) {
        uint64_t c = crc, v;
        for(; n >= 8; n -= 8, p += 8) {
            memcpy(&v, p, 8);
            __asm__("crc32q %1, %0" : "+r" (c) : "r" (v));
        }
        crc = (uint32_t) c;
        for(; n > 0; n--, p++)
            __asm__("crc32b %1, %0" : "+r" (crc) : "qm" (*p));
        return crc;
    }
#endif
    if(crc32c_table[255] == 0)
        make_tables();
    while(n--)
        crc = crc32c_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return crc;
}

uint16_t e4_crc16(uint16_t crc, const void *data, size_t n) {
    if(crc32c_table[255] == 0)
        make_tables();
    const uint8_t *p = data;
    while(n--)
        crc = crc16_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return crc;
}

/* ------------------------------------------------------------------------- */
/* The directory hash. The same as in Linux: the order on the disk depends on it */
/* ------------------------------------------------------------------------- */

static uint32_t rol(uint32_t v, int s) {
    return (v << s) | (v >> (32 - s));
}

static uint32_t f(uint32_t x, uint32_t y, uint32_t z) { return z ^ (x & (y ^ z)); }
static uint32_t g(uint32_t x, uint32_t y, uint32_t z) { return (x & y) + ((x ^ y) & z); }
static uint32_t h(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }

// MD4 cut down to 8 steps a round, over 8 words
static void half_md4(uint32_t *buf, const uint32_t *in) {
    static const uint8_t order[3][8] = {
        {0, 1, 2, 3, 4, 5, 6, 7}, {1, 3, 5, 7, 0, 2, 4, 6}, {3, 7, 2, 6, 1, 5, 0, 4}
    };
    static const uint8_t shift[3][4] = {{3, 7, 11, 19}, {3, 5, 9, 13}, {3, 9, 11, 15}};
    static const uint32_t add[3] = {0, 0x5A827999, 0x6ED9EBA1};
    uint32_t v[4] = {buf[0], buf[1], buf[2], buf[3]};
    for(int r = 0; r < 3; r++) {
        for(int i = 0; i < 8; i++) {
            // a, d, c, b take turns
            uint32_t *a = &v[(4 - i % 4) % 4];
            uint32_t b = v[(5 - i % 4) % 4], c = v[(6 - i % 4) % 4], d = v[(7 - i % 4) % 4];
            uint32_t t = r == 0 ? f(b, c, d) : r == 1 ? g(b, c, d) : h(b, c, d);
            *a = rol(*a + t + in[order[r][i]] + add[r], shift[r][i % 4]);
        }
    }
    for(int i = 0; i < 4; i++)
        buf[i] += v[i];
}

static int char_at_sign(const char *s, int i, int is_unsigned) {
    return is_unsigned ? (int) (uint8_t) s[i] : (int) (int8_t) s[i];
}

// The next words of the name for a round, padded with its length
static void name_to_words(const char *msg, int len, uint32_t *buf, int num, int is_unsigned) {
    uint32_t pad = (uint32_t) len | ((uint32_t) len << 8);
    pad |= pad << 16;
    uint32_t val = pad;
    if(len > num * 4)
        len = num * 4;
    int i;
    for(i = 0; i < len; i++) {
        val = (uint32_t) char_at_sign(msg, i, is_unsigned) + (val << 8);
        if(i % 4 == 3) {
            *buf++ = val;
            val = pad;
            num--;
        }
    }
    if(--num >= 0)
        *buf++ = val;
    while(--num >= 0)
        *buf++ = pad;
}

/**
 * Hash of a name in the index (half MD4 with the seed of the volume)
 */
uint32_t e4_dir_hash(ext4_fs_t *fs, const char *name, int len) {
    uint32_t buf[4] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
    uint32_t in[8], seed[4];
    memcpy(seed, fs->sb->hash_seed, sizeof(seed));
    if(seed[0] || seed[1] || seed[2] || seed[3])
        memcpy(buf, seed, sizeof(buf));
    // The CPU that made the volume had signed or unsigned characters
    int is_unsigned = (fs->sb->flags & E4_FLAG_UNSIGNED_HASH) != 0;
    for(; len > 0; len -= 32, name += 32) {
        name_to_words(name, len, in, 8, is_unsigned);
        half_md4(buf, in);
    }
    uint32_t v = buf[1] & ~1u;      // the low bit marks a hash that goes on in the next block
    return v == 0xFFFFFFFE ? 0xFFFFFFFC : v;    // the former is the end of a directory in Linux
}
