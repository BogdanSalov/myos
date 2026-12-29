#include <power.h>
#include <stddef.h>

mx_status_t power_get_status(power_status_t *out) {
    if(!out)
        return MX_ERR_INVALID_ARGS;
    mx_handle_t root, ch = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_connect(root, POWER_SERVICE, &ch);
    if(st != MX_OK)
        return st;
    uint32_t req = POWER_PROTOCOL, bytes = 0, handles = 0;
    power_status_t reply = {0};
    mx_channel_call_args_t args = {
        &req, NULL, sizeof(req), 0, &reply, NULL, sizeof(reply), 0
    };
    st = mx_channel_call(ch,&args,MX_MSEC(250),&bytes,&handles);
    mx_handle_close(ch);
    if(st != MX_OK)
        return st;
    if(bytes != sizeof(reply) || handles || reply.version != POWER_PROTOCOL)
        return MX_ERR_INVALID_ARGS;
    *out = reply;
    return reply.status;
}
