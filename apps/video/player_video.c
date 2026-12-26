#include "player_internal.h"

#include <string.h>

/* The thread that decodes the picture and makes it ready for the screen. */

#define LATE 20000              /* a frame this much too late isn't worth drawing */
#define VERY_LATE 300000        /* then even decoding is cut short */
#define MOST_DROPPED 8          /* one is drawn after so many all the same */

typedef struct {
    player_t *p;
    AVCodecContext *codec;
    converter_t converter;
    unsigned seek;              /* what is worked for */
    int64_t next_time;          /* the end of the last frame */
    int dropped;
    int hurries;                /* to the target of a seek */
    AVFrame *before;            /* the last one before the target */
} work_t;

/* Locked */
static int free_slot(const player_t *p) {
    for(int i = 0; i < SLOTS; i++)
        if(p->slot_state[i] == SLOT_FREE)
            return i;
    return -1;
}

static void size_for(player_t *p, const AVFrame *f, int *width, int *height) {
    int w, h;
    picture_natural_size(f, p->quarters, &w, &h);
    p->status.width = w;
    p->status.height = h;
    if(p->area_width > 0 && p->area_height > 0)
        picture_fit(w, h, p->area_width, p->area_height, &w, &h);
    *width = w;
    *height = h;
}

/* Locked. The window changed while the picture stands still: the same one in the
 * new size. 1: something was done */
static int refresh(work_t *w) {
    player_t *p = w->p;
    int from = p->shown, width, height, to;
    if(p->running || p->refreshed >= 0 || from < 0 || !p->slot[from].source)
        return 0;
    size_for(p, p->slot[from].source, &width, &height);
    if((p->slot[from].width == width && p->slot[from].height == height) || (to = free_slot(p)) < 0)
        return 0;
    AVFrame *source = av_frame_clone(p->slot[from].source);
    if(!source)
        return 0;
    p->slot_state[to] = SLOT_FILLING;
    picture_t *out = &p->slot[to];
    int64_t time = p->slot[from].time;
    PLAYER_UNLOCK(p);
    int rc = picture_convert(&w->converter, out, source, p->quarters, width, height);
    PLAYER_LOCK(p);
    if(rc < 0 || p->shown != from) {
        av_frame_free(&source);
        p->slot_state[to] = SLOT_FREE;
        return rc >= 0;
    }
    av_frame_free(&out->source);
    out->source = source;
    out->time = time;
    out->serial = ++p->pictures;
    p->slot_state[to] = SLOT_REFRESHED;
    p->slot_seek[to] = p->slot_seek[from];
    p->refreshed = to;
    player_changed(p);
    return 1;
}

/* Locked. A free slot for the next picture; -1: it isn't wanted any more */
static int wait_for_slot(work_t *w) {
    player_t *p = w->p;
    while(!p->quit && w->seek == p->seek) {
        int i = p->pending_count < PENDING ? free_slot(p) : -1;
        if(i >= 0)
            return i;
        if(!refresh(w))
            pthread_cond_wait(&p->cond, &p->lock);
    }
    return -1;
}

/* always: even when it is too early or too late */
static void show(work_t *w, const AVFrame *f, int64_t time, int64_t end, int always) {
    player_t *p = w->p;
    int width, height;
    PLAYER_LOCK(p);
    if(!always && p->target_known && end <= p->target && !p->still) {
        PLAYER_UNLOCK(p);
        av_frame_unref(w->before);
        av_frame_ref(w->before, f);
        return;
    }
    int64_t late = p->running ? player_clock(p) - end : 0;
    w->codec->skip_frame = late > VERY_LATE ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    if(late > LATE && w->dropped < MOST_DROPPED) {
        w->dropped++;
        PLAYER_UNLOCK(p);
        return;
    }
    w->dropped = 0;
    int i = wait_for_slot(w);
    if(i < 0) {
        PLAYER_UNLOCK(p);
        return;
    }
    p->slot_state[i] = SLOT_FILLING;
    size_for(p, f, &width, &height);
    PLAYER_UNLOCK(p);

    picture_t *out = &p->slot[i];
    int rc = picture_convert(&w->converter, out, f, p->quarters, width, height);
    av_frame_free(&out->source);
    out->source = av_frame_clone(f);

    PLAYER_LOCK(p);
    if(rc < 0 || w->seek != p->seek) {
        p->slot_state[i] = SLOT_FREE;
    } else {
        out->time = time;
        out->serial = ++p->pictures;
        p->slot_state[i] = SLOT_PENDING;
        p->slot_seek[i] = w->seek;
        p->pending[p->pending_count++] = i;
        p->last_picture_end = end;
        if(!p->target_known) {
            p->target = p->clock_time = time > 0 ? time : 0;
            p->target_known = 1;
        }
        p->first_picture = 1;
        player_update(p);
    }
    player_changed(p);
    PLAYER_UNLOCK(p);
}

/* All frames the decoder has now */
static void receive(work_t *w, AVFrame *f) {
    player_t *p = w->p;
    while(avcodec_receive_frame(w->codec, f) >= 0) {
        if(p->shape.num > 0)
            f->sample_aspect_ratio = p->shape;
        int64_t time = player_time(p, f->best_effort_timestamp, p->video_time_base);
        int64_t duration = av_rescale_q(f->duration, p->video_time_base, AV_TIME_BASE_Q);
        if(time == AV_NOPTS_VALUE)
            time = w->next_time;
        if(duration <= 0)
            duration = p->frame_duration;
        w->next_time = time + duration;
        show(w, f, time, time + duration, 0);
        av_frame_unref(f);
    }
}

static void finish(work_t *w, AVFrame *f) {
    player_t *p = w->p;
    avcodec_send_packet(w->codec, NULL);
    receive(w, f);
    /* The target is after the last frame: that one is shown */
    PLAYER_LOCK(p);
    int nothing = !p->first_picture && w->seek == p->seek && w->before->data[0];
    int64_t target = p->target;
    PLAYER_UNLOCK(p);
    if(nothing)
        show(w, w->before, target, target, 1);
    PLAYER_LOCK(p);
    if(w->seek == p->seek && !p->first_picture && !p->seek_wanted && p->target_known && p->target > p->seek_back) {
        /* Not one frame: in some formats a place near the end has no whole
         * picture after it. The same place again, read from further back */
        p->seek_to = p->target;
        p->seek_back = p->seek_back ? p->seek_back * 4 : 2000000;
        p->seek_exact = p->seek_wanted = p->seeking = 1;
        p->video.done = 1;      /* until then */
        player_changed(p);
    } else if(w->seek == p->seek) {
        p->video.done = 1;
        player_update(p);
        player_changed(p);
    }
    PLAYER_UNLOCK(p);
}

void *player_video_main(void *arg) {
    player_t *p = arg;
    work_t w = { .p = p, .codec = p->video_codec, .before = av_frame_alloc() };
    AVFrame *frame = av_frame_alloc();
    int ok = frame && w.before && converter_init(&w.converter) == 0;
    PLAYER_LOCK(p);
    if(!ok)
        p->video.stream = -1;
    while(ok && !p->quit) {
        if(w.seek != p->seek) {
            w.seek = p->seek;
            w.next_time = p->target;
            w.dropped = 0;
            w.codec->skip_frame = AVDISCARD_DEFAULT;
            avcodec_flush_buffers(w.codec);
            av_frame_unref(w.before);
        }
        AVPacket *packet = p->video.done ? NULL : player_take_packet(p, &p->video);
        if(!packet && (p->video.done || !p->video.finished)) {
            if(!refresh(&w))
                pthread_cond_wait(&p->cond, &p->lock);
            continue;
        }
        int64_t target = p->target_known ? p->target : INT64_MIN;
        PLAYER_UNLOCK(p);
        if(packet) {
            /* On the way to the target only what others are made from is needed */
            int64_t time = player_time(p, packet->pts, p->video_time_base);
            if(time != AV_NOPTS_VALUE && target != INT64_MIN && !p->still &&
               time + 2 * p->frame_duration < target) {
                w.codec->skip_frame = AVDISCARD_NONREF;
                w.hurries = 1;
            } else if(w.hurries) {
                w.codec->skip_frame = AVDISCARD_DEFAULT;
                w.hurries = 0;
            }
            while(avcodec_send_packet(w.codec, packet) == AVERROR(EAGAIN))
                receive(&w, frame);
            av_packet_free(&packet);
            receive(&w, frame);
        } else {
            finish(&w, frame);
        }
        PLAYER_LOCK(p);
    }
    PLAYER_UNLOCK(p);
    converter_free(&w.converter);
    av_frame_free(&w.before);
    av_frame_free(&frame);
    return NULL;
}
