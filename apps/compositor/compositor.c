/*
 * compositor: the window server (protocol: include/lib/gui.h)
 *
 *   compositor [-t <sec>] [-w <file.png>|none] [program ...]
 *
 * The wallpaper: -w file, else /assets/wallpaper.png (the assets/ folder of the
 * repository, copied to every disk), else the same file on the disk the
 * compositor was started from; scaled to cover the screen (lib/png.c), the
 * gradient if there is none.
 * Gets /dev/fb and the input devices from seatd as VT 7 (include/lib/seat.h:
 * the service "seat" of init's registry, reached with the registry channel
 * the compositor was started with, e.g. from a console's shell; without one
 * it opens the devices itself), listens on GUI_SOCKET and starts the programs
 * given (fork + execvp; "windemo 2" passes arguments). Clients draw their
 * windows into memfd buffers that the compositor maps, and it puts them
 * together on the screen with a title bar, a frame and a mouse pointer.
 * Everything is waited for in one libsys wait set: the seat channel, the
 * input channels (include/lib/input.h), and the listening socket and the
 * clients as fd handles.
 *
 *  - left click: raises a window and gives it the keyboard; the title bar
 *    moves it, the bottom right corner resizes it (the client gets
 *    GUI_RESIZE and answers with a new buffer), the box on the right of the
 *    title asks the client to close (GUI_CLOSE)
 *  - keys go to the focused window, mouse events to the window under the
 *    pointer (or the one a button was pressed in, until it is released)
 *  - full screen (GUI_FULLSCREEN, F11 in the programs that offer it): the
 *    window goes to 0,0 without a frame and gets the size of the screen; while
 *    it is the top window only its buffer is copied to the screen (and the
 *    pointer), nothing else is composed
 *  - Alt+Tab: next window, Alt+F4: close the focused one,
 *    Ctrl+Alt+F1..F12: another VT (the consoles: F1..F6; the compositor stops
 *    drawing until it is shown again), Ctrl+Alt+Backspace: quit (also after
 *    -t seconds)
 *  - the characters of the keys (gui_event_t.ch) come from lib/keymap.c
 *
 * The clients see their socket close when the compositor ends; the consoles
 * come back.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <fb.h>
#include <input.h>
#include <gui.h>
#include <font8x8.h>
#include <keymap.h>
#include <seat.h>
#include <libsys.h>
#include <png.h>

#define MAX_CLIENTS 16
#define MAX_WINDOWS 32
#define MAX_START   8
#define TITLE_H     24
#define BORDER      2
#define CLOSE_W     18
#define GRIP        14          // the resize corner

typedef struct {
    int fd;                     // -1: free
    mx_handle_t h;              // fd as a handle, to wait on
} client_t;

typedef struct {
    int used;
    uint32_t id;
    int client;
    int x, y;                   // top left of the contents on the screen
    int w, h;                   // the buffer
    uint32_t *buf;
    int flags;
    char title[GUI_TITLE_LEN];
    int frame_wanted;           // damage came: send GUI_FRAME after the next frame
    int fullscreen;             // GUI_FULLSCREEN: at 0,0, the size of the screen, no frame
    int saved_x, saved_y, saved_w, saved_h;     // the window before it
} window_t;

static fb_info_t fb;
static uint8_t *screen, *back, *wallpaper;
static int fast32;
static client_t clients[MAX_CLIENTS];
static window_t wins[MAX_WINDOWS];
static int order[MAX_WINDOWS], nwin = 0;   // stacking, bottom first
static int focus = -1;                      // window index with the keyboard
static uint32_t next_id = 1;
static int cx, cy;                          // the pointer
static int dirty = 1;
static int drag = -1, drag_dx, drag_dy;     // moving a window
static int sizing = -1, size_w, size_h;     // resizing: the new size so far
static seat_t seat;
static int enabled = 0;                     // we have the screen (seatd)

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - fb.red_size)) << fb.red_pos) |
           ((g >> (8 - fb.green_size)) << fb.green_pos) |
           ((b >> (8 - fb.blue_size)) << fb.blue_pos);
}

static void put(uint8_t *p, uint32_t v) {
    switch(fb.bytes_per_pixel) {
        case 4: *(uint32_t *) p = v; break;
        case 3: p[0] = v; p[1] = v >> 8; p[2] = v >> 16; break;
        default: *(uint16_t *) p = (uint16_t) v; break;
    }
}

static void rect(int x, int y, int w, int h, uint32_t rgb) {
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > (int) fb.width) w = fb.width - x;
    if(y + h > (int) fb.height) h = fb.height - y;
    if(w <= 0 || h <= 0)
        return;
    uint32_t v = pack(rgb);
    for(int j = 0; j < h; j++) {
        uint8_t *line = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) x * fb.bytes_per_pixel;
        if(fb.bytes_per_pixel == 4) {
            uint32_t *px = (uint32_t *) line;
            for(int i = 0; i < w; i++)
                px[i] = v;
        } else {
            for(int i = 0; i < w; i++)
                put(line + i * fb.bytes_per_pixel, v);
        }
    }
}

static void outline(int x, int y, int w, int h, uint32_t rgb) {
    rect(x, y, w, 2, rgb);
    rect(x, y + h - 2, w, 2, rgb);
    rect(x, y, 2, h, rgb);
    rect(x + w - 2, y, 2, h, rgb);
}

// Text in the 8x8 font, scale 2, clipped to max_x
static void text(int x, int y, const char *s, uint32_t rgb, int max_x) {
    for(; *s && x + 16 <= max_x; s++, x += 16) {
        const unsigned char *g = font8x8[(unsigned char) *s & 0x7F];
        for(int r = 0; r < 8; r++)
            for(int c = 0; c < 8; c++)
                if(g[r] & (0x80 >> c))
                    rect(x + c * 2, y + r * 2, 2, 2, rgb);
    }
}

static void blit(uint32_t *src, int sw, int sh, int x, int y) {
    int x0 = x < 0 ? -x : 0, y0 = y < 0 ? -y : 0;
    int x1 = sw, y1 = sh;
    if(x + x1 > (int) fb.width) x1 = fb.width - x;
    if(y + y1 > (int) fb.height) y1 = fb.height - y;
    if(x0 >= x1 || y0 >= y1)
        return;
    for(int j = y0; j < y1; j++) {
        uint8_t *dst = back + (uint64_t) (y + j) * fb.pitch + (uint64_t) (x + x0) * fb.bytes_per_pixel;
        uint32_t *s = src + j * sw + x0;
        if(fast32) {
            memcpy(dst, s, (x1 - x0) * 4);
        } else {
            for(int i = 0; i < x1 - x0; i++)
                put(dst + i * fb.bytes_per_pixel, pack(s[i]));
        }
    }
}

/* The default wallpaper: a vertical gradient (also under a PNG with transparency) */
static void make_wallpaper() {
    uint8_t *save = back;
    back = wallpaper;
    for(uint32_t y = 0; y < fb.height; y++) {
        uint32_t g = 40 + y * 60 / fb.height;
        rect(0, y, fb.width, 1, (g / 3) << 16 | g << 8 | (g + 30));
    }
    back = save;
}

/* The wallpaper pixel at p as 0xRRGGBB (the inverse of pack) */
static uint32_t unpack(const uint8_t *p) {
    uint32_t v;
    switch(fb.bytes_per_pixel) {
        case 4: v = *(const uint32_t *) p; break;
        case 3: v = p[0] | p[1] << 8 | p[2] << 16; break;
        default: v = *(const uint16_t *) p; break;
    }
    uint32_t r = (v >> fb.red_pos) & ((1u << fb.red_size) - 1);
    uint32_t g = (v >> fb.green_pos) & ((1u << fb.green_size) - 1);
    uint32_t b = (v >> fb.blue_pos) & ((1u << fb.blue_size) - 1);
    return (r << (8 - fb.red_size)) << 16 | (g << (8 - fb.green_size)) << 8 | b << (8 - fb.blue_size);
}

/* Reads the whole file into a malloc'd buffer; NULL if it can't */
static uint8_t *read_whole(const char *path, size_t *size) {
    FILE *f = fopen((char *) path, "rb");
    if(!f)
        return NULL;
    uint8_t *data = NULL;
    long sz = -1;
    if(fseek(f, 0, SEEK_END) == 0)
        sz = ftell(f);
    if(sz > 0 && fseek(f, 0, SEEK_SET) == 0 && (data = malloc((size_t) sz)) != NULL &&
       fread(data, 1, (size_t) sz, f) != (size_t) sz) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *size = (size_t) sz;
    return data;
}

/*
 * Draws a PNG over the whole wallpaper: scaled to cover the screen (the part that
 * doesn't fit is cut off evenly on both sides), nearest neighbour, alpha blended
 * over what is already there. 0 on success, -1 (and a message) if it can't
 */
static int load_wallpaper_png(const char *path) {
    size_t sz = 0;
    uint8_t *data = read_whole(path, &sz);
    if(!data) {
        printf("compositor: %s: %s\n", path, strerror(errno));
        return -1;
    }
    PngImage img = {0};
    int rc = png_decode(data, sz, &img);
    free(data);
    if(rc != PNG_OK) {
        printf("compositor: %s: %s\n", path, png_strerror(rc));
        return -1;
    }

    // The part of the image that goes on the screen (same aspect ratio as the screen)
    uint64_t sw = img.width, sh = img.height, dw = fb.width, dh = fb.height;
    uint64_t crop_w = sw, crop_h = sh, crop_x = 0, crop_y = 0;
    if(sw * dh > sh * dw) {
        crop_w = sh * dw / dh;          // wider than the screen: cut the sides
        crop_x = (sw - crop_w) / 2;
    } else {
        crop_h = sw * dh / dw;          // taller: cut the top and the bottom
        crop_y = (sh - crop_h) / 2;
    }

    for(uint64_t y = 0; y < dh; y++) {
        uint64_t sy = crop_y + y * crop_h / dh;
        uint8_t *line = wallpaper + y * fb.pitch;
        const uint8_t *srow = img.rgba + sy * sw * 4;
        for(uint64_t x = 0; x < dw; x++) {
            const uint8_t *sp = srow + (crop_x + x * crop_w / dw) * 4;
            uint8_t *dp = line + x * fb.bytes_per_pixel;
            uint32_t r = sp[0], g = sp[1], b = sp[2], a = sp[3];
            if(a == 0)
                continue;
            if(a < 255) {
                uint32_t under = unpack(dp);
                r = (r * a + ((under >> 16) & 0xFF) * (255 - a)) / 255;
                g = (g * a + ((under >> 8) & 0xFF) * (255 - a)) / 255;
                b = (b * a + (under & 0xFF) * (255 - a)) / 255;
            }
            put(dp, pack(r << 16 | g << 8 | b));
        }
    }
    png_free(&img);
    return 0;
}

/*
 * The wallpaper file: -w path, else assets/wallpaper.png of the root and then of
 * the disk the compositor was started from (argv[0] = <disk>/apps/compositor)
 */
static void load_wallpaper(const char *path, const char *argv0) {
    make_wallpaper();
    if(path) {
        if(strcmp(path, "none") != 0)
            load_wallpaper_png(path);
        return;
    }
    if(access("/assets/wallpaper.png", 0) == 0) {
        load_wallpaper_png("/assets/wallpaper.png");
        return;
    }
    char other[256];
    const char *apps = NULL;
    for(const char *p = argv0; *p && !apps; p++)
        if(strncmp((char *) p, "/apps/", 6) == 0)
            apps = p;
    if(apps && apps != argv0 && (size_t) (apps - argv0) + 24 < sizeof(other)) {
        memcpy(other, argv0, apps - argv0);
        strcpy(other + (apps - argv0), "/assets/wallpaper.png");
        if(access(other, 0) == 0)
            load_wallpaper_png(other);
    }
}

/* ------------------------------------------------------------------------- */
/* Windows                                                                   */
/* ------------------------------------------------------------------------- */

static int decorated(window_t *w) {
    return !(w->flags & GUI_FLAG_NODECOR) && !w->fullscreen;
}

// The whole window on the screen, frame included
static void frame_box(window_t *w, int *x, int *y, int *fw, int *fh) {
    int d = decorated(w);
    *x = w->x - (d ? BORDER : 0);
    *y = w->y - (d ? TITLE_H + BORDER : 0);
    *fw = w->w + (d ? 2 * BORDER : 0);
    *fh = w->h + (d ? TITLE_H + 2 * BORDER : 0);
}

static void send_to(window_t *w, gui_msg_t *m) {
    m->win = w->id;
    int fd = clients[w->client].fd;
    if(fd >= 0)
        send(fd, m, sizeof(*m), MSG_DONTWAIT | MSG_NOSIGNAL);   // a stuck client loses events
}

static void send_simple(window_t *w, uint32_t type, int x, int y, uint32_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.x = x;
    m.y = y;
    m.code = code;
    m.value = value;
    send_to(w, &m);
}

static void set_focus(int i) {
    if(i == focus)
        return;
    if(focus >= 0 && wins[focus].used)
        send_simple(&wins[focus], GUI_FOCUS, 0, 0, 0, 0);
    focus = i;
    if(i >= 0)
        send_simple(&wins[i], GUI_FOCUS, 0, 0, 0, 1);
    dirty = 1;
}

static void raise_window(int i) {
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k == nwin)
        return;
    for(; k < nwin - 1; k++)
        order[k] = order[k + 1];
    order[nwin - 1] = i;
    dirty = 1;
}

/**
 * The whole screen for window i (on), or its window back (off). The client
 * gets GUI_STATE, then GUI_RESIZE: it answers with a buffer of that size
 */
static void set_fullscreen(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->fullscreen)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    if(on) {
        w->saved_x = w->x;
        w->saved_y = w->y;
        w->saved_w = w->w;
        w->saved_h = w->h;
        w->x = w->y = 0;
        m.w = fb.width;
        m.h = fb.height;
        raise_window(i);
        set_focus(i);
    } else {
        w->x = w->saved_x;
        w->y = w->saved_y;
        m.w = w->saved_w;
        m.h = w->saved_h;
    }
    w->fullscreen = on;
    if(drag == i) drag = -1;
    if(sizing == i) sizing = -1;
    send_simple(w, GUI_STATE, 0, 0, 0, on ? GUI_STATE_FULLSCREEN : 0);
    m.type = GUI_RESIZE;
    send_to(w, &m);
    dirty = 1;
}

static void remove_window(int i) {
    window_t *w = &wins[i];
    if(w->buf)
        munmap(w->buf, (size_t) w->w * w->h * 4);
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k < nwin) {
        for(; k < nwin - 1; k++)
            order[k] = order[k + 1];
        nwin--;
    }
    memset(w, 0, sizeof(*w));
    if(focus == i) {
        focus = -1;
        if(nwin > 0)
            set_focus(order[nwin - 1]);
    }
    dirty = 1;
}

static int find_window(int client, uint32_t id) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].id == id && wins[i].client == client)
            return i;
    return -1;
}

/**
 * Maps the memfd of a client: NULL if it is too small for w x h
 */
static uint32_t *map_buffer(int fd, int w, int h) {
    size_t size = (size_t) w * h * 4;
    long end = lseek(fd, 0, SEEK_END);
    if(end < (long) size)
        return NULL;
    uint32_t *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    return p == MAP_FAILED ? NULL : p;
}

enum { AT_NONE, AT_CONTENT, AT_TITLE, AT_CLOSE, AT_GRIP, AT_FRAME };

// The window under the point (top first) and which part of it
static int window_at(int x, int y, int *part) {
    for(int k = nwin - 1; k >= 0; k--) {
        window_t *w = &wins[order[k]];
        int fx, fy, fw, fh;
        frame_box(w, &fx, &fy, &fw, &fh);
        if(x < fx || x >= fx + fw || y < fy || y >= fy + fh)
            continue;
        if(!(w->flags & GUI_FLAG_NORESIZE) && !w->fullscreen && x >= fx + fw - GRIP && y >= fy + fh - GRIP)
            *part = AT_GRIP;
        else if(x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h)
            *part = AT_CONTENT;
        else if(decorated(w) && y < w->y && y >= w->y - TITLE_H)
            *part = (x >= w->x + w->w - CLOSE_W - 3) ? AT_CLOSE : AT_TITLE;
        else
            *part = AT_FRAME;
        return order[k];
    }
    *part = AT_NONE;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Clients                                                                   */
/* ------------------------------------------------------------------------- */

static void drop_client(int c) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].client == c)
            remove_window(i);
    close(clients[c].fd);
    clients[c].fd = -1;
    mx_handle_close(clients[c].h);
    clients[c].h = MX_HANDLE_INVALID;
}

static void error_to(int c, uint32_t err) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_ERROR;
    m.code = err;
    send(clients[c].fd, &m, sizeof(m), MSG_DONTWAIT | MSG_NOSIGNAL);
}

/**
 * A request of client c: 0, or -1 if it is gone (or broke the protocol)
 */
static int client_request(int c) {
    gui_msg_t m;
    int fds[2], nfds = 2;
    long n = recv_fds(clients[c].fd, &m, sizeof(m), fds, &nfds);
    if(n <= 0)
        return -1;
    while(n < (long) sizeof(m)) {
        long k = read(clients[c].fd, (char *) &m + n, sizeof(m) - n);
        if(k <= 0) {
            for(int i = 0; i < nfds; i++)
                close(fds[i]);
            return -1;
        }
        n += k;
    }
    int fd = nfds > 0 ? fds[0] : -1;
    for(int i = 1; i < nfds; i++)
        close(fds[i]);
    int i = (m.type == GUI_CREATE) ? -1 : find_window(c, m.win);
    switch(m.type) {
        case GUI_CREATE: {
            int slot = -1;
            for(int k = 0; k < MAX_WINDOWS && slot < 0; k++)
                if(!wins[k].used)
                    slot = k;
            uint32_t *buf = NULL;
            if(fd < 0 || m.w <= 0 || m.h <= 0 || m.w > GUI_MAX_W || m.h > GUI_MAX_H ||
               (buf = map_buffer(fd, m.w, m.h)) == NULL) {
                error_to(c, EINVAL);
                break;
            }
            if(slot < 0) {
                munmap(buf, (size_t) m.w * m.h * 4);
                error_to(c, ENOMEM);
                break;
            }
            window_t *w = &wins[slot];
            memset(w, 0, sizeof(*w));
            w->used = 1;
            w->id = next_id++;
            w->client = c;
            w->w = m.w;
            w->h = m.h;
            w->buf = buf;
            w->flags = m.code;
            memcpy(w->title, m.text, GUI_TITLE_LEN);
            w->title[GUI_TITLE_LEN - 1] = 0;
            // Cascade from the top left, inside the screen
            int k = (w->id - 1) % 8;
            w->x = 60 + k * 48;
            w->y = 60 + TITLE_H + k * 40;
            if(w->x + w->w > (int) fb.width)
                w->x = fb.width > (uint32_t) w->w ? (int) fb.width - w->w : 0;
            if(w->y + w->h > (int) fb.height)
                w->y = fb.height > (uint32_t) w->h + TITLE_H ? (int) fb.height - w->h : TITLE_H;
            order[nwin++] = slot;
            gui_msg_t a;
            memset(&a, 0, sizeof(a));
            a.type = GUI_CREATED;
            a.x = w->x;
            a.y = w->y;
            a.w = w->w;
            a.h = w->h;
            send_to(w, &a);
            set_focus(slot);
            dirty = 1;
            break;
        }
        case GUI_BUFFER: {
            uint32_t *buf = NULL;
            if(i < 0 || fd < 0 || m.w <= 0 || m.h <= 0 || m.w > GUI_MAX_W || m.h > GUI_MAX_H ||
               (buf = map_buffer(fd, m.w, m.h)) == NULL) {
                error_to(c, EINVAL);
                break;
            }
            window_t *w = &wins[i];
            munmap(w->buf, (size_t) w->w * w->h * 4);
            w->buf = buf;
            w->w = m.w;
            w->h = m.h;
            w->frame_wanted = 1;
            dirty = 1;
            break;
        }
        case GUI_DAMAGE:
            if(i >= 0) {
                wins[i].frame_wanted = 1;
                dirty = 1;
            }
            break;
        case GUI_TITLE:
            if(i >= 0) {
                memcpy(wins[i].title, m.text, GUI_TITLE_LEN);
                wins[i].title[GUI_TITLE_LEN - 1] = 0;
                dirty = 1;
            }
            break;
        case GUI_DESTROY:
            if(i >= 0)
                remove_window(i);
            break;
        case GUI_FULLSCREEN:
            if(i >= 0)
                set_fullscreen(i, m.value != 0);
            break;
        default:
            error_to(c, EINVAL);
    }
    if(fd >= 0)
        close(fd);      // the mapping keeps the pages
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The screen                                                                */
/* ------------------------------------------------------------------------- */

static int grab = -1;                       // a button was pressed in this window
static int hover = -1;

static void draw_pointer() {
    // An arrow with an outline
    for(int r = 0; r < 16; r++) {
        int len = r < 11 ? r + 1 : 16 - r;
        rect(cx - 1, cy + r - 1, len + 2, 3, 0x000000);
    }
    for(int r = 0; r < 15; r++) {
        int len = r < 10 ? r : 15 - r - 1;
        if(len > 0)
            rect(cx, cy + r, len, 1, 0xFFFFFF);
    }
}

static void compose() {
    // A full screen window on top covers everything: its buffer goes straight to
    // the screen (one copy instead of wallpaper + windows + back buffer)
    if(nwin > 0 && sizing < 0) {
        window_t *top = &wins[order[nwin - 1]];
        if(top->fullscreen && top->w == (int) fb.width && top->h == (int) fb.height) {
            uint8_t *save = back;
            back = screen;
            blit(top->buf, top->w, top->h, 0, 0);
            draw_pointer();
            back = save;
            return;
        }
    }
    memcpy(back, wallpaper, (uint64_t) fb.pitch * fb.height);
    for(int k = 0; k < nwin; k++) {
        int i = order[k];
        window_t *w = &wins[i];
        int fx, fy, fw, fh;
        frame_box(w, &fx, &fy, &fw, &fh);
        if(decorated(w)) {
            int active = i == focus;
            rect(fx + 6, fy + 6, fw, fh, 0x101418);                         // shadow
            rect(fx, fy, fw, fh, active ? 0xE8E8E8 : 0x707070);             // frame
            rect(w->x, w->y - TITLE_H, w->w, TITLE_H, active ? 0x3060A0 : 0x484848);
            text(w->x + 6, w->y - TITLE_H + 4, w->title, active ? 0xFFFFFF : 0xB0B0B0,
                 w->x + w->w - CLOSE_W - 6);
            int bx = w->x + w->w - CLOSE_W - 3, by = w->y - TITLE_H + 3;
            rect(bx, by, CLOSE_W, CLOSE_W, active ? 0xC04040 : 0x606060);
            for(int d = 4; d < CLOSE_W - 4; d++) {      // an X
                rect(bx + d, by + d, 2, 2, 0xFFFFFF);
                rect(bx + CLOSE_W - 2 - d, by + d, 2, 2, 0xFFFFFF);
            }
        }
        blit(w->buf, w->w, w->h, w->x, w->y);
        if(!(w->flags & GUI_FLAG_NORESIZE) && decorated(w)) {
            // The resize corner
            for(int d = 0; d < 3; d++) {
                rect(fx + fw - 4 - d * 4, fy + fh - 4, 2, 2, 0x404040);
                rect(fx + fw - 4, fy + fh - 4 - d * 4, 2, 2, 0x404040);
            }
        }
    }
    if(sizing >= 0) {
        window_t *w = &wins[sizing];
        outline(w->x - BORDER, w->y - TITLE_H - BORDER, size_w + 2 * BORDER, size_h + TITLE_H + 2 * BORDER,
                0xFFD040);
    }
    draw_pointer();
    memcpy(screen, back, (uint64_t) fb.pitch * fb.height);
}

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static keymap_t km;
static uint32_t mods = 0;
static int quit = 0;
static int buttons = 0;

static void key_event(input_event_t *e) {
    mods = keymap_update(&km, e->code, e->value);
    int ctrl_alt = (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT);
    if(e->value == 1 && ctrl_alt && e->code == KC_BACKSPACE) {
        quit = 1;
        return;
    }
    // Ctrl+Alt+Fn: another VT (seatd sees it too: asking twice does no harm)
    int f = (e->code >= KC_F1 && e->code <= KC_F10) ? e->code - KC_F1 + 1 :
            e->code == KC_F11 ? 11 : e->code == KC_F12 ? 12 : 0;
    if(e->value == 1 && ctrl_alt && f) {
        seat_switch(&seat, f);
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_TAB) {
        if(nwin > 1) {
            int i = order[0];       // the bottom one comes to the top
            raise_window(i);
            set_focus(i);
        }
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_F4) {
        if(focus >= 0)
            send_simple(&wins[focus], GUI_CLOSE, 0, 0, 0, 0);
        return;
    }
    if(focus >= 0) {
        gui_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = GUI_KEY;
        m.code = e->code;
        m.value = e->value;
        m.ch = e->value ? keymap_char(&km, e->code) : 0;
        m.mods = mods;
        send_to(&wins[focus], &m);
    }
}

static void motion() {
    if(drag >= 0) {
        wins[drag].x = cx - drag_dx;
        wins[drag].y = cy - drag_dy;
        return;
    }
    if(sizing >= 0) {
        window_t *w = &wins[sizing];
        size_w = cx - w->x;
        size_h = cy - w->y;
        if(size_w < 64) size_w = 64;
        if(size_h < 32) size_h = 32;
        if(size_w > GUI_MAX_W) size_w = GUI_MAX_W;
        if(size_h > GUI_MAX_H) size_h = GUI_MAX_H;
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab < 0 && part != AT_CONTENT)
        i = -1;
    if(i != hover) {
        if(hover >= 0 && wins[hover].used)
            send_simple(&wins[hover], GUI_ENTER, 0, 0, 0, 0);
        if(i >= 0)
            send_simple(&wins[i], GUI_ENTER, cx - wins[i].x, cy - wins[i].y, 0, 1);
        hover = i;
    }
    if(i >= 0)
        send_simple(&wins[i], GUI_MOTION, cx - wins[i].x, cy - wins[i].y, buttons, 0);
}

static void button_event(input_event_t *e) {
    int bit = e->code == BTN_LEFT ? 1 : e->code == BTN_RIGHT ? 2 : e->code == BTN_MIDDLE ? 4 : 0;
    if(e->value)
        buttons |= bit;
    else
        buttons &= ~bit;
    if(e->value == 0) {
        if(e->code == BTN_LEFT && drag >= 0) {
            drag = -1;
            return;
        }
        if(e->code == BTN_LEFT && sizing >= 0) {
            window_t *w = &wins[sizing];
            if(size_w != w->w || size_h != w->h) {
                gui_msg_t m;
                memset(&m, 0, sizeof(m));
                m.type = GUI_RESIZE;
                m.w = size_w;
                m.h = size_h;
                send_to(w, &m);
            }
            sizing = -1;
            dirty = 1;
            return;
        }
        if(grab >= 0) {
            send_simple(&wins[grab], GUI_BUTTON, cx - wins[grab].x, cy - wins[grab].y, e->code, 0);
            if(buttons == 0)
                grab = -1;
        }
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab >= 0)
        part = AT_CONTENT;
    if(i < 0) {
        set_focus(-1);
        return;
    }
    raise_window(i);
    set_focus(i);
    window_t *w = &wins[i];
    if(e->code == BTN_LEFT && part == AT_TITLE) {
        drag = i;
        drag_dx = cx - w->x;
        drag_dy = cy - w->y;
    } else if(e->code == BTN_LEFT && part == AT_GRIP) {
        sizing = i;
        size_w = w->w;
        size_h = w->h;
    } else if(e->code == BTN_LEFT && part == AT_CLOSE) {
        send_simple(w, GUI_CLOSE, 0, 0, 0, 0);
    } else if(part == AT_CONTENT) {
        grab = i;
        send_simple(w, GUI_BUTTON, cx - w->x, cy - w->y, e->code, 1);
    }
}

static void mouse_events(input_event_t *ev, int n);

// Everything an input channel has; closed once seatd closed its end
static void read_input(mx_handle_t *h, int keyboard) {
    static input_msg_t m;
    int r = 0;
    while(*h != MX_HANDLE_INVALID && (r = input_read(*h, &m)) == 1) {
        if(m.type == INPUT_MSG_INFO) {
            if(!keyboard && m.info.type == INPUT_TYPE_MOUSE) {
                cx = m.info.x < 0 ? 0 : m.info.x >= (int) fb.width ? (int) fb.width - 1 : m.info.x;
                cy = m.info.y < 0 ? 0 : m.info.y >= (int) fb.height ? (int) fb.height - 1 : m.info.y;
                dirty = 1;
            }
        } else if(keyboard) {
            for(uint32_t i = 0; i < m.count; i++)
                if(m.ev[i].type == EV_KEY)
                    key_event(&m.ev[i]);
        } else {
            mouse_events(m.ev, (int) m.count);
        }
    }
    if(r < 0)
        seat_input_gone(h);
}

static void mouse_events(input_event_t *ev, int n) {
    int moved = 0;
    for(int i = 0; i < n; i++) {
        input_event_t *e = &ev[i];
        if(e->type == EV_REL && (e->code == REL_X || e->code == REL_Y)) {
            if(e->code == REL_X)
                cx += e->value;
            else
                cy += e->value;
            if(cx < 0) cx = 0;
            if(cy < 0) cy = 0;
            if(cx >= (int) fb.width) cx = fb.width - 1;
            if(cy >= (int) fb.height) cy = fb.height - 1;
            moved = 1;
        } else if(e->type == EV_SYN && moved) {
            motion();
            moved = 0;
            dirty = 1;
        } else if(e->type == EV_KEY) {
            if(moved) {
                motion();
                moved = 0;
            }
            button_event(e);
            dirty = 1;
        } else if(e->type == EV_REL && e->code == REL_WHEEL) {
            int part;
            int w = window_at(cx, cy, &part);
            if(w >= 0 && part == AT_CONTENT)
                send_simple(&wins[w], GUI_WHEEL, cx - wins[w].x, cy - wins[w].y, 0, e->value);
        }
    }
    if(moved) {
        motion();
        dirty = 1;
    }
}

/* ------------------------------------------------------------------------- */
/* Start                                                                     */
/* ------------------------------------------------------------------------- */

static int start_program(char *cmd) {
    static char copy[MAX_START][128];
    static int used = 0;
    if(used >= MAX_START)
        return -1;
    char *s = copy[used++];
    strncpy(s, cmd, 127);
    char *argv[16];
    int argc = 0;
    while(*s && argc < 15) {
        while(*s == ' ')
            *s++ = 0;
        if(*s == 0)
            break;
        argv[argc++] = s;
        while(*s && *s != ' ')
            s++;
    }
    argv[argc] = NULL;
    if(argc == 0)
        return -1;
    int pid = fork();
    if(pid == 0) {
        execvp(argv[0], argv);
        exit(127);
    }
    return pid;
}

// Wait set cookies besides the client numbers
#define W_LISTEN    (-1)
#define W_KBD       (-2)
#define W_MOUSE     (-3)
#define W_SEAT      (-4)

int main(int argc, char **argv) {
    int seconds = 0;
    char *wallpaper_path = NULL;
    char *programs[MAX_START];
    int nprog = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if(strcmp(argv[i], "-w") == 0 && i + 1 < argc)
            wallpaper_path = argv[++i];
        else if(nprog < MAX_START)
            programs[nprog++] = argv[i];
    }
    // The screen and the input devices: from seatd, shown at once
    if(seat_open(&seat, 0, 1) < 0) {
        printf("compositor: no seat: %s\n", strerror(errno));
        return 1;
    }
    seat_event_t se;
    while(1) {
        int r = seat_dispatch(&seat, &se);
        if(r < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
        if(r == 1 && se.type == SEAT_EV_ENABLE)
            break;
        if(r == 1 && se.type == SEAT_EV_DISABLE)
            seat_ack_disable(&seat);
        if(r == 0 && seat_poll(&seat, -1) < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
    }
    enabled = 1;
    if(seat.fb < 0 || ioctl(seat.fb, FBIOGET_INFO, &fb) < 0) {
        printf("compositor: /dev/fb: %s\n", strerror(errno));
        return 1;
    }
    fast32 = fb.bytes_per_pixel == 4 && fb.red_pos == 16 && fb.green_pos == 8 && fb.blue_pos == 0 &&
             fb.red_size == 8 && fb.green_size == 8 && fb.blue_size == 8;
    screen = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, seat.fb, 0);
    back = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    wallpaper = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(screen == MAP_FAILED || back == MAP_FAILED || wallpaper == MAP_FAILED) {
        printf("compositor: mmap: %s\n", strerror(errno));
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, GUI_SOCKET);
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    mx_handle_t ls_h = MX_HANDLE_INVALID;
    if(ls < 0 || bind(ls, (struct sockaddr *) &addr, sizeof(addr)) < 0 || listen(ls, MAX_CLIENTS) < 0 ||
       mx_handle_from_fd(ls, MX_RIGHT_WAIT, &ls_h) != MX_OK) {
        printf("compositor: %s: %s\n", GUI_SOCKET, strerror(errno));
        return 1;
    }
    if(seat.kbd == MX_HANDLE_INVALID && seat.mouse == MX_HANDLE_INVALID) {
        printf("compositor: no input devices\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    // The mouse's INFO (it comes with the first events) moves it to the kernel's pointer
    cx = fb.width / 2;
    cy = fb.height / 2;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = -1;
        clients[i].h = MX_HANDLE_INVALID;
    }
    // After listen(): a client that connects meanwhile waits for its answer instead
    // of finding nobody (decoding a big PNG takes a moment)
    load_wallpaper(wallpaper_path, argv[0]);
    for(int i = 0; i < nprog; i++)
        start_program(programs[i]);

    unsigned long end = seconds > 0 ? ticks() + seconds * 1000UL : 0, last = 0;
    int frames = 0;
    while(!quit && (end == 0 || ticks() < end)) {
        // seatd: shown again (new input descriptors) or left (stop drawing)
        int sr;
        while((sr = seat_dispatch(&seat, &se)) == 1) {
            if(se.type == SEAT_EV_ENABLE) {
                memset(&km, 0, sizeof(km));
                mods = 0;
                enabled = 1;
                dirty = 1;
            } else {
                enabled = 0;
                seat_ack_disable(&seat);
            }
        }
        if(sr < 0)
            break;
        // Level-triggered: what is ready now (an input channel seatd took away
        // is PEER_CLOSED: closed, the next ENABLE brings new ones)
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, ls_h, MX_SIGNAL_READABLE, (uint64_t) W_LISTEN);
        if(enabled && seat.kbd != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.kbd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_KBD);
        if(enabled && seat.mouse != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.mouse, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_MOUSE);
        if(seat_handle(&seat) != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat_handle(&seat), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SEAT);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].fd >= 0)
                mx_waitset_add(&ws, clients[i].h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) i);
        // At most a frame every 16 ms
        unsigned long now = ticks();
        int timeout = (dirty && enabled) ? (now - last >= 16 ? 0 : (int) (16 - (now - last))) : 500;
        if(seat.pending)
            timeout = 0;
        mx_wait_result_t res[4 + MAX_CLIENTS];
        uint32_t nres = 0;
        mx_status_t ws_st = mx_waitset_wait(&ws, MX_MSEC(timeout), res, 4 + MAX_CLIENTS, &nres);
        if(ws_st != MX_OK && ws_st != MX_ERR_TIMED_OUT && ws_st != MX_ERR_INTERRUPTED &&
           ws_st != MX_ERR_CANCELED)
            break;
        for(uint32_t k = 0; k < nres; k++) {
            int who = (int) (int64_t) res[k].cookie;
            if(who == W_LISTEN) {
                int c;
                while((c = accept(ls, NULL, NULL)) >= 0) {
                    int slot = -1;
                    for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
                        if(clients[i].fd < 0)
                            slot = i;
                    mx_handle_t h = MX_HANDLE_INVALID;
                    if(slot < 0 || mx_handle_from_fd(c, MX_RIGHT_WAIT, &h) != MX_OK) {
                        close(c);
                        continue;
                    }
                    fcntl(c, F_SETFD, FD_CLOEXEC);
                    clients[slot].fd = c;
                    clients[slot].h = h;
                }
            } else if(who == W_SEAT) {
                continue;       // read at the top of the loop
            } else if(who == W_KBD) {
                read_input(&seat.kbd, 1);
            } else if(who == W_MOUSE) {
                read_input(&seat.mouse, 0);
            } else if(clients[who].fd >= 0 && client_request(who) < 0) {
                int c = who;
                if(drag >= 0 && wins[drag].client == c) drag = -1;
                if(sizing >= 0 && wins[sizing].client == c) sizing = -1;
                if(grab >= 0 && wins[grab].client == c) grab = -1;
                if(hover >= 0 && wins[hover].client == c) hover = -1;
                drop_client(c);
            }
        }
        // Programs we started that ended
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        now = ticks();
        if(dirty && enabled && now - last >= 16) {
            compose();
            frames++;
            last = now;
            dirty = 0;
            for(int i = 0; i < MAX_WINDOWS; i++) {
                if(wins[i].used && wins[i].frame_wanted) {
                    wins[i].frame_wanted = 0;
                    send_simple(&wins[i], GUI_FRAME, 0, 0, 0, 0);
                }
            }
        }
    }

    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].fd >= 0)
            drop_client(i);
    mx_handle_close(ls_h);
    close(ls);
    // Give the started programs a moment to see the end
    for(int i = 0; i < 50; i++) {
        int status;
        if(waitpid(-1, &status, WNOHANG) < 0)
            break;
        msleep(10);
    }
    munmap(back, fb.size);
    munmap(wallpaper, fb.size);
    munmap(screen, fb.size);
    seat_close(&seat);      // seatd shows the consoles again
    printf("compositor: %d frames\n", frames);
    return 0;
}
