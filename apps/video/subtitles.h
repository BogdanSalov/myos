#ifndef VIDEO_SUBTITLES_H
#define VIDEO_SUBTITLES_H

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <stdint.h>

/* What is to be read over the picture, and when. Not locked: the player does it. */

typedef struct {
    int64_t start, end;         /* microseconds */
    char *text;                 /* lines separated by \n; NULL: a picture */
    /* RGBA; x, y and the size are in a picture of of_width x of_height */
    uint8_t *rgba;
    int x, y, width, height, of_width, of_height;
} subtitle_t;

typedef struct {
    subtitle_t *item;           /* by start */
    int count, capacity;
} subtitles_t;

#define SUBTITLE_IMAGES 4
#define SUBTITLE_TEXT 1024

/* What is shown at one moment. The pictures are copies. */
typedef struct {
    unsigned serial;            /* changes with the contents */
    char text[SUBTITLE_TEXT];
    subtitle_t image[SUBTITLE_IMAGES];
    int images;
} subtitle_view_t;

void subtitles_clear(subtitles_t *);
/* Decodes a packet of a subtitle stream. offset: what its times are too late by. */
void subtitles_decode(subtitles_t *, AVCodecContext *, AVPacket *, AVRational time_base, int64_t offset);
/* The text and pictures at that time; view must be zero before the first call. */
void subtitles_at(const subtitles_t *, int64_t time, subtitle_view_t *view);
void subtitle_view_free(subtitle_view_t *);

/* A whole file (SRT, ASS, WebVTT). 0, or an AVERROR. */
int subtitles_load(subtitles_t *, const char *path);

/* A decoder for the stream, or NULL. */
AVCodecContext *subtitles_open(const AVStream *);

#endif
