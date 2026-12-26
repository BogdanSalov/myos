#include "view.h"

#include <gui_symbols.h>
#include <gui_text.h>
#include <string.h>

#define LINES 8

/* --- Text ----------------------------------------------------------------- */

/* Readable on any picture: with a black edge */
static void edged_text(gui_renderer_t *renderer, int x, int y, int width, const char *text, uint32_t color,
                       int scale) {
    int d = (scale + 1) / 2;
    for(int dy = -d; dy <= d; dy += d)
        for(int dx = -d; dx <= d; dx += d)
            if(dx || dy)
                gui_render_text_clipped(renderer, x + dx, y + dy, width, text, 0x000000, scale);
    gui_render_text_clipped(renderer, x, y, width, text, color, scale);
}

/* Breaks text into lines that fit, at spaces; they are written to buffer */
static int break_lines(const char *text, int width, int scale, char *buffer, size_t size, char **line) {
    int count = 0;
    char *out = buffer, *end = buffer + size;
    while(*text && count < LINES) {
        size_t n = strcspn(text, "\n"), take = n;
        if(n >= (size_t)(end - out))
            break;
        memcpy(out, text, n);
        out[n] = 0;
        while(gui_text_width(out, scale) > width) {
            char *space = strrchr(out, ' ');
            if(!space || space == out)
                break;
            *space = 0;
            take = (size_t)(space - out) + 1;
        }
        line[count++] = out;
        out += strlen(out) + 1;
        text += take;
        if(take == n && *text == '\n')
            text++;
    }
    return count;
}

static void paint_text(gui_renderer_t *renderer, gui_rect_t r, const char *text) {
    char buffer[SUBTITLE_TEXT + LINES], *line[LINES];
    int scale = (r.h + 210) / 270;
    scale = scale < 1 ? 1 : scale;
    int width = r.w - r.w / 10, step = scale * 15;
    int count = break_lines(text, width, scale, buffer, sizeof(buffer), line);
    int y = r.y + r.h - r.h / 24 - count * step;
    for(int i = 0; i < count; i++, y += step) {
        int w = gui_text_width(line[i], scale);
        edged_text(renderer, r.x + (r.w - w) / 2, y, w + scale, line[i], 0xFFFFFF, scale);
    }
}

/* --- The picture ---------------------------------------------------------- */

static gui_rect_t picture_area(const screen_t *s, gui_rect_t r) {
    if(s->width <= 0 || s->height <= 0 || r.w <= 0 || r.h <= 0)
        return (gui_rect_t){r.x, r.y, 0, 0};
    int w, h;
    picture_fit(s->width, s->height, r.w, r.h, &w, &h);
    return (gui_rect_t){r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h};
}

gui_rect_t screen_picture_area(screen_t *s) {
    return picture_area(s, gui_widget_window_bounds(&s->widget));
}

static void paint_subtitles(const screen_t *s, gui_renderer_t *renderer, gui_rect_t r, gui_rect_t area) {
    for(int i = 0; i < s->subtitles->images; i++) {
        const subtitle_t *t = &s->subtitles->image[i];
        gui_rect_t to = {area.x + t->x * area.w / t->of_width, area.y + t->y * area.h / t->of_height,
                         t->width * area.w / t->of_width, t->height * area.h / t->of_height};
        gui_render_image(renderer, to, t->rgba, (uint32_t)t->width, (gui_rect_t){0, 0, t->width, t->height});
    }
    r.h -= s->covered;
    if(s->subtitles->text[0])
        paint_text(renderer, r, s->subtitles->text);
}

static void screen_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    (void)state;
    const screen_t *s = (const screen_t *)widget;
    gui_rect_t area = picture_area(s, r);
    if(s->picture && area.w > 0) {
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y, r.w, area.y - r.y}, 0);
        gui_render_fill(renderer, (gui_rect_t){r.x, area.y + area.h, r.w, r.y + r.h - area.y - area.h}, 0);
        gui_render_fill(renderer, (gui_rect_t){r.x, area.y, area.x - r.x, area.h}, 0);
        gui_render_fill(renderer, (gui_rect_t){area.x + area.w, area.y, r.x + r.w - area.x - area.w, area.h}, 0);
        gui_render_pixels(renderer, area, s->picture->pixels, (uint32_t)s->picture->width,
                          (gui_rect_t){0, 0, s->picture->width, s->picture->height});
    } else {
        gui_render_fill(renderer, r, 0);
    }
    if(s->note)
        gui_symbol_draw(renderer, GUI_SYMBOL_NOTE, r.x + r.w / 2 - 40, r.y + r.h / 2 - 60, 80, 0x6F8FC4);
    if(s->subtitles)
        paint_subtitles(s, renderer, r, area);
    if(s->message[0]) {
        int w = gui_text_width(s->message, 1), room = r.w - 24;
        int x = w < room ? r.x + (r.w - w) / 2 : r.x + 12;
        gui_render_text(renderer, x, r.y + r.h / 2 + (s->note ? 36 : -8), room, s->message,
                        s->message_bad ? C_RED : C_MUTED, 1);
    }
    if(s->notice[0])
        edged_text(renderer, r.x + 16, r.y + 12, r.w - 32, s->notice, 0xFFFFFF, r.h >= 400 ? 2 : 1);
}

static int screen_event(gui_widget_t *widget, const gui_event_t *ev) {
    return ((screen_t *)widget)->event(ev);
}

void screen_init(screen_t *s, int (*event)(const gui_event_t *)) {
    static const gui_widget_ops_t ops = { .paint = screen_paint, .event = screen_event, .ignores_state = 1 };
    *s = (screen_t){ .event = event };
    gui_widget_init(&s->widget, &ops, (gui_rect_t){0});
}

/* --- The bar -------------------------------------------------------------- */

static void bar_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    static const uint8_t glass[4] = { 0x12, 0x17, 0x20, 0xC8 };
    (void)state;
    if(((bar_t *)widget)->over) {
        gui_render_image(renderer, r, glass, 1, (gui_rect_t){0, 0, 1, 1});
    } else {
        gui_render_fill(renderer, r, C_PANEL);
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y, r.w, 1}, C_LINE);
    }
}

/* What is pressed between the controls doesn't get to the picture */
static int bar_event(gui_widget_t *widget, const gui_event_t *ev) {
    (void)widget;
    return ev->type == GUI_BUTTON;
}

void bar_init(bar_t *b) {
    static const gui_widget_ops_t ops = { .paint = bar_paint, .event = bar_event, .ignores_state = 1 };
    *b = (bar_t){0};
    gui_widget_init(&b->widget, &ops, (gui_rect_t){0});
}
