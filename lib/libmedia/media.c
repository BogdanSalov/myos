#include "media_format.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The formats, in the order they are asked. MP3 last: any two bytes may look
 * like the start of its frames. */
static const media_format_t *const formats[] = {
    &media_format_wav,
    &media_format_flac,
    &media_format_mp3,
};
#define FORMATS ((int)(sizeof(formats) / sizeof(formats[0])))

#define FILE_BUFFER 65536

/* --- The source ---------------------------------------------------------- */

size_t source_read(media_t *m, void *buf, size_t n) {
    return fread(buf, 1, n, m->file);
}

int source_seek(media_t *m, uint64_t offset) {
    return fseeko(m->file, (off_t)offset, SEEK_SET) == 0 ? MEDIA_OK : MEDIA_ERR_IO;
}

uint64_t source_tell(media_t *m) {
    off_t at = ftello(m->file);
    return at < 0 ? 0 : (uint64_t)at;
}

/* --- Formats ------------------------------------------------------------- */

const char *media_format_name(int i) {
    return i >= 0 && i < FORMATS ? formats[i]->description : NULL;
}

const char *media_format_patterns(int i) {
    return i >= 0 && i < FORMATS ? formats[i]->patterns : NULL;
}

/* The format whose patterns ("*.a;*.b") have the extension of path. */
static const media_format_t *by_name(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *dot = strrchr(slash ? slash : path, '.');
    if(!dot)
        return NULL;
    size_t n = strlen(dot);
    for(int i = 0; i < FORMATS; i++)
        for(const char *p = strchr(formats[i]->patterns, '.'); p; p = strchr(p + 1, '.'))
            if(strncasecmp(p, dot, n) == 0 && (p[n] == ';' || !p[n]))
                return formats[i];
    return NULL;
}

int media_is_playable_name(const char *path) {
    return by_name(path) != NULL;
}

static const media_format_t *recognize(media_t *m, const char *path) {
    uint8_t head[MEDIA_PROBE_SIZE];
    if(source_seek(m, m->start) != MEDIA_OK)
        return NULL;
    size_t n = source_read(m, head, sizeof(head));
    for(int i = 0; i < FORMATS; i++)
        if(formats[i]->probe(head, n))
            return formats[i];
    return by_name(path);
}

/* --- Files --------------------------------------------------------------- */

int media_open(const char *path, unsigned flags, media_t **out) {
    media_t *m = calloc(1, sizeof(*m));
    if(!m)
        return MEDIA_ERR_MEMORY;
    m->flags = flags;
    int rc = MEDIA_ERR_IO;
    m->file = fopen(path, "rb");
    if(!m->file)
        goto fail;
    setvbuf(m->file, NULL, _IOFBF, FILE_BUFFER);
    off_t size;
    if(fseeko(m->file, 0, SEEK_END) < 0 || (size = ftello(m->file)) < 0)
        goto fail;
    m->size = (uint64_t)size;
    m->start = tags_read_id3v2(m, 0);
    m->format = recognize(m, path);
    rc = MEDIA_ERR_FORMAT;
    if(!m->format)
        goto fail;
    if(source_seek(m, m->start) != MEDIA_OK) {
        rc = MEDIA_ERR_IO;
        goto fail;
    }
    rc = m->format->open(m);
    if(rc != MEDIA_OK)
        goto fail;
    rc = MEDIA_ERR_DATA;
    if(m->info.rate == 0 || m->info.channels == 0 || m->info.channels > MEDIA_CHANNELS_MAX)
        goto fail;
    m->info.format = m->format->name;
    if(!m->info.bitrate && m->info.frames)
        m->info.bitrate = (unsigned)((double)(m->size - m->start) * 8 * m->info.rate / m->info.frames);
    m->info.cover = m->cover;
    *out = m;
    return MEDIA_OK;
fail:;
    int error = errno;
    media_close(m);
    errno = error;
    return rc;
}

void media_close(media_t *m) {
    if(!m)
        return;
    if(m->format)
        m->format->close(m);
    if(m->file)
        fclose(m->file);
    free(m->cover);
    free(m);
}

const media_info_t *media_info(const media_t *m) {
    return &m->info;
}

/* Speaker positions of 3..8 channels in the order of WAV and FLAC files:
 * L, R, Center, Bass (left out), or a left / right one at the side or back */
static const char *const layouts[] = {
    "LRC", "LRlr", "LRClr", "LRCBlr", "LRCBclr", "LRCBlrlr",
};

static void downmix(const float *in, unsigned channels, float *out, unsigned frames) {
    const float side = 0.7071f;
    float gain[2][MEDIA_CHANNELS_MAX], sum = 0;
    const char *layout = layouts[channels - 3];
    for(unsigned c = 0; c < channels; c++) {
        char p = layout[c];
        gain[0][c] = p == 'L' ? 1 : p == 'l' || p == 'C' || p == 'c' ? side : 0;
        gain[1][c] = p == 'R' ? 1 : p == 'r' || p == 'C' || p == 'c' ? side : 0;
        sum += gain[0][c];
    }
    for(unsigned i = 0; i < frames; i++, in += channels) {
        float left = 0, right = 0;
        for(unsigned c = 0; c < channels; c++) {
            left += in[c] * gain[0][c];
            right += in[c] * gain[1][c];
        }
        out[2 * i] = left / sum;
        out[2 * i + 1] = right / sum;
    }
}

int media_read(media_t *m, float *out, unsigned frames) {
    unsigned channels = m->info.channels;
    if(channels == 2)
        return m->format->read(m, out, frames);
    if(channels == 1) {
        int n = m->format->read(m, out, frames);
        for(int i = n; i-- > 0;)
            out[2 * i] = out[2 * i + 1] = out[i];
        return n;
    }
    float in[256 * MEDIA_CHANNELS_MAX];
    int n = m->format->read(m, in, frames < 256 ? frames : 256);
    if(n > 0)
        downmix(in, channels, out, (unsigned)n);
    return n;
}

int media_seek(media_t *m, uint64_t frame) {
    if(m->info.frames && frame > m->info.frames)
        frame = m->info.frames;
    return m->format->seek(m, frame);
}

const char *media_strerror(int error) {
    switch(error) {
    case MEDIA_OK: return "No error";
    case MEDIA_ERR_IO: return strerror(errno ? errno : EIO);
    case MEDIA_ERR_FORMAT: return "Not a supported music file";
    case MEDIA_ERR_UNSUPPORTED: return "This variant of the format is not supported";
    case MEDIA_ERR_DATA: return "The file is damaged";
    case MEDIA_ERR_MEMORY: return "Out of memory";
    }
    return "Unknown error";
}
