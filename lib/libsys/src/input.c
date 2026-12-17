/*
 * libsys: input devices (kernel/include/shared/input.h has the messages)
 */

#include "sys.h"

mx_status_t mx_input_connect(uint32_t device, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    int32_t h = MX_HANDLE_INVALID;
    mx_status_t st = mx_st(mx_syscall3(MX_SYS_INPUT_CONNECT, device, options, &h));
    *out = st == MX_OK ? h : MX_HANDLE_INVALID;
    return st;
}
