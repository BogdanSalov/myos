#include "media_format.h"

#include <stdlib.h>

/* MPEG-1/2/2.5 layers I-III, decoded by minimp3 (third_party/sources.cfg) */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_FLOAT_OUTPUT
#define MINIMP3_NO_STDIO
#include <minimp3_ex.h>

typedef struct {
    mp3dec_ex_t decoder;
    mp3dec_io_t io;
    int opened;
} mp3_t;

static size_t io_read(void *buf, size_t size, void *data) {
    return source_read(data, buf, size);
}

/* Offsets of minimp3 count from the end of our ID3v2 tag */
static int io_seek(uint64_t position, void *data) {
    media_t *m = data;
    return source_seek(m, m->start + position);
}

static int mp3_probe(const uint8_t *h, size_t n) {
    return n >= 4 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0 &&
           (h[1] & 0x18) != 0x08 &&         /* version */
           (h[1] & 0x06) != 0 &&            /* layer */
           (h[2] & 0xF0) != 0xF0 &&         /* bitrate */
           (h[2] & 0x0C) != 0x0C;           /* rate */
}

static int mp3_open(media_t *m) {
    mp3_t *s = m->state = calloc(1, sizeof(*s));
    if(!s)
        return MEDIA_ERR_MEMORY;
    s->io = (mp3dec_io_t){ .read = io_read, .read_data = m, .seek = io_seek, .seek_data = m };
    /* Without a VBR header the exact length takes a walk over the whole file */
    int flags = MP3D_SEEK_TO_SAMPLE | (m->flags & MEDIA_INFO_ONLY ? MP3D_DO_NOT_SCAN : 0);
    int rc = mp3dec_ex_open_cb(&s->decoder, &s->io, flags);
    s->opened = 1;
    if(rc)
        return rc == MP3D_E_MEMORY ? MEDIA_ERR_MEMORY : rc == MP3D_E_IOERROR ? MEDIA_ERR_IO : MEDIA_ERR_DATA;
    const mp3dec_frame_info_t *f = &s->decoder.info;
    if(!f->hz || !f->channels)
        return MEDIA_ERR_FORMAT;    /* no frame in it */
    m->info.rate = (unsigned)f->hz;
    m->info.channels = (unsigned)f->channels;
    m->info.frames = s->decoder.samples / (unsigned)f->channels;
    if(!m->info.frames && f->bitrate_kbps) {
        m->info.bitrate = (unsigned)f->bitrate_kbps * 1000;
        m->info.frames = (uint64_t)((double)(m->size - m->start) * 8 * f->hz / m->info.bitrate);
    }
    uint64_t at = source_tell(m);
    tags_read_id3v1(m);
    return source_seek(m, at);
}

static int mp3_read(media_t *m, float *out, unsigned frames) {
    mp3_t *s = m->state;
    size_t n = mp3dec_ex_read(&s->decoder, out, (size_t)frames * m->info.channels);
    if(!n && s->decoder.last_error)
        return s->decoder.last_error == MP3D_E_IOERROR ? MEDIA_ERR_IO : MEDIA_ERR_DATA;
    return (int)(n / m->info.channels);
}

static int mp3_seek(media_t *m, uint64_t frame) {
    mp3_t *s = m->state;
    return mp3dec_ex_seek(&s->decoder, frame * m->info.channels) ? MEDIA_ERR_IO : MEDIA_OK;
}

static void mp3_close(media_t *m) {
    mp3_t *s = m->state;
    if(s && s->opened)
        mp3dec_ex_close(&s->decoder);
    free(s);
}

const media_format_t media_format_mp3 = {
    .name = "MP3", .description = "MP3 audio", .patterns = "*.mp3;*.mp2;*.mpga",
    .probe = mp3_probe, .open = mp3_open, .read = mp3_read, .seek = mp3_seek, .close = mp3_close,
};
