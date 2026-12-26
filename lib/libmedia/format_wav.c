#include "media_format.h"

#include <stdlib.h>
#include <string.h>

#define WAV_PCM        1U
#define WAV_FLOAT      3U
#define WAV_EXTENSIBLE 0xFFFEU
#define BLOCK_FRAMES   512U

typedef struct {
    unsigned kind, block;               /* bytes per frame */
    uint64_t data, frames, position;    /* offset in the file; in frames */
    uint8_t buffer[BLOCK_FRAMES * MEDIA_CHANNELS_MAX * 8];
} wav_t;

static int wav_probe(const uint8_t *h, size_t n) {
    return n >= 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4);
}

static int parse_format(media_t *m, wav_t *s, const uint8_t *f, uint64_t size) {
    s->kind = le16(f);
    s->block = le16(f + 12);
    m->info.channels = le16(f + 2);
    m->info.rate = le32(f + 4);
    m->info.bits = le16(f + 14);
    /* The sub-format GUID starts with the real tag */
    if(s->kind == WAV_EXTENSIBLE && size >= 40)
        s->kind = le16(f + 24);
    unsigned bits = m->info.bits;
    if(m->info.channels == 0 || m->info.channels > MEDIA_CHANNELS_MAX ||
       m->info.rate < 4000 || m->info.rate > 192000 ||
       !((s->kind == WAV_PCM && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) ||
         (s->kind == WAV_FLOAT && (bits == 32 || bits == 64))))
        return MEDIA_ERR_UNSUPPORTED;
    return s->block == m->info.channels * bits / 8 ? MEDIA_OK : MEDIA_ERR_DATA;
}

/* LIST INFO: chunks with one text each */
static void read_info(media_t *m, uint64_t at, uint64_t end) {
    uint8_t h[8], text[MEDIA_TAG_SIZE];
    while(at + 8 <= end && source_seek(m, at) == MEDIA_OK && source_read(m, h, 8) == 8) {
        uint32_t size = le32(h + 4);
        size_t n = source_read(m, text, size < sizeof(text) ? size : sizeof(text));
        if(!memcmp(h, "INAM", 4) && !m->info.title[0]) tags_set_text(m->info.title, text, n);
        else if(!memcmp(h, "IART", 4) && !m->info.artist[0]) tags_set_text(m->info.artist, text, n);
        else if(!memcmp(h, "IPRD", 4) && !m->info.album[0]) tags_set_text(m->info.album, text, n);
        at += 8 + (uint64_t)size + (size & 1);
    }
}

/* Sizes written by streaming programs (0 or 0xffffffff) and truncated files
 * play up to the end of the file */
static int wav_open(media_t *m) {
    wav_t *s = m->state = calloc(1, sizeof(*s));
    if(!s)
        return MEDIA_ERR_MEMORY;
    uint8_t h[12];
    if(source_read(m, h, 12) != 12 || !wav_probe(h, 12))
        return MEDIA_ERR_FORMAT;
    int have_format = 0;
    uint64_t bytes = 0;
    for(uint64_t at = m->start + 12; at + 8 <= m->size;) {
        if(source_seek(m, at) != MEDIA_OK || source_read(m, h, 8) != 8)
            return MEDIA_ERR_IO;
        uint64_t size = le32(h + 4);
        at += 8;
        if(!memcmp(h, "fmt ", 4) && !have_format) {
            uint8_t f[40] = {0};
            size_t want = size < sizeof(f) ? (size_t)size : sizeof(f);
            if(size < 16 || source_read(m, f, want) != want)
                return MEDIA_ERR_DATA;
            int rc = parse_format(m, s, f, size);
            if(rc != MEDIA_OK)
                return rc;
            have_format = 1;
        } else if(!memcmp(h, "data", 4) && !s->data) {
            s->data = at;
            bytes = size == 0 || size == 0xFFFFFFFFU || size > m->size - at ? m->size - at : size;
            size = bytes;
        } else if(!memcmp(h, "LIST", 4) && size >= 4 &&
                  source_read(m, h, 4) == 4 && !memcmp(h, "INFO", 4)) {
            read_info(m, at + 4, at + size < m->size ? at + size : m->size);
        } else if(!memcmp(h, "id3 ", 4) || !memcmp(h, "ID3 ", 4)) {
            tags_read_id3v2(m, at);
        }
        at += size + (size & 1);
    }
    if(!have_format || !s->data)
        return MEDIA_ERR_DATA;
    m->info.frames = s->frames = bytes / s->block;
    m->info.bitrate = m->info.rate * s->block * 8;
    return source_seek(m, s->data);
}

static float sample(const wav_t *s, const uint8_t *p, unsigned bits) {
    if(s->kind == WAV_FLOAT) {
        float f;
        double d;
        if(bits == 32) {
            memcpy(&f, p, 4);
            return f;
        }
        memcpy(&d, p, 8);
        return (float)d;
    }
    switch(bits) {
    case 8: return ((int)p[0] - 128) / 128.0f;
    case 16: return (int16_t)le16(p) / 32768.0f;
    case 24: return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
    default: return (int32_t)le32(p) / 2147483648.0f;
    }
}

static int wav_read(media_t *m, float *out, unsigned frames) {
    wav_t *s = m->state;
    if(frames > BLOCK_FRAMES)
        frames = BLOCK_FRAMES;
    if(frames > s->frames - s->position)
        frames = (unsigned)(s->frames - s->position);
    unsigned n = (unsigned)(source_read(m, s->buffer, (size_t)frames * s->block) / s->block);
    unsigned bytes = m->info.bits / 8;
    for(unsigned i = 0; i < n * m->info.channels; i++)
        out[i] = sample(s, s->buffer + i * bytes, m->info.bits);
    s->position += n;
    return (int)n;
}

static int wav_seek(media_t *m, uint64_t frame) {
    wav_t *s = m->state;
    s->position = frame < s->frames ? frame : s->frames;
    return source_seek(m, s->data + s->position * s->block);
}

static void wav_close(media_t *m) {
    free(m->state);
}

const media_format_t media_format_wav = {
    .name = "WAV", .description = "WAV audio", .patterns = "*.wav;*.wave",
    .probe = wav_probe, .open = wav_open, .read = wav_read, .seek = wav_seek, .close = wav_close,
};
