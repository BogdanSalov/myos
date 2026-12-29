#ifndef COMPOSITOR_RENDER_IMAGE_H
#define COMPOSITOR_RENDER_IMAGE_H
#include <stdint.h>
#include <stddef.h>
#include <libsys.h>

/* Frame-local image index; zero means no image. Identity and revision are
 * separate from storage, so devices can import or upload and cache images.
 * The host mapping and VMO are import mechanisms, not scene attributes.
 * Both are borrowed until the frame's completion fence is retired. */
typedef uint32_t render_image_id;
enum { RENDER_XRGB8888=1, RENDER_ARGB8888=2 };
typedef struct {
    render_image_id id;
    uint32_t identity,slot,revision;
    uint64_t storage_id; // changes on replacement, 0 means no persistent identity
    uint32_t width,height,pitch,format;
    const void *host_data;
    mx_handle_t vmo;
} render_image_t;
#endif
