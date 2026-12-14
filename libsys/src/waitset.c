/*
 * libsys: wait sets, an event loop's list of handles over mx_object_wait_many
 */

#include "sys.h"

void mx_waitset_init(mx_waitset_t *ws) {
    if(ws)
        ws->count = 0;
}

static int find(const mx_waitset_t *ws, mx_handle_t h) {
    for(uint32_t i = 0; i < ws->count; i++)
        if(ws->items[i].handle == h)
            return (int) i;
    return -1;
}

mx_status_t mx_waitset_add(mx_waitset_t *ws, mx_handle_t h, mx_signals_t waitfor, uint64_t cookie) {
    if(ws == 0 || ws->count > MX_WAIT_MANY_MAX)
        return MX_ERR_INVALID_ARGS;
    if(h == MX_HANDLE_INVALID)
        return MX_ERR_BAD_HANDLE;
    if(find(ws, h) >= 0)
        return MX_ERR_ALREADY_EXISTS;
    if(ws->count >= MX_WAIT_MANY_MAX)
        return MX_ERR_NO_RESOURCES;
    mx_wait_item_t *it = &ws->items[ws->count];
    it->handle = h;
    it->waitfor = waitfor;
    it->pending = 0;
    it->reserved = 0;
    ws->cookies[ws->count++] = cookie;
    return MX_OK;
}

mx_status_t mx_waitset_modify(mx_waitset_t *ws, mx_handle_t h, mx_signals_t waitfor) {
    if(ws == 0 || ws->count > MX_WAIT_MANY_MAX)
        return MX_ERR_INVALID_ARGS;
    int i = find(ws, h);
    if(i < 0)
        return MX_ERR_NOT_FOUND;
    ws->items[i].waitfor = waitfor;
    return MX_OK;
}

mx_status_t mx_waitset_remove(mx_waitset_t *ws, mx_handle_t h) {
    if(ws == 0 || ws->count > MX_WAIT_MANY_MAX)
        return MX_ERR_INVALID_ARGS;
    int i = find(ws, h);
    if(i < 0)
        return MX_ERR_NOT_FOUND;
    // Keep the order the entries were added in
    for(uint32_t j = (uint32_t) i; j + 1 < ws->count; j++) {
        ws->items[j] = ws->items[j + 1];
        ws->cookies[j] = ws->cookies[j + 1];
    }
    ws->count--;
    return MX_OK;
}

mx_status_t mx_waitset_wait(mx_waitset_t *ws, mx_duration_t timeout, mx_wait_result_t *out,
                            uint32_t max, uint32_t *count) {
    if(count == 0)
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    if(ws == 0 || ws->count > MX_WAIT_MANY_MAX || (max && out == 0))
        return MX_ERR_INVALID_ARGS;
    if(ws->count == 0) {
        // Nothing to wait for: only the timeout
        if(timeout < 0)
            return MX_ERR_INVALID_ARGS;
        mx_status_t st = mx_nanosleep(timeout);
        return st == MX_OK ? MX_ERR_TIMED_OUT : st;
    }
    for(uint32_t i = 0; i < ws->count; i++)
        ws->items[i].pending = 0;
    mx_status_t st = mx_object_wait_many(ws->items, ws->count, timeout);
    // MX_ERR_CANCELED: the closed handle's entry has MX_SIGNAL_HANDLE_CLOSED
    if(st != MX_OK && st != MX_ERR_CANCELED)
        return st;
    uint32_t n = 0;
    for(uint32_t i = 0; i < ws->count && n < max; i++) {
        mx_wait_item_t *it = &ws->items[i];
        if(it->pending & (it->waitfor | MX_SIGNAL_HANDLE_CLOSED)) {
            out[n].handle = it->handle;
            out[n].pending = it->pending;
            out[n].cookie = ws->cookies[i];
            n++;
        }
    }
    *count = n;
    return st;
}
