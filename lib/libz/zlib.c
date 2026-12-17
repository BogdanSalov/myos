#include <string.h>
#include <zlib.h>

#define MAXBITS     15
#define MAXLCODES   286
#define MAXDCODES   30
#define MAXCODES    (MAXLCODES + MAXDCODES)
#define FIXLCODES   288

static const uint16_t len_base[29] = {
    3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
    35,43,51,59,67,83,99,115,131,163,195,227,258
};
static const uint8_t len_extra[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
    3,3,3,3,4,4,4,4,5,5,5,5,0
};
static const uint16_t dist_base[30] = {
    1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
    257,385,513,769,1025,1537,2049,3073,4097,6145,
    8193,12289,16385,24577
};
static const uint8_t dist_extra[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
    7,7,8,8,9,9,10,10,11,11,12,12,13,13
};

typedef struct {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    uint32_t       bitbuf;
    int            bitcnt;
} BitReader;

static void br_init(BitReader *br, const uint8_t *data, size_t size) {
    br->data   = data;
    br->size   = size;
    br->pos    = 0;
    br->bitbuf = 0;
    br->bitcnt = 0;
}

static int br_need(BitReader *br, int n) {
    while (br->bitcnt < n) {
        if (br->pos >= br->size) return -1;
        br->bitbuf |= (uint32_t)br->data[br->pos++] << br->bitcnt;
        br->bitcnt += 8;
    }
    return 0;
}

static int br_get(BitReader *br, int n, uint32_t *out) {
    if (n == 0) { *out = 0; return 0; }
    if (br_need(br, n) < 0) return -1;
    *out = br->bitbuf & ((1u << n) - 1u);
    br->bitbuf >>= n;
    br->bitcnt -= n;
    return 0;
}

static void br_align(BitReader *br) {
    int drop = br->bitcnt & 7;
    br->bitbuf >>= drop;
    br->bitcnt -= drop;
}

static size_t br_bytes_consumed(const BitReader *br) {
    return br->pos - (size_t)(br->bitcnt / 8);
}

typedef struct {
    uint16_t count[MAXBITS + 1];
    uint16_t symbol[MAXCODES];
} Huffman;

/* <0: over-subscribed, 0: complete, >0: incomplete (allowed: one-code trees) */
static int huff_build(Huffman *h, const uint8_t *lengths, int n) {
    int i, len, left;
    uint16_t offs[MAXBITS + 1];

    for (len = 0; len <= MAXBITS; len++) h->count[len] = 0;
    for (i = 0; i < n; i++) h->count[lengths[i]]++;
    if (h->count[0] == n) return 0;

    left = 1;
    for (len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return INFLATE_EHUFFMAN;
    }

    offs[1] = 0;
    for (len = 1; len < MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];

    for (i = 0; i < n; i++)
        if (lengths[i] != 0)
            h->symbol[offs[lengths[i]]++] = (uint16_t)i;

    return left;
}

static int huff_decode(BitReader *br, const Huffman *h, int *sym) {
    int len, code = 0, first = 0, index = 0;

    for (len = 1; len <= MAXBITS; len++) {
        uint32_t b;
        if (br_get(br, 1, &b) < 0) return INFLATE_EINPUT;
        code |= (int)b;
        int count = h->count[len];
        if (code - count < first) {
            *sym = h->symbol[index + (code - first)];
            return INFLATE_OK;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return INFLATE_EHUFFMAN;
}

static uint32_t adler32_update(uint32_t adler, const uint8_t *data, size_t len) {
    uint32_t a = adler & 0xFFFF;
    uint32_t b = (adler >> 16) & 0xFFFF;
    while (len > 0) {
        size_t chunk = len > 5552 ? 5552 : len;
        len -= chunk;
        while (chunk--) { a += *data++; b += a; }
        a %= 65521;
        b %= 65521;
    }
    return (b << 16) | a;
}

static int inflate_codes(BitReader *br, const Huffman *lencode,
                         const Huffman *distcode,
                         uint8_t *dst, size_t dst_capacity, size_t *dst_pos)
{
    for (;;) {
        int sym;
        int rc = huff_decode(br, lencode, &sym);
        if (rc != INFLATE_OK) return rc;

        if (sym < 256) {
            if (*dst_pos >= dst_capacity) return INFLATE_EOUTPUT;
            dst[(*dst_pos)++] = (uint8_t)sym;
        } else if (sym == 256) {
            return INFLATE_OK;
        } else {
            sym -= 257;
            if (sym >= 29) return INFLATE_EDATA;

            uint32_t extra;
            if (br_get(br, len_extra[sym], &extra) < 0) return INFLATE_EINPUT;
            size_t length = (size_t)len_base[sym] + extra;

            int dsym;
            rc = huff_decode(br, distcode, &dsym);
            if (rc != INFLATE_OK) return rc;
            if (dsym >= 30) return INFLATE_EDATA;
            if (br_get(br, dist_extra[dsym], &extra) < 0) return INFLATE_EINPUT;
            size_t distance = (size_t)dist_base[dsym] + extra;

            if (distance > *dst_pos) return INFLATE_EDATA;
            if (*dst_pos + length > dst_capacity) return INFLATE_EOUTPUT;

            size_t s = *dst_pos - distance;
            for (size_t i = 0; i < length; i++)
                dst[*dst_pos + i] = dst[s + i];
            *dst_pos += length;
        }
    }
}

static int inflate_stored(BitReader *br, uint8_t *dst, size_t dst_capacity,
                          size_t *dst_pos)
{
    br_align(br);
    size_t p = br->pos;
    if (p + 4 > br->size) return INFLATE_EINPUT;
    uint16_t len  = (uint16_t)(br->data[p] | (br->data[p + 1] << 8));
    uint16_t nlen = (uint16_t)(br->data[p + 2] | (br->data[p + 3] << 8));
    p += 4;
    if ((uint16_t)~len != nlen) return INFLATE_EDATA;
    if (p + len > br->size) return INFLATE_EINPUT;
    if (*dst_pos + len > dst_capacity) return INFLATE_EOUTPUT;

    memcpy(dst + *dst_pos, br->data + p, len);
    *dst_pos += len;
    br->pos = p + len;
    br->bitbuf = 0;
    br->bitcnt = 0;
    return INFLATE_OK;
}

static int inflate_fixed(BitReader *br, uint8_t *dst, size_t dst_capacity,
                         size_t *dst_pos)
{
    uint8_t lengths[FIXLCODES];
    int i;
    for (i = 0; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++)      lengths[i] = 9;
    for (; i < 280; i++)      lengths[i] = 7;
    for (; i < FIXLCODES; i++)lengths[i] = 8;

    Huffman lencode, distcode;
    int rc = huff_build(&lencode, lengths, FIXLCODES);
    if (rc < 0) return rc;

    uint8_t dlengths[32];
    for (i = 0; i < 32; i++) dlengths[i] = 5;
    rc = huff_build(&distcode, dlengths, 32);
    if (rc < 0) return rc;

    return inflate_codes(br, &lencode, &distcode, dst, dst_capacity, dst_pos);
}

static int inflate_dynamic(BitReader *br, uint8_t *dst, size_t dst_capacity,
                           size_t *dst_pos)
{
    static const uint8_t order[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };
    uint32_t v;
    if (br_get(br, 5, &v) < 0) return INFLATE_EINPUT;
    int nlen = (int)v + 257;
    if (br_get(br, 5, &v) < 0) return INFLATE_EINPUT;
    int ndist = (int)v + 1;
    if (br_get(br, 4, &v) < 0) return INFLATE_EINPUT;
    int ncode = (int)v + 4;

    if (nlen > MAXLCODES || ndist > MAXDCODES) return INFLATE_EDATA;

    uint8_t lens[19] = {0};
    for (int i = 0; i < ncode; i++) {
        if (br_get(br, 3, &v) < 0) return INFLATE_EINPUT;
        lens[order[i]] = (uint8_t)v;
    }

    Huffman lencode, distcode;
    int rc = huff_build(&lencode, lens, 19);
    if (rc < 0) return rc;

    uint8_t lengths[MAXCODES];
    int idx = 0;
    while (idx < nlen + ndist) {
        int sym;
        rc = huff_decode(br, &lencode, &sym);
        if (rc != INFLATE_OK) return rc;

        if (sym < 16) {
            lengths[idx++] = (uint8_t)sym;
        } else if (sym == 16) {
            if (idx == 0) return INFLATE_EDATA;
            if (br_get(br, 2, &v) < 0) return INFLATE_EINPUT;
            int rep = 3 + (int)v;
            if (idx + rep > nlen + ndist) return INFLATE_EDATA;
            uint8_t prev = lengths[idx - 1];
            while (rep--) lengths[idx++] = prev;
        } else if (sym == 17) {
            if (br_get(br, 3, &v) < 0) return INFLATE_EINPUT;
            int rep = 3 + (int)v;
            if (idx + rep > nlen + ndist) return INFLATE_EDATA;
            while (rep--) lengths[idx++] = 0;
        } else if (sym == 18) {
            if (br_get(br, 7, &v) < 0) return INFLATE_EINPUT;
            int rep = 11 + (int)v;
            if (idx + rep > nlen + ndist) return INFLATE_EDATA;
            while (rep--) lengths[idx++] = 0;
        } else {
            return INFLATE_EDATA;
        }
    }

    rc = huff_build(&lencode, lengths, nlen);
    if (rc < 0) return rc;
    if (lengths[256] == 0) return INFLATE_EHUFFMAN;

    rc = huff_build(&distcode, lengths + nlen, ndist);
    if (rc < 0) return rc;

    return inflate_codes(br, &lencode, &distcode, dst, dst_capacity, dst_pos);
}

/* ──────── public functions ──────── */

int inflate_raw(const uint8_t *src, size_t src_size,
                uint8_t *dst, size_t dst_capacity,
                size_t *src_used, size_t *dst_used)
{
    if (!src || !dst || !src_used || !dst_used) return INFLATE_EINVAL;

    BitReader br;
    br_init(&br, src, src_size);

    size_t dst_pos = 0;
    int final = 0;

    while (!final) {
        uint32_t v;
        if (br_get(&br, 1, &v) < 0) goto einput;
        final = (int)v;
        if (br_get(&br, 2, &v) < 0) goto einput;
        int btype = (int)v;

        int rc;
        switch (btype) {
            case 0:  rc = inflate_stored (&br, dst, dst_capacity, &dst_pos); break;
            case 1:  rc = inflate_fixed  (&br, dst, dst_capacity, &dst_pos); break;
            case 2:  rc = inflate_dynamic(&br, dst, dst_capacity, &dst_pos); break;
            default: rc = INFLATE_EDATA; break;
        }

        if (rc != INFLATE_OK) {
            *src_used = br_bytes_consumed(&br);
            *dst_used = dst_pos;
            return rc;
        }
    }

    *src_used = br_bytes_consumed(&br);
    *dst_used = dst_pos;
    return INFLATE_OK;

    einput:
    *src_used = br_bytes_consumed(&br);
    *dst_used = dst_pos;
    return INFLATE_EINPUT;
}

int inflate_zlib(const uint8_t *src, size_t src_size,
                 uint8_t *dst, size_t dst_capacity,
                 size_t *src_used, size_t *dst_used)
{
    if (!src || !dst || !src_used || !dst_used) return INFLATE_EINVAL;

    *src_used = 0;
    *dst_used = 0;

    if (src_size < 2) return INFLATE_EINPUT;

    uint8_t cmf = src[0];
    uint8_t flg = src[1];

    if ((cmf & 0x0F) != 8 || (cmf >> 4) > 7) return INFLATE_EDATA;
    if ((((uint32_t)cmf << 8) | flg) % 31 != 0) return INFLATE_EDATA;
    if (flg & 0x20) return INFLATE_EDICT;

    size_t raw_src_used = 0, raw_dst_used = 0;
    int rc = inflate_raw(src + 2, src_size - 2,
                         dst, dst_capacity,
                         &raw_src_used, &raw_dst_used);

    *src_used = 2 + raw_src_used;
    *dst_used = raw_dst_used;
    if (rc != INFLATE_OK) return rc;

    size_t t = 2 + raw_src_used;
    if (t + 4 > src_size) return INFLATE_EINPUT;

    uint32_t expected = ((uint32_t)src[t]     << 24)
    | ((uint32_t)src[t + 1] << 16)
    | ((uint32_t)src[t + 2] << 8)
    |  (uint32_t)src[t + 3];

    if (adler32_update(1, dst, raw_dst_used) != expected)
        return INFLATE_ECHECKSUM;

    *src_used = t + 4;
    return INFLATE_OK;
}

const char *inflate_strerror(int code) {
    switch (code) {
        case INFLATE_OK:        return "ok";
        case INFLATE_EINVAL:    return "invalid argument";
        case INFLATE_EINPUT:    return "truncated input";
        case INFLATE_EOUTPUT:   return "output buffer too small";
        case INFLATE_EHUFFMAN:  return "invalid huffman tree";
        case INFLATE_EDATA:     return "corrupt deflate data";
        case INFLATE_ECHECKSUM: return "adler32 mismatch";
        case INFLATE_EDICT:     return "preset dictionary required";
        default:                return "unknown error";
    }
}
