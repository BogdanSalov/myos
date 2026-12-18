/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef VIDEO_H
#define VIDEO_H

#include <types.h>
#include <boot_info.h>


void video_init(int h, int w);
#include <kmsg.h>     // printk
void vbe_init(boot_info_t *info);
void earlycon_early(boot_info_t *info);   // the console at the start of kmain
int is_text_mode();
int video_width();
int video_height();
int video_scale();
void video_get_info(uint32_t *w, uint32_t *h, uint32_t *bpp, uint64_t *buffer_size);
// The early console (the kernel log and /dev/console while no program has the screen)
void earlycon_write(const char *s, uint64_t n);
struct fb_console_font;
void earlycon_set_font(const struct fb_console_font *font);
void earlycon_hide(int hide);   // a program took the screen (1) or let it go (0)
void earlycon_panic();          // over everything
void fbdev_register();      // /dev/fb (kernel/drivers/video/fbdev.c), called by devfs_init

struct vbe_mem {
    uint64_t buffer_size;   // pitch * yres
    uint8_t *mem;           // the framebuffer (mapped write combining)
    uint64_t phys;          // its physical address (mmap of /dev/fb)
    uint32_t xres;
    uint32_t yres;
    uint32_t bpp;
    uint32_t bytes;         // bytes per pixel
    uint32_t pitch;         // bytes per line (can be more than xres * bytes)
    uint8_t red_pos, red_size;
    uint8_t green_pos, green_size;
    uint8_t blue_pos, blue_size;
    int scale;              // size of the font (1 up to ~1280x720, 2 for Full HD...)
};

typedef struct vbe_controller_info {
    uint8_t signature[4];      // "VESA"
    uint16_t version;          // Either 0x0200 (VBE 2.0) or 0x0300 (VBE 3.0)
    uint32_t oem_string;       // Far pointer to OEM name
    uint8_t capabilities[4];   // capabilities
    uint32_t video_modes_ptr;  // Far pointer to video mode list
    uint16_t total_memory;     // Memory size in 64K blocks
    uint16_t oem_software_rev;
    uint32_t oem_vendor_name_ptr;
    uint32_t oem_product_name_ptr;
    uint32_t oem_product_rev_ptr;
    uint8_t reserved[222];
    uint8_t oem_data[256];
} __attribute__((__packed__)) vbe_controller_info_t;

typedef struct vbe_mode_info {
    uint16_t attributes;		// deprecated, only bit 7 should be of interest to you, and it indicates the mode supports a linear frame buffer.
    uint8_t window_a;			// deprecated
    uint8_t window_b;			// deprecated
    uint16_t granularity;		// deprecated; used while calculating bank numbers
    uint16_t window_size;
    uint16_t segment_a;
    uint16_t segment_b;
    uint32_t win_func_ptr;		// deprecated; used to switch banks from protected mode without returning to real mode
    uint16_t pitch;			// number of bytes per horizontal line
    uint16_t width;			// width in pixels
    uint16_t height;			// height in pixels
    uint8_t w_char;			// unused...
    uint8_t y_char;			// ...
    uint8_t planes;
    uint8_t bpp;			// bits per pixel in this mode
    uint8_t banks;			// deprecated; total number of banks in this mode
    uint8_t memory_model;
    uint8_t bank_size;		// deprecated; size of a bank, almost always 64 KB but may be 16 KB...
    uint8_t image_pages;
    uint8_t reserved0;

    uint8_t red_mask;
    uint8_t red_position;
    uint8_t green_mask;
    uint8_t green_position;
    uint8_t blue_mask;
    uint8_t blue_position;
    uint8_t reserved_mask;
    uint8_t reserved_position;
    uint8_t direct_color_attributes;

    uint32_t framebuffer;		// physical address of the linear frame buffer; write here to draw to the screen
    uint32_t off_screen_mem_off;
    uint16_t off_screen_mem_size;	// size of memory in the framebuffer but not being displayed on the screen
    uint8_t reserved1[206];
} __attribute__((packed)) vbe_mode_info_t;

#endif

