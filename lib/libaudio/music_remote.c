#include <music_remote.h>
#include <errno.h>
#include <string.h>

mx_status_t music_remote(uint32_t operation, const char *path) {
    music_msg_t request = { .operation = operation }, reply;
    if(path) {
        if(strlen(path) >= sizeof(request.path))
            return -ENAMETOOLONG;
        strcpy(request.path, path);
    }
    mx_handle_t registry, channel;
    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_connect(registry, MUSIC_SERVICE_NAME, &channel);
    if(st != MX_OK)
        return st;
    mx_channel_call_args_t args = { &request, NULL, sizeof(request), 0, &reply, NULL, sizeof(reply), 0 };
    uint32_t bytes = 0, handles = 0;
    st = mx_channel_call(channel, &args, MX_MSEC(500), &bytes, &handles);
    mx_handle_close(channel);
    return st != MX_OK ? st : bytes == sizeof(reply) ? reply.status : MX_ERR_INVALID_ARGS;
}
