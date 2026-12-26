#ifndef MEDIA_H
#define MEDIA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * libmedia: reading music files, whatever their format.
 *
 *     media_t *m;
 *     int rc = media_open("/home/user/song.mp3", 0, &m);
 *     if(rc != MEDIA_OK) puts(media_strerror(rc));
 *     const media_info_t *info = media_info(m);
 *     float samples[1024 * 2];
 *     while((rc = media_read(m, samples, 1024)) > 0) ...
 *     media_close(m);
 *
 * Samples are always stereo floats (-1..1) at the rate of the file: mono is
 * doubled, more channels are mixed down. The format is recognized by the contents,
 * by the name only when they say nothing. A media_t belongs to one thread at a time.
 *
 * To add a format, write one file with a media_format_t (media_format.h) and add it
 * to the list in media.c: every program that uses the library plays it then.
 */

enum {
    MEDIA_OK = 0,
    MEDIA_ERR_IO = -1,          /* cannot open or read it: errno */
    MEDIA_ERR_FORMAT = -2,      /* not a format we know */
    MEDIA_ERR_UNSUPPORTED = -3, /* a known format, a variant of it that isn't supported */
    MEDIA_ERR_DATA = -4,        /* damaged */
    MEDIA_ERR_MEMORY = -5,
};

#define MEDIA_TAG_SIZE 192

typedef struct {
    const char *format;         /* "MP3" */
    unsigned rate;              /* frames per second */
    unsigned channels;          /* in the file */
    unsigned bits;              /* per sample; 0: lossy, there is no such number */
    unsigned bitrate;           /* bits per second of the file, on average */
    uint64_t frames;            /* length; 0: unknown */
    /* UTF-8, "" when the file doesn't say */
    char title[MEDIA_TAG_SIZE], artist[MEDIA_TAG_SIZE], album[MEDIA_TAG_SIZE];
    unsigned year, track;       /* 0: not said */
    const uint8_t *cover;       /* a picture file (PNG, JPEG...), or NULL */
    size_t cover_size;
} media_info_t;

typedef struct media media_t;

/* Only what is quick to find: the length may be an estimate, no cover. For lists. */
#define MEDIA_INFO_ONLY 1u

int media_open(const char *path, unsigned flags, media_t **out);
void media_close(media_t *);
const media_info_t *media_info(const media_t *);
/* Frames read, 0 at the end, or MEDIA_ERR_*. */
int media_read(media_t *, float *stereo, unsigned frames);
/* The next media_read starts at this frame. */
int media_seek(media_t *, uint64_t frame);
const char *media_strerror(int error);

/* The formats, for file dialogs: "MP3 audio", "*.mp3;*.mp2"; NULL past the last. */
const char *media_format_name(int index);
const char *media_format_patterns(int index);
/* Whether the name has an extension of one of them. */
int media_is_playable_name(const char *path);

#ifdef __cplusplus
}
#endif

#endif
