#include <audio_service.h>
#include <string.h>
#include <errno.h>

mx_status_t audio_connect(mx_handle_t *channel) {
    mx_handle_t registry;
    mx_status_t st = mx_svc_root(&registry);
    if(st != MX_OK)
        return st;
    return mx_svc_connect(registry, AUDIO_SERVICE_NAME, channel);
}

static mx_status_t call(mx_handle_t channel, const audio_request_t *request, audio_reply_t *reply) {
    mx_channel_call_args_t args = { request, NULL, sizeof(*request), 0,
                                    reply, NULL, sizeof(*reply), 0 };
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_call(channel, &args, MX_SEC(1), &bytes, &handles);
    if(st != MX_OK)
        return st;
    if(bytes != sizeof(*reply) || handles != 0 ||
       reply->version != AUDIO_PROTOCOL_VERSION || reply->operation != request->operation)
        return -EIO;
    return reply->status;
}

mx_status_t audio_call(mx_handle_t channel, uint32_t operation, const char *path,
                       audio_reply_t *reply) {
    audio_request_t request = { .version = AUDIO_PROTOCOL_VERSION, .operation = operation };
    if(path) {
        size_t n = strlen(path);
        if(n >= sizeof(request.path))
            return -ENAMETOOLONG;
        memcpy(request.path, path, n + 1);
    }
    return call(channel, &request, reply);
}

mx_status_t audio_set_volume(mx_handle_t channel, int volume, int muted, audio_reply_t *reply) {
    audio_request_t request = {
        .version = AUDIO_PROTOCOL_VERSION, .operation = AUDIO_SET_VOLUME,
        .volume = volume, .muted = muted != 0,
    };
    return call(channel, &request, reply);
}
