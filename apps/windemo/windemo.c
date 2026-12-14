/*
 * windemo: a client of the compositor (include/lib/gui.h)
 *
 *   windemo [n]     a window numbered n (its color; default: by pid), until it is closed
 *
 * Draws an animation in its window, frame by frame as the compositor shows
 * them. Shows the keys typed into it, marks mouse clicks, follows resizes.
 * Space pauses the animation; the close button or Alt+F4 ends it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <gui.h>
#include <lib/gui_draw.h>
#include <lib/gui_text.h>
#include <input.h>

static const uint32_t colors[] = { 0xD05050, 0x50B060, 0x5080D0, 0xD0A040, 0xA060C0, 0x40B0B0 };

static char typed[64];
static int clicks[16][2], nclicks = 0;
static int mx = -1, my = -1;
static int focused = 0;

static void draw(gui_window_t *w, int idx, int t) {
    uint32_t base = colors[idx % 6];
    int br = (base >> 16) & 0xFF, bg = (base >> 8) & 0xFF, bb = base & 0xFF;
    for(int y = 0; y < w->canvas.height; y++) {
        uint32_t *row = w->canvas.pixels + y * w->canvas.width;
        int shade = 150 + 105 * y / w->canvas.height;
        for(int x = 0; x < w->canvas.width; x++) {
            int k = ((x + y + t * 2) / 14) & 1 ? 255 : 170;
            row[x] = (uint32_t) ((br * k / 255 * shade / 255) << 16 | (bg * k / 255 * shade / 255) << 8 |
                                 (bb * k / 255 * shade / 255));
        }
    }
    // A ball on a circle
    int r = (w->canvas.width < w->canvas.height ? w->canvas.width : w->canvas.height) / 3;
    int bx = w->canvas.width / 2 + (int) (r * cos(t * 0.05)), by = w->canvas.height / 2 + (int) (r * sin(t * 0.05));
    for(int y = -12; y <= 12; y++)
        for(int x = -12; x <= 12; x++)
            if(x * x + y * y <= 144)
                gui_canvas_fill(&w->canvas, bx + x, by + y, 1, 1, 0xFFFFFF);
    for(int i = 0; i < nclicks; i++)
        gui_canvas_fill(&w->canvas, clicks[i][0] - 3, clicks[i][1] - 3, 7, 7, 0x000000);
    char line[80];
    snprintf(line, sizeof(line), "%dx%d %s", w->canvas.width, w->canvas.height, focused ? "focused" : "");
    gui_canvas_text(&w->canvas, 8, 8, line, 0xFFFFFF, 1);
    if(mx >= 0) {
        snprintf(line, sizeof(line), "mouse %d,%d", mx, my);
        gui_canvas_text(&w->canvas, 8, 20, line, 0xFFFFFF, 1);
    }
    gui_canvas_fill(&w->canvas, 0, w->canvas.height - 26, w->canvas.width, 26, 0x202020);
    gui_canvas_text(&w->canvas, 6, w->canvas.height - 21, typed, 0xFFFFFF, 2);
}

int main(int argc, char **argv) {
    int idx = argc > 1 ? atoi(argv[1]) : getpid() % 6;
    char title[32];
    snprintf(title, sizeof(title), "Demo %d", idx);
    gui_window_t *w = gui_create(title, 360 + 40 * (idx % 3), 240 + 30 * (idx % 2), 0);
    if(w == NULL) {
        printf("windemo: %s\n", strerror(errno));
        return 1;
    }
    int t = idx * 30, paused = 0, redraw = 1;
    while(1) {
        gui_event_t ev;
        int r = gui_event(&ev, (paused || w->frame_pending) && !redraw ? -1 : 16);
        if(r < 0)
            break;      // the compositor ended
        if(r == 1) {
            switch(ev.type) {
                case GUI_CLOSE:
                    gui_destroy(w);
                    gui_disconnect();
                    return 0;
                case GUI_RESIZE:
                    gui_resize(w, ev.w, ev.h);
                    redraw = 1;
                    break;
                case GUI_KEY:
                    if(ev.value == 1 && ev.ch == ' ')
                        paused = !paused;
                    if(ev.value != 0 && ev.ch >= 32 && ev.ch < 127) {
                        int n = strlen(typed);
                        if(n >= (int) sizeof(typed) - 1) {
                            for(int i = 0; i < n; i++)
                                typed[i] = typed[i + 1];
                            n--;
                        }
                        typed[n] = (char) ev.ch;
                        typed[n + 1] = 0;
                    } else if(ev.value != 0 && ev.ch == '\b' && typed[0]) {
                        typed[strlen(typed) - 1] = 0;
                    }
                    redraw = 1;
                    break;
                case GUI_BUTTON:
                    if(ev.value == 1 && ev.code == BTN_LEFT) {
                        clicks[nclicks % 16][0] = ev.x;
                        clicks[nclicks % 16][1] = ev.y;
                        if(nclicks < 16)
                            nclicks++;
                    }
                    redraw = 1;
                    break;
                case GUI_MOTION:
                    mx = ev.x;
                    my = ev.y;
                    redraw = 1;
                    break;
                case GUI_FOCUS:
                    focused = ev.value;
                    redraw = 1;
                    break;
            }
        }
        if(!w->frame_pending && (redraw || !paused)) {
            if(!paused)
                t++;
            draw(w, idx, t);
            gui_damage(w, 0, 0, 0, 0);
            redraw = 0;
        }
    }
    gui_disconnect();
    return 0;
}
