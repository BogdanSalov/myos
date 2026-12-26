#include "player_internal.h"

#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <string.h>

/* The thread that decodes the sound and writes it to a stream of audiod. What it
 * writes has no holes: silence where the file has none, so a frame of the stream
 * always stands for one time of the film. */

#define JITTER 20000            /* times in files are rounded: less than this is no hole */
#define RETRIES 5
#define RETRY_MS 400
#define SILENCE 1024

typedef struct {
    player_t *p;
    AVCodecContext *codec;
    int codec_stream;
    struct SwrContext *converter;
    int in_format, in_rate;
    AVChannelLayout in_layout;
    unsigned rate;              /* of the stream */
    unsigned seek;              /* what is worked for */
    unsigned flushed;           /* nothing older than this seek is left */
    int started;                /* the stream runs */
    unsigned volume;
    float *block;               /* stereo, to be written next */
    unsigned capacity, have, used;
    uint64_t silence;           /* frames of it to be written before the block */
    uint64_t written;           /* since the base */
    int64_t base;               /* the time of the first of them */
    int decoded;                /* everything */
} work_t;

/* --- The stream ----------------------------------------------------------- */

static void close_stream(work_t *w) {
    player_t *p = w->p;
    PLAYER_LOCK(p);
    player_set_clock(p);
    audio_stream_t *s = p->stream;
    p->stream = NULL;
    PLAYER_UNLOCK(p);
    audio_stream_close(s);
    w->started = 0;
}

static mx_status_t open_stream(work_t *w) {
    player_t *p = w->p;
    audio_format_t format = { w->rate, 2, AUDIO_SAMPLE_F32, w->rate / 2 };
    audio_stream_t *s;
    mx_status_t st = audio_stream_open(&format, "video", &s);
    if(st != MX_OK)
        return st;
    audio_stream_set_volume(s, w->volume);
    PLAYER_LOCK(p);
    p->stream = s;
    p->stream_rate = w->rate;
    PLAYER_UNLOCK(p);
    w->started = 0;
    return MX_OK;
}

/* The film goes on without sound */
static void give_up(work_t *w) {
    player_t *p = w->p;
    if(p->stream)
        close_stream(w);
    PLAYER_LOCK(p);
    p->status.no_sound = 1;
    p->audio.stream = -1;       /* the reader leaves its packets out */
    player_update(p);
    player_changed(p);
    PLAYER_UNLOCK(p);
}

/* audiod ended: init starts it again. What was in the stream is lost, so the file
 * is read again from here */
static void stream_lost(work_t *w) {
    player_t *p = w->p;
    close_stream(w);
    mx_status_t st = MX_ERR_PEER_CLOSED;
    for(int i = 0; i < RETRIES && st != MX_OK && !p->quit; i++) {
        mx_nanosleep(MX_MSEC(RETRY_MS));
        st = open_stream(w);
    }
    if(st != MX_OK) {
        give_up(w);
        return;
    }
    PLAYER_LOCK(p);
    if(!p->seek_wanted)
        player_seek_locked(p, player_clock(p), 1);
    PLAYER_UNLOCK(p);
}

/* --- Decoding ------------------------------------------------------------- */

static void close_codec(work_t *w) {
    avcodec_free_context(&w->codec);
    swr_free(&w->converter);
    av_channel_layout_uninit(&w->in_layout);
}

static int open_codec(work_t *w) {
    player_t *p = w->p;
    close_codec(w);
    PLAYER_LOCK(p);
    const AVCodec *codec = avcodec_find_decoder(p->audio_parameters->codec_id);
    w->codec = codec ? avcodec_alloc_context3(codec) : NULL;
    int rc = w->codec ? avcodec_parameters_to_context(w->codec, p->audio_parameters) : AVERROR_DECODER_NOT_FOUND;
    if(w->codec)
        w->codec->pkt_timebase = p->audio_time_base;
    w->codec_stream = p->audio.stream;
    PLAYER_UNLOCK(p);
    if(rc >= 0)
        rc = avcodec_open2(w->codec, codec, NULL);
    if(rc < 0)
        avcodec_free_context(&w->codec);
    return rc;
}

static int set_converter(work_t *w, const AVFrame *f) {
    static const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    if(w->converter && w->in_format == f->format && w->in_rate == f->sample_rate &&
       av_channel_layout_compare(&w->in_layout, &f->ch_layout) == 0)
        return 0;
    swr_free(&w->converter);
    int rc = swr_alloc_set_opts2(&w->converter, &stereo, AV_SAMPLE_FMT_FLT, (int)w->rate,
                                 &f->ch_layout, f->format, f->sample_rate, 0, NULL);
    if(rc >= 0)
        rc = swr_init(w->converter);
    if(rc >= 0)
        rc = av_channel_layout_copy(&w->in_layout, &f->ch_layout);
    if(rc < 0)
        swr_free(&w->converter);
    w->in_format = f->format;
    w->in_rate = f->sample_rate;
    return rc;
}

/* The frame becomes the block, with silence before it or without its beginning */
static int take_frame(work_t *w, const AVFrame *f) {
    player_t *p = w->p;
    if(!w->rate) {
        w->rate = (unsigned)f->sample_rate;
        if(w->rate < AUDIO_RATE_MIN || w->rate > AUDIO_RATE_MAX)
            w->rate = 48000;
    }
    int rc = set_converter(w, f);
    if(rc < 0)
        return rc;
    int most = swr_get_out_samples(w->converter, f->nb_samples);
    if(most > (int)w->capacity) {
        av_free(w->block);
        w->block = av_malloc_array((size_t)most, 2 * sizeof(float));
        w->capacity = w->block ? (unsigned)most : 0;
    }
    if(most <= 0 || !w->block)
        return most < 0 ? most : AVERROR(ENOMEM);
    uint8_t *out = (uint8_t *)w->block;
    int n = swr_convert(w->converter, &out, most, (const uint8_t **)f->extended_data, f->nb_samples);
    if(n <= 0)
        return n;
    w->have = (unsigned)n;
    w->used = 0;
    int64_t time = player_time(p, f->best_effort_timestamp, p->audio_time_base);
    int64_t expected = w->base + av_rescale((int64_t)w->written, 1000000, w->rate);
    int64_t gap = time == AV_NOPTS_VALUE ? 0 : time - expected, limit = w->written ? JITTER : 0;
    if(gap > limit) {
        w->silence = (uint64_t)av_rescale(gap, w->rate, 1000000);
    } else if(gap < -limit) {
        int64_t skip = av_rescale(-gap, w->rate, 1000000);
        w->used = skip < n ? (unsigned)skip : (unsigned)n;
    }
    return 0;
}

/* One step of decoding. 0: there is nothing to decode now */
static int decode(work_t *w, AVFrame *frame) {
    player_t *p = w->p;
    int rc = avcodec_receive_frame(w->codec, frame);
    if(rc >= 0) {
        take_frame(w, frame);           /* a damaged frame is only skipped */
        av_frame_unref(frame);
        return 1;
    }
    if(rc == AVERROR_EOF) {
        w->decoded = 1;
        return 1;
    }
    PLAYER_LOCK(p);
    AVPacket *packet = w->seek == p->seek ? player_take_packet(p, &p->audio) : NULL;
    int last = !packet && w->seek == p->seek && p->audio.finished;
    PLAYER_UNLOCK(p);
    if(!packet && !last)
        return 0;
    avcodec_send_packet(w->codec, packet);
    av_packet_free(&packet);
    return 1;
}

/* --- Writing -------------------------------------------------------------- */

/* What fits into the stream. 0: it is full, or there is nothing */
static int write_some(work_t *w) {
    static const float silence[SILENCE * 2];
    player_t *p = w->p;
    unsigned n;
    if(!p->stream && open_stream(w) != MX_OK) {
        give_up(w);
        return 0;
    }
    if(!w->written) {
        PLAYER_LOCK(p);
        p->sound_base_frame = audio_stream_written(p->stream);
        p->sound_base_time = w->base;
        p->sound_seek = w->seek;
        PLAYER_UNLOCK(p);
    }
    if(w->silence) {
        n = audio_stream_write(p->stream, silence, w->silence < SILENCE ? (uint32_t)w->silence : SILENCE);
        w->silence -= n;
    } else {
        n = audio_stream_write(p->stream, w->block + 2 * w->used, w->have - w->used);
        w->used += n;
    }
    w->written += n;
    return n > 0;
}

static void primed(work_t *w, int done) {
    player_t *p = w->p;
    PLAYER_LOCK(p);
    if(w->seek == p->seek && (!p->primed || (done && !p->audio.done))) {
        p->primed = 1;
        p->audio.done = done;
        player_update(p);
        player_changed(p);
    }
    PLAYER_UNLOCK(p);
}

/* 0: only waiting helps */
static int step(work_t *w, AVFrame *frame) {
    player_t *p = w->p;
    if(p->audio.stream < 0 || !w->codec)
        return 0;
    if(!w->silence && w->used == w->have) {
        w->used = w->have = 0;
        if(!w->decoded)
            return decode(w, frame);
        primed(w, 1);
        return 0;
    }
    if(write_some(w))
        return 1;
    primed(w, 0);
    return 0;
}

/* What the window or a seek changed */
static int follow(work_t *w) {
    player_t *p = w->p;
    PLAYER_LOCK(p);
    int quit = p->quit, run = p->running, sought = w->seek != p->seek, known = p->target_known;
    unsigned volume = p->volume, seek = p->seek;
    int64_t target = p->target;
    int stream = p->audio.stream;
    PLAYER_UNLOCK(p);
    if(quit)
        return 0;
    if(volume != w->volume) {
        w->volume = volume;
        if(p->stream)
            audio_stream_set_volume(p->stream, volume);
    }
    if(sought && w->flushed != seek) {
        w->flushed = seek;
        if(p->stream && audio_stream_flush(p->stream) != MX_OK)
            close_stream(w);            /* write_some opens another one */
        if(w->codec)
            avcodec_flush_buffers(w->codec);
        w->have = w->used = 0;
        w->silence = w->written = 0;
        w->decoded = 0;
    }
    /* Without a target the first picture says where the sound begins */
    if(sought && known) {
        if(stream >= 0 && stream != w->codec_stream) {
            if(p->stream)
                close_stream(w);        /* it may have another rate */
            w->rate = 0;
            if(open_codec(w) < 0)
                give_up(w);
        }
        w->base = target;
        w->seek = seek;
    }
    if(p->stream && run != w->started) {
        mx_status_t st = run ? audio_stream_start(p->stream) : audio_stream_pause(p->stream);
        if(st == MX_OK)
            w->started = run;
        else if(st != MX_ERR_PEER_CLOSED)
            give_up(w);
    }
    return 1;
}

void *player_audio_main(void *arg) {
    player_t *p = arg;
    work_t w = { .p = p, .codec_stream = -1, .volume = p->volume };
    AVFrame *frame = av_frame_alloc();
    if(!frame)
        give_up(&w);
    while(frame) {
        mx_object_signal(p->sound_wake, MX_SIGNAL_SIGNALED, 0);
        if(!follow(&w))
            break;
        int current = w.seek == p->seek;
        if(current && step(&w, frame))
            continue;
        mx_wait_item_t items[3] = { { p->sound_wake, MX_SIGNAL_SIGNALED, 0, 0 } };
        uint32_t count = 1;
        if(p->stream) {
            items[count++] = (mx_wait_item_t){ audio_stream_channel(p->stream), MX_SIGNAL_PEER_CLOSED, 0, 0 };
            items[count++] = (mx_wait_item_t){ audio_stream_event(p->stream), AUDIO_SIGNAL_ROOM, 0, 0 };
            audio_stream_arm(p->stream);
            if(current && step(&w, frame))
                continue;
            if(!p->stream)
                continue;
        }
        if(mx_object_wait_many(items, count, MX_TIME_INFINITE) == MX_OK && count == 3 &&
           (items[1].pending & MX_SIGNAL_PEER_CLOSED))
            stream_lost(&w);
    }
    if(p->stream)
        close_stream(&w);
    close_codec(&w);
    av_free(w.block);
    av_frame_free(&frame);
    return NULL;
}
