#include "player_internal.h"

#include <libavutil/avstring.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENOUGH 1500000          /* read ahead, microseconds */
#define QUEUE_BYTES (48 << 20)
#define QUEUE_BYTES_MOST (192 << 20)    /* when one of the decoders still has nothing */
#define SOUND_JUMP 80000        /* the clock is set, not only pulled, to the sound */
#define EARLY 3000              /* a picture due this soon is shown now */
#define DECODER_STACK (1024 * 1024)

/* --- Queues --------------------------------------------------------------- */

static void clear_queue(packet_queue_t *q) {
    while(q->first) {
        packet_node_t *n = q->first;
        q->first = n->next;
        av_packet_free(&n->packet);
        free(n);
    }
    *q = (packet_queue_t){ .stream = q->stream };
}

static int64_t packet_duration(const player_t *p, const AVPacket *packet) {
    return av_rescale_q(packet->duration, p->format->streams[packet->stream_index]->time_base, AV_TIME_BASE_Q);
}

/* Takes what the packet refers to */
static void put_packet(packet_queue_t *q, AVPacket *packet, int64_t duration) {
    packet_node_t *n = calloc(1, sizeof(*n));
    if(n && (n->packet = av_packet_alloc())) {
        av_packet_move_ref(n->packet, packet);
        n->packet->opaque = NULL;
        if(q->last)
            q->last->next = n;
        else
            q->first = n;
        q->last = n;
        q->count++;
        q->bytes += n->packet->size;
        q->duration += duration;
    } else {
        free(n);
        av_packet_unref(packet);
    }
}

AVPacket *player_take_packet(player_t *p, packet_queue_t *q) {
    packet_node_t *n = q->first;
    if(!n)
        return NULL;
    AVPacket *packet = n->packet;
    q->first = n->next;
    if(!q->first)
        q->last = NULL;
    free(n);
    q->count--;
    q->bytes -= packet->size;
    q->duration -= av_rescale_q(packet->duration,
                                q == &p->video ? p->video_time_base : p->audio_time_base, AV_TIME_BASE_Q);
    player_changed(p);          /* there is room */
    return packet;
}

/* Locked. The reader has nothing to do for now */
static int queues_full(player_t *p) {
    const packet_queue_t *queue[] = { &p->video, &p->audio };
    int enough = 1, starving = 0;
    int64_t bytes = 0;
    for(int i = 0; i < 2; i++) {
        const packet_queue_t *q = queue[i];
        if(q->stream < 0 || q->finished)
            continue;
        bytes += q->bytes;
        enough &= q->count > 8 && q->duration > ENOUGH;
        starving |= q->count == 0;
    }
    int full = enough || bytes > QUEUE_BYTES_MOST || (bytes > QUEUE_BYTES && !starving);
    if(full && starving && !p->overfull) {
        p->overfull = 1;
        player_update(p);
    }
    return full;
}

/* --- The clock ------------------------------------------------------------ */

static int64_t now_us(void) {
    return mx_clock_get_monotonic() / 1000;
}

int64_t player_time(const player_t *p, int64_t pts, AVRational time_base) {
    return pts == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : av_rescale_q(pts, time_base, AV_TIME_BASE_Q) - p->offset;
}

/* The sound still plays */
static int sound_heard(const player_t *p) {
    return p->stream && p->audio.stream >= 0 && p->sound_seek == p->seek &&
           !(p->audio.done && audio_stream_played(p->stream) >= audio_stream_written(p->stream));
}

int64_t player_clock(player_t *p) {
    if(!p->running)
        return p->clock_time;
    int64_t now = now_us(), time = p->clock_time + now - p->clock_at;
    if(sound_heard(p)) {
        /* audiod counts in blocks: the system's clock goes on between them and
         * is pulled to the sound, a little each time */
        int64_t heard = p->sound_base_time +
                        av_rescale((int64_t)(audio_stream_played(p->stream) - p->sound_base_frame),
                                   1000000, p->stream_rate);
        int64_t error = heard - time;
        time = llabs(error) > SOUND_JUMP ? heard : time + error / 16;
        p->clock_time = time;
        p->clock_at = now;
    }
    return time;
}

void player_changed(player_t *p) {
    pthread_cond_broadcast(&p->cond);
    mx_object_signal(p->sound_wake, 0, MX_SIGNAL_SIGNALED);
    mx_object_signal(p->wake, 0, MX_SIGNAL_SIGNALED);
}

void player_set_clock(player_t *p) {
    p->clock_time = player_clock(p);
    p->clock_at = now_us();
}

void player_update(player_t *p) {
    if(p->video.done)
        p->target_known = 1;    /* even without a picture: the sound goes on alone */
    if(!p->ready && p->status.opened && p->target_known &&
       (p->video.stream < 0 || p->first_picture || p->video.done) &&
       (p->audio.stream < 0 || p->primed || p->audio.done || p->overfull)) {
        p->ready = 1;
        p->seeking = p->seek_wanted;
    }
    int run = p->ready && !p->paused && !p->ended && !p->seek_wanted;
    if(run == p->running)
        return;
    player_set_clock(p);
    p->running = run;
}

/* --- Opening -------------------------------------------------------------- */

static void fail(player_t *p, const char *text) {
    PLAYER_LOCK(p);
    p->status.failed = 1;
    snprintf(p->status.error, sizeof(p->status.error), "%s", text);
    player_changed(p);
    PLAYER_UNLOCK(p);
}

static int interrupted(void *p) {
    return ((player_t *)p)->quit;
}

static const char *language_name(const char *code) {
    static const char *const names[][2] = {
        { "ukr", "Ukrainian" }, { "eng", "English" }, { "pol", "Polish" }, { "ger", "German" },
        { "deu", "German" }, { "fre", "French" }, { "fra", "French" }, { "spa", "Spanish" },
        { "ita", "Italian" }, { "jpn", "Japanese" }, { "chi", "Chinese" }, { "zho", "Chinese" },
        { "kor", "Korean" }, { "rus", "Russian" }, { "cze", "Czech" }, { "ces", "Czech" },
        { "por", "Portuguese" }, { "tur", "Turkish" },
    };
    for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if(!av_strcasecmp(code, names[i][0]))
            return names[i][1];
    return code;
}

static const char *channels_name(int n) {
    return n == 1 ? "mono" : n == 2 ? "stereo" : n == 6 ? "5.1" : n == 8 ? "7.1" : "surround";
}

/* "Ukrainian, Commentary (AC-3, 5.1)" */
static void name_track(track_t *t, const AVStream *s, int number) {
    const AVDictionaryEntry *language = av_dict_get(s->metadata, "language", NULL, 0);
    const AVDictionaryEntry *title = av_dict_get(s->metadata, "title", NULL, 0);
    char *out = t->name;
    size_t size = sizeof(t->name);
    if(language && !strcmp(language->value, "und"))
        language = NULL;
    out[0] = 0;
    if(language)
        av_strlcpy(out, language_name(language->value), size);
    if(title && title->value[0])
        av_strlcatf(out, size, "%s%.50s", out[0] ? ", " : "", title->value);
    if(!out[0])
        snprintf(out, size, "Track %d", number);
    if(s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
        av_strlcatf(out, size, " (%s, %s)", avcodec_get_name(s->codecpar->codec_id),
                    channels_name(s->codecpar->ch_layout.nb_channels));
}

static void list_tracks(player_t *p, player_status_t *st) {
    for(unsigned i = 0; i < p->format->nb_streams; i++) {
        const AVStream *s = p->format->streams[i];
        int kind = s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO ? TRACK_AUDIO :
                   s->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE ? TRACK_SUBTITLES : -1;
        if(kind < 0 || st->tracks[kind] == TRACKS_MAX || !avcodec_find_decoder(s->codecpar->codec_id))
            continue;
        track_t *t = &st->track[kind][st->tracks[kind]++];
        t->stream = (int)i;
        name_track(t, s, st->tracks[kind]);
        if(kind == TRACK_SUBTITLES && st->selected[kind] < 0 &&
           (s->disposition & (AV_DISPOSITION_DEFAULT | AV_DISPOSITION_FORCED)))
            st->selected[kind] = st->tracks[kind] - 1;
    }
    int best = av_find_best_stream(p->format, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    for(int i = 0; i < st->tracks[TRACK_AUDIO]; i++)
        if(st->track[TRACK_AUDIO][i].stream == best)
            st->selected[TRACK_AUDIO] = i;
}

static void describe(player_t *p, player_status_t *st, const AVStream *video) {
    const AVDictionary *tags = p->format->metadata;
    int sound = st->selected[TRACK_AUDIO];
    if(!video && !av_dict_get(tags, "title", NULL, 0) && sound >= 0)    /* Ogg has them there */
        tags = p->format->streams[st->track[TRACK_AUDIO][sound].stream]->metadata;
    const AVDictionaryEntry *title = av_dict_get(tags, "title", NULL, 0);
    const AVDictionaryEntry *artist = !video || p->still ? av_dict_get(tags, "artist", NULL, 0) : NULL;
    if(title)
        snprintf(st->title, sizeof(st->title), "%s%s%s", artist ? artist->value : "", artist ? " - " : "",
                 title->value);
    if(video && !p->still) {
        const AVCodecParameters *c = video->codecpar;
        AVRational rate = av_guess_frame_rate(p->format, (AVStream *)video, NULL);
        snprintf(st->format, sizeof(st->format), "%s  %dx%d", avcodec_get_name(c->codec_id), c->width, c->height);
        if(rate.num > 0 && rate.den > 0)
            av_strlcatf(st->format, sizeof(st->format), "  %.4g fps", av_q2d(rate));
    }
    AVFrame *size = video ? av_frame_alloc() : NULL;
    if(size) {
        size->width = video->codecpar->width;
        size->height = video->codecpar->height;
        size->sample_aspect_ratio = p->shape.num > 0 ? p->shape : video->codecpar->sample_aspect_ratio;
        picture_natural_size(size, p->quarters, &st->width, &st->height);
        av_frame_free(&size);
    }
    st->length_ms = p->format->duration > 0 ? p->format->duration / 1000 : 0;
}

static AVCodecContext *open_video(player_t *p, AVStream *s) {
    const AVCodec *codec = avcodec_find_decoder(s->codecpar->codec_id);
    AVCodecContext *c = codec ? avcodec_alloc_context3(codec) : NULL;
    if(!c)
        return NULL;
    int rc = avcodec_parameters_to_context(c, s->codecpar);
    c->pkt_timebase = s->time_base;
    c->thread_count = 0;        /* as many as there are processors */
    if(rc < 0 || avcodec_open2(c, codec, NULL) < 0) {
        avcodec_free_context(&c);
        return NULL;
    }
    AVRational rate = av_guess_frame_rate(p->format, s, NULL);
    p->frame_duration = rate.num > 0 && rate.den > 0 ? av_rescale(1000000, rate.den, rate.num) : 40000;
    p->still = (s->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
    p->video_time_base = s->time_base;
    p->shape = s->sample_aspect_ratio;
    /* Telephones turn the picture with a note in the file */
    const AVPacketSideData *matrix = av_packet_side_data_get(s->codecpar->coded_side_data,
                                                             s->codecpar->nb_coded_side_data,
                                                             AV_PKT_DATA_DISPLAYMATRIX);
    if(matrix && matrix->size >= 9 * 4) {
        double angle = -av_display_rotation_get((const int32_t *)matrix->data);
        if(!isnan(angle))
            p->quarters = (int)lrint(angle / 90) & 3;
    }
    return c;
}

/* Locked. The streams the reader is to give, after the choice of tracks changed */
static void choose_streams(player_t *p) {
    player_status_t *st = &p->status;
    int audio = st->selected[TRACK_AUDIO], subtitles = st->selected[TRACK_SUBTITLES];
    p->audio.stream = audio >= 0 && !st->no_sound ? st->track[TRACK_AUDIO][audio].stream : -1;
    if(p->audio.stream >= 0) {
        const AVStream *s = p->format->streams[p->audio.stream];
        avcodec_parameters_copy(p->audio_parameters, s->codecpar);
        p->audio_time_base = s->time_base;
    }
    int inner = subtitles >= 0 ? st->track[TRACK_SUBTITLES][subtitles].stream : -1;
    avcodec_free_context(&p->subtitle_codec);
    if(inner >= 0)
        p->subtitle_codec = subtitles_open(p->format->streams[inner]);
    for(int i = 0; i < (int)p->format->nb_streams; i++)
        p->format->streams[i]->discard = i == p->video.stream || i == p->audio.stream || i == inner ?
                                         AVDISCARD_DEFAULT : AVDISCARD_ALL;
}

static int start_thread(pthread_t *thread, void *(*run)(void *), player_t *p) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, DECODER_STACK);
    int rc = pthread_create(thread, &attr, run, p);
    pthread_attr_destroy(&attr);
    return rc == 0;
}

static int open_file(player_t *p) {
    char text[160];
    p->format = avformat_alloc_context();
    if(!p->format) {
        fail(p, strerror(ENOMEM));
        return -1;
    }
    p->format->interrupt_callback = (AVIOInterruptCB){ interrupted, p };
    int rc = avformat_open_input(&p->format, p->path, NULL, NULL);
    if(rc >= 0)
        rc = avformat_find_stream_info(p->format, NULL);
    if(rc < 0) {
        fail(p, rc == AVERROR_INVALIDDATA ? "This is not a video or sound file that can be played" : av_err2str(rc));
        return -1;
    }
    p->offset = p->format->start_time != AV_NOPTS_VALUE ? p->format->start_time : 0;

    player_status_t st = { .opened = 1, .selected = { -1, -1 } };
    int video = av_find_best_stream(p->format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    const char *unknown = NULL;
    if(video >= 0) {
        AVStream *s = p->format->streams[video];
        p->video_codec = open_video(p, s);
        if(!p->video_codec) {
            unknown = avcodec_get_name(s->codecpar->codec_id);
            video = -1;
        }
    }
    list_tracks(p, &st);
    describe(p, &st, video >= 0 ? p->format->streams[video] : NULL);
    if(video < 0 && (!st.tracks[TRACK_AUDIO] || p->still)) {
        snprintf(text, sizeof(text), unknown ? "There is no decoder for %s video" : "There is nothing to play in this file",
                 unknown);
        fail(p, text);
        return -1;
    }
    if(unknown)
        snprintf(st.error, sizeof(st.error), "There is no decoder for %s video: only the sound is played", unknown);

    PLAYER_LOCK(p);
    p->status = st;
    p->video.stream = video;
    p->seek = 1;
    p->target_known = 1;
    choose_streams(p);
    player_changed(p);
    PLAYER_UNLOCK(p);
    if(video >= 0)
        p->picture_runs = start_thread(&p->picture, player_video_main, p);
    if(st.tracks[TRACK_AUDIO])
        p->sound_runs = start_thread(&p->sound, player_audio_main, p);
    if((video >= 0 && !p->picture_runs) || (st.tracks[TRACK_AUDIO] && !p->sound_runs)) {
        fail(p, strerror(EAGAIN));
        return -1;
    }
    return 0;
}

/* --- Reading -------------------------------------------------------------- */

/* Locked. The cover of a music file is not among its packets, or only at first */
static void put_still(player_t *p) {
    AVPacket *cover = av_packet_clone(&p->format->streams[p->video.stream]->attached_pic);
    if(cover)
        put_packet(&p->video, cover, 0);
    av_packet_free(&cover);
    p->video.finished = 1;
}

static void carry_out_seek(player_t *p) {
    PLAYER_LOCK(p);
    int64_t to = p->seek_to, from = p->offset + (to > p->seek_back ? to - p->seek_back : 0);
    int exact = p->seek_exact || p->video.stream < 0 || p->still;
    p->seek_wanted = 0;
    PLAYER_UNLOCK(p);

    int rc = avformat_seek_file(p->format, -1, INT64_MIN, from, from, 0);
    if(rc < 0)
        rc = av_seek_frame(p->format, -1, from, AVSEEK_FLAG_BACKWARD);
    if(rc < 0 && to == 0)
        rc = avformat_seek_file(p->format, -1, 0, 0, 0, AVSEEK_FLAG_BYTE);

    PLAYER_LOCK(p);
    if(rc < 0) {
        /* Not in this file: it goes on where it was */
        p->seeking = p->seek_wanted;
        player_update(p);
        player_changed(p);
        PLAYER_UNLOCK(p);
        return;
    }
    clear_queue(&p->video);
    clear_queue(&p->audio);
    choose_streams(p);
    subtitles_clear(&p->inner);
    p->seek++;
    p->running = 0;
    p->target = to;
    p->clock_time = to;
    p->target_known = exact;
    p->first_picture = p->primed = p->overfull = p->ready = p->ended = 0;
    for(int i = 0; i < p->pending_count; i++)
        p->slot_state[p->pending[i]] = SLOT_FREE;
    p->pending_count = 0;
    if(p->still)
        put_still(p);
    player_changed(p);
    PLAYER_UNLOCK(p);
}

static void take_packet(player_t *p, AVPacket *packet) {
    int64_t duration = packet_duration(p, packet);
    const AVStream *s = p->format->streams[packet->stream_index];
    int subtitles = p->subtitle_codec && s->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE &&
                    s->discard != AVDISCARD_ALL;
    PLAYER_LOCK(p);
    if(packet->stream_index == p->video.stream && !p->still)
        put_packet(&p->video, packet, duration);
    else if(packet->stream_index == p->audio.stream)
        put_packet(&p->audio, packet, duration);
    else if(subtitles)
        subtitles_decode(&p->inner, p->subtitle_codec, packet, s->time_base, p->offset);
    player_changed(p);
    PLAYER_UNLOCK(p);
    av_packet_unref(packet);
}

static void *reader_main(void *arg) {
    player_t *p = arg;
    AVPacket *packet = av_packet_alloc();
    if(!packet || open_file(p) < 0) {
        av_packet_free(&packet);
        return NULL;
    }
    PLAYER_LOCK(p);
    if(p->still)
        put_still(p);
    while(!p->quit) {
        if(p->seek_wanted) {
            PLAYER_UNLOCK(p);
            carry_out_seek(p);
            PLAYER_LOCK(p);
            continue;
        }
        int ended = (p->video.stream < 0 || p->video.finished) && (p->audio.stream < 0 || p->audio.finished);
        if(ended || queues_full(p)) {
            pthread_cond_wait(&p->cond, &p->lock);
            continue;
        }
        PLAYER_UNLOCK(p);
        int rc = av_read_frame(p->format, packet);
        if(rc >= 0)
            take_packet(p, packet);
        PLAYER_LOCK(p);
        if(rc < 0 && rc != AVERROR(EAGAIN)) {
            p->video.finished = p->audio.finished = 1;
            player_changed(p);
        }
    }
    PLAYER_UNLOCK(p);
    av_packet_free(&packet);
    return NULL;
}

/* --- The window's side ---------------------------------------------------- */

player_t *player_open(const char *path, int64_t start_ms, int paused, unsigned volume, mx_handle_t wake) {
    player_t *p = calloc(1, sizeof(*p));
    if(!p)
        return NULL;
    pthread_mutex_init(&p->lock, NULL);
    pthread_cond_init(&p->cond, NULL);
    p->path = strdup(path);
    p->audio_parameters = avcodec_parameters_alloc();
    p->wake = wake;
    p->paused = paused;
    p->volume = volume;
    p->shown = p->refreshed = -1;
    p->video.stream = p->audio.stream = -1;
    p->status.selected[TRACK_AUDIO] = p->status.selected[TRACK_SUBTITLES] = -1;
    if(start_ms > 0) {
        p->seek_wanted = p->seek_exact = p->seeking = 1;
        p->seek_to = start_ms * 1000;
    }
    if(!p->path || !p->audio_parameters || mx_event_create(0, &p->sound_wake) != MX_OK ||
       !(p->reader_runs = start_thread(&p->reader, reader_main, p))) {
        player_close(p);
        return NULL;
    }
    return p;
}

void player_close(player_t *p) {
    if(!p)
        return;
    PLAYER_LOCK(p);
    p->quit = 1;
    player_changed(p);
    PLAYER_UNLOCK(p);
    if(p->reader_runs)
        pthread_join(p->reader, NULL);          /* it starts the other two */
    if(p->picture_runs)
        pthread_join(p->picture, NULL);
    if(p->sound_runs)
        pthread_join(p->sound, NULL);
    clear_queue(&p->video);
    clear_queue(&p->audio);
    for(int i = 0; i < SLOTS; i++)
        picture_free(&p->slot[i]);
    subtitles_clear(&p->inner);
    for(int i = 0; i < TRACKS_MAX; i++)
        subtitles_clear(&p->outer[i]);
    avcodec_free_context(&p->video_codec);
    avcodec_free_context(&p->subtitle_codec);
    avcodec_parameters_free(&p->audio_parameters);
    avformat_close_input(&p->format);
    mx_handle_close(p->sound_wake);
    pthread_cond_destroy(&p->cond);
    pthread_mutex_destroy(&p->lock);
    free(p->path);
    free(p);
}

/* Locked. Everything there is was seen and heard */
static int at_end(player_t *p, int64_t time) {
    if(!p->running || p->pending_count || sound_heard(p))
        return 0;
    if(p->audio.stream >= 0 && !p->audio.done)
        return 0;
    return p->video.stream < 0 || p->still || (p->video.done && time >= p->last_picture_end);
}

void player_status(player_t *p, player_status_t *out) {
    PLAYER_LOCK(p);
    int64_t time = player_clock(p);
    if(at_end(p, time)) {
        p->ended = p->paused = 1;
        player_update(p);
        player_changed(p);
    }
    *out = p->status;
    out->paused = p->paused;
    out->ended = p->ended;
    out->seeking = p->seeking;
    out->position_ms = (p->seek_wanted ? p->seek_to : time) / 1000;
    if(out->length_ms && out->position_ms > out->length_ms)
        out->position_ms = out->length_ms;
    PLAYER_UNLOCK(p);
}

void player_pause(player_t *p, int paused) {
    PLAYER_LOCK(p);
    if(p->ended && !paused)
        player_seek_locked(p, 0, 1);
    p->paused = paused;
    player_update(p);
    player_changed(p);
    PLAYER_UNLOCK(p);
}

void player_seek_locked(player_t *p, int64_t time, int exact) {
    p->seek_to = time > 0 ? time : 0;
    p->seek_back = 0;
    p->seek_exact = exact;
    p->seek_wanted = p->seeking = 1;
    player_update(p);
    player_changed(p);
}

void player_seek(player_t *p, int64_t ms, int exact) {
    PLAYER_LOCK(p);
    if(p->ended)
        p->paused = 0;
    player_seek_locked(p, ms * 1000, exact);
    PLAYER_UNLOCK(p);
}

void player_set_volume(player_t *p, unsigned volume) {
    PLAYER_LOCK(p);
    p->volume = volume;
    player_changed(p);
    PLAYER_UNLOCK(p);
}

void player_set_area(player_t *p, int width, int height) {
    PLAYER_LOCK(p);
    if(p->area_width != width || p->area_height != height) {
        p->area_width = width;
        p->area_height = height;
        player_changed(p);
    }
    PLAYER_UNLOCK(p);
}

void player_select(player_t *p, int kind, int index) {
    PLAYER_LOCK(p);
    player_status_t *st = &p->status;
    if(st->opened && !st->failed && index < st->tracks[kind] && index != st->selected[kind]) {
        st->selected[kind] = index;
        if(kind == TRACK_AUDIO)
            st->no_sound = 0;           /* perhaps there is a device now */
        /* What is in the queues is of the old track, or was left out */
        if(index < 0 ? kind == TRACK_AUDIO : st->track[kind][index].stream >= 0)
            player_seek_locked(p, p->seek_wanted ? p->seek_to : player_clock(p), 1);
        player_changed(p);
    }
    PLAYER_UNLOCK(p);
}

int player_add_subtitles(player_t *p, const char *path) {
    subtitles_t s = {0};
    if(subtitles_load(&s, path) < 0) {
        subtitles_clear(&s);
        return -1;
    }
    PLAYER_LOCK(p);
    player_status_t *st = &p->status;
    int i = st->tracks[TRACK_SUBTITLES];
    if(i == TRACKS_MAX) {
        PLAYER_UNLOCK(p);
        subtitles_clear(&s);
        return -1;
    }
    p->outer[i] = s;
    const char *name = strrchr(path, '/');
    st->track[TRACK_SUBTITLES][i].stream = -1;
    snprintf(st->track[TRACK_SUBTITLES][i].name, TRACK_NAME, "%s", name ? name + 1 : path);
    st->tracks[TRACK_SUBTITLES]++;
    st->selected[TRACK_SUBTITLES] = i;
    PLAYER_UNLOCK(p);
    return 0;
}

void player_subtitles(player_t *p, subtitle_view_t *out) {
    static const subtitles_t none;
    PLAYER_LOCK(p);
    const player_status_t *st = &p->status;
    int i = st->selected[TRACK_SUBTITLES];
    subtitles_at(i < 0 ? &none : st->track[TRACK_SUBTITLES][i].stream < 0 ? &p->outer[i] : &p->inner,
                 player_clock(p), out);
    PLAYER_UNLOCK(p);
}

/* Locked. Slot i takes the place of the picture on the screen */
static void show_slot(player_t *p, int i) {
    if(p->shown >= 0)
        p->slot_state[p->shown] = SLOT_FREE;
    p->shown = i;
    p->slot_state[i] = SLOT_SHOWN;
    player_changed(p);
}

const picture_t *player_picture(player_t *p, mx_duration_t *next) {
    *next = MX_TIME_INFINITE;
    PLAYER_LOCK(p);
    if(p->refreshed >= 0) {
        int i = p->refreshed;
        p->refreshed = -1;
        show_slot(p, i);
    }
    while(p->pending_count) {
        int i = p->pending[0];
        /* The first one after a seek is seen at once */
        int first = p->shown < 0 || p->slot_seek[p->shown] != p->seek;
        int64_t wait = p->slot[i].time - player_clock(p);
        if(!first && (!p->running || wait > EARLY)) {
            if(p->running)
                *next = MX_USEC(wait);
            break;
        }
        memmove(p->pending, p->pending + 1, sizeof(p->pending[0]) * (size_t)--p->pending_count);
        show_slot(p, i);
    }
    const picture_t *shown = p->shown >= 0 ? &p->slot[p->shown] : NULL;
    PLAYER_UNLOCK(p);
    return shown;
}
