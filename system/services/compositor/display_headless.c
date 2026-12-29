/* In-memory display backend for rendering and lifecycle regression tests.
 * No seat, hardware, scanout mapping or real presentation clock is emulated. */
#include <stdlib.h>
#include "output.h"

static int headless_open(output_t *output, int fd) {
    (void)fd;
    output->fb = (fb_info_t){
        .width = 640, .height = 480, .pitch = 640 * 4,
        .bpp = 32, .bytes_per_pixel = 4,
        .red_pos = 16, .red_size = 8, .green_pos = 8, .green_size = 8,
        .blue_pos = 0, .blue_size = 8, .size = 640 * 480 * 4
    };
    output->front = calloc(1, (size_t)output->fb.size);
    return output->front ? 0 : -1;
}

static void headless_close(output_t *output) {
    free(output->front);
    output->front = NULL;
}

const display_backend_t display_headless_backend = {
    .open = headless_open, .close = headless_close,
    .present = output_copy_rows, .direct_target = NULL
};
