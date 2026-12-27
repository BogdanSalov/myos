#ifndef VIDEO_H
#define VIDEO_H

#include <types.h>
#include <boot_info.h>
#include <kmsg.h>     // printk

/*
 * The framebuffer and the kernel's own console on it (kernel/drivers/video/video.c),
 * and /dev/fb, which programs draw through (fbdev.c)
 */
typedef struct screen {
    uint8_t *mem;           // mapped write combining. NULL: there is no framebuffer
    uint64_t phys;          // its physical address (mmap of /dev/fb)
    uint64_t buffer_size;   // pitch * yres
    uint32_t xres, yres;    // pixels, 4 bytes each
    uint32_t pitch;         // bytes per line (can be more than xres * 4)
    uint8_t red_pos, red_size;
    uint8_t green_pos, green_size;
    uint8_t blue_pos, blue_size;
    int scale;              // size of the font (1 up to ~1280x720, 2 for Full HD...)
} screen_t;

extern screen_t screen;

void earlycon_early(boot_info_t *info);     // the console at the start of kmain
void video_init(boot_info_t *info);         // the final mapping, after vmm_init
int video_width();                          // without a framebuffer: the size of the
int video_height();                         // text grid (the pointer moves on it)

// The early console (the kernel log and /dev/console while no program has the screen)
void earlycon_write(const char *s, uint64_t n);
struct fb_console_font;
void earlycon_set_font(const struct fb_console_font *font);
void earlycon_hide(int hide);   // a program took the screen (1) or let it go (0)
void earlycon_panic();          // over everything

void fbdev_register();          // /dev/fb (devfs_init)

#endif
