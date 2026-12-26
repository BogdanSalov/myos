#ifndef MEDIA_FORMAT_H
#define MEDIA_FORMAT_H

#include <media.h>
#include <stdio.h>

/*
 * Inside libmedia: what a format implements. media.c opens the file, skips an
 * ID3v2 tag at its start (some programs put one before any format), asks each
 * format to probe the first bytes and lets the one that knows them open it.
 */

#define MEDIA_CHANNELS_MAX 8
#define MEDIA_PROBE_SIZE 64

typedef struct media_format {
    const char *name;           /* media_info_t.format */
    const char *description;    /* for people: "MP3 audio" */
    const char *patterns;       /* "*.mp3;*.mp2" */
    /* Whether the file starts like this format (n may be less than MEDIA_PROBE_SIZE). */
    int (*probe)(const uint8_t *head, size_t n);
    /* The source is at m->start. Fills m->info (rate and channels at least) and
     * m->state; close is called after a failure too. MEDIA_OK or MEDIA_ERR_*. */
    int (*open)(media_t *m);
    /* Interleaved floats of info.channels; frames, 0 at the end, MEDIA_ERR_*. */
    int (*read)(media_t *m, float *out, unsigned frames);
    int (*seek)(media_t *m, uint64_t frame);
    void (*close)(media_t *m);
} media_format_t;

struct media {
    const media_format_t *format;
    void *state;                /* the format's own */
    unsigned flags;             /* of media_open */
    uint64_t start, size;       /* first byte after an ID3v2 tag; of the file */
    media_info_t info;
    uint8_t *cover;             /* info.cover: malloc'd, freed by media.c */
    /* Used only by the source_ functions */
    FILE *file;
};

extern const media_format_t media_format_wav, media_format_flac, media_format_mp3;

/* The file. read returns fewer bytes only at the end or after an error. */
size_t source_read(media_t *m, void *buf, size_t n);
int source_seek(media_t *m, uint64_t offset);
uint64_t source_tell(media_t *m);

/* --- tags.c --- */
/* Reads an ID3v2 tag at offset into m->info. Its size in bytes, 0: there is none. */
uint64_t tags_read_id3v2(media_t *m, uint64_t offset);
/* The 128 bytes at the end of old MP3 files; fills only what is empty. */
void tags_read_id3v1(media_t *m);
/* One "NAME=value" of a Vorbis comment (FLAC, Ogg). */
void tags_vorbis_comment(media_t *m, const char *comment, size_t n);
/* Text of an unnamed 8-bit encoding: UTF-8 if it is valid, else Windows-1251 or Latin-1. */
void tags_set_text(char out[MEDIA_TAG_SIZE], const uint8_t *text, size_t n);
/* Takes data (malloc'd) as the cover if there is none yet, else frees it. */
void tags_set_cover(media_t *m, uint8_t *data, size_t n);

static inline uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline unsigned le16(const uint8_t *p) {
    return p[0] | (unsigned)p[1] << 8;
}

static inline uint32_t be32(const uint8_t *p) {
    return p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
}

static inline uint32_t be24(const uint8_t *p) {
    return p[2] | (uint32_t)p[1] << 8 | (uint32_t)p[0] << 16;
}

#endif
