/* Client side of clipd (clipboard.h) */
#include <clipboard.h>
#include <stdlib.h>

#define CALL_TIMEOUT MX_SEC(2)

/* One request on a connection of its own. give moves with it (closed here if
 * it could not be sent); got receives the handle of the reply, if any. */
static mx_status_t call(mx_handle_t registry, clipboard_msg_t *msg, mx_handle_t give, mx_handle_t *got) {
    mx_handle_t channel = MX_HANDLE_INVALID, h = MX_HANDLE_INVALID;
    clipboard_msg_t reply = {0};
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = MX_OK;
    if(registry == MX_HANDLE_INVALID)
        st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_connect(registry, CLIPBOARD_SERVICE_NAME, &channel);
    if(st == MX_OK) {
        mx_channel_call_args_t args = {
            msg, &give, sizeof(*msg), give != MX_HANDLE_INVALID, &reply, &h, sizeof(reply), 1
        };
        st = mx_channel_call(channel, &args, CALL_TIMEOUT, &bytes, &handles);
    }
    if(st != MX_OK) {
        /* Harmless when it was sent: handle values are not reused soon. */
        mx_handle_close(give);
        mx_handle_close(channel);
        return st;
    }
    mx_handle_close(channel);
    if(bytes != sizeof(reply) || reply.op != msg->op)
        st = MX_ERR_INVALID_ARGS;
    else
        st = reply.status;
    if(handles && (st != MX_OK || !got)) {
        mx_handle_close(h);
        h = MX_HANDLE_INVALID;
    }
    *msg = reply;
    if(got)
        *got = handles ? h : MX_HANDLE_INVALID;
    return st;
}

mx_status_t clipboard_set(mx_handle_t registry, uint32_t format, const void *data, size_t size) {
    mx_handle_t vmo = MX_HANDLE_INVALID;
    if(size > CLIPBOARD_MAX_SIZE)
        return MX_ERR_INVALID_ARGS;
    if(size) {
        uint64_t done = 0;
        mx_status_t st = mx_vmo_create(size, 0, &vmo);
        if(st != MX_OK)
            return st;
        st = mx_vmo_write(vmo, data, 0, size, &done);
        if(st == MX_OK && done != size)
            st = MX_ERR_NO_MEMORY;
        if(st != MX_OK) {
            mx_handle_close(vmo);
            return st;
        }
    }
    clipboard_msg_t msg = { CLIPBOARD_OP_SET, 0, format, (uint32_t) size };
    return call(registry, &msg, vmo, NULL);
}

mx_status_t clipboard_get(mx_handle_t registry, uint32_t format, char **data, size_t *size) {
    mx_handle_t vmo = MX_HANDLE_INVALID;
    clipboard_msg_t msg = { CLIPBOARD_OP_GET, 0, format, 0 };
    *data = NULL;
    *size = 0;
    mx_status_t st = call(registry, &msg, MX_HANDLE_INVALID, &vmo);
    if(st != MX_OK)
        return st;
    uint64_t done = 0;
    char *copy = msg.size <= CLIPBOARD_MAX_SIZE ? malloc((size_t) msg.size + 1) : NULL;
    st = copy ? mx_vmo_read(vmo, copy, 0, msg.size, &done) : MX_ERR_NO_MEMORY;
    mx_handle_close(vmo);
    if(st == MX_OK && done != msg.size)
        st = MX_ERR_INVALID_ARGS;
    if(st != MX_OK) {
        free(copy);
        return st;
    }
    copy[msg.size] = 0;
    *data = copy;
    *size = msg.size;
    return MX_OK;
}

mx_status_t clipboard_info(mx_handle_t registry, uint32_t format, size_t *size) {
    clipboard_msg_t msg = { CLIPBOARD_OP_INFO, 0, format, 0 };
    mx_status_t st = call(registry, &msg, MX_HANDLE_INVALID, NULL);
    *size = st == MX_OK ? msg.size : 0;
    return st;
}
