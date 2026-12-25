/*
 * libsys: surfaces (pixel buffers described over a VMO)
 */

#include "sys.h"

mx_status_t mx_surface_create(mx_handle_t vmo, uint32_t width, uint32_t height, uint32_t stride,
                              uint32_t format, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall5(MX_SYS_SURFACE_CREATE, vmo, width, height, stride, format), out);
}

mx_status_t mx_surface_get_vmo(mx_handle_t surface, mx_rights_t rights, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall2(MX_SYS_SURFACE_GET_VMO, surface, rights), out);
}

mx_status_t mx_surface_get_info(mx_handle_t surface, mx_surface_info_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_st(mx_syscall2(MX_SYS_SURFACE_INFO, surface, out));
}
