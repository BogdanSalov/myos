#ifndef VIDEO_PLAYER_H
#define VIDEO_PLAYER_H

#include <libsys.h>
#include <stdint.h>
#include "picture.h"
#include "subtitles.h"

/*
 * Playback of one file. Three threads: one reads the file and splits it into
 * packets (player.c), one decodes the picture (player_video.c), one the sound,
 * which it writes to a stream of audiod (player_audio.c). The window only gives
 * commands, which return at once, and takes the picture that is due.
 *
 * The sound sets the pace: the clock follows what audiod says was heard. Without
 * sound it is the system's clock.
 */

typedef struct player player_t;

enum { TRACK_AUDIO, TRACK_SUBTITLES, TRACK_KINDS };
#define TRACKS_MAX 24
#define TRACK_NAME 96

typedef struct {
    int stream;                 /* in the file; -1: subtitles from another file */
    char name[TRACK_NAME];
} track_t;

typedef struct {
    int opened;                 /* the fields below are known */
    int failed;                 /* it can't be played: error */
    char error[160];
    int paused, ended;
    int seeking;                /* what was asked for is not on the screen yet */
    int64_t position_ms, length_ms;     /* length 0: unknown, no seeking */
    int width, height;          /* of the picture as it is to be seen; 0: only sound */
    int no_sound;               /* there is sound in the file, but no way to play it */
    char title[128];
    char format[96];
    track_t track[TRACK_KINDS][TRACKS_MAX];
    int tracks[TRACK_KINDS], selected[TRACK_KINDS];     /* -1: none */
} player_status_t;

/* wake: an event signaled (MX_SIGNAL_SIGNALED) when the status changed or a
 * picture came. NULL: no memory. What is wrong with the file is in the status. */
player_t *player_open(const char *path, int64_t start_ms, int paused, unsigned volume, mx_handle_t wake);
/* Waits for the threads. The picture of player_picture is gone after it. */
void player_close(player_t *);

void player_status(player_t *, player_status_t *out);
void player_pause(player_t *, int paused);
/* exact 0: to the nearest place where decoding can start, for dragging. */
void player_seek(player_t *, int64_t ms, int exact);
void player_set_volume(player_t *, unsigned volume);    /* 0..AUDIO_STREAM_VOLUME_MAX */
void player_select(player_t *, int kind, int index);    /* -1: none */
/* Adds the subtitles of another file and selects them. -1: it has none. */
int player_add_subtitles(player_t *, const char *path);
/* The room for the picture: it is made as large as fits. */
void player_set_area(player_t *, int width, int height);

/* The picture to be seen now, or NULL: valid until the next call. *next: until
 * another one is due, MX_TIME_INFINITE when that is not known (wake tells). */
const picture_t *player_picture(player_t *, mx_duration_t *next);
/* The subtitles for the time of the last player_status; see subtitles.h. */
void player_subtitles(player_t *, subtitle_view_t *out);

#endif
