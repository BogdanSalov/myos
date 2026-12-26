#ifndef VIDEO_PLAYER_INTERNAL_H
#define VIDEO_PLAYER_INTERNAL_H

#include "player.h"

#include <audio_stream.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <pthread.h>

/*
 * What the three threads and the window share. Everything is under one lock, held
 * only for moments; player_changed tells all of them that something is new.
 *
 * A seek empties the queues and gives p->seek a new number. The decoders compare it
 * with the number they work for, so nothing from before a seek is shown after it.
 */

#define PENDING 4               /* pictures made ahead */
#define SLOTS (PENDING + 2)     /* and the one shown, and that one in a new size */

typedef struct packet_node {
    AVPacket *packet;
    struct packet_node *next;
} packet_node_t;

typedef struct {
    int stream;                 /* of the file; -1: none */
    packet_node_t *first, *last;
    int count;
    int64_t bytes, duration;    /* microseconds */
    int finished;               /* the file has no more */
    int done;                   /* and all of it is decoded and given on */
} packet_queue_t;

enum { SLOT_FREE, SLOT_FILLING, SLOT_PENDING, SLOT_SHOWN, SLOT_REFRESHED };

struct player {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    mx_handle_t wake;           /* the window's */
    mx_handle_t sound_wake;     /* the sound thread also waits for audiod */
    pthread_t reader, picture, sound;
    int reader_runs, picture_runs, sound_runs;
    int quit;
    char *path;

    /* The file. Its context is the reader's alone */
    AVFormatContext *format;
    int64_t offset;             /* the time of its beginning */
    player_status_t status;     /* what doesn't change with every picture */

    /* What the window wants */
    int seek_wanted, seek_exact, seeking;
    int64_t seek_to;
    int64_t seek_back;          /* the file is read from so much earlier */
    int paused;
    unsigned volume;
    int area_width, area_height;
    int wanted[TRACK_KINDS];    /* the track */

    /* Since the last seek */
    unsigned seek;
    int64_t target;             /* nothing before this is shown or heard */
    int target_known;           /* 0: it will be the time of the first picture */
    int first_picture;          /* there is one */
    int primed;                 /* there is enough sound to start */
    int overfull;               /* the queues are full and still one decoder has nothing */
    int ready;                  /* all of that: the clock may run */
    int ended;

    /* The clock: clock_time when it was clock_at, running since */
    int running;
    int64_t clock_time, clock_at;

    packet_queue_t video, audio;

    /* Pictures, player_video.c */
    AVCodecContext *video_codec;
    AVRational video_time_base;
    AVRational shape;           /* of a pixel, as the file says it; num 0: ask the frames */
    int64_t frame_duration;     /* when the frames don't say */
    int quarters;               /* to be turned by */
    int still;                  /* the cover of a music file */
    picture_t slot[SLOTS];
    int slot_state[SLOTS];
    unsigned slot_seek[SLOTS];
    int pending[PENDING], pending_count;
    int shown;                  /* a slot, -1: none */
    int refreshed;              /* the one shown again in the size of now, -1 */
    unsigned pictures;          /* made so far: their numbers */
    int64_t last_picture_end;

    /* Sound, player_audio.c */
    AVCodecParameters *audio_parameters;
    AVRational audio_time_base;
    audio_stream_t *stream;
    unsigned stream_rate;
    unsigned sound_seek;        /* the base is of this seek */
    int64_t sound_base_time;    /* the time of the stream's frame sound_base_frame */
    uint64_t sound_base_frame;

    /* Subtitles */
    AVCodecContext *subtitle_codec;     /* the reader's */
    subtitles_t inner;                  /* of the file, since the last seek */
    subtitles_t outer[TRACKS_MAX];      /* of other files, by track */
};

#define PLAYER_LOCK(p) pthread_mutex_lock(&(p)->lock)
#define PLAYER_UNLOCK(p) pthread_mutex_unlock(&(p)->lock)

/* All of these with the lock held */
void player_changed(player_t *);
void player_update(player_t *);         /* whether the clock runs, after any change */
int64_t player_clock(player_t *);
void player_set_clock(player_t *);      /* it goes on from here without the sound */
AVPacket *player_take_packet(player_t *, packet_queue_t *);     /* NULL: none now */
void player_seek_locked(player_t *, int64_t time, int exact);

void *player_video_main(void *);
void *player_audio_main(void *);

/* Microseconds from the beginning of the file, or AV_NOPTS_VALUE */
int64_t player_time(const player_t *, int64_t pts, AVRational time_base);

#endif
