/*
 * libsys: handles and the calls every object type has (wait, signal, info)
 */

#include "sys.h"

mx_status_t mx_handle_close(mx_handle_t h) {
    if(h == MX_HANDLE_INVALID)
        return MX_OK;
    return mx_st(mx_syscall1(MX_SYS_H_CLOSE, h));
}

mx_status_t mx_handle_duplicate(mx_handle_t h, mx_rights_t rights, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    return mx_out_handle(mx_syscall2(MX_SYS_H_DUPLICATE, h, rights), out);
}

mx_status_t mx_handle_replace(mx_handle_t h, mx_rights_t rights, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    return mx_out_handle(mx_syscall2(MX_SYS_H_REPLACE, h, rights), out);
}

mx_status_t mx_object_wait_one(mx_handle_t h, mx_signals_t waitfor, mx_duration_t timeout,
                               mx_signals_t *observed) {
    if(observed)
        *observed = MX_SIGNAL_NONE;
    return mx_st(mx_syscall4(MX_SYS_H_WAIT_ONE, h, waitfor, timeout, observed));
}

mx_status_t mx_object_wait_many(mx_wait_item_t *items, uint32_t count, mx_duration_t timeout) {
    if(count == 0 || count > MX_WAIT_MANY_MAX || items == 0)
        return MX_ERR_INVALID_ARGS;
    for(uint32_t i = 0; i < count; i++)
        items[i].pending = MX_SIGNAL_NONE;
    return mx_st(mx_syscall3(MX_SYS_H_WAIT_MANY, items, count, timeout));
}

mx_status_t mx_object_signal(mx_handle_t h, mx_signals_t clear, mx_signals_t set) {
    return mx_st(mx_syscall3(MX_SYS_H_SIGNAL, h, clear, set));
}

mx_status_t mx_object_signal_wait(mx_handle_t h, mx_signals_t clear, mx_signals_t set,
                                  mx_wait_item_t *items, uint32_t count, mx_duration_t timeout) {
    return mx_st(mx_syscall6(MX_SYS_H_SIGNAL_WAIT, h, clear, set, (long) items, count, timeout));
}

mx_status_t mx_object_get_info(mx_handle_t h, mx_object_info_t *out) {
    return mx_query_one(h, MX_INFO_OBJECT, out, sizeof(*out));
}

mx_status_t mx_handle_get_rights(mx_handle_t h, mx_rights_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_RIGHT_NONE;
    mx_object_info_t info;
    mx_status_t st = mx_object_get_info(h, &info);
    if(st == MX_OK)
        *out = info.rights;
    return st;
}

mx_status_t mx_event_create(uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall1(MX_SYS_EVENT_CREATE, options), out);
}

mx_status_t mx_event_subscribe(mx_handle_t event, mx_handle_t h, mx_signals_t signals, mx_signals_t set) {
    return mx_st(mx_syscall4(MX_SYS_EVENT_SUBSCRIBE, event, h, signals, set));
}

mx_status_t mx_event_unsubscribe(mx_handle_t event, mx_handle_t h) {
    return mx_st(mx_syscall2(MX_SYS_EVENT_UNSUBSCRIBE, event, h));
}

mx_status_t mx_handle_from_fd(int fd, mx_rights_t rights, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall2(MX_SYS_H_FROM_FD, fd, rights), out);
}

mx_status_t mx_handle_to_fd(mx_handle_t h, uint32_t options, int *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = -1;
    long r = mx_syscall2(MX_SYS_FD_FROM_H, h, options);
    if(r < 0)
        return (mx_status_t) r;
    *out = (int) r;
    return MX_OK;
}

int mx_status_to_errno(mx_status_t st) {
    return st < 0 ? -st : 0;
}

const char *mx_status_str(mx_status_t st) {
    switch(st) {
        case MX_OK: return "MX_OK";
        case MX_ERR_NOT_PERMITTED: return "MX_ERR_NOT_PERMITTED";
        case MX_ERR_NOT_FOUND: return "MX_ERR_NOT_FOUND";
        case MX_ERR_INTERRUPTED: return "MX_ERR_INTERRUPTED";
        case MX_ERR_IO: return "MX_ERR_IO";
        case MX_ERR_BAD_HANDLE: return "MX_ERR_BAD_HANDLE";
        case MX_ERR_SHOULD_WAIT: return "MX_ERR_SHOULD_WAIT";
        case MX_ERR_NO_MEMORY: return "MX_ERR_NO_MEMORY";
        case MX_ERR_ACCESS_DENIED: return "MX_ERR_ACCESS_DENIED";
        case MX_ERR_BAD_ADDRESS: return "MX_ERR_BAD_ADDRESS";
        case MX_ERR_BUSY: return "MX_ERR_BUSY";
        case MX_ERR_NO_DEVICE: return "MX_ERR_NO_DEVICE";
        case MX_ERR_ALREADY_EXISTS: return "MX_ERR_ALREADY_EXISTS";
        case MX_ERR_INVALID_ARGS: return "MX_ERR_INVALID_ARGS";
        case MX_ERR_NO_RESOURCES: return "MX_ERR_NO_RESOURCES";
        case MX_ERR_OUT_OF_RANGE: return "MX_ERR_OUT_OF_RANGE";
        case MX_ERR_PEER_CLOSED: return "MX_ERR_PEER_CLOSED";
        case MX_ERR_NOT_SUPPORTED: return "MX_ERR_NOT_SUPPORTED";
        case MX_ERR_LOOP: return "MX_ERR_LOOP";
        case MX_ERR_BUFFER_TOO_SMALL: return "MX_ERR_BUFFER_TOO_SMALL";
        case MX_ERR_TIMED_OUT: return "MX_ERR_TIMED_OUT";
        case MX_ERR_CANCELED: return "MX_ERR_CANCELED";
        case MX_ERR_BAD_STATE: return "MX_ERR_BAD_STATE";
    }
    return "MX_ERR_UNKNOWN";
}
