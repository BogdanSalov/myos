#include <audio_stream.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

struct audio_stream {
    mx_handle_t channel, event;
    audio_ring_t *ring;
    uint8_t *data;
    size_t mapped;
    uint32_t frames, frame_bytes;
    uint64_t written;
};

mx_status_t audio_stream_open(const audio_format_t *format, const char *name, audio_stream_t **out) {
    mx_handle_t service;
    mx_status_t st = audio_connect(&service);
    if(st != MX_OK)
        return st;
    audio_request_t request = {
        .version = AUDIO_PROTOCOL_VERSION, .operation = AUDIO_OPEN_STREAM, .format = *format,
    };
    strncpy(request.name, name, sizeof(request.name) - 1);
    audio_reply_t reply;
    mx_handle_t h[3] = { MX_HANDLE_INVALID, MX_HANDLE_INVALID, MX_HANDLE_INVALID };
    mx_channel_call_args_t args = { &request, NULL, sizeof(request), 0, &reply, h, sizeof(reply), 3 };
    uint32_t bytes = 0, handles = 0;
    st = mx_channel_call(service, &args, MX_SEC(2), &bytes, &handles);
    mx_handle_close(service);
    if(st != MX_OK)
        return st;
    audio_stream_t *s = NULL;
    if(bytes != sizeof(reply) || reply.version != AUDIO_PROTOCOL_VERSION ||
       (reply.status == MX_OK && handles != 3))
        st = -EIO;
    else if(reply.status != MX_OK)
        st = reply.status;
    else if(!(s = calloc(1, sizeof(*s))))
        st = -ENOMEM;
    void *memory = NULL;
    if(st == MX_OK) {
        s->frame_bytes = format->channels * (format->sample == AUDIO_SAMPLE_F32 ? 4 : 2);
        s->frames = reply.frames;
        s->mapped = AUDIO_RING_DATA + (size_t)s->frames * s->frame_bytes;
        st = mx_vmo_map(h[1], NULL, 0, s->mapped, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &memory);
    }
    if(st != MX_OK) {
        for(uint32_t i = 0; i < handles && i < 3; i++)
            mx_handle_close(h[i]);
        free(s);
        return st;
    }
    mx_handle_close(h[1]);      /* the mapping keeps the memory */
    s->channel = h[0];
    s->event = h[2];
    s->ring = memory;
    s->data = (uint8_t *)memory + AUDIO_RING_DATA;
    *out = s;
    return MX_OK;
}

void audio_stream_close(audio_stream_t *s) {
    if(!s)
        return;
    mx_handle_close(s->channel);
    mx_handle_close(s->event);
    munmap(s->ring, s->mapped);
    free(s);
}

static mx_status_t call(audio_stream_t *s, uint32_t operation, uint32_t value) {
    audio_stream_msg_t request = { .operation = operation, .value = value }, reply;
    mx_channel_call_args_t args = { &request, NULL, sizeof(request), 0,
                                    &reply, NULL, sizeof(reply), 0 };
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_call(s->channel, &args, MX_SEC(2), &bytes, &handles);
    if(st != MX_OK)
        return st;
    return bytes == sizeof(reply) && reply.operation == operation ? reply.status : -EIO;
}

mx_status_t audio_stream_start(audio_stream_t *s) {
    return call(s, AUDIO_STREAM_START, 0);
}

mx_status_t audio_stream_pause(audio_stream_t *s) {
    return call(s, AUDIO_STREAM_PAUSE, 0);
}

mx_status_t audio_stream_flush(audio_stream_t *s) {
    return call(s, AUDIO_STREAM_FLUSH, 0);
}

mx_status_t audio_stream_set_volume(audio_stream_t *s, unsigned volume) {
    return call(s, AUDIO_STREAM_VOLUME, volume);
}

uint32_t audio_stream_room(const audio_stream_t *s) {
    uint64_t used = s->written - __atomic_load_n(&s->ring->read, __ATOMIC_ACQUIRE);
    return used < s->frames ? s->frames - (uint32_t)used : 0;
}

uint32_t audio_stream_write(audio_stream_t *s, const void *samples, uint32_t frames) {
    uint32_t room = audio_stream_room(s);
    if(frames > room)
        frames = room;
    uint32_t at = (uint32_t)(s->written % s->frames);
    uint32_t first = s->frames - at < frames ? s->frames - at : frames;
    memcpy(s->data + (size_t)at * s->frame_bytes, samples, (size_t)first * s->frame_bytes);
    memcpy(s->data, (const uint8_t *)samples + (size_t)first * s->frame_bytes,
           (size_t)(frames - first) * s->frame_bytes);
    s->written += frames;
    __atomic_store_n(&s->ring->written, s->written, __ATOMIC_RELEASE);
    return frames;
}

uint64_t audio_stream_written(const audio_stream_t *s) {
    return s->written;
}

uint64_t audio_stream_played(const audio_stream_t *s) {
    return __atomic_load_n(&s->ring->played, __ATOMIC_ACQUIRE);
}

mx_handle_t audio_stream_event(const audio_stream_t *s) {
    return s->event;
}

mx_handle_t audio_stream_channel(const audio_stream_t *s) {
    return s->channel;
}

void audio_stream_arm(audio_stream_t *s) {
    mx_object_signal(s->event, AUDIO_SIGNAL_ROOM, 0);
    __atomic_store_n(&s->ring->waiting, 1, __ATOMIC_SEQ_CST);
}

mx_status_t audio_stream_wait(audio_stream_t *s, mx_duration_t timeout) {
    mx_wait_item_t items[2] = {
        { s->event, AUDIO_SIGNAL_ROOM, 0, 0 },
        { s->channel, MX_SIGNAL_PEER_CLOSED, 0, 0 },
    };
    uint64_t played = audio_stream_played(s);
    uint32_t room = audio_stream_room(s);
    audio_stream_arm(s);
    if(played != audio_stream_played(s) || room != audio_stream_room(s))
        return MX_OK;
    mx_status_t st = mx_object_wait_many(items, 2, timeout);
    return st == MX_OK && (items[1].pending & MX_SIGNAL_PEER_CLOSED) ? MX_ERR_PEER_CLOSED : st;
}

mx_status_t audio_stream_write_all(audio_stream_t *s, const void *samples, uint32_t frames) {
    const uint8_t *p = samples;
    while(frames) {
        uint32_t n = audio_stream_write(s, p, frames);
        p += (size_t)n * s->frame_bytes;
        frames -= n;
        if(!frames)
            break;
        mx_status_t st = audio_stream_wait(s, MX_SEC(5));
        if(st != MX_OK && st != MX_ERR_INTERRUPTED)
            return st;
    }
    return MX_OK;
}

mx_status_t audio_stream_drain(audio_stream_t *s) {
    while(audio_stream_played(s) < s->written) {
        mx_status_t st = audio_stream_wait(s, MX_SEC(5));
        if(st != MX_OK && st != MX_ERR_INTERRUPTED)
            return st;
    }
    return MX_OK;
}
