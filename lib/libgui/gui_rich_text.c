/* Read-only styled UTF-8 text with word wrapping. */
#include <gui_rich_text.h>
#include <gui_text.h>
#include <limits.h>
#include <string.h>

static int scale_of(const gui_rich_span_t *s) { return s->scale < 1 ? 1 : s->scale > 8 ? 8 : s->scale; }

static int unit(const char *p) {
    unsigned char c = (unsigned char)*p;
    int n = c >= 0xF0 && c <= 0xF4 ? 4 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xC2 && c <= 0xDF ? 2 : 1;
    for(int i = 1; i < n; i++)
        if(((unsigned char)p[i] & 0xC0) != 0x80) return 1;
    return n;
}

static int measure(char *buf, const char *p, int n, int scale) {
    memcpy(buf, p, (size_t)n);
    buf[n] = 0;
    int w = gui_text_width(buf, scale);
    return w > 0 ? w : 0;
}

static int layout(const gui_rich_text_t *t, int width, gui_renderer_t *r, gui_rect_t bounds) {
    if(width <= 0 || !t->count) return 0;
    int line = 16;
    for(int i = 0; i < t->count; i++)
        if(scale_of(&t->spans[i]) * 16 > line) line = scale_of(&t->spans[i]) * 16;
    int x = 0;
    int64_t y = 0;
    int any = 0;
    for(int i = 0; i < t->count; i++) {
        const gui_rich_span_t *s = &t->spans[i];
        int scale = scale_of(s);
        const char *p = s->text;
        if(!p) continue;
        while(*p) {
            any = 1;
            if(r && y >= bounds.h) return (int)y;
            if(*p == '\n') {
                if(y > INT_MAX - line) return INT_MAX;
                x = 0; y += line; p++; continue;
            }
            if(*p == '\r') { p++; continue; }
            int space = *p == ' ' || *p == '\t';
            const char *word = p;
            int n = 0;
            char buf[128];
            if(space) {
                word = " ";
                n = 1;
            } else {
                while(p[n] && p[n] != '\n' && p[n] != '\r' && p[n] != ' ' && p[n] != '\t') {
                    int k = unit(p + n);
                    if(n + k >= (int)sizeof(buf)) break;
                    n += k;
                }
            }
            int w = measure(buf, word, n, scale);
            if(x && w > width - x) {
                x = 0; y += line;
                if(space) { p++; continue; }
            }
            if(r && y >= bounds.h) return (int)y;
            /* Split long words at complete UTF-8 units. Always make progress,
             * even if a single glyph is wider than the viewport. */
            int used = n;
            if(w > width - x && !space) {
                used = 0;
                while(used < n) {
                    int k = unit(word + used);
                    int trial = measure(buf, word, used + k, scale);
                    if(used && trial > width - x) break;
                    used += k;
                    if(trial > width - x) break;
                }
                w = measure(buf, word, used, scale);
            }
            int draw_w = w < width - x ? w : width - x;
            if(r && draw_w > 0) {
                int px = bounds.x + x, py = bounds.y + (int)y + (line - scale * 16) / 2;
                if(s->flags & GUI_RICH_BACKGROUND)
                    gui_render_fill(r, (gui_rect_t){px, py, draw_w, scale * 16}, s->background);
                gui_render_text_clipped(r, px, py, draw_w, buf, s->foreground, scale);
                if(s->flags & GUI_RICH_UNDERLINE)
                    gui_render_fill(r, (gui_rect_t){px, py + scale * 15 - 1, draw_w, 1}, s->foreground);
            }
            x += draw_w;
            p += space ? 1 : used;
            if(y > INT_MAX - line) return INT_MAX;
        }
    }
    return any ? (y > INT_MAX - line ? INT_MAX : (int)y + line) : 0;
}

int gui_rich_text_height(const gui_rich_text_t *t, int width) {
    return layout(t, width, NULL, (gui_rect_t){0});
}

static void paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)state;
    layout((gui_rich_text_t *)w, b.w, r, b);
}

void gui_rich_text_set(gui_rich_text_t *t, const gui_rich_span_t *spans, int count) {
    t->spans = spans;
    t->count = spans && count > 0 ? count : 0;
    gui_widget_invalidate(&t->widget);
}

void gui_rich_text_init(gui_rich_text_t *t, gui_rect_t b, const gui_rich_span_t *spans, int count) {
    static const gui_widget_ops_t ops = {.paint = paint, .ignores_state = 1};
    *t = (gui_rich_text_t){0};
    gui_widget_init(&t->widget, &ops, b);
    gui_rich_text_set(t, spans, count);
}
