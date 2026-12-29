/* A client's Surface mapped here: window buffers (read only), pictures of the screen */

#include <errno.h>
#include <sys/mman.h>
#include "compositor.h"

static uint64_t next_storage_id;

int buffer_map(mx_handle_t surface, int w, int h, int writable, buffer_t *out) {
    if(!out || w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H)
        return EINVAL;
    mx_surface_info_t info;
    mx_status_t st = mx_surface_get_info(surface, &info);
    if(st != MX_OK)
        return -st;
    if(info.width != (uint32_t) w || info.height != (uint32_t) h ||
       info.format != MX_SURFACE_FORMAT_XRGB8888 || info.stride != (uint32_t) w * 4 ||
       info.size != (uint64_t) w * h * 4)
        return EINVAL;
    mx_handle_t vmo;
    st = mx_surface_get_vmo(surface, MX_RIGHT_READ | MX_RIGHT_MAP | (writable ? MX_RIGHT_WRITE : 0), &vmo);
    if(st != MX_OK)
        return -st;
    void *p;
    st = mx_vmo_map(vmo, NULL, 0, info.size, MX_VM_PERM_READ | (writable ? MX_VM_PERM_WRITE : 0), &p);
    if(st != MX_OK) {
        mx_handle_close(vmo);
        return -st;
    }
    if(++next_storage_id==0) ++next_storage_id;
    *out = (buffer_t){.pixels=p,.w=w,.h=h,.vmo=vmo,.has_vmo=1,.storage_id=next_storage_id};
    return 0;
}

void buffer_unmap(buffer_t *b) {
    if(b->pixels)
        munmap(b->pixels, (size_t) b->w * b->h * 4);
    if(b->has_vmo) mx_handle_close(b->vmo);
    *b = (buffer_t){0};
}
