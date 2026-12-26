#ifndef MUSIC_ENGINE_H
#define MUSIC_ENGINE_H

#include <media.h>
#include <libsys.h>
#include <stdint.h>

/*
 * Playback: a thread that decodes one file after another (libmedia), equalizes
 * and writes to a stream of audiod (libaudio). The window only gives commands,
 * which return at once, and reads the status.
 *
 * Tracks have numbers of the caller's choice. The caller names the next track
 * ahead (engine_set_next), so it is already decoded when the current one ends
 * and there is no gap between them.
 */

enum { ENGINE_STOPPED, ENGINE_PLAYING, ENGINE_PAUSED };

typedef struct {
    int state;
    int track;                  /* what is heard now; 0: nothing */
    int64_t position_ms, length_ms;     /* length 0: unknown */
    media_info_t info;          /* of the track; no cover here */
    unsigned info_serial;       /* changes with info */
    /* Things that happened since the last engine_status */
    int ended;                  /* the last track was heard to its end */
    int failed;                 /* this track can't be played... */
    int no_output;              /* there is no sound at all... */
    char error[160];            /* ...because of this */
} engine_status_t;

/* wake: an event signaled (MX_SIGNAL_SIGNALED) when the status changed by itself. */
int engine_start(mx_handle_t wake);
void engine_shutdown(void);

void engine_play(int track, const char *path, int64_t start_ms, int paused);
void engine_set_next(int track, const char *path);      /* 0, NULL: none */
void engine_pause(int paused);
void engine_stop(void);
void engine_seek(int64_t ms);
void engine_set_volume(unsigned volume);        /* 0..AUDIO_STREAM_VOLUME_MAX */
void engine_set_equalizer(int preset);          /* equalizer.h */

void engine_status(engine_status_t *out);
/* The cover of the current track as a file (malloc'd), or NULL. */
uint8_t *engine_take_cover(size_t *size);
/* The last count mono samples heard; 0 while nothing plays. */
unsigned engine_samples(float *out, unsigned count, unsigned *rate);

#endif
