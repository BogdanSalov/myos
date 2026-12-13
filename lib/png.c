#include <string.h>
#include <stdlib.h>
#include <png.h>
#include <zlib.h>

/* Can be overridden, e.g. in the kernel: -DPNG_MALLOC=kmalloc -DPNG_FREE=kfree */
#ifndef PNG_MALLOC
#define PNG_MALLOC malloc
#endif
#ifndef PNG_FREE
#define PNG_FREE free
#endif

#ifndef PNG_MAX_DIM
#define PNG_MAX_DIM 16384
#endif
#ifndef PNG_MAX_PIXELS
#define PNG_MAX_PIXELS (64u * 1024u * 1024u)
#endif

static const uint8_t png_sig[8] = {0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A};

/* ── CRC32 (IEEE 802.3) ─────────────────────────────────────────────────── */
static uint32_t crc_table[256];
static int crc_ready = 0;

static void crc_build(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[n] = c;
    }
    crc_ready = 1;
}

static uint32_t png_crc32(const uint8_t *buf, size_t len) {
    if (!crc_ready) crc_build();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        c = crc_table[(c ^ buf[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
    | ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* ── Parser state ───────────────────────────────────────────────────────── */
typedef struct {
    uint32_t width, height;
    uint8_t  bit_depth, color_type, compression, filter, interlace;
    uint8_t  plte[256 * 3];
    int      plte_size;
    uint8_t  trns[256];
    int      trns_len;
    uint8_t *idat;
    size_t   idat_len, idat_cap;
} PngCtx;

static int channels_for(int ct) {
    switch (ct) {
        case 0: return 1;
        case 2: return 3;
        case 3: return 1;
        case 4: return 2;
        case 6: return 4;
    }
    return -1;
}

static int valid_bit_depth(int ct, int bd) {
    switch (ct) {
        case 0: return bd==1||bd==2||bd==4||bd==8||bd==16;
        case 2: return bd==8||bd==16;
        case 3: return bd==1||bd==2||bd==4||bd==8;
        case 4: return bd==8||bd==16;
        case 6: return bd==8||bd==16;
    }
    return 0;
}

static int pass_dim(int total, int start, int step) {
    if (total <= start) return 0;
    return (total - start + step - 1) / step;
}

/* Exact size of the inflated stream: the sum over all passes */
static size_t compute_inflated_size(int w, int h, int ch, int bd, int interlace) {
    static const int X0[7] = {0,4,0,2,0,1,0};
    static const int Y0[7] = {0,0,4,0,2,0,1};
    static const int DX[7] = {8,8,4,4,2,2,1};
    static const int DY[7] = {8,8,8,4,4,2,2};
    size_t total = 0;
    int np = interlace ? 7 : 1;
    for (int p = 0; p < np; p++) {
        int pw = pass_dim(w, interlace ? X0[p] : 0, interlace ? DX[p] : 1);
        int ph = pass_dim(h, interlace ? Y0[p] : 0, interlace ? DY[p] : 1);
        if (pw == 0 || ph == 0) continue;
        size_t bpl = ((size_t)pw * ch * bd + 7) / 8;
        total += (size_t)ph * (1 + bpl);
    }
    return total;
}

/* ── Paeth predictor ─────────────────────────────────────────────────────── */
static int paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* ── Unfilter one scanline ──────────────────────────────────────────────── */
static int unfilter_line(int filter, const uint8_t *in, uint8_t *out,
                         const uint8_t *prev, size_t len, int bpp)
{
    switch (filter) {
        case 0:
            memcpy(out, in, len);
            return PNG_OK;
        case 1:
            for (size_t i = 0; i < len; i++) {
                int a = (i >= (size_t)bpp) ? out[i - bpp] : 0;
                out[i] = (uint8_t)(in[i] + a);
            }
            return PNG_OK;
        case 2:
            for (size_t i = 0; i < len; i++) {
                int b = prev ? prev[i] : 0;
                out[i] = (uint8_t)(in[i] + b);
            }
            return PNG_OK;
        case 3:
            for (size_t i = 0; i < len; i++) {
                int a = (i >= (size_t)bpp) ? out[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                out[i] = (uint8_t)(in[i] + ((a + b) >> 1));
            }
            return PNG_OK;
        case 4:
            for (size_t i = 0; i < len; i++) {
                int a = (i >= (size_t)bpp) ? out[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
                out[i] = (uint8_t)(in[i] + paeth(a, b, c));
            }
            return PNG_OK;
    }
    return PNG_EBADFILTER;
}

/* ── Sub-byte samples (1, 2, 4 bits) ───────────────────────────────────── */
static uint32_t get_sub_byte(const uint8_t *line, int x, int bd) {
    int bit_pos = x * bd;
    int byte_idx = bit_pos / 8;
    int shift = 8 - bd - (bit_pos % 8);
    return (line[byte_idx] >> shift) & ((1u << bd) - 1);
}

/* ── One pixel → RGBA8 ─────────────────────────────────────────────────── */
static int convert_pixel(const uint8_t *line, int x, PngCtx *ctx, uint8_t *out) {
    int ct = ctx->color_type;
    int bd = ctx->bit_depth;
    uint8_t r = 0, g = 0, b = 0, a = 255;

    switch (ct) {
        case 0: { /* grayscale */
            uint16_t v16;
            uint8_t gv;
            if (bd == 16) {
                v16 = ((uint16_t)line[x*2] << 8) | line[x*2+1];
                gv = line[x*2];
            } else if (bd == 8) {
                v16 = line[x];
                gv = line[x];
            } else {
                uint32_t raw = get_sub_byte(line, x, bd);
                uint32_t maxv = (1u << bd) - 1;
                v16 = (uint16_t)raw;
                gv = (uint8_t)((raw * 255 + maxv/2) / maxv);
            }
            r = g = b = gv;
            if (ctx->trns_len == 2) {
                uint16_t tv = ((uint16_t)ctx->trns[0] << 8) | ctx->trns[1];
                if (v16 == tv) a = 0;
            }
            break;
        }
        case 2: { /* RGB */
            uint16_t rr, gg, bb;
            if (bd == 8) {
                rr = line[x*3]; gg = line[x*3+1]; bb = line[x*3+2];
                r = (uint8_t)rr; g = (uint8_t)gg; b = (uint8_t)bb;
            } else {
                rr = ((uint16_t)line[x*6] << 8) | line[x*6+1];
                gg = ((uint16_t)line[x*6+2] << 8) | line[x*6+3];
                bb = ((uint16_t)line[x*6+4] << 8) | line[x*6+5];
                r = (uint8_t)(rr >> 8); g = (uint8_t)(gg >> 8); b = (uint8_t)(bb >> 8);
            }
            if (ctx->trns_len == 6) {
                uint16_t tr = ((uint16_t)ctx->trns[0] << 8) | ctx->trns[1];
                uint16_t tg = ((uint16_t)ctx->trns[2] << 8) | ctx->trns[3];
                uint16_t tb = ((uint16_t)ctx->trns[4] << 8) | ctx->trns[5];
                if (rr == tr && gg == tg && bb == tb) a = 0;
            }
            break;
        }
        case 3: { /* palette */
            uint32_t idx = (bd == 8) ? line[x] : get_sub_byte(line, x, bd);
            if ((int)idx >= ctx->plte_size) return PNG_EFORMAT;
            r = ctx->plte[idx*3];
            g = ctx->plte[idx*3+1];
            b = ctx->plte[idx*3+2];
            if ((int)idx < ctx->trns_len) a = ctx->trns[idx];
            break;
        }
        case 4: { /* gray + alpha */
            if (bd == 8) {
                r = g = b = line[x*2];
                a = line[x*2+1];
            } else {
                r = g = b = line[x*4];
                a = line[x*4+2];
            }
            break;
        }
        case 6: { /* RGBA */
            if (bd == 8) {
                r = line[x*4]; g = line[x*4+1]; b = line[x*4+2]; a = line[x*4+3];
            } else {
                r = line[x*8]; g = line[x*8+2]; b = line[x*8+4]; a = line[x*8+6];
            }
            break;
        }
        default:
            return PNG_EUNSUP;
    }
    out[0] = r; out[1] = g; out[2] = b; out[3] = a;
    return PNG_OK;
}

/* ── All passes (Adam7, or one pass) ───────────────────────────────────── */
static int process_passes(const uint8_t *inflated, size_t inflated_size,
                          PngCtx *ctx, uint8_t *rgba)
{
    static const int X0[7] = {0,4,0,2,0,1,0};
    static const int Y0[7] = {0,0,4,0,2,0,1};
    static const int DX[7] = {8,8,4,4,2,2,1};
    static const int DY[7] = {8,8,8,4,4,2,2};

    int ch  = channels_for(ctx->color_type);
    int bpp = (ctx->bit_depth < 8) ? 1 : (ctx->bit_depth / 8) * ch;
    size_t in_pos = 0;
    int np = ctx->interlace ? 7 : 1;

    for (int p = 0; p < np; p++) {
        int x0 = ctx->interlace ? X0[p] : 0;
        int y0 = ctx->interlace ? Y0[p] : 0;
        int dx = ctx->interlace ? DX[p] : 1;
        int dy = ctx->interlace ? DY[p] : 1;

        int pw = pass_dim((int)ctx->width,  x0, dx);
        int ph = pass_dim((int)ctx->height, y0, dy);
        if (pw == 0 || ph == 0) continue;

        size_t bpl = ((size_t)pw * ch * ctx->bit_depth + 7) / 8;
        uint8_t *rows = PNG_MALLOC(2 * bpl);
        if (!rows) return PNG_EOOM;

        uint8_t *prev = NULL;
        int cur_idx = 0;
        for (int y = 0; y < ph; y++) {
            if (in_pos + 1 + bpl > inflated_size) {
                PNG_FREE(rows);
                return PNG_EINPUT;
            }
            int filter = inflated[in_pos++];
            uint8_t *cur = rows + (size_t)cur_idx * bpl;
            int rc = unfilter_line(filter, inflated + in_pos, cur, prev, bpl, bpp);
            if (rc != PNG_OK) { PNG_FREE(rows); return rc; }
            in_pos += bpl;

            int oy = y0 + y * dy;
            for (int x = 0; x < pw; x++) {
                int ox = x0 + x * dx;
                uint8_t *out = rgba + ((size_t)oy * ctx->width + ox) * 4;
                rc = convert_pixel(cur, x, ctx, out);
                if (rc != PNG_OK) { PNG_FREE(rows); return rc; }
            }
            prev = cur;
            cur_idx ^= 1;
        }
        PNG_FREE(rows);
    }
    return PNG_OK;
}

/* ── Growing the IDAT buffer ───────────────────────────────────────────── */
static int idat_grow(PngCtx *ctx, size_t need) {
    if (need > SIZE_MAX - ctx->idat_len) return -1;
    if (ctx->idat_len + need <= ctx->idat_cap) return 0;

    size_t new_cap = ctx->idat_cap ? ctx->idat_cap : 65536;
    while (new_cap < ctx->idat_len + need) {
        if (new_cap > SIZE_MAX / 2) return -1;
        new_cap *= 2;
    }
    uint8_t *p = PNG_MALLOC(new_cap);
    if (!p) return -1;
    if (ctx->idat) {
        memcpy(p, ctx->idat, ctx->idat_len);
        PNG_FREE(ctx->idat);
    }
    ctx->idat = p;
    ctx->idat_cap = new_cap;
    return 0;
}

/* ── Entry point ───────────────────────────────────────────────────────── */
int png_decode(const uint8_t *src, size_t src_size, PngImage *out) {
    if (!src || !out) return PNG_EINVAL;
    out->rgba = NULL;
    out->width = out->height = 0;

    if (src_size < 8) return PNG_EINPUT;
    if (memcmp(src, png_sig, 8) != 0) return PNG_EFORMAT;

    PngCtx ctx;
    memset(&ctx, 0, sizeof(ctx));

    size_t pos = 8;
    int have_ihdr = 0, have_iend = 0;

    while (pos + 12 <= src_size) {
        uint32_t length = be32(src + pos);
        const uint8_t *type = src + pos + 4;
        const uint8_t *data = src + pos + 8;

        if (length > 0x7FFFFFFFu) goto fmt_err;
        if ((size_t)length + 12 > src_size - pos) goto in_err;

        if (png_crc32(type, 4 + length) != be32(data + length)) goto crc_err;

        if (memcmp(type, "IHDR", 4) == 0) {
            if (have_ihdr || length != 13) goto fmt_err;
            ctx.width       = be32(data);
            ctx.height      = be32(data + 4);
            ctx.bit_depth   = data[8];
            ctx.color_type  = data[9];
            ctx.compression = data[10];
            ctx.filter      = data[11];
            ctx.interlace   = data[12];

            if (!valid_bit_depth(ctx.color_type, ctx.bit_depth)) goto unsup_err;
            if (ctx.compression != 0 || ctx.filter != 0 || ctx.interlace > 1) goto unsup_err;
            if (ctx.width == 0 || ctx.height == 0) goto fmt_err;
            if (ctx.width > PNG_MAX_DIM || ctx.height > PNG_MAX_DIM) goto unsup_err;
            if ((uint64_t)ctx.width * ctx.height > PNG_MAX_PIXELS) goto unsup_err;
            have_ihdr = 1;
        }
        else if (memcmp(type, "PLTE", 4) == 0) {
            /* Required for indexed images, forbidden for gray ones; truecolor
             * images may carry a suggested palette, which is ignored */
            if (!have_ihdr || ctx.color_type == 0 || ctx.color_type == 4) goto fmt_err;
            if (length == 0 || length % 3 != 0 || length > 256 * 3) goto fmt_err;
            if (ctx.color_type != 3) { pos += 12 + length; continue; }
            memcpy(ctx.plte, data, length);
            ctx.plte_size = (int)(length / 3);
        }
        else if (memcmp(type, "tRNS", 4) == 0) {
            if (!have_ihdr || length > 256) goto fmt_err;
            memcpy(ctx.trns, data, length);
            ctx.trns_len = (int)length;
        }
        else if (memcmp(type, "IDAT", 4) == 0) {
            if (!have_ihdr) goto fmt_err;
            if (idat_grow(&ctx, length) != 0) goto oom_err;
            memcpy(ctx.idat + ctx.idat_len, data, length);
            ctx.idat_len += length;
        }
        else if (memcmp(type, "IEND", 4) == 0) {
            have_iend = 1;
            break;
        }
        /* other (ancillary) chunks are ignored */

        pos += 12 + length;
    }

    if (!have_ihdr) goto fmt_err;
    if (!have_iend) goto in_err;
    if (ctx.color_type == 3 && ctx.plte_size == 0) goto fmt_err;
    if (ctx.idat_len == 0) goto fmt_err;

    {
        int ch = channels_for(ctx.color_type);
        size_t inflated_size = compute_inflated_size(
            (int)ctx.width, (int)ctx.height, ch, ctx.bit_depth, ctx.interlace);
        if (inflated_size == 0) goto fmt_err;

        size_t rgba_size = (size_t)ctx.width * ctx.height * 4;
        uint8_t *rgba = PNG_MALLOC(rgba_size);
        if (!rgba) goto oom_err;

        uint8_t *inflated = PNG_MALLOC(inflated_size);
        if (!inflated) { PNG_FREE(rgba); goto oom_err; }

        size_t src_used = 0, dst_used = 0;
        int irc = inflate_zlib(ctx.idat, ctx.idat_len,
                               inflated, inflated_size,
                               &src_used, &dst_used);
        PNG_FREE(ctx.idat);
        if (irc != INFLATE_OK) {
            PNG_FREE(inflated); PNG_FREE(rgba);
            return PNG_EZLIB;
        }
        if (dst_used != inflated_size) {
            PNG_FREE(inflated); PNG_FREE(rgba);
            return PNG_EINPUT;
        }

        int rc = process_passes(inflated, inflated_size, &ctx, rgba);
        PNG_FREE(inflated);
        if (rc != PNG_OK) { PNG_FREE(rgba); return rc; }

        out->width  = ctx.width;
        out->height = ctx.height;
        out->rgba   = rgba;
    }
    return PNG_OK;

    fmt_err:   PNG_FREE(ctx.idat); return PNG_EFORMAT;
    in_err:    PNG_FREE(ctx.idat); return PNG_EINPUT;
    crc_err:   PNG_FREE(ctx.idat); return PNG_ECRC;
    unsup_err: PNG_FREE(ctx.idat); return PNG_EUNSUP;
    oom_err:   PNG_FREE(ctx.idat); return PNG_EOOM;
}

void png_free(PngImage *img) {
    if (!img) return;
    if (img->rgba) PNG_FREE(img->rgba);
    img->rgba = NULL;
    img->width = img->height = 0;
}

const char *png_strerror(int code) {
    switch (code) {
        case PNG_OK:         return "ok";
        case PNG_EINVAL:     return "invalid argument";
        case PNG_EINPUT:     return "truncated input";
        case PNG_EFORMAT:    return "bad PNG structure";
        case PNG_ECRC:       return "CRC mismatch";
        case PNG_EUNSUP:     return "unsupported PNG variant";
        case PNG_EOOM:       return "out of memory";
        case PNG_EZLIB:      return "zlib decompression failed";
        case PNG_EBADFILTER: return "invalid scanline filter";
        default:             return "unknown error";
    }
}
