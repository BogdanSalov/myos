#include "audiod.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/* The client can write anything into the shared ring at any time: sizes come from
 * our own copy, its counter is checked, samples that are not numbers become 0. */

struct stream {
    mx_handle_t channel, event;
    audio_ring_t *ring;
    uint8_t *data;
    size_t mapped;
    audio_format_t format;
    uint32_t frame_bytes;
    uint64_t read, played;
    unsigned silent;            /* device frames mixed since the last samples */
    int running, flushing;
    float volume, gain;         /* gain moves to volume or 0 over a block */
    resampler_t *resampler;
    unsigned resampler_rate;    /* the device rate it is for */
};

stream_t *streams[STREAMS_MAX];

static void destroy(stream_t *s) {
    if(s->channel != MX_HANDLE_INVALID)
        mx_handle_close(s->channel);
    if(s->event != MX_HANDLE_INVALID)
        mx_handle_close(s->event);
    if(s->ring)
        munmap(s->ring, s->mapped);
    resampler_destroy(s->resampler);
    free(s);
}

mx_status_t stream_open(const audio_request_t *request, audio_reply_t *reply, mx_handle_t handles[3]) {
    audio_format_t f = request->format;
    if(f.rate < AUDIO_RATE_MIN || f.rate > AUDIO_RATE_MAX || f.channels < 1 || f.channels > 2 ||
       (f.sample != AUDIO_SAMPLE_S16 && f.sample != AUDIO_SAMPLE_F32))
        return -EINVAL;
    pcm_volume_t volume;
    mx_status_t st = output_volume(PCM_GET_VOLUME, &volume);
    if(st != MX_OK)
        return st;              /* no sound device */
    int slot = 0;
    while(slot < STREAMS_MAX && streams[slot])
        slot++;
    if(slot == STREAMS_MAX)
        return MX_ERR_NO_RESOURCES;

    /* At least two blocks, at most two seconds */
    uint32_t least = 2 * (uint32_t)((uint64_t)MIX_FRAMES * f.rate / 44100 + 1);
    if(!f.frames)
        f.frames = f.rate / 4;
    if(f.frames < least)
        f.frames = least;
    if(f.frames > 2 * f.rate)
        f.frames = 2 * f.rate;

    stream_t *s = calloc(1, sizeof(*s));
    if(!s)
        return -ENOMEM;
    s->format = f;
    s->frame_bytes = f.channels * (f.sample == AUDIO_SAMPLE_F32 ? 4 : 2);
    s->volume = 1.0f;
    s->mapped = AUDIO_RING_DATA + (size_t)f.frames * s->frame_bytes;
    mx_handle_t vmo = MX_HANDLE_INVALID, event = MX_HANDLE_INVALID, channel = MX_HANDLE_INVALID;
    void *memory = NULL;
    st = mx_vmo_create(s->mapped, 0, &vmo);
    if(st == MX_OK)
        st = mx_vmo_map(vmo, NULL, 0, s->mapped, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &memory);
    s->ring = memory;
    if(st == MX_OK)
        st = mx_event_create(0, &s->event);
    if(st == MX_OK)
        st = mx_handle_duplicate(s->event, MX_RIGHT_SAME_RIGHTS, &event);
    if(st == MX_OK)
        st = mx_channel_create(0, &s->channel, &channel);
    if(st != MX_OK) {
        if(vmo != MX_HANDLE_INVALID)
            mx_handle_close(vmo);
        if(event != MX_HANDLE_INVALID)
            mx_handle_close(event);
        destroy(s);
        return st;
    }
    s->data = (uint8_t *)memory + AUDIO_RING_DATA;
    reply->frames = f.frames;
    handles[0] = channel;
    handles[1] = vmo;
    handles[2] = event;
    streams[slot] = s;
    return MX_OK;
}

void stream_close(int i) {
    destroy(streams[i]);
    streams[i] = NULL;
}

mx_handle_t stream_channel(int i) {
    return streams[i]->channel;
}

unsigned streams_playing(void) {
    unsigned n = 0;
    for(int i = 0; i < STREAMS_MAX; i++)
        n += streams[i] && streams[i]->running;
    return n;
}

int streams_active(void) {
    for(int i = 0; i < STREAMS_MAX; i++)
        if(streams[i] && (streams[i]->running || streams[i]->gain > 0))
            return 1;
    return 0;
}

void streams_fail(void) {
    for(int i = 0; i < STREAMS_MAX; i++)
        if(streams[i] && (streams[i]->running || streams[i]->gain > 0))
            stream_close(i);
}

static mx_status_t answer(stream_t *s, uint32_t operation, mx_status_t status) {
    audio_stream_msg_t reply = { .operation = operation, .status = status };
    return mx_channel_write(s->channel, &reply, sizeof(reply), NULL, 0);
}

static void tell(stream_t *s) {
    if(__atomic_exchange_n(&s->ring->waiting, 0, __ATOMIC_SEQ_CST))
        mx_object_signal(s->event, 0, AUDIO_SIGNAL_ROOM);
}

/* Frames the client has ready. A counter that cannot be true gives none. */
static uint32_t available(const stream_t *s) {
    uint64_t n = __atomic_load_n(&s->ring->written, __ATOMIC_ACQUIRE) - s->read;
    return n <= s->format.frames ? (uint32_t)n : 0;
}

static void finish_flush(stream_t *s) {
    s->read += available(s);
    s->played = s->read;
    s->flushing = 0;
    if(s->resampler)
        resampler_reset(s->resampler);
    __atomic_store_n(&s->ring->played, s->played, __ATOMIC_RELEASE);
    __atomic_store_n(&s->ring->read, s->read, __ATOMIC_RELEASE);
    answer(s, AUDIO_STREAM_FLUSH, MX_OK);
}

static mx_status_t start(stream_t *s) {
    unsigned others = streams_playing() - (s->running ? 1 : 0);
    mx_status_t st = output_start(s->format.rate, others == 0);
    if(st == MX_OK)
        s->running = 1;
    return st;
}

int stream_serve(int i) {
    stream_t *s = streams[i];
    audio_stream_msg_t m;
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(s->channel, &m, sizeof(m), NULL, 0, &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT)
        return 1;
    if(st != MX_OK || bytes != sizeof(m))
        return 0;
    switch(m.operation) {
    case AUDIO_STREAM_START:
        st = start(s);
        break;
    case AUDIO_STREAM_PAUSE:
        s->running = 0;
        break;
    case AUDIO_STREAM_FLUSH:
        if(s->flushing)
            return 0;           /* the client waits for the answer */
        s->flushing = 1;
        if(s->gain == 0)
            finish_flush(s);
        return 1;
    case AUDIO_STREAM_VOLUME:
        if(m.value > AUDIO_STREAM_VOLUME_MAX)
            st = -EINVAL;
        else        /* squared, like the volume of the device: closer to how loud it sounds */
            s->volume = (float)m.value * m.value / (AUDIO_STREAM_VOLUME_MAX * AUDIO_STREAM_VOLUME_MAX);
        break;
    default:
        st = -EINVAL;
    }
    return answer(s, m.operation, st) == MX_OK;
}

static float clean(float v) {
    return v >= -8.0f && v <= 8.0f ? v : 0.0f;
}

/* Takes frames out of the ring as stereo; what is missing becomes silence. */
static void take(stream_t *s, float *out, uint32_t frames) {
    uint32_t have = available(s), n = have < frames ? have : frames;
    int mono = s->format.channels == 1;
    for(uint32_t i = 0; i < n; i++) {
        const uint8_t *p = s->data + (size_t)((s->read + i) % s->format.frames) * s->frame_bytes;
        if(s->format.sample == AUDIO_SAMPLE_F32) {
            const float *v = (const float *)p;
            out[2 * i] = clean(v[0]);
            out[2 * i + 1] = clean(v[!mono]);
        } else {
            const int16_t *v = (const int16_t *)p;
            out[2 * i] = v[0] / 32768.0f;
            out[2 * i + 1] = v[!mono] / 32768.0f;
        }
    }
    memset(out + 2 * n, 0, (size_t)(frames - n) * 2 * sizeof(float));
    if(n < frames && s->running && n)
        s->ring->underruns++;
    s->read += n;
    s->silent = n ? 0 : s->silent + MIX_FRAMES;
}

static void mix(stream_t *s, float *block) {
    float target = s->running && !s->flushing ? s->volume : 0;
    if(target == 0 && s->gain == 0 && !(s->running && !s->flushing)) {
        if(s->silent < 1U << 30)
            s->silent += MIX_FRAMES;
        return;
    }
    float samples[MIX_FRAMES * MIX_CHANNELS];
    unsigned rate = output_rate();
    if(rate == s->format.rate) {
        take(s, samples, MIX_FRAMES);
    } else {
        if(s->resampler_rate != rate) {
            resampler_destroy(s->resampler);
            s->resampler = resampler_create(s->format.rate, rate);
            s->resampler_rate = s->resampler ? rate : 0;
            if(!s->resampler)
                return;
        }
        unsigned need = resampler_need(s->resampler, MIX_FRAMES);
        take(s, resampler_push(s->resampler, need), need);
        resampler_run(s->resampler, samples, MIX_FRAMES);
    }
    float gain = s->gain, step = (target - gain) / MIX_FRAMES;
    for(unsigned i = 0; i < MIX_FRAMES; i++) {
        gain += step;
        block[2 * i] += samples[2 * i] * gain;
        block[2 * i + 1] += samples[2 * i + 1] * gain;
    }
    s->gain = target;
}

void streams_mix(float *block) {
    memset(block, 0, MIX_FRAMES * MIX_CHANNELS * sizeof(float));
    for(int i = 0; i < STREAMS_MAX; i++)
        if(streams[i])
            mix(streams[i], block);
}

void streams_update(void) {
    unsigned queued = output_queued(), rate = output_rate();
    for(int i = 0; i < STREAMS_MAX; i++) {
        stream_t *s = streams[i];
        if(!s)
            continue;
        if(s->flushing && s->gain == 0) {
            finish_flush(s);
            s->silent = queued;         /* what is still in the device was dropped */
        }
        /* What the device has not played yet, without the silence behind it */
        uint64_t late = queued > s->silent && rate ?
                        (uint64_t)(queued - s->silent) * s->format.rate / rate : 0;
        uint64_t played = s->read > late ? s->read - late : 0;
        if(played > s->played)
            s->played = played;
        if(s->ring->played == s->played && s->ring->read == s->read)
            continue;
        __atomic_store_n(&s->ring->played, s->played, __ATOMIC_RELEASE);
        __atomic_store_n(&s->ring->read, s->read, __ATOMIC_RELEASE);
        tell(s);
    }
}
