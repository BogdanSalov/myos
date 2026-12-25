/* Client-side API for fontd. */
#include <font.h>
#include <string.h>
#include <stddef.h>

#define CALL_TIMEOUT    MX_SEC(5)   /* a fontd that hangs must not hang its clients */

/* After a timeout the channel is of no use any more: disconnect */
static mx_status_t font_call(font_client_t *client, const font_request_t *request,
                             font_reply_t *reply, mx_handle_t *received,
                             uint32_t *actual_bytes, uint32_t *actual_handles) {
    if(client == 0 || client->channel == MX_HANDLE_INVALID ||
       request == 0 || reply == 0)
        return MX_ERR_INVALID_ARGS;

    mx_handle_t handle = MX_HANDLE_INVALID;
    mx_channel_call_args_t args = {
        request, 0, sizeof(*request), 0,
        reply, &handle, sizeof(*reply), 1
    };
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_call(client->channel, &args, CALL_TIMEOUT,
                                     &bytes, &handles);
    if(st != MX_OK) {
        if(handle != MX_HANDLE_INVALID)
            mx_handle_close(handle);
        return st;
    }
    if(bytes < offsetof(font_reply_t, data) ||
       reply->version != FONT_PROTOCOL_VERSION || reply->op != request->op) {
        if(handle != MX_HANDLE_INVALID)
            mx_handle_close(handle);
        return MX_ERR_INVALID_ARGS;
    }
    if(actual_bytes)
        *actual_bytes = bytes;
    if(actual_handles)
        *actual_handles = handles;
    if(received)
        *received = handle;
    else if(handle != MX_HANDLE_INVALID)
        mx_handle_close(handle);
    return reply->status;
}

mx_status_t font_connect(mx_handle_t registry, font_client_t *client) {
    if(client == 0)
        return MX_ERR_INVALID_ARGS;
    client->channel = MX_HANDLE_INVALID;
    return mx_svc_connect(registry, FONT_SERVICE_NAME, &client->channel);
}

void font_disconnect(font_client_t *client) {
    if(client == 0)
        return;
    if(client->channel != MX_HANDLE_INVALID)
        mx_handle_close(client->channel);
    client->channel = MX_HANDLE_INVALID;
}

mx_status_t font_list(font_client_t *client, uint32_t start,
                      font_info_t *out, uint32_t capacity,
                      uint32_t *count, uint32_t *total, uint32_t *next) {
    font_request_t request;
    font_reply_t reply;
    uint32_t bytes = 0, handles = 0;
    mx_handle_t unexpected = MX_HANDLE_INVALID;
    memset(&request, 0, sizeof(request));
    request.version = FONT_PROTOCOL_VERSION;
    request.op = FONT_OP_LIST;
    request.start = start;

    mx_status_t st = font_call(client, &request, &reply, &unexpected, &bytes, &handles);
    if(unexpected != MX_HANDLE_INVALID)
        mx_handle_close(unexpected);
    if(st != MX_OK)
        return st;
    if(handles != 0 || reply.count > FONT_PAGE_SIZE ||
       bytes < offsetof(font_reply_t, data) + reply.count * sizeof(font_info_t))
        return MX_ERR_INVALID_ARGS;
    if(count)
        *count = reply.count;
    if(total)
        *total = reply.total;
    if(next)
        *next = reply.next;
    if(reply.count > capacity)
        return MX_ERR_BUFFER_TOO_SMALL;
    if(reply.count && out == 0)
        return MX_ERR_INVALID_ARGS;
    if(reply.count)
        memcpy(out, reply.data.fonts, reply.count * sizeof(font_info_t));
    return MX_OK;
}

mx_status_t font_open(font_client_t *client, uint64_t id,
                      mx_handle_t *out_vmo, font_info_t *out_info) {
    font_request_t request;
    font_reply_t reply;
    uint32_t bytes = 0, handles = 0;
    mx_handle_t vmo = MX_HANDLE_INVALID;
    if(out_vmo == 0 || id == 0)
        return MX_ERR_INVALID_ARGS;
    *out_vmo = MX_HANDLE_INVALID;
    memset(&request, 0, sizeof(request));
    request.version = FONT_PROTOCOL_VERSION;
    request.op = FONT_OP_OPEN;
    request.id = id;

    mx_status_t st = font_call(client, &request, &reply, &vmo, &bytes, &handles);
    if(st != MX_OK) {
        if(vmo != MX_HANDLE_INVALID)
            mx_handle_close(vmo);
        return st;
    }
    if(handles != 1 ||
       bytes < offsetof(font_reply_t, data) + sizeof(font_info_t) ||
       vmo == MX_HANDLE_INVALID || reply.data.opened.id != id) {
        if(vmo != MX_HANDLE_INVALID)
            mx_handle_close(vmo);
        return MX_ERR_INVALID_ARGS;
    }
    if(out_info)
        *out_info = reply.data.opened;
    *out_vmo = vmo;
    return MX_OK;
}

mx_status_t font_refresh(font_client_t *client) {
    font_request_t request;
    font_reply_t reply;
    uint32_t handles = 0;
    mx_handle_t unexpected = MX_HANDLE_INVALID;
    memset(&request, 0, sizeof(request));
    request.version = FONT_PROTOCOL_VERSION;
    request.op = FONT_OP_REFRESH;
    mx_status_t st = font_call(client, &request, &reply, &unexpected, 0, &handles);
    if(unexpected != MX_HANDLE_INVALID)
        mx_handle_close(unexpected);
    if(st != MX_OK)
        return st;
    return handles == 0 ? MX_OK : MX_ERR_INVALID_ARGS;
}
