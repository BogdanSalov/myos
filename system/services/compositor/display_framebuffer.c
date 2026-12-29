/* Legacy /dev/fb backend: synchronous CPU copies, no VBlank or page flip. */
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "output.h"

static int framebuffer_open(output_t *output, int fd) {
    if(fd < 0) { errno = EBADF; return -1; }
    if(ioctl(fd, FBIOGET_INFO, &output->fb) < 0)
        return -1;
    if(!output_validate_mode(&output->fb)) { errno = EINVAL; return -1; }
    void *mapping = mmap(NULL, output->fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if(mapping == MAP_FAILED) return -1;
    output->front = mapping;
    return 0;
}

static void framebuffer_close(output_t *output) {
    if(output->front) munmap(output->front, output->fb.size);
    output->front = NULL;
}

static uint8_t *framebuffer_target(output_t *output) { return output->front; }

const display_backend_t display_framebuffer_backend = {
    .open = framebuffer_open, .close = framebuffer_close,
    .present = output_copy_rows, .direct_target = framebuffer_target
};
