/*
 * screenshot: a picture of the desktop as a PNG file
 *
 *   screenshot [-a] [file.png]
 *
 * The compositor draws the picture (gui_capture: the windows without the
 * pointer). -a: an area of it, selected with the mouse on the picture itself,
 * shown over the whole screen, so that open menus and running animations stay
 * as they were. Without a file it goes to $HOME/Pictures, named by the time.
 *
 * The shell starts it for Print Screen (all) and Shift+Print Screen (-a).
 * Prints the file's path. Exit code: 0 saved, 1 failed, 2 wrong arguments,
 * 3 the selection was cancelled (system/core/shell/screenshot.c reads it).
 */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <gui.h>
#include <gui_redraw.h>
#include <gui_regions.h>
#include <gui_text.h>
#include <image.h>
#include <input.h>

enum { EXIT_SAVED, EXIT_FAILED, EXIT_USAGE, EXIT_CANCELLED };

#define MIN_AREA    3           // less in both directions: a click, not a selection
#define LINE        2           // the frame around the selection
#define LABEL_W     96          // its size, next to it
#define LABEL_H     20
#define HINT_W      480
#define HINT_H      32
#define HINT_Y      24
#define C_LINE      0x4D8DFF
#define C_BOX       0x202838
#define C_TEXT      0xEDF2FA

static gui_buffer_t shot;       // the whole screen
static gui_rect_t area;         // selected so far, w = 0: nothing

static gui_rect_t hint_box(void) {
    int w = HINT_W < shot.w ? HINT_W : shot.w;
    return (gui_rect_t){(shot.w - w) / 2, HINT_Y, w, HINT_H};
}

// Above the selection's top left corner, or inside where there is no room
static gui_rect_t label_box(gui_rect_t a) {
    int x = a.x + LABEL_W <= shot.w ? a.x : shot.w - LABEL_W;
    int y = a.y >= LABEL_H + LINE ? a.y - LABEL_H - LINE : a.y;
    return (gui_rect_t){x < 0 ? 0 : x, y, LABEL_W, LABEL_H};
}

static void dim(uint32_t *to, const uint32_t *from, int n) {
    for(int i = 0; i < n; i++)
        to[i] = (from[i] >> 1) & 0x7F7F7F;
}

static void draw(gui_window_t *win) {
    gui_canvas_t *c = &win->canvas;
    gui_rect_t clip = c->clip_stack[c->clip_depth - 1];
    for(int y = clip.y; y < clip.y + clip.h; y++) {
        const uint32_t *from = shot.pixels + (size_t) y * shot.w;
        uint32_t *to = c->pixels + (size_t) y * c->stride;
        gui_rect_t bright = {0};
        if(area.w && y >= area.y && y < area.y + area.h)
            bright = gui_render_intersect(clip, area);
        if(bright.w <= 0) {
            dim(to + clip.x, from + clip.x, clip.w);
            continue;
        }
        int end = bright.x + bright.w;
        dim(to + clip.x, from + clip.x, bright.x - clip.x);
        memcpy(to + bright.x, from + bright.x, (size_t) bright.w * 4);
        dim(to + end, from + end, clip.x + clip.w - end);
    }
    if(!area.w) {
        gui_rect_t h = hint_box();
        gui_fill(win, h.x, h.y, h.w, h.h, C_BOX);
        gui_canvas_text_ellipsized(c, h.x + 12, h.y + 10, h.w - 24,
                                   "Drag to select an area.  Enter: whole screen.  Esc: cancel",
                                   C_TEXT, 1);
        return;
    }
    gui_fill(win, area.x - LINE, area.y - LINE, area.w + 2 * LINE, LINE, C_LINE);
    gui_fill(win, area.x - LINE, area.y + area.h, area.w + 2 * LINE, LINE, C_LINE);
    gui_fill(win, area.x - LINE, area.y, LINE, area.h, C_LINE);
    gui_fill(win, area.x + area.w, area.y, LINE, area.h, C_LINE);
    char text[32];
    snprintf(text, sizeof(text), "%d x %d", area.w, area.h);
    gui_rect_t l = label_box(area);
    gui_fill(win, l.x, l.y, l.w, l.h, C_BOX);
    gui_canvas_text_ellipsized(c, l.x + 6, l.y + 4, l.w - 12, text, C_TEXT, 1);
}

static gui_rect_t framed(gui_rect_t a) {
    return (gui_rect_t){a.x - LINE, a.y - LINE, a.w + 2 * LINE, a.h + 2 * LINE};
}

// What draw() puts on the picture besides the area and its frame
static gui_rect_t text_box(gui_rect_t a) {
    return a.w ? label_box(a) : hint_box();
}

// What differs between the picture with the area old and the one with the area now: the
// texts and the strips around the part that is selected in both
static void area_changed(gui_redraw_t *dirty, const gui_window_t *win, gui_rect_t old, gui_rect_t now) {
    gui_redraw_add(dirty, win, text_box(old));
    gui_redraw_add(dirty, win, text_box(now));
    gui_rect_t both = old.w && now.w ? gui_render_intersect(old, now) : (gui_rect_t){0};
    if(both.w <= 0 || both.h <= 0) {
        if(old.w)
            gui_redraw_add(dirty, win, framed(old));
        if(now.w)
            gui_redraw_add(dirty, win, framed(now));
        return;
    }
    gui_rect_t all = gui_region_bounds(framed(old), framed(now));
    int right = both.x + both.w, bottom = both.y + both.h;
    gui_redraw_add(dirty, win, (gui_rect_t){all.x, all.y, all.w, both.y - all.y});
    gui_redraw_add(dirty, win, (gui_rect_t){all.x, bottom, all.w, all.y + all.h - bottom});
    gui_redraw_add(dirty, win, (gui_rect_t){all.x, both.y, both.x - all.x, both.h});
    gui_redraw_add(dirty, win, (gui_rect_t){right, both.y, all.x + all.w - right, both.h});
}

static int limit(int v, int max) {
    return v < 0 ? 0 : v > max ? max : v;
}

// From the pixel where the button was pressed to the one under the pointer, both in it
static gui_rect_t span(int x0, int y0, int x1, int y1) {
    x1 = limit(x1, shot.w - 1);
    y1 = limit(y1, shot.h - 1);
    int x = x0 < x1 ? x0 : x1, y = y0 < y1 ? y0 : y1;
    return (gui_rect_t){x, y, abs(x1 - x0) + 1, abs(y1 - y0) + 1};
}

static int no_window(void) {
    fprintf(stderr, "screenshot: no window: %s\n", strerror(errno));
    return EXIT_FAILED;
}

// The user selects area: 0, else the exit code. The shell knows the window by its title
static int select_area(void) {
    gui_window_t *win = gui_create("Screenshot", shot.w, shot.h, GUI_FLAG_NODECOR | GUI_FLAG_NORESIZE);
    if(!win)
        return no_window();
    // Drawn before it covers the screen: the first text waits for the font
    draw(win);
    if(gui_set_fullscreen(win, 1) < 0 || gui_damage(win, 0, 0, 0, 0) < 0)
        return no_window();
    gui_redraw_t dirty = {0};
    gui_rect_t drawn = area;
    int pressed = 0, x0 = 0, y0 = 0;
    for(;;) {
        // Compared once per frame, however often the mouse moved since the last one
        if(!win->frame_pending && memcmp(&drawn, &area, sizeof(area)) != 0) {
            area_changed(&dirty, win, drawn, area);
            drawn = area;
        }
        gui_event_t ev;
        int r = gui_redraw_run(&dirty, win, draw) < 0 ? -1 : gui_event(&ev, -1);
        if(r < 0)
            return no_window();
        if(r == 0)                      // interrupted: nothing in ev
            continue;
        switch(ev.type) {
            case GUI_CLOSE:
                return EXIT_CANCELLED;
            case GUI_KEY:
                if(ev.value == 1 && ev.code == KC_ESC)
                    return EXIT_CANCELLED;
                if(ev.value == 1 && (ev.code == KC_ENTER || ev.code == KC_KPENTER)) {
                    area = (gui_rect_t){0, 0, shot.w, shot.h};
                    return 0;
                }
                break;
            case GUI_BUTTON:
                if(ev.code == BTN_RIGHT && ev.value)
                    return EXIT_CANCELLED;
                if(ev.code != BTN_LEFT)
                    break;
                if(ev.value) {
                    pressed = 1;
                    x0 = limit(ev.x, shot.w - 1);
                    y0 = limit(ev.y, shot.h - 1);
                } else if(pressed) {
                    pressed = 0;
                    gui_rect_t a = span(x0, y0, ev.x, ev.y);
                    area = a.w >= MIN_AREA || a.h >= MIN_AREA ? a : (gui_rect_t){0};
                    if(area.w)
                        return 0;
                }
                break;
            case GUI_MOTION:
                if(pressed)
                    area = span(x0, y0, ev.x, ev.y);
                break;
        }
    }
}

// path = the text and what it is made of: 0, or -1 if it doesn't fit
static int make_path(char *path, size_t size, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(path, size, format, args);
    va_end(args);
    if(n >= 0 && (size_t) n < size)
        return 0;
    errno = ENAMETOOLONG;
    return -1;
}

// A new file in $HOME/Pictures, named by the time of the picture, its path in path; -1: errno
static int new_picture(char *path, size_t size, time_t taken) {
    const char *home = getenv("HOME");
    char stamp[32], again[8] = "";
    if(!home || strcmp(home, "/") == 0)
        home = "";
    if(make_path(path, size, "%s/Pictures", home) < 0 || (mkdir(path, 0755) < 0 && errno != EEXIST))
        return -1;
    strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", localtime(&taken));
    for(int n = 2; ; n++) {
        if(make_path(path, size, "%s/Pictures/Screenshot_%s%s.png", home, stamp, again) < 0)
            return -1;
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if(fd >= 0 || errno != EEXIST || n == 100)
            return fd;
        snprintf(again, sizeof(again), "_%d", n);       // more than one in a second
    }
}

static int write_all(int fd, const uint8_t *data, size_t size) {
    while(size > 0) {
        ssize_t n = write(fd, data, size);
        if(n < 0 && errno == EINTR)
            continue;
        if(n <= 0) {
            if(n == 0)
                errno = ENOSPC;
            return -1;
        }
        data += n;
        size -= (size_t) n;
    }
    return 0;
}

// The PNG is ready before the file is opened: running out of memory leaves an old file alone, and
// one big write costs a file system much less than many small ones
static int save(const char *file, time_t taken) {
    uint8_t *png;
    size_t size;
    int r = image_encode_png(shot.pixels + (size_t) area.y * shot.w + area.x, area.w, area.h, shot.w, &png, &size);
    if(r != IMAGE_OK) {
        fprintf(stderr, "screenshot: %s\n", image_strerror(r));
        return EXIT_FAILED;
    }
    char path[512] = "";
    int fd = file ? open(file, O_WRONLY | O_CREAT | O_TRUNC, 0644) : new_picture(path, sizeof(path), taken);
    if(!file)
        file = path;
    int error = 0;
    if(fd < 0)
        error = errno;
    else {
        struct stat st;
        int regular = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
        if(write_all(fd, png, size) < 0)
            error = errno;
        if(close(fd) < 0 && !error)
            error = errno;
        if(error && regular)
            unlink(file);               // half a picture is of no use
    }
    free(png);
    if(error) {
        fprintf(stderr, "screenshot: %s: %s\n", file, strerror(error));
        return EXIT_FAILED;
    }
    printf("%s\n", file);
    return EXIT_SAVED;
}

int main(int argc, char **argv) {
    const char *file = NULL;
    int select = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-a") == 0)
            select = 1;
        else if(argv[i][0] != '-' && !file)
            file = argv[i];
        else {
            fprintf(stderr, "usage: screenshot [-a] [file.png]\n"
                            "  -a  select an area with the mouse\n"
                            "Without a file: $HOME/Pictures/Screenshot_<time>.png\n");
            return EXIT_USAGE;
        }
    }
    if(gui_connect() < 0) {
        fprintf(stderr, "screenshot: no desktop: %s\n", strerror(errno));
        return EXIT_FAILED;
    }
    int w, h;
    gui_screen_size(&w, &h);
    if(gui_capture(0, 0, w, h, &shot) < 0) {
        fprintf(stderr, "screenshot: %s\n", strerror(errno));
        return EXIT_FAILED;
    }
    time_t taken = time(NULL);
    area = (gui_rect_t){0, 0, select ? 0 : w, select ? 0 : h};
    int r = select ? select_area() : 0;
    gui_disconnect();                   // the desktop is back while the file is written
    return r ? r : save(file, taken);
}
