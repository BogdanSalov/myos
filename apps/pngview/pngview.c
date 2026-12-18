#include <gui_redraw.h>
/*
 * pngview: a small PNG image viewer.
 *
 * Usage: pngview <file.png>
 * F: fit image to window; 1: show at native pixel size; Q/Esc: close.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <png.h>
#include <gui.h>
#include <gui_text.h>
#include <gui_pixels.h>
#include <input.h>

#define BAR_H 26

static PngImage image;
static char *image_path;
static int fit_mode = 1;

static int load_png(char *path) {
    FILE *f = fopen(path, "rb");
    if(!f) {
        printf("pngview: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if(fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        printf("pngview: cannot seek %s\n", path);
        return -1;
    }
    long length = ftell(f);
    if(length <= 0 || (unsigned long) length > 128UL * 1024UL * 1024UL) {
        fclose(f);
        printf("pngview: invalid or too large file\n");
        return -1;
    }
    rewind(f);
    uint8_t *data = malloc((size_t) length);
    if(!data) {
        fclose(f);
        printf("pngview: out of memory\n");
        return -1;
    }
    size_t got = fread(data, 1, (size_t) length, f);
    fclose(f);
    if(got != (size_t) length) {
        free(data);
        printf("pngview: cannot read complete file\n");
        return -1;
    }

    int rc = png_decode(data, got, &image);
    free(data);
    if(rc != PNG_OK) {
        printf("pngview: %s: %s\n", path, png_strerror(rc));
        return -1;
    }
    return 0;
}

static void draw(gui_window_t *win) {
    int width = win->canvas.width;
    int height = win->canvas.height;
    int view_w = width;
    int view_h = height - BAR_H * 2;
    if(view_h < 1)
        view_h = 1;

    gui_canvas_fill(&win->canvas, 0, 0, width, height, 0x202020);
    gui_canvas_fill(&win->canvas, 0, 0, width, BAR_H, 0x30343B);
    gui_canvas_fill(&win->canvas, 0, height - BAR_H, width, BAR_H, 0x30343B);

    uint32_t scale = 65536;
    if(fit_mode) {
        uint32_t sx = (uint32_t) (((uint64_t) view_w << 16) / image.width);
        uint32_t sy = (uint32_t) (((uint64_t) view_h << 16) / image.height);
        scale = sx < sy ? sx : sy;
        if(scale > 65536)
            scale = 65536; /* do not enlarge small images */
        if(scale == 0)
            scale = 1;
    }

    int draw_w = (int) (((uint64_t) image.width * scale) >> 16);
    int draw_h = (int) (((uint64_t) image.height * scale) >> 16);
    if(draw_w < 1) draw_w = 1;
    if(draw_h < 1) draw_h = 1;
    int ox = (width - draw_w) / 2;
    int oy = BAR_H + (view_h - draw_h) / 2;

    /* Checkerboard and image pixels are restricted to the image viewport. */
    int clipped = gui_canvas_clip_push(&win->canvas, 0, BAR_H, width, view_h) == 0;
    for(int y = BAR_H; y < height - BAR_H; y += 16) {
        int tile_h = height - BAR_H - y;
        if(tile_h > 16) tile_h = 16;
        for(int x = 0; x < width; x += 16) {
            uint32_t c = (((x / 16) + (y / 16)) & 1) ? 0x454545 : 0x383838;
            gui_canvas_fill(&win->canvas, x, y, 16, tile_h, c);
        }
    }
    if(clipped)
        gui_rgba_scale(&win->canvas, NULL, NULL, (gui_rect_t){ox, oy, draw_w, draw_h},
                       image.rgba, image.width, (gui_rect_t){0, 0, image.width, image.height});
    if(clipped)
        gui_canvas_clip_pop(&win->canvas);

    char info[128];
    snprintf(info, sizeof(info), "%s  (%u x %u)", image_path, image.width, image.height);
    gui_canvas_text(&win->canvas, 8, 8, info, 0xFFFFFF, 1);
    snprintf(info, sizeof(info), "%s   F: fit   1: actual size   Q: close",
             fit_mode ? "Fit" : "100%");
    gui_canvas_text(&win->canvas, 8, height - BAR_H + 8, info, 0xD8D8D8, 1);
}

int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: pngview <file.png>\n");
        return 1;
    }
    image_path = argv[1];
    if(load_png(image_path) < 0)
        return 1;

    if(gui_connect() < 0) {
        printf("pngview: cannot connect to GUI compositor\n");
        png_free(&image);
        return 1;
    }

    char title[GUI_TITLE_LEN];
    snprintf(title, sizeof(title), "PNG: %s", image_path);
    gui_window_t *win = gui_create(title, 800, 600, 0);
    if(!win) {
        printf("pngview: cannot create window: %s\n", strerror(errno));
        gui_disconnect();
        png_free(&image);
        return 1;
    }

    gui_redraw_t redraw = { .full = 1 };
    while(1) {
        gui_redraw_run(&redraw, win, draw);

        gui_event_t ev;
        int r = gui_event(&ev, gui_redraw_pending(&redraw) && !win->frame_pending ? 16 : -1);
        if(r < 0)
            break;
        if(r == 0)
            continue;
        if(ev.win != win->id)
            continue;

        if(ev.type == GUI_CLOSE) {
            break;
        } else if(ev.type == GUI_RESIZE) {
            if(gui_resize(win, ev.w, ev.h) == 0)
                gui_redraw_all(&redraw);
        } else if(ev.type == GUI_KEY && ev.value != 0) {
            if(ev.ch == 'q' || ev.ch == 'Q' || ev.ch == 27) {
                break;
            } else if(ev.ch == 'f' || ev.ch == 'F') {
                fit_mode = 1;
                gui_redraw_all(&redraw);
            } else if(ev.ch == '1') {
                fit_mode = 0;
                gui_redraw_all(&redraw);
            }
        }
    }

    gui_destroy(win);
    gui_disconnect();
    png_free(&image);
    return 0;
}
