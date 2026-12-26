#include "audiod.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define CLIENTS_MAX 16
#define LINGER_BLOCKS 48        /* a second of silence, then the device is closed */

static mx_handle_t clients[CLIENTS_MAX];

static mx_status_t set_volume(const audio_request_t *request) {
    if(request->volume < 0 || request->volume > AUDIO_VOLUME_MAX || request->muted > 1)
        return -EINVAL;
    pcm_volume_t volume = { (uint32_t)request->volume, request->muted };
    return output_volume(PCM_SET_VOLUME, &volume);
}

/* 0: drop the client. */
static int serve(mx_handle_t channel) {
    audio_request_t request;
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(channel, &request, sizeof(request), NULL, 0, &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT)
        return 1;
    if(st != MX_OK || bytes != sizeof(request))
        return 0;
    audio_reply_t reply = { .version = AUDIO_PROTOCOL_VERSION, .operation = request.operation };
    mx_handle_t given[3];
    uint32_t give = 0;
    if(request.version != AUDIO_PROTOCOL_VERSION) {
        reply.status = -EINVAL;
    } else if(request.operation == AUDIO_SET_VOLUME) {
        reply.status = set_volume(&request);
    } else if(request.operation == AUDIO_OPEN_STREAM) {
        reply.status = stream_open(&request, &reply, given);
        give = reply.status == MX_OK ? 3 : 0;
    } else if(request.operation != AUDIO_STATUS) {
        reply.status = -EINVAL;
    }
    pcm_volume_t volume;
    reply.volume = -1;
    if(output_volume(PCM_GET_VOLUME, &volume) == MX_OK) {
        reply.volume = (int32_t)volume.volume;
        reply.muted = volume.muted;
    }
    reply.streams = streams_playing();
    reply.device_rate = output_rate();
    st = mx_channel_write(channel, &reply, sizeof(reply), given, give);
    /* The new stream's channel ends with these: the loop closes it */
    if(st != MX_OK)
        for(uint32_t i = 0; i < give; i++)
            mx_handle_close(given[i]);
    return st == MX_OK;
}

static void accept_clients(mx_handle_t service) {
    mx_handle_t channel;
    while(mx_svc_accept(service, 0, &channel) == MX_OK) {
        int i = 0;
        while(i < CLIENTS_MAX && clients[i] != MX_HANDLE_INVALID)
            i++;
        if(i < CLIENTS_MAX)
            clients[i] = channel;
        else
            mx_handle_close(channel);
    }
}

/* One block for the device. When nothing plays any more it still gets silence for
 * a while: the rest is heard, and the next sound starts without a delay. */
static void play_block(void) {
    static unsigned idle;
    float block[MIX_FRAMES * MIX_CHANNELS];
    idle = streams_active() ? 0 : idle + 1;
    if(idle > LINGER_BLOCKS) {
        idle = 0;
        output_stop();
        return;
    }
    streams_mix(block);
    mx_status_t st = output_write(block);
    if(st != MX_OK) {
        fprintf(stderr, "audiod: %s: %s\n", PCM_DEVICE, strerror(-st));
        output_stop();
        streams_fail();
        return;
    }
    streams_update();
}

enum { COOKIE_SERVICE, COOKIE_OUTPUT, COOKIE_CLIENT, COOKIE_STREAM = COOKIE_CLIENT + CLIENTS_MAX };

int main(void) {
    for(int i = 0; i < CLIENTS_MAX; i++)
        clients[i] = MX_HANDLE_INVALID;
    mx_handle_t root, service;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_register(root, AUDIO_SERVICE_NAME, &service);
    if(st != MX_OK) {
        fprintf(stderr, "audiod: cannot register service: %s\n", strerror(-st));
        return 1;
    }
    printf("audiod: registered audio service\n");
    for(;;) {
        const mx_signals_t input = MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED;
        mx_waitset_t set;
        mx_wait_result_t results[COOKIE_STREAM + STREAMS_MAX];
        uint32_t count = 0;
        mx_waitset_init(&set);
        /* The device first: results come in this order */
        if(output_rate())
            mx_waitset_add(&set, output_handle(), MX_SIGNAL_WRITABLE | MX_SIGNAL_ERROR, COOKIE_OUTPUT);
        mx_waitset_add(&set, service, input, COOKIE_SERVICE);
        for(int i = 0; i < CLIENTS_MAX; i++)
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&set, clients[i], input, COOKIE_CLIENT + i);
        for(int i = 0; i < STREAMS_MAX; i++)
            if(streams[i])
                mx_waitset_add(&set, stream_channel(i), input, COOKIE_STREAM + i);
        st = mx_waitset_wait(&set, MX_TIME_INFINITE, results, COOKIE_STREAM + STREAMS_MAX, &count);
        if(st == MX_ERR_INTERRUPTED)
            continue;
        if(st != MX_OK) {
            fprintf(stderr, "audiod: wait: %s\n", strerror(-st));
            return 1;
        }
        for(uint32_t r = 0; r < count; r++) {
            uint64_t cookie = results[r].cookie;
            mx_signals_t pending = results[r].pending;
            if(cookie == COOKIE_OUTPUT) {
                play_block();
            } else if(cookie == COOKIE_SERVICE) {
                if(!(pending & MX_SIGNAL_READABLE))
                    return 1;           /* init is gone */
                accept_clients(service);
            } else if(cookie < COOKIE_STREAM) {
                int i = (int)(cookie - COOKIE_CLIENT);
                if(!(pending & MX_SIGNAL_READABLE) || !serve(clients[i])) {
                    mx_handle_close(clients[i]);
                    clients[i] = MX_HANDLE_INVALID;
                }
            } else {
                int i = (int)(cookie - COOKIE_STREAM);
                /* play_block may have closed it */
                if(streams[i] && (!(pending & MX_SIGNAL_READABLE) || !stream_serve(i)))
                    stream_close(i);
            }
        }
    }
}
