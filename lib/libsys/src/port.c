/*
 * libsys: ports and counters
 */

#include "sys.h"

mx_status_t mx_port_create(uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall1(MX_SYS_PORT_CREATE, options), out);
}

mx_status_t mx_port_bind(mx_handle_t port, mx_handle_t h, uint64_t key, mx_signals_t signals, uint32_t options) {
    return mx_st(mx_syscall5(MX_SYS_PORT_BIND, port, h, key, signals, options));
}

mx_status_t mx_port_unbind(mx_handle_t port, mx_handle_t h) {
    return mx_st(mx_syscall2(MX_SYS_PORT_UNBIND, port, h));
}

mx_status_t mx_port_queue(mx_handle_t port, const mx_port_packet_t *packet) {
    return mx_st(mx_syscall2(MX_SYS_PORT_QUEUE, port, packet));
}

mx_status_t mx_port_wait(mx_handle_t port, mx_duration_t timeout, mx_port_packet_t *out, uint32_t max,
                         uint32_t *count) {
    if(count)
        *count = 0;
    long r = mx_syscall4(MX_SYS_PORT_WAIT, port, out, max, timeout);
    if(r < 0)
        return (mx_status_t) r;
    if(count)
        *count = (uint32_t) r;
    return MX_OK;
}

mx_status_t mx_counter_create(uint64_t value, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall2(MX_SYS_COUNTER_CREATE, value, options), out);
}

mx_status_t mx_counter_add(mx_handle_t h, uint64_t n) {
    return mx_st(mx_syscall2(MX_SYS_COUNTER_ADD, h, n));
}

mx_status_t mx_counter_take(mx_handle_t h, uint32_t options, uint64_t *value) {
    uint64_t v = 0;
    mx_status_t st = mx_st(mx_syscall3(MX_SYS_COUNTER_TAKE, h, options, &v));
    if(value)
        *value = v;
    return st;
}
