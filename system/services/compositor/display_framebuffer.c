/* /dev/fb backend. Copies are made by the GPU when the kernel offers it
 * (FBIO_BLIT), else by the CPU. No VBlank or page flip. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "output.h"

static struct {
    int fd;
    size_t size;
    int top, bottom;    /* rows of this frame to copy */
    int lost;           /* the device failed: the same memory, copied by the CPU */
} blit;

static void blit_open(output_t *output, int fd) {
    fb_blit_info_t info;
    if(ioctl(fd, FBIO_GET_BLIT, &info) < 0 ||
       info.size < (uint64_t)output->fb.pitch * output->fb.height)
        return;
    void *mapping = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)info.map_offset);
    if(mapping == MAP_FAILED) return;
    output->shared = mapping;
    blit.fd = fd; blit.size = info.size;
    blit.lost = blit.top = blit.bottom = 0;
    printf("compositor: the GPU copies to the screen\n");
}

static int framebuffer_open(output_t *output, int fd) {
    if(fd < 0) { errno = EBADF; return -1; }
    if(ioctl(fd, FBIOGET_INFO, &output->fb) < 0)
        return -1;
    if(!output_validate_mode(&output->fb)) { errno = EINVAL; return -1; }
    void *mapping = mmap(NULL, output->fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if(mapping == MAP_FAILED) return -1;
    output->front = mapping;
    blit_open(output, fd);
    return 0;
}

static void framebuffer_close(output_t *output) {
    if(output->shared) munmap(output->shared, blit.size);
    if(output->front) munmap(output->front, output->fb.size);
    output->shared = output->front = NULL;
}

/* The GPU copies whole rows once a frame, after everything is drawn: the rows
 * of one region contain others. */
static void framebuffer_present(output_t *output, const uint8_t *source, gui_rect_t r, int full_pitch) {
    if(!output->shared || blit.lost || source != output->shared) {
        output_copy_rows(output, source, r, full_pitch);
        return;
    }
    if(blit.top == blit.bottom) { blit.top = r.y; blit.bottom = r.y + r.h; return; }
    if(r.y < blit.top) blit.top = r.y;
    if(r.y + r.h > blit.bottom) blit.bottom = r.y + r.h;
}

/* Copies of earlier frames may be missing as well: the whole screen again */
static void blit_failed(output_t *output) {
    blit.lost = 1;
    printf("compositor: the GPU failed (%s), the CPU copies\n", strerror(errno));
    output_copy_rows(output, output->shared, (gui_rect_t){0, 0, (int)output->fb.width, (int)output->fb.height}, 1);
}

static void framebuffer_begin(output_t *output) {
    if(output->shared && !blit.lost && ioctl(blit.fd, FBIO_BLIT_WAIT, NULL) < 0) blit_failed(output);
}

static void framebuffer_end(output_t *output) {
    fb_blit_t rows = { (uint32_t)blit.top, (uint32_t)(blit.bottom - blit.top) };
    blit.top = blit.bottom = 0;
    /* EPERM: another session has the screen */
    if(rows.height && ioctl(blit.fd, FBIO_BLIT, &rows) < 0 && errno != EPERM) blit_failed(output);
}

/* The CPU must not draw on the screen while a copy can still be under way */
static uint8_t *framebuffer_target(output_t *output) {
    return output->shared && !blit.lost ? NULL : output->front;
}

const display_backend_t display_framebuffer_backend = {
    .open = framebuffer_open, .close = framebuffer_close,
    .present = framebuffer_present, .direct_target = framebuffer_target,
    .begin = framebuffer_begin, .end = framebuffer_end
};
