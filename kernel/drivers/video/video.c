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

/*
 * The screen of the kernel: the early console. It shows the kernel log (printk)
 * and what is written to /dev/console (ttyS0) until a program takes the screen
 * (/dev/fb: kernel/drivers/video/fbdev.c), and again when no program has it. A panic
 * shows it over the program. Text only: no colors, no cursor, ANSI sequences
 * are skipped. The grid retains text until userspace supplies the font.
 *
 * The consoles people use live in userspace: consoled (text) and the
 * compositor (windows), see system/services/consoled and system/services/seatd.
 *
 * Graphics mode: the framebuffer supplied by the bootloader, any
 * resolution and pixel format; otherwise the 80x25 VGA text mode.
 */

#include <drivers/video.h>
#include <drivers/serial.h>
#include <drivers/io.h>
#include <proc/spinlock.h>
#include <arch/x86_64/percpu.h>
#include <shared/string.h>
#include <mm/memory.h>
#include <shared/fb.h>

struct vbe_mem vbemem;

static uint16_t *vga = (uint16_t *) 0xB8000;
static int cols = 80, rows = 25;    // characters
static int cx, cy;                  // where the next one goes
static uint8_t *grid;                  // graphics mode: the characters shown (cols * rows)
static int cell_w = 8, cell_h = 14; // pixels of a character (graphics mode)
static volatile int hidden;         // a program has the screen
static int redraw_all;              // scrolled: redraw at the end of the write
static int esc;                     // skipping an escape sequence (1: ESC seen, 2: CSI)
static int utf8_left;
static uint32_t utf8_cp, utf8_min;
static fb_console_font_t console_font;
static uint32_t shades[256];
static int font_ready;
static spinlock_t con_lock = SPINLOCK_INIT("earlycon");
extern volatile int panic_cpu;

#define FG  0xC8C8C8
#define BG  0x101214

void video_init(int h, int w) {
    rows = h;
    cols = w;
    cx = cy = 0;
}

/* ------------------------------------------------------------------------- */
/* Pixels                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t pack_color(uint32_t color) {
    uint32_t r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF;
    return ((r >> (8 - vbemem.red_size)) << vbemem.red_pos) |
           ((g >> (8 - vbemem.green_size)) << vbemem.green_pos) |
           ((b >> (8 - vbemem.blue_size)) << vbemem.blue_pos);
}

static inline void put_pixel(uint8_t *where, uint32_t value) {
    switch(vbemem.bytes) {
        case 4:
            *(uint32_t *) where = value;
            break;
        case 3:
            where[0] = value & 0xFF;
            where[1] = (value >> 8) & 0xFF;
            where[2] = (value >> 16) & 0xFF;
            break;
        default:
            *(uint16_t *) where = (uint16_t) value;
            break;
    }
}

// Character c at cell (x, y), with its background
static void draw_cell(int x, int y, uint8_t slot) {
    if(!font_ready) return;
    int s = vbemem.scale;
    int px = x * cell_w, py = y * cell_h;
    for(int r = 0; r < cell_h; r++) {
        uint8_t *line = vbemem.mem + (uint64_t) (py + r) * vbemem.pitch + (uint64_t) px * vbemem.bytes;
        const uint8_t *alpha = console_font.alpha[slot][r / s];
        for(int k = 0; k < cell_w; k++)
            put_pixel(line + k * vbemem.bytes, shades[alpha[k / s]]);
    }
}

static void draw_all() {
    if(vbemem.mem == NULL)
        return;
    // The part of the screen the cells don't cover
    uint32_t bg = pack_color(BG);
    for(uint32_t y = 0; y < vbemem.yres; y++) {
        uint8_t *line = vbemem.mem + (uint64_t) y * vbemem.pitch;
        uint32_t x0 = (y < (uint32_t) (rows * cell_h)) ? (uint32_t) (cols * cell_w) : 0;
        for(uint32_t x = x0; x < vbemem.xres; x++)
            put_pixel(line + x * vbemem.bytes, bg);
    }
    for(int y = 0; y < rows; y++)
        for(int x = 0; x < cols; x++)
            draw_cell(x, y, grid[y * cols + x]);
}

/* ------------------------------------------------------------------------- */
/* Text                                                                      */
/* ------------------------------------------------------------------------- */

static void vga_cursor() {
    uint16_t pos = cy * cols + cx;
    outportb(0x3D4, 0x0F);
    outportb(0x3D5, pos & 0xFF);
    outportb(0x3D4, 0x0E);
    outportb(0x3D5, pos >> 8);
}

static void put_at(int x, int y, uint8_t c) {
    if(grid) {
        grid[y * cols + x] = c;
        if(!hidden && !redraw_all)
            draw_cell(x, y, c);
    } else {
        vga[y * cols + x] = (uint16_t) (0x0F00 | (uint8_t) c);
    }
}

static void scroll() {
    if(grid) {
        memmove(grid, grid + cols, cols * (rows - 1));
        memset(grid + cols * (rows - 1), ' ', cols);
        redraw_all = 1;
    } else {
        memmove(vga, vga + cols, cols * (rows - 1) * 2);
        for(int i = 0; i < cols; i++)
            vga[cols * (rows - 1) + i] = 0x0F20;
    }
}

static void new_line() {
    cx = 0;
    if(++cy >= rows) {
        cy = rows - 1;
        scroll();
    }
}

static void put_codepoint(uint32_t cp) {
    if(cx >= cols) new_line();
    put_at(cx++, cy, grid ? fb_font_slot(cp) : (cp < 128 ? cp : '?'));
}

static void put_char(char c) {
    unsigned char u = (unsigned char) c;
    if(esc == 1) {
        esc = (c == '[') ? 2 : 0;
        return;
    }
    if(esc == 2) {
        if(u >= 0x40 && u <= 0x7E)
            esc = 0;
        return;
    }
    if(utf8_left) {
        if((u & 0xc0) == 0x80) {
            utf8_cp = (utf8_cp << 6) | (u & 63);
            if(--utf8_left == 0)
                put_codepoint(utf8_cp < utf8_min ? '?' : utf8_cp);
            return;
        }
        utf8_left = 0;
        put_codepoint('?');
    }
    switch(c) {
        case 27: esc = 1; return;
        case '\n': new_line(); return;
        case '\r': cx = 0; return;
        case '\b': if(cx > 0) cx--; return;
        case '\t':
            cx = (cx / 8 + 1) * 8;
            if(cx >= cols)
                new_line();
            return;
    }
    if(u < 32 || u == 127)
        return;
    if(u < 128) {
        put_codepoint(u);
    } else if(u >= 0xc2 && u <= 0xf4) {
        utf8_left = u < 0xe0 ? 1 : u < 0xf0 ? 2 : 3;
        utf8_min = utf8_left == 1 ? 0x80 : utf8_left == 2 ? 0x800 : 0x10000;
        utf8_cp = u & (0x3f >> utf8_left);
    } else {
        put_codepoint('?');
    }
}

void earlycon_set_font(const struct fb_console_font *font) {
    uint64_t flags = spin_lock_irqsave(&con_lock);
    memcpy(&console_font, font, sizeof(console_font));
    for(unsigned a = 0; a < 256; a++) {
        uint32_t rgb = 0;
        for(unsigned bit = 0; bit <= 16; bit += 8) {
            unsigned fg = (FG >> bit) & 255, bg = (BG >> bit) & 255;
            rgb |= ((fg * a + bg * (255 - a)) / 255) << bit;
        }
        shades[a] = pack_color(rgb);
    }
    font_ready = 1;
    spin_unlock_irqrestore(&con_lock, flags);
}

void earlycon_write(const char *s, uint64_t n) {
    // The CPU that panicked writes without the lock (it may have stopped holding it)
    int nolock = panic_cpu >= 0 && panic_cpu == this_cpu_safe()->id;
    uint64_t flags = nolock ? 0 : spin_lock_irqsave(&con_lock);
    for(uint64_t i = 0; i < n; i++)
        put_char(s[i]);
    if(redraw_all && !hidden && grid) {
        redraw_all = 0;
        draw_all();
    }
    if(!grid)
        vga_cursor();
    if(!nolock)
        spin_unlock_irqrestore(&con_lock, flags);
}

/**
 * A program takes the screen (1) or lets it go (0): then the text comes back
 */
void earlycon_hide(int hide) {
    uint64_t flags = spin_lock_irqsave(&con_lock);
    hidden = hide;
    if(!hide && grid) {
        redraw_all = 0;
        draw_all();
    }
    spin_unlock_irqrestore(&con_lock, flags);
}

/**
 * A panic: the console over whatever a program drew (no lock: other CPUs stopped)
 */
void earlycon_panic() {
    hidden = 0;
    redraw_all = 0;
    if(grid)
        draw_all();
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                     */
/* ------------------------------------------------------------------------- */

// The text grid of the graphics console: a static array, so the console works from
// the first line of kmain, before the kernel heap (earlycon_early)
#define GRID_MAX_COLS   256
#define GRID_MAX_ROWS   256
static uint8_t grid_buf[GRID_MAX_COLS * GRID_MAX_ROWS];

static int fb_usable(boot_info_t *info) {
    return info->has_framebuffer && info->fb_type == BOOT_FRAMEBUFFER_RGB &&
           (info->fb_bpp == 32 || info->fb_bpp == 24 || info->fb_bpp == 16 || info->fb_bpp == 15) &&
           info->fb_addr != 0 && info->fb_width >= 320 && info->fb_height >= 200 &&
           info->fb_width <= 8192 && info->fb_height <= 8192 &&
           info->fb_pitch >= info->fb_width * ((info->fb_bpp + 7) / 8);
}

// Mode, colors and font size from boot information (vbemem.mem not touched)
static void fb_params(boot_info_t *info) {
    vbemem.xres = info->fb_width;
    vbemem.yres = info->fb_height;
    vbemem.bpp = info->fb_bpp;
    vbemem.bytes = (info->fb_bpp + 7) / 8;
    vbemem.pitch = info->fb_pitch;
    vbemem.red_pos = info->fb_red_pos;
    vbemem.red_size = info->fb_red_size;
    vbemem.green_pos = info->fb_green_pos;
    vbemem.green_size = info->fb_green_size;
    vbemem.blue_pos = info->fb_blue_pos;
    vbemem.blue_size = info->fb_blue_size;
    vbemem.buffer_size = (uint64_t) info->fb_pitch * info->fb_height;

    // Text size: 1 up to about 1280x720, 2 for Full HD, 4 for 4K
    int sx = vbemem.xres / 960, sy = vbemem.yres / 540;
    vbemem.scale = (sx < sy) ? sx : sy;
    if(vbemem.scale < 1)
        vbemem.scale = 1;
    if(vbemem.scale > 4)
        vbemem.scale = 4;
}

// Shows the grid on framebuffer fb (mapped at virtual address fb), from an empty screen
static void console_start(uint8_t *fb, uint64_t phys) {
    int c = vbemem.xres / (FB_FONT_WIDTH * vbemem.scale), r = vbemem.yres / (FB_FONT_HEIGHT * vbemem.scale);
    if(c > GRID_MAX_COLS)
        c = GRID_MAX_COLS;
    if(r > GRID_MAX_ROWS)
        r = GRID_MAX_ROWS;
    memset(grid_buf, ' ', sizeof(grid_buf));
    vbemem.mem = fb;
    vbemem.phys = phys;
    cell_w = FB_FONT_WIDTH * vbemem.scale;
    cell_h = FB_FONT_HEIGHT * vbemem.scale;
    cols = c;
    rows = r;
    cx = cy = 0;
    grid = grid_buf;
    draw_all();
}

/*
 * Early mapping of a framebuffer above 4GB (UEFI GOP on many real PCs: the boot page
 * tables map only the first 4GB). Static tables in PML4 slot 508, 2MB pages,
 * PWT (PAT entry 1: write-through from the firmware, write combining after vmm_init).
 * Below 4GB the direct map is used
 */
#define EARLY_FB_VIRT   0xFFFFFE0000000000ULL
#define EARLY_FB_PDS    2       // up to 2GB of framebuffer
static uint64_t early_pdpt[512] __attribute__((aligned(4096)));
static uint64_t early_pd[EARLY_FB_PDS][512] __attribute__((aligned(4096)));
extern uint64_t boot_pml4[];

static uint8_t *early_map(uint64_t phys, uint64_t size) {
    if(phys + size <= HHDM_SIZE)
        return (uint8_t *) PHYS_TO_VIRT(phys);
    uint64_t start = phys & ~0x1FFFFFULL;
    uint64_t end = (phys + size + 0x1FFFFF) & ~0x1FFFFFULL;
    uint64_t pages = (end - start) >> 21;
    if(pages > EARLY_FB_PDS * 512ULL || (phys >> 52) != 0)
        return NULL;
    for(uint64_t i = 0; i < pages; i++)
        early_pd[i / 512][i % 512] = (start + (i << 21)) | 0x83 | 0x08;   // present, rw, 2MB, PWT
    for(int i = 0; i < EARLY_FB_PDS; i++)
        early_pdpt[i] = (uint64_t) early_pd[i] | 0x03;
    boot_pml4[(EARLY_FB_VIRT >> 39) & 511] = (uint64_t) early_pdpt | 0x03;
    asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" : : : "rax", "memory");
    return (uint8_t *) (EARLY_FB_VIRT + (phys - start));
}

/**
 * The console on the firmware's framebuffer right at the start of kmain (before the
 * memory managers). Serial output is immediate. The grid becomes visible
 * after fontd installs the TrueType masks.
 */
void earlycon_early(boot_info_t *info) {
    if(!fb_usable(info))
        return;
    fb_params(info);
    uint8_t *fb = early_map(info->fb_addr, vbemem.buffer_size);
    if(fb == NULL)
        return;
    console_start(fb, info->fb_addr);
}

/**
 * Sets up graphics from boot information.
 * Any resolution, 15/16/24/32 bits per pixel, any order of the colors (the tag says
 * where red, green and blue are), any pitch. The framebuffer can be anywhere in the
 * physical address space: it is mapped in the kernel half, write combining.
 * Without a usable framebuffer the kernel uses the 80x25 text mode.
 * If earlycon_early already shows the console, only the mapping changes (the text stays)
 */
void vbe_init(boot_info_t *info) {
    if(!fb_usable(info)) {
        vbemem.mem = NULL;      // is_text_mode() checks this
        // Text mode (BIOS only: UEFI always gives a graphics framebuffer).
        // BIOS calls are not possible in 64 bit mode, so a graphics mode the kernel
        // can't draw on can't be switched back to text mode
        if(info->has_framebuffer && info->fb_type != BOOT_FRAMEBUFFER_EGA_TEXT)
            printk("Unsupported video mode: %dx%dx%d type %d\n", info->fb_width, info->fb_height, info->fb_bpp, info->fb_type);
        return;
    }
    fb_params(info);
    uint8_t *fb = (uint8_t *) vmm_map_mmio(info->fb_addr, vbemem.buffer_size, 1);
    if(fb == NULL) {
        printk("Cannot map the framebuffer\n");
        return;     // the early mapping (if any) stays
    }
    uint64_t flags = spin_lock_irqsave(&con_lock);
    if(vbemem.mem != NULL && vbemem.phys == info->fb_addr)
        vbemem.mem = fb;
    else
        console_start(fb, info->fb_addr);
    spin_unlock_irqrestore(&con_lock, flags);
}

int video_width() {
    return vbemem.mem ? (int) vbemem.xres : cols;
}

int video_height() {
    return vbemem.mem ? (int) vbemem.yres : rows;
}

int video_scale() {
    return vbemem.mem ? vbemem.scale : 1;
}

int is_text_mode() {
    return vbemem.mem == NULL;
}

/**
 * Screen size; bpp 0 in text mode
 */
void video_get_info(uint32_t *w, uint32_t *h, uint32_t *bpp, uint64_t *buffer_size) {
    if(vbemem.mem == NULL) {
        *w = cols;
        *h = rows;
        *bpp = 0;
        *buffer_size = 0;
        return;
    }
    *w = vbemem.xres;
    *h = vbemem.yres;
    *bpp = vbemem.bpp;
    *buffer_size = vbemem.buffer_size;
}
