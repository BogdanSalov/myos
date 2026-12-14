/*
 * libsys: channels
 */

#include "sys.h"

mx_status_t mx_channel_create(uint32_t options, mx_handle_t *out0, mx_handle_t *out1) {
    if(out0)
        *out0 = MX_HANDLE_INVALID;
    if(out1)
        *out1 = MX_HANDLE_INVALID;
    if(out0 == 0 || out1 == 0)
        return MX_ERR_INVALID_ARGS;
    if(out0 == out1)
        return MX_ERR_INVALID_ARGS;
    int32_t ends[2] = { MX_HANDLE_INVALID, MX_HANDLE_INVALID };
    long r = mx_syscall2(MX_SYS_CHANNEL_CREATE, options, ends);
    if(r < 0)
        return (mx_status_t) r;
    *out0 = ends[0];
    *out1 = ends[1];
    return MX_OK;
}

mx_status_t mx_channel_write(mx_handle_t h, const void *bytes, uint32_t num_bytes,
                             const mx_handle_t *handles, uint32_t num_handles) {
    return mx_st(mx_syscall5(MX_SYS_CHANNEL_WRITE, h, bytes, num_bytes, handles, num_handles));
}

mx_status_t mx_channel_read(mx_handle_t h, void *bytes, uint32_t num_bytes,
                            mx_handle_t *handles, uint32_t num_handles,
                            uint32_t *actual_bytes, uint32_t *actual_handles) {
    mx_sys_channel_read_args_t a = { bytes, handles, num_bytes, num_handles, 0, 0 };
    long r = mx_syscall2(MX_SYS_CHANNEL_READ, h, &a);
    // The sizes come with MX_ERR_BUFFER_TOO_SMALL too
    if(actual_bytes)
        *actual_bytes = a.actual_bytes;
    if(actual_handles)
        *actual_handles = a.actual_handles;
    return mx_st(r);
}

mx_status_t mx_channel_read_wait(mx_handle_t h, void *bytes, uint32_t num_bytes,
                                 mx_handle_t *handles, uint32_t num_handles, mx_duration_t timeout,
                                 uint32_t *actual_bytes, uint32_t *actual_handles) {
    mx_status_t st = mx_object_wait_one(h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, timeout, 0);
    if(st != MX_OK) {
        if(actual_bytes)
            *actual_bytes = 0;
        if(actual_handles)
            *actual_handles = 0;
        return st;
    }
    // Readable, or the peer is gone: then read says MX_ERR_PEER_CLOSED once
    // nothing is left
    return mx_channel_read(h, bytes, num_bytes, handles, num_handles, actual_bytes, actual_handles);
}

mx_status_t mx_channel_call(mx_handle_t h, const mx_channel_call_args_t *args, mx_duration_t timeout,
                            uint32_t *actual_bytes, uint32_t *actual_handles) {
    if(actual_bytes)
        *actual_bytes = 0;
    if(actual_handles)
        *actual_handles = 0;
    if(args == 0)
        return MX_ERR_INVALID_ARGS;
    mx_status_t st = mx_channel_write(h, args->wr_bytes, args->wr_num_bytes, args->wr_handles,
                                      args->wr_num_handles);
    if(st != MX_OK) {
        if(actual_bytes)
            *actual_bytes = 0;
        if(actual_handles)
            *actual_handles = 0;
        return st;
    }
    return mx_channel_read_wait(h, args->rd_bytes, args->rd_num_bytes, args->rd_handles,
                                args->rd_num_handles, timeout, actual_bytes, actual_handles);
}
