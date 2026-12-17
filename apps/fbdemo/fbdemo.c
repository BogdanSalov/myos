/*
 * fbdemo: an animation in a window of the compositor (lib/libgui/include/gui.h)
 *
 *   fbdemo           in a window, for 10 seconds
 *   fbdemo -f [sec]  on the whole screen (asked from the compositor), for sec seconds
 *   fbdemo info      only prints the size and pixel format of /dev/fb
 *
 * Everything goes through the compositor: the program draws into its window
 * buffer and asks for the whole screen with GUI_FULLSCREEN (F11 switches); the
 * compositor decides, gives it the size of the screen and then copies only
 * this buffer to the screen. Start it from the compositor (compositor fbdemo,
 * or from a term window).
 *
 * The mouse: a left click puts the square under the pointer, the right click
 * stops or starts it, the wheel changes its size; Esc or q ends the demo.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <fb.h>
#include <gui.h>
#include <input.h>

static gui_window_t *win;

static void rect(int x, int y, int w, int h, uint32_t rgb) {
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > win->canvas.width) w = win->canvas.width - x;
    if(y + h > win->canvas.height) h = win->canvas.height - y;
    for(int j = 0; j < h; j++) {
        uint32_t *line = win->canvas.pixels + (y + j) * win->canvas.stride + x;
        for(int i = 0; i < w; i++)
            line[i] = rgb;
    }
}

// A gradient that slowly shifts with t: red across, green down (up and down: no seam)
static void background(int t) {
    for(int y = 0; y < win->canvas.height; y++) {
        uint32_t g = (y * 255 / win->canvas.height + t * 2) & 0x1FF;
        if(g > 255)
            g = 511 - g;
        uint32_t row = g << 8 | 0x60;
        uint32_t *line = win->canvas.pixels + y * win->canvas.stride;
        for(int x = 0; x < win->canvas.width; x++)
            line[x] = ((uint32_t) (x * 255 / win->canvas.width) << 16) | row;
    }
}

static int info() {
    fb_info_t fb;
    int fd = open("/dev/fb", O_RDONLY);      // read only: nobody's screen is taken
    if(fd < 0 || ioctl(fd, FBIOGET_INFO, &fb) < 0) {
        printf("fbdemo: /dev/fb: %s\n", strerror(errno));
        return 1;
    }
    printf("%ux%u, %u bpp, pitch %u, %lu bytes at 0x%lx\n", fb.width, fb.height, fb.bpp, fb.pitch,
           (unsigned long) fb.size, (unsigned long) fb.phys);
    printf("red %u:%u green %u:%u blue %u:%u\n", fb.red_pos, fb.red_size, fb.green_pos,
           fb.green_size, fb.blue_pos, fb.blue_size);
    close(fd);
    return 0;
}

int main(int argc, char **argv) {
    int full = 0, seconds = 10, i = 1;
    if(argc > 1 && strcmp(argv[1], "info") == 0)
        return info();
    if(i < argc && strcmp(argv[i], "-f") == 0) {
        full = 1;
        i++;
    }
    if(i < argc && atoi(argv[i]) > 0)
        seconds = atoi(argv[i]);

    win = gui_create("fbdemo (F11: full screen)", 640, 400, 0);
    if(win == NULL) {
        printf("fbdemo: no compositor (%s): start it with \"compositor fbdemo\"\n", strerror(errno));
        return 1;
    }
    if(full)
        gui_set_fullscreen(win, 1);

    int size = win->canvas.height / 5;
    int x = win->canvas.width / 3, y = win->canvas.height / 4, dx = 5, dy = 4, moving = 1;
    int frames = 0, quit = 0, fullscreen = 0;
    unsigned long end = ticks() + seconds * 1000UL;
    while(ticks() < end && !quit) {
        // Draw when the last frame is on the screen (the compositor's pace)
        if(!win->frame_pending) {
            background(frames);
            rect(x + 8, y + 8, size, size, 0x202020);       // shadow
            rect(x, y, size, size, 0xFFD040);
            rect(x + size / 4, y + size / 4, size / 2, size / 2, 0xE04020);
            gui_damage(win, 0, 0, 0, 0);
            frames++;
            if(moving) {
                x += dx;
                y += dy;
            }
            if(x < 0) { x = 0; dx = dx < 0 ? -dx : dx; }
            if(y < 0) { y = 0; dy = dy < 0 ? -dy : dy; }
            if(x + size > win->canvas.width) { x = win->canvas.width - size; dx = dx > 0 ? -dx : dx; }
            if(y + size > win->canvas.height) { y = win->canvas.height - size; dy = dy > 0 ? -dy : dy; }
        }
        gui_event_t ev;
        int r = gui_event(&ev, 16);
        if(r < 0)
            break;          // the compositor ended
        if(r == 0)
            continue;
        switch(ev.type) {
            case GUI_KEY:
                if(ev.value == 1 && (ev.code == KC_ESC || ev.code == KC_Q))
                    quit = 1;
                else if(ev.value == 1 && ev.code == KC_F11)
                    gui_set_fullscreen(win, !fullscreen);
                break;
            case GUI_STATE:
                fullscreen = (ev.value & GUI_STATE_FULLSCREEN) != 0;
                break;
            case GUI_RESIZE:
                if(gui_resize(win, ev.w, ev.h) == 0) {
                    size = win->canvas.height / 5;
                    if(x + size > win->canvas.width) x = 0;
                    if(y + size > win->canvas.height) y = 0;
                }
                break;
            case GUI_BUTTON:
                if(ev.value == 1 && ev.code == BTN_LEFT) {
                    x = ev.x - size / 2;
                    y = ev.y - size / 2;
                } else if(ev.value == 1 && ev.code == BTN_RIGHT) {
                    moving = !moving;
                }
                break;
            case GUI_WHEEL:
                size += ev.value * 8;
                if(size < 16) size = 16;
                if(size > win->canvas.height / 2) size = win->canvas.height / 2;
                break;
            case GUI_CLOSE:
                quit = 1;
                break;
        }
    }
    gui_destroy(win);
    gui_disconnect();
    printf("fbdemo: %d frames\n", frames);
    return 0;
}
