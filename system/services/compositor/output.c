/* Display backend selection and primary output lifecycle. */
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <gui_pixels.h>
#include "output.h"

output_t screen;
static const display_backend_t *backend = &display_framebuffer_backend;
static int opened;

int output_validate_mode(const fb_info_t *fb) {
    if(!fb || fb->bytes_per_pixel < 2 || fb->bytes_per_pixel > 4)
        return 0;
    unsigned bits = 8 * fb->bytes_per_pixel;
    return fb->width && fb->height && fb->width <= GUI_MAX_W && fb->height <= GUI_MAX_H &&
           (uint64_t)fb->width * fb->bytes_per_pixel <= fb->pitch &&
           (uint64_t)fb->pitch * fb->height <= fb->size && fb->size <= SIZE_MAX &&
           fb->red_size && fb->red_size <= 8 && fb->green_size && fb->green_size <= 8 &&
           fb->blue_size && fb->blue_size <= 8 && fb->red_pos + fb->red_size <= bits &&
           fb->green_pos + fb->green_size <= bits && fb->blue_pos + fb->blue_size <= bits;
}

int output_select(const display_backend_t *candidate) {
    if(opened) { errno = EBUSY; return -1; }
    if(!candidate || !candidate->open || !candidate->close || (!candidate->present && !candidate->present_native) ||
       (candidate->present_native && !candidate->drain_native)) {
        errno = EINVAL;
        return -1;
    }
    backend = candidate;
    return 0;
}

int output_open(int fd) {
    if(opened) { errno = EBUSY; return -1; }
    screen = (output_t){0};
    if(backend->open(&screen, fd) < 0) {
        screen = (output_t){0};
        return -1;
    }
    int dimensions=screen.fb.width && screen.fb.height &&
                   screen.fb.width<=GUI_MAX_W && screen.fb.height<=GUI_MAX_H;
    if(!dimensions || (backend->present && !output_validate_mode(&screen.fb))) {
        backend->close(&screen);
        screen = (output_t){0};
        errno = EINVAL;
        return -1;
    }
    screen.fast32 = backend->present && gui_fb_is_xrgb(&screen.fb);
    frame_clock_init(&screen.clock);
    opened = 1;
    return 0;
}

static int native_pending;
void output_drain_native(void) {
    if(opened && native_pending) {
        backend->drain_native(&screen);
        native_pending=0;
    }
}
void output_close(void) {
    if(!opened) return;
    output_drain_native();
    backend->close(&screen);
    screen = (output_t){0};
    opened = 0;
}

void output_begin(void) {
    if(opened && backend->begin) backend->begin(&screen);
}
void output_end(void) {
    if(opened && backend->end) backend->end(&screen);
}

int output_present(const uint8_t *source, gui_rect_t r, int full_pitch) {
    if(!backend->present) return -ENOTSUP;
    /* Also supports in-memory fixtures which supply their own mappings. */
    if(!source || r.x < 0 || r.y < 0 || r.w <= 0 || r.h <= 0 ||
       r.x > SCREEN_W || r.y > SCREEN_H ||
       r.w > SCREEN_W - r.x || r.h > SCREEN_H - r.y ||
       (full_pitch && (r.x != 0 || r.w != SCREEN_W)))
        return -EINVAL;
    backend->present(&screen, source, r, full_pitch);
    return 0;
}
unsigned output_capabilities(void) {
    return (backend->present?OUTPUT_CPU_COPY:0) |
           (backend->present_native?OUTPUT_NATIVE_IMAGE:0) |
           (backend->direct_target?OUTPUT_CPU_DIRECT:0);
}
int output_present_native(const output_native_image_t *image) {
    if(!opened || !backend->present_native) return -ENOTSUP;
    if(!image || !image->image || !image->device || !image->format ||
       image->width!=screen.fb.width || image->height!=screen.fb.height)
        return -EINVAL;
    int result=backend->present_native(&screen,image);
    if(!result) native_pending=1;
    return result;
}

uint8_t *output_direct_target(void) {
    return backend->direct_target ? backend->direct_target(&screen) : NULL;
}

void output_copy_rows(output_t *output, const uint8_t *source,
                                gui_rect_t r, int full_pitch) {
    if(!output->front) return;
    size_t offset = (size_t)r.y * output->fb.pitch +
                    (size_t)r.x * output->fb.bytes_per_pixel;
    size_t row = full_pitch ? output->fb.pitch : (size_t)r.w * output->fb.bytes_per_pixel;
    for(int y = 0; y < r.h; y++, offset += output->fb.pitch)
        memcpy(output->front + offset, source + offset, row);
}

