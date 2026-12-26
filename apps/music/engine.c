#include "engine.h"
#include "equalizer.h"

#include <audio_stream.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK 1024
#define PARTS 8                 /* tracks that may be in the stream at once */
#define HEARD 65536             /* mono samples kept for engine_samples */
#define RETRIES 3

/* A stretch of the stream that comes from one track */
typedef struct {
    int track;
    uint64_t start;             /* the stream's frame where it begins */
    uint64_t offset;            /* the track's frame there */
    media_info_t info;
    uint8_t *cover;
    char *path;
} part_t;

/* Commands of the window, taken by the thread. Only the last of each counts. */
typedef struct {
    int play, stop, seek, quit, volume_set, equalizer_set, pause_set;
    int track, paused, pause, preset;
    char *path;
    int64_t start_ms, seek_ms;
    unsigned volume;
} commands_t;

static struct {
    pthread_mutex_t lock;       /* all of this, held only for moments */
    commands_t command;
    int next_track;
    char *next_path;

    audio_stream_t *stream;
    unsigned rate;
    part_t part[PARTS];
    int parts;
    int state;
    /* What the window asked for and the thread has not done yet: shown as if it
     * had, because the stream's own position jumps meanwhile */
    int starting;               /* a track, 0: none */
    int64_t starting_ms;
    int seeking;                /* a track, 0: none */
    int64_t seeking_ms;
    unsigned info_serial;
    int shown_track;            /* of the last status */
    int ended, failed, no_output;
    char error[160];
    float heard[HEARD];         /* by frame of the stream % HEARD */
} engine = { .lock = PTHREAD_MUTEX_INITIALIZER };

static pthread_t thread;
static int thread_runs;
static mx_handle_t wake_window, wake_thread;

/* --- The thread's own ----------------------------------------------------- */

static media_t *media;
static int media_track;
static char *media_path;
static float block[BLOCK * 2];
static unsigned block_have, block_used;
static int finished;            /* media has no more samples */
static equalizer_t equalizer;
static int preset;
static unsigned volume = AUDIO_STREAM_VOLUME_MAX;
static int retries;

static void notify(void) {
    mx_object_signal(wake_window, 0, MX_SIGNAL_SIGNALED);
}

static void lock(void) {
    pthread_mutex_lock(&engine.lock);
}

static void unlock(void) {
    pthread_mutex_unlock(&engine.lock);
}

static void set_state(int state) {
    lock();
    engine.state = state;
    unlock();
    notify();
}

/* Locked */
static void clear_parts(void) {
    for(int i = 0; i < engine.parts; i++) {
        free(engine.part[i].cover);
        free(engine.part[i].path);
    }
    engine.parts = 0;
}

/* The next block written belongs to the open file, from its frame offset on */
static void add_part(uint64_t offset, int only) {
    const media_info_t *info = media_info(media);
    uint8_t *cover = NULL;
    if(info->cover && (cover = malloc(info->cover_size)))
        memcpy(cover, info->cover, info->cover_size);
    lock();
    if(only)
        clear_parts();
    if(engine.parts == PARTS) {
        free(engine.part[0].cover);
        free(engine.part[0].path);
        memmove(engine.part, engine.part + 1, sizeof(part_t) * --engine.parts);
    }
    part_t *p = &engine.part[engine.parts++];
    *p = (part_t){ .track = media_track, .start = engine.stream ? audio_stream_written(engine.stream) : 0,
                   .offset = offset, .info = *info, .cover = cover, .path = strdup(media_path) };
    p->info.cover = cover;
    if(!engine.command.seek)
        engine.seeking = 0;
    unlock();
    notify();
}

static void close_media(void) {
    media_close(media);
    media = NULL;
    media_track = 0;
    free(media_path);
    media_path = NULL;
    block_have = block_used = 0;
    finished = 0;
}

static void close_stream(void) {
    lock();
    audio_stream_t *s = engine.stream;
    engine.stream = NULL;
    clear_parts();
    unlock();
    audio_stream_close(s);
}

static void stop(void) {
    if(engine.stream && engine.state == ENGINE_PLAYING)
        audio_stream_flush(engine.stream);      /* fades out */
    close_stream();
    close_media();
    set_state(ENGINE_STOPPED);
}

static void track_failed(int track, int rc) {
    lock();
    engine.failed = track;
    snprintf(engine.error, sizeof(engine.error), "%s", media_strerror(rc));
    unlock();
    notify();
}

static void output_failed(mx_status_t st) {
    stop();
    lock();
    engine.no_output = 1;
    snprintf(engine.error, sizeof(engine.error), "No sound: %s",
             st == MX_ERR_NOT_FOUND ? "no sound device was found" :
             st == -EBUSY ? "another program holds the sound device" : strerror(-st));
    unlock();
    notify();
}

static mx_status_t open_stream(unsigned rate, int start) {
    audio_format_t format = { rate, 2, AUDIO_SAMPLE_F32, 0 };
    audio_stream_t *s;
    mx_status_t st = audio_stream_open(&format, "music", &s);
    if(st != MX_OK)
        return st;
    audio_stream_set_volume(s, volume);
    if(start && (st = audio_stream_start(s)) != MX_OK) {
        audio_stream_close(s);
        return st;
    }
    lock();
    engine.stream = s;
    engine.rate = rate;
    unlock();
    return MX_OK;
}

/* Takes path. 0: it can't be played */
static int open_media(int track, char *path) {
    media_t *m;
    int rc = media_open(path, 0, &m);
    if(rc != MEDIA_OK) {
        free(path);
        track_failed(track, rc);
        return 0;
    }
    close_media();
    media = m;
    media_track = track;
    media_path = path;
    return 1;
}

static uint64_t frame_at(int64_t ms) {
    return ms > 0 ? (uint64_t)ms * media_info(media)->rate / 1000 : 0;
}

/* The place in the open file that is heard now */
static uint64_t frame_heard(void) {
    uint64_t frame = 0;
    lock();
    uint64_t played = engine.stream ? audio_stream_played(engine.stream) : 0;
    for(int i = 0; i < engine.parts; i++)
        if(engine.part[i].track == media_track)
            frame = engine.part[i].offset + (played > engine.part[i].start ? played - engine.part[i].start : 0);
    unlock();
    return frame;
}

static void begin(int track, char *path, int64_t start_ms, int paused) {
    /* audiod was restarted while nothing played: a new stream */
    if(engine.stream && audio_stream_flush(engine.stream) != MX_OK)
        close_stream();
    if(!open_media(track, path)) {
        stop();
        return;
    }
    unsigned rate = media_info(media)->rate;
    if(!engine.stream || engine.rate != rate) {
        close_stream();
        mx_status_t st = open_stream(rate, !paused);
        if(st != MX_OK) {
            output_failed(st);
            return;
        }
    } else if(paused) {
        audio_stream_pause(engine.stream);
    } else {
        mx_status_t st = audio_stream_start(engine.stream);
        if(st != MX_OK) {
            output_failed(st);
            return;
        }
    }
    equalizer_set(&equalizer, preset, rate);
    uint64_t frame = frame_at(start_ms);
    if(frame && media_seek(media, frame) != MEDIA_OK)
        frame = 0;
    add_part(frame, 1);
    retries = 0;
    set_state(paused ? ENGINE_PAUSED : ENGINE_PLAYING);
}

static void seek(int64_t ms) {
    if(!media)
        return;
    /* While the last moments of a track are heard the next one is open already:
     * then the seek is about the file before */
    char *path = NULL;
    lock();
    int track = engine.seeking;
    for(int i = 0; i < engine.parts && track != media_track; i++)
        if(engine.part[i].track == track && !path && engine.part[i].path)
            path = strdup(engine.part[i].path);
    if(path) {
        free(engine.next_path);
        engine.next_track = media_track;
        engine.next_path = strdup(media_path);
    }
    unlock();
    audio_stream_flush(engine.stream);
    if(path && !open_media(track, path)) {
        stop();
        return;
    }
    block_have = block_used = 0;
    finished = 0;
    uint64_t frame = frame_at(ms);
    if(media_seek(media, frame) != MEDIA_OK)
        frame = 0;
    equalizer_set(&equalizer, preset, engine.rate);
    add_part(frame, 1);
}

/* audiod ended: init starts it again. The stream goes on where it was */
static void stream_lost(void) {
    uint64_t frame = frame_heard();
    int paused = engine.state == ENGINE_PAUSED;
    close_stream();
    mx_status_t st = MX_ERR_PEER_CLOSED;
    while(retries++ < RETRIES && st != MX_OK) {
        mx_nanosleep(MX_MSEC(400));
        st = open_stream(media_info(media)->rate, !paused);
    }
    if(st != MX_OK || media_seek(media, frame) != MEDIA_OK) {
        output_failed(st);
        return;
    }
    block_have = block_used = 0;
    finished = 0;
    add_part(frame, 1);
}

/* 1: go on with the next track right after this one */
static int advance(void) {
    lock();
    int track = engine.next_track;
    char *path = engine.next_path;
    engine.next_track = 0;
    engine.next_path = NULL;
    unlock();
    if(!path)
        return 0;
    unsigned rate = engine.rate;
    if(!open_media(track, path))
        return 0;
    if(media_info(media)->rate != rate) {
        /* Another stream: this one is heard to its end first */
        if(audio_stream_drain(engine.stream) != MX_OK) {
            stream_lost();
            return 1;
        }
        close_stream();
        mx_status_t st = open_stream(media_info(media)->rate, 1);
        if(st != MX_OK) {
            output_failed(st);
            return 1;
        }
        equalizer_set(&equalizer, preset, engine.rate);
    }
    add_part(0, 0);
    return 1;
}

/* Until the thread has nothing to do but wait: 0. Something was done: 1 */
static int pump(void) {
    if(!media || !engine.stream)
        return 0;
    if(block_used == block_have) {
        int n = finished ? 0 : media_read(media, block, BLOCK);
        if(n < 0)
            track_failed(media_track, n);
        finished = n <= 0;
        if(n <= 0) {
            if(engine.state == ENGINE_PLAYING && advance())
                return 1;
            if(audio_stream_played(engine.stream) < audio_stream_written(engine.stream))
                return 0;
            if(engine.state != ENGINE_PLAYING)
                return 0;
            stop();
            lock();
            engine.ended = !engine.command.play;
            unlock();
            notify();
            return 1;
        }
        equalizer_run(&equalizer, block, (unsigned)n);
        block_used = 0;
        block_have = (unsigned)n;
    }
    uint64_t at = audio_stream_written(engine.stream);
    const float *from = block + 2 * block_used;
    unsigned n = audio_stream_write(engine.stream, from, block_have - block_used);
    if(!n)
        return 0;
    block_used += n;
    lock();
    for(unsigned i = 0; i < n; i++)
        engine.heard[(at + i) % HEARD] = (from[2 * i] + from[2 * i + 1]) * 0.5f;
    unlock();
    return 1;
}

static int run_commands(void) {
    lock();
    commands_t c = engine.command;
    memset(&engine.command, 0, sizeof(engine.command));
    unlock();
    if(c.quit) {
        stop();
        free(c.path);
        return 0;
    }
    if(c.volume_set) {
        volume = c.volume;
        if(engine.stream)
            audio_stream_set_volume(engine.stream, volume);
    }
    if(c.equalizer_set) {
        preset = c.preset;
        if(engine.stream)
            equalizer_set(&equalizer, preset, engine.rate);
    }
    if(c.stop)
        stop();
    if(c.play) {
        begin(c.track, c.path, c.start_ms, c.paused);
        lock();
        if(!engine.command.play)
            engine.starting = 0;
        unlock();
        notify();
    }
    if(c.seek)
        seek(c.seek_ms);
    if(c.pause_set && engine.stream && media) {
        mx_status_t st = c.pause ? audio_stream_pause(engine.stream) : audio_stream_start(engine.stream);
        if(st == MX_OK)
            set_state(c.pause ? ENGINE_PAUSED : ENGINE_PLAYING);
        else if(st != MX_ERR_PEER_CLOSED)
            output_failed(st);
    }
    return 1;
}

static void *engine_main(void *unused) {
    (void)unused;
    for(;;) {
        mx_object_signal(wake_thread, MX_SIGNAL_SIGNALED, 0);
        if(!run_commands())
            return NULL;
        if(pump())
            continue;
        mx_wait_item_t items[3] = { { wake_thread, MX_SIGNAL_SIGNALED, 0, 0 } };
        uint32_t count = 1;
        if(engine.stream) {
            items[count++] = (mx_wait_item_t){ audio_stream_event(engine.stream), AUDIO_SIGNAL_ROOM, 0, 0 };
            items[count++] = (mx_wait_item_t){ audio_stream_channel(engine.stream), MX_SIGNAL_PEER_CLOSED, 0, 0 };
            audio_stream_arm(engine.stream);
            if(pump())
                continue;
        }
        if(!engine.stream && count > 1)
            continue;
        mx_status_t st = mx_object_wait_many(items, count, MX_TIME_INFINITE);
        if(st == MX_OK && count == 3 && (items[2].pending & MX_SIGNAL_PEER_CLOSED))
            stream_lost();
    }
}

/* --- The window's side ---------------------------------------------------- */

int engine_start(mx_handle_t wake) {
    wake_window = wake;
    if(mx_event_create(0, &wake_thread) != MX_OK)
        return -1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);       /* decoders keep tables on it */
    thread_runs = pthread_create(&thread, &attr, engine_main, NULL) == 0;
    pthread_attr_destroy(&attr);
    return thread_runs ? 0 : -1;
}

static void send(void) {
    unlock();
    mx_object_signal(wake_thread, 0, MX_SIGNAL_SIGNALED);
}

void engine_shutdown(void) {
    if(!thread_runs)
        return;
    lock();
    engine.command.quit = 1;
    send();
    pthread_join(thread, NULL);
    thread_runs = 0;
}

/* Locked. What was asked before about another track is out of date */
static void drop_commands(void) {
    commands_t *c = &engine.command;
    free(c->path);
    c->path = NULL;
    c->play = c->seek = c->pause_set = 0;
    engine.starting = engine.seeking = 0;
    free(engine.next_path);
    engine.next_path = NULL;
    engine.next_track = 0;
}

void engine_play(int track, const char *path, int64_t start_ms, int paused) {
    char *copy = strdup(path);
    if(!copy)
        return;
    lock();
    drop_commands();
    commands_t *c = &engine.command;
    c->play = 1;
    c->stop = 0;
    c->track = track;
    c->path = copy;
    c->start_ms = start_ms;
    c->paused = paused;
    engine.starting = track;
    engine.starting_ms = start_ms;
    engine.ended = engine.failed = engine.no_output = 0;
    send();
}

void engine_set_next(int track, const char *path) {
    char *copy = path ? strdup(path) : NULL;
    lock();
    free(engine.next_path);
    engine.next_path = copy;
    engine.next_track = copy ? track : 0;
    unlock();
}

void engine_pause(int paused) {
    lock();
    if(engine.command.play) {
        engine.command.paused = paused;
    } else {
        engine.command.pause_set = 1;
        engine.command.pause = paused;
    }
    send();
}

void engine_stop(void) {
    lock();
    drop_commands();
    engine.command.stop = 1;
    engine.ended = 0;
    send();
}

/* Locked. The part that is heard, NULL: none */
static part_t *current(uint64_t *played) {
    *played = engine.stream ? audio_stream_played(engine.stream) : 0;
    int i = engine.parts - 1;
    while(i > 0 && (engine.seeking ? engine.part[i].track != engine.seeking
                                   : engine.part[i].start > *played))
        i--;
    return i >= 0 ? &engine.part[i] : NULL;
}

void engine_seek(int64_t ms) {
    lock();
    uint64_t played;
    const part_t *p = current(&played);
    if(engine.command.play) {
        engine.command.start_ms = engine.starting_ms = ms;
    } else if(p) {
        engine.command.seek = 1;
        engine.command.seek_ms = engine.seeking_ms = ms;
        engine.seeking = p->track;
    }
    send();
}

void engine_set_volume(unsigned v) {
    lock();
    engine.command.volume_set = 1;
    engine.command.volume = v;
    send();
}

void engine_set_equalizer(int p) {
    lock();
    engine.command.equalizer_set = 1;
    engine.command.preset = p;
    send();
}

void engine_status(engine_status_t *out) {
    memset(out, 0, sizeof(*out));
    lock();
    uint64_t played;
    const part_t *p = current(&played);
    out->state = engine.state;
    if(engine.starting) {
        out->state = engine.command.play && engine.command.paused ? ENGINE_PAUSED : ENGINE_PLAYING;
        out->track = engine.starting;
        out->position_ms = engine.starting_ms;
    } else if(p) {
        uint64_t frame = p->offset + (played > p->start ? played - p->start : 0);
        out->track = p->track;
        out->info = p->info;
        out->info.cover = NULL;
        out->position_ms = engine.seeking ? engine.seeking_ms : (int64_t)(frame * 1000 / p->info.rate);
        out->length_ms = (int64_t)(p->info.frames * 1000 / p->info.rate);
    }
    if(!engine.starting && out->track != engine.shown_track) {
        engine.shown_track = out->track;
        engine.info_serial++;
    }
    out->info_serial = engine.info_serial;
    out->ended = engine.ended;
    out->failed = engine.failed;
    out->no_output = engine.no_output;
    memcpy(out->error, engine.error, sizeof(out->error));
    engine.ended = engine.failed = engine.no_output = 0;
    unlock();
}

uint8_t *engine_take_cover(size_t *size) {
    lock();
    uint64_t played;
    part_t *p = engine.starting ? NULL : current(&played);
    uint8_t *cover = p ? p->cover : NULL;
    if(cover) {
        *size = p->info.cover_size;
        p->cover = NULL;
    }
    unlock();
    return cover;
}

unsigned engine_samples(float *out, unsigned count, unsigned *rate) {
    lock();
    uint64_t played;
    unsigned n = 0;
    if(!engine.starting && current(&played) && engine.state == ENGINE_PLAYING && played >= count && count <= HEARD / 2) {
        for(; n < count; n++)
            out[n] = engine.heard[(played - count + n) % HEARD];
        *rate = engine.rate;
    }
    unlock();
    return n;
}
