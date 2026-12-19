/*
 * libsys: network control channels (kernel/include/shared/net/netctl.h has the messages)
 */

#include "sys.h"

mx_status_t mx_net_connect(uint32_t kind, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    int32_t h = MX_HANDLE_INVALID;
    mx_status_t st = mx_st(mx_syscall3(MX_SYS_NET_CONNECT, kind, options, &h));
    *out = st == MX_OK ? h : MX_HANDLE_INVALID;
    return st;
}
