#ifndef FB_H
#define FB_H

#include <types.h>

/*
 * /dev/fb: the framebuffer (shared with the kernel: kernel/drivers/video/fbdev.c)
 *
 *   int fd = open("/dev/fb", "r+");          // "r+": takes the screen
 *   fb_info_t info;
 *   ioctl(fd, FBIOGET_INFO, &info);
 *   uint8_t *fb = mmap(NULL, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
 *   // pixel (x, y) at fb + y * info.pitch + x * info.bytes_per_pixel
 *
 * The master is the one open that may draw (like DRM master). Opening for writing
 * makes the open the master if there is none: the kernel's early console stops
 * drawing (the log still goes to COM1 and /proc/kmsg) until the master is gone
 * (FBIO_DROP_MASTER, or its last descriptor and mapping closed). While there is a
 * master, only a process that holds it may open for writing again (EBUSY): a seat
 * manager (seatd) keeps the master and opens one /dev/fb per session, then moves
 * the master with FBIO_SET_MASTER when the user switches (lib/seat.h).
 * write() needs the master (EBUSY); mmap needs an open for writing, and a session
 * that is not active must not draw. Read only opens can always get the info and
 * read the pixels.
 */

typedef struct fb_info {
    uint32_t width;             // pixels
    uint32_t height;
    uint32_t pitch;             // bytes per line (can be more than width * bytes_per_pixel)
    uint32_t bpp;               // bits per pixel: 15, 16, 24 or 32
    uint32_t bytes_per_pixel;
    uint8_t red_pos, red_size;  // where the colors are in a pixel
    uint8_t green_pos, green_size;
    uint8_t blue_pos, blue_size;
    uint8_t reserved[2];
    uint64_t size;              // bytes to map: pitch * height rounded up to 4096
    uint64_t phys;              // physical address (information only)
} fb_info_t;

// ioctl requests of /dev/fb
#define FBIOGET_INFO    0x4600  // arg: fb_info_t *
//              0x4601  (removed: FBIO_CONSOLE, now FBIO_DROP_MASTER)
#define FBIO_SET_MASTER 0x4602  // this open becomes the master (none, or the caller holds it)
#define FBIO_DROP_MASTER 0x4603 // the master gives the screen up (EINVAL if not the master)
#define FBIO_IS_MASTER  0x4604  // -> 1 if this open is the master

#endif
