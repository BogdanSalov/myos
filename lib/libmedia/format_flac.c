#include "media_format.h"

#include <stdlib.h>
#include <string.h>

/* FLAC (RFC 9639), up to 24 bits a sample. Written for MyOS. */

#define READ_SIZE   65536u
#define KEEP        8u                  /* bytes that may still be in the bit cache */
#define BLOCK_MAX   65535u
#define COVER_MAX   (32u << 20)
#define SEEK_NEAR   32768u              /* bytes that are decoded, not searched */

typedef struct {
    uint32_t block, channels, assignment;
    uint64_t sample;                    /* of its first frame */
} frame_header_t;

typedef struct {
    /* Bits, most significant first: cache holds `bits` of them at its top */
    uint8_t buf[KEEP + READ_SIZE];
    size_t pos, len;                    /* next byte for the cache */
    uint64_t base;                      /* offset of buf[0] in the file */
    uint64_t cache;
    unsigned bits;
    int end;                            /* read past the last byte */
    size_t crc_at;                      /* bytes before it are in crc */
    uint16_t crc;

    uint64_t first;                     /* offset of the first frame */
    unsigned block_max, block_fixed;
    int32_t *samples[MEDIA_CHANNELS_MAX];
    unsigned have, used;                /* frames decoded, given out */
    uint64_t position;                  /* of the frame at `used` */
} flac_t;

static uint16_t crc16_table[256];
static uint8_t crc8_table[256];

static void make_tables(void) {
    for(unsigned i = 0; i < 256; i++) {
        unsigned a = i, b = i << 8;
        for(int k = 0; k < 8; k++) {
            a = a << 1 ^ (a & 0x80 ? 0x07 : 0);
            b = b << 1 ^ (b & 0x8000 ? 0x8005 : 0);
        }
        crc8_table[i] = (uint8_t)a;
        crc16_table[i] = (uint16_t)b;
    }
}

/* --- Bits ---------------------------------------------------------------- */

static void crc_to(flac_t *s, size_t end) {
    for(; s->crc_at < end; s->crc_at++)
        s->crc = (uint16_t)(s->crc << 8 ^ crc16_table[s->crc >> 8 ^ s->buf[s->crc_at]]);
}

static int load(media_t *m, flac_t *s) {
    size_t keep = s->len < KEEP ? s->len : KEEP, drop = s->len - keep;
    crc_to(s, drop);
    s->crc_at -= drop;
    memmove(s->buf, s->buf + drop, keep);
    s->base += drop;
    s->pos = s->len = keep;
    s->len += source_read(m, s->buf + keep, READ_SIZE);
    return s->pos < s->len;
}

static void fill(media_t *m, flac_t *s) {
    while(s->bits <= 56) {
        if(s->pos == s->len && !load(m, s))
            return;
        s->cache |= (uint64_t)s->buf[s->pos++] << (56 - s->bits);
        s->bits += 8;
    }
}

static uint32_t get(media_t *m, flac_t *s, unsigned n) {   /* n <= 32 */
    if(n == 0)
        return 0;
    if(s->bits < n) {
        fill(m, s);
        if(s->bits < n) {
            s->end = 1;
            s->cache = 0;
            s->bits = 0;
            return 0;
        }
    }
    uint32_t v = (uint32_t)(s->cache >> (64 - n));
    s->cache <<= n;
    s->bits -= n;
    return v;
}

static int32_t get_signed(media_t *m, flac_t *s, unsigned n) {
    if(n == 0)
        return 0;
    return (int32_t)(get(m, s, n) << (32 - n)) >> (32 - n);
}

static uint32_t get_unary(media_t *m, flac_t *s) {
    uint32_t zeros = 0;
    for(;;) {
        if(s->bits == 0)
            fill(m, s);
        if(s->bits == 0) {
            s->end = 1;
            return 0;
        }
        if(s->cache) {
            unsigned n = (unsigned)__builtin_clzll(s->cache);
            s->cache = n == 63 ? 0 : s->cache << (n + 1);
            s->bits -= n + 1;
            return zeros + n;
        }
        zeros += s->bits;
        s->bits = 0;
    }
}

/* Offset in the file of the next byte (the reader is at a byte's start) */
static uint64_t tell(const flac_t *s) {
    return s->base + s->pos - s->bits / 8;
}

static int go(media_t *m, flac_t *s, uint64_t offset) {
    s->cache = 0;
    s->bits = 0;
    s->end = 0;
    if(offset >= s->base && offset <= s->base + s->len) {
        s->pos = (size_t)(offset - s->base);
    } else {
        s->pos = s->len = 0;
        s->base = offset;
        if(source_seek(m, offset) != MEDIA_OK)
            return MEDIA_ERR_IO;
    }
    s->crc_at = s->pos;
    s->crc = 0;
    return MEDIA_OK;
}

/* --- Frames -------------------------------------------------------------- */

static uint32_t header_byte(media_t *m, flac_t *s, uint8_t *crc) {
    uint32_t v = get(m, s, 8);
    *crc = crc8_table[*crc ^ v];
    return v;
}

/* The two sync bytes were read. 0: this is not a frame of this file */
static int parse_header(media_t *m, flac_t *s, uint32_t second, frame_header_t *h) {
    uint8_t crc = crc8_table[crc8_table[0xFF] ^ second];
    uint32_t sizes = header_byte(m, s, &crc), kind = header_byte(m, s, &crc);
    uint32_t lead = header_byte(m, s, &crc);
    uint64_t number = lead;
    if(lead & 0x80) {                   /* like UTF-8, up to 36 bits */
        int more = __builtin_clz(~(lead << 24)) - 1;
        if(more < 1 || more > 6)
            return 0;
        number = more == 6 ? 0 : lead & (0x3Fu >> more);
        while(more--) {
            uint32_t b = header_byte(m, s, &crc);
            if((b & 0xC0) != 0x80)
                return 0;
            number = number << 6 | (b & 0x3F);
        }
    }
    uint32_t size = sizes >> 4, rate = sizes & 15;
    if(size == 0 || rate == 15)
        return 0;
    if(size == 1) h->block = 192;
    else if(size < 6) h->block = 576u << (size - 2);
    else if(size == 6) h->block = header_byte(m, s, &crc) + 1;
    else if(size == 7) {
        h->block = header_byte(m, s, &crc) << 8;
        h->block = (h->block | header_byte(m, s, &crc)) + 1;
    } else h->block = 256u << (size - 8);
    for(unsigned n = rate == 12 ? 1 : rate > 12 ? 2 : 0; n; n--)
        header_byte(m, s, &crc);
    if(get(m, s, 8) != crc || s->end)
        return 0;
    static const uint8_t depth[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    unsigned bits = kind >> 1 & 7;
    h->assignment = kind >> 4;
    h->channels = h->assignment < 8 ? h->assignment + 1 : 2;
    h->sample = second & 1 ? number : number * s->block_fixed;
    return !(kind & 1) && h->assignment <= 10 && bits != 3 && (!bits || depth[bits] == m->info.bits) &&
           h->channels == m->info.channels && h->block <= s->block_max &&
           (!m->info.frames || h->sample < m->info.frames);
}

/* Finds the next frame from here on and reads its header; at gets its offset */
static int find_frame(media_t *m, flac_t *s, frame_header_t *h, uint64_t *at) {
    uint32_t last = get(m, s, 8);
    while(!s->end) {
        uint32_t b = get(m, s, 8);
        if(last == 0xFF && (b & 0xFE) == 0xF8 && !s->end) {
            *at = tell(s) - 2;
            /* The checksum of the frame starts here */
            crc_to(s, (size_t)(*at - s->base));
            s->crc = 0;
            if(parse_header(m, s, b, h))
                return 1;
            if(go(m, s, *at + 1) != MEDIA_OK)
                return 0;
            b = get(m, s, 8);
        }
        last = b;
    }
    return 0;
}

static int residual(media_t *m, flac_t *s, int32_t *out, unsigned block, unsigned order) {
    unsigned method = get(m, s, 2), parts = get(m, s, 4);
    if(method > 1 || block & ((1u << parts) - 1) || (block >> parts) < order)
        return 0;
    unsigned width = method ? 5 : 4, escape = method ? 31 : 15, i = order;
    for(unsigned p = 0; p < 1u << parts; p++) {
        unsigned end = (p + 1) * (block >> parts), k = get(m, s, width);
        if(k == escape) {
            unsigned n = get(m, s, 5);
            for(; i < end; i++)
                out[i] = get_signed(m, s, n);
        } else {
            for(; i < end; i++) {
                uint32_t q = get_unary(m, s);
                uint32_t v = q << k | get(m, s, k);
                out[i] = (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
            }
        }
        if(s->end)
            return 0;
    }
    return 1;
}

/* Sums wrap around like the encoder's: in damaged data they may overflow */
static void predict(int32_t *x, unsigned block, unsigned order, const int32_t *c, unsigned shift) {
    for(unsigned i = order; i < block; i++) {
        int64_t sum = 0;
        for(unsigned k = 0; k < order; k++)
            sum += (int64_t)c[k] * x[i - 1 - k];
        x[i] = (int32_t)((uint32_t)x[i] + (uint32_t)(sum >> shift));
    }
}

static int subframe(media_t *m, flac_t *s, int32_t *out, unsigned block, unsigned bits) {
    static const int32_t fixed[5][4] = { {0}, {1}, {2, -1}, {3, -3, 1}, {4, -6, 4, -1} };
    unsigned type = get(m, s, 8), wasted = 0;
    if(type & 0x80)
        return 0;
    if(type & 1) {
        wasted = get_unary(m, s) + 1;
        if(wasted >= bits)
            return 0;
        bits -= wasted;
    }
    type = type >> 1 & 0x3F;
    if(type == 0) {
        int32_t v = get_signed(m, s, bits);
        for(unsigned i = 0; i < block; i++)
            out[i] = v;
    } else if(type == 1) {
        for(unsigned i = 0; i < block; i++)
            out[i] = get_signed(m, s, bits);
    } else if((type >= 8 && type <= 12) || type >= 32) {
        unsigned order = type >= 32 ? type - 31 : type - 8, shift = 0;
        int32_t c[32];
        if(order > block)
            return 0;
        for(unsigned i = 0; i < order; i++)
            out[i] = get_signed(m, s, bits);
        if(type >= 32) {
            unsigned precision = get(m, s, 4) + 1;
            int32_t by = get_signed(m, s, 5);
            if(precision == 16 || by < 0)
                return 0;
            shift = (unsigned)by;
            for(unsigned i = 0; i < order; i++)
                c[i] = get_signed(m, s, precision);
        }
        if(!residual(m, s, out, block, order))
            return 0;
        predict(out, block, order, type >= 32 ? c : fixed[order], shift);
    } else {
        return 0;
    }
    if(wasted)
        for(unsigned i = 0; i < block; i++)
            out[i] = (int32_t)((uint32_t)out[i] << wasted);
    return !s->end;
}

static int decode(media_t *m, flac_t *s, const frame_header_t *h) {
    for(unsigned c = 0; c < h->channels; c++) {
        /* The difference of two channels needs a bit more */
        int side = (h->assignment == 8 && c == 1) || (h->assignment == 9 && c == 0) ||
                   (h->assignment == 10 && c == 1);
        if(!subframe(m, s, s->samples[c], h->block, m->info.bits + side))
            return 0;
    }
    get(m, s, s->bits % 8);
    crc_to(s, (size_t)(tell(s) - s->base));
    uint16_t crc = s->crc;
    if(get(m, s, 16) != crc || s->end)
        return 0;
    int32_t *a = s->samples[0], *b = s->samples[1];
    for(unsigned i = 0; h->assignment >= 8 && i < h->block; i++) {
        uint32_t x = (uint32_t)a[i], y = (uint32_t)b[i];
        if(h->assignment == 8) {
            b[i] = (int32_t)(x - y);
        } else if(h->assignment == 9) {
            a[i] = (int32_t)(x + y);
        } else {
            x = x << 1 | (y & 1);
            a[i] = (int32_t)(x + y) >> 1;
            b[i] = (int32_t)(x - y) >> 1;
        }
    }
    return 1;
}

/* Decodes the next good frame; damaged ones are left out. 0: the end */
static int next_frame(media_t *m, flac_t *s) {
    frame_header_t h;
    uint64_t at;
    s->have = s->used = 0;
    while(find_frame(m, s, &h, &at)) {
        if(decode(m, s, &h)) {
            s->have = h.block;
            s->position = h.sample;
            return 1;
        }
        if(go(m, s, at + 2) != MEDIA_OK)
            return 0;
    }
    return 0;
}

/* --- The file ------------------------------------------------------------ */

static int flac_probe(const uint8_t *h, size_t n) {
    return n >= 4 && !memcmp(h, "fLaC", 4);
}

static void read_comments(media_t *m, uint32_t size) {
    uint8_t h[4];
    uint64_t at = source_tell(m), end = at + size;
    if(source_read(m, h, 4) != 4)
        return;
    at += 4 + (uint64_t)le32(h);        /* the encoder's name */
    if(at + 4 > end || source_seek(m, at) != MEDIA_OK || source_read(m, h, 4) != 4)
        return;
    at += 4;
    for(uint32_t n = le32(h); n && at + 4 <= end; n--) {
        char text[1024];
        if(source_seek(m, at) != MEDIA_OK || source_read(m, h, 4) != 4)
            return;
        uint32_t length = le32(h);
        at += 4;
        if(length > end - at)
            return;
        size_t want = length < sizeof(text) ? length : sizeof(text);
        if(source_read(m, text, want) != want)
            return;
        tags_vorbis_comment(m, text, want);
        at += length;
    }
}

static void read_picture(media_t *m, uint32_t size) {
    uint8_t h[20];
    uint64_t at = source_tell(m), end = at + size;
    if(source_read(m, h, 8) != 8)       /* kind, length of the type */
        return;
    at += 8 + (uint64_t)be32(h + 4);
    if(at + 4 > end || source_seek(m, at) != MEDIA_OK || source_read(m, h, 4) != 4)
        return;
    at += 4 + (uint64_t)be32(h);        /* the description */
    if(at + 20 > end || source_seek(m, at) != MEDIA_OK || source_read(m, h, 20) != 20)
        return;
    uint32_t n = be32(h + 16);          /* after width, height, depth, colors */
    if(!n || n > end - at - 20 || n > COVER_MAX)
        return;
    uint8_t *data = malloc(n);
    if(data && source_read(m, data, n) != n) {
        free(data);
        data = NULL;
    }
    tags_set_cover(m, data, n);
}

static int flac_open(media_t *m) {
    flac_t *s = m->state = calloc(1, sizeof(*s));
    if(!s)
        return MEDIA_ERR_MEMORY;
    if(!crc8_table[1])
        make_tables();
    uint8_t h[34];
    if(source_read(m, h, 4) != 4 || !flac_probe(h, 4))
        return MEDIA_ERR_FORMAT;
    uint64_t at = m->start + 4;
    for(int last = 0; !last;) {
        if(source_seek(m, at) != MEDIA_OK || source_read(m, h, 4) != 4)
            return MEDIA_ERR_DATA;
        last = h[0] & 0x80;
        unsigned type = h[0] & 0x7F;
        uint32_t size = be24(h + 1);
        at += 4;
        if(type == 0) {
            if(size < 34 || source_read(m, h, 34) != 34)
                return MEDIA_ERR_DATA;
            unsigned least = (unsigned)h[0] << 8 | h[1];
            s->block_max = (unsigned)h[2] << 8 | h[3];
            s->block_fixed = least;
            m->info.rate = be24(h + 10) >> 4;
            m->info.channels = (h[12] >> 1 & 7) + 1;
            m->info.bits = ((h[12] & 1u) << 4 | h[13] >> 4) + 1;
            m->info.frames = (uint64_t)(h[13] & 15) << 32 | be32(h + 14);
        } else if(type == 4) {
            read_comments(m, size);
        } else if(type == 6 && !(m->flags & MEDIA_INFO_ONLY)) {
            read_picture(m, size);
        }
        at += size;
    }
    if(!m->info.rate || !s->block_max)
        return MEDIA_ERR_DATA;
    if(m->info.bits < 4 || m->info.bits > 24)
        return MEDIA_ERR_UNSUPPORTED;
    s->first = at;
    if(m->flags & MEDIA_INFO_ONLY)
        return MEDIA_OK;
    for(unsigned c = 0; c < m->info.channels; c++)
        if(!(s->samples[c] = malloc(s->block_max * sizeof(int32_t))))
            return MEDIA_ERR_MEMORY;
    s->base = at + 1;                   /* nothing is buffered: go() reads the file */
    return go(m, s, at);
}

static int flac_read(media_t *m, float *out, unsigned frames) {
    flac_t *s = m->state;
    if(!s->samples[0])
        return MEDIA_ERR_UNSUPPORTED;   /* opened for its information only */
    if(s->used == s->have && !next_frame(m, s))
        return ferror(m->file) ? MEDIA_ERR_IO : 0;
    unsigned n = s->have - s->used, channels = m->info.channels;
    if(n > frames)
        n = frames;
    const float scale = 1.0f / (float)(1u << (m->info.bits - 1));
    for(unsigned c = 0; c < channels; c++)
        for(unsigned i = 0; i < n; i++)
            out[i * channels + c] = (float)s->samples[c][s->used + i] * scale;
    s->used += n;
    s->position += n;
    return (int)n;
}

/* Halves the part of the file that holds the frame, by the numbers in the
 * headers found there, and decodes the last bit of the way */
static int flac_seek(media_t *m, uint64_t frame) {
    flac_t *s = m->state;
    uint64_t low = s->first, high = m->size;
    if(!s->samples[0])
        return MEDIA_ERR_UNSUPPORTED;
    while(high > low && high - low > SEEK_NEAR) {
        uint64_t middle = low + (high - low) / 2, at;
        frame_header_t h;
        if(go(m, s, middle) != MEDIA_OK)
            return MEDIA_ERR_IO;
        if(!find_frame(m, s, &h, &at) || at >= high || h.sample > frame)
            high = middle;
        else
            low = at;
    }
    if(go(m, s, low) != MEDIA_OK)
        return MEDIA_ERR_IO;
    while(next_frame(m, s)) {
        if(frame < s->position + s->have) {
            s->used = frame > s->position ? (unsigned)(frame - s->position) : 0;
            s->position += s->used;
            return MEDIA_OK;
        }
    }
    return MEDIA_OK;                    /* past the end: the next read says so */
}

static void flac_close(media_t *m) {
    flac_t *s = m->state;
    for(unsigned c = 0; s && c < MEDIA_CHANNELS_MAX; c++)
        free(s->samples[c]);
    free(s);
}

const media_format_t media_format_flac = {
    .name = "FLAC", .description = "FLAC audio", .patterns = "*.flac;*.fla",
    .probe = flac_probe, .open = flac_open, .read = flac_read, .seek = flac_seek, .close = flac_close,
};
