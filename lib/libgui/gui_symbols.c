#include <gui_symbols.h>
#include <input.h>
#include <math.h>
#include <stdlib.h>

static int box(float x, float y, float x0, float y0, float x1, float y1) {
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

static int triangle(float x, float y, float ax, float ay, float bx, float by, float cx, float cy) {
    float a = (bx - ax) * (y - ay) - (by - ay) * (x - ax);
    float b = (cx - bx) * (y - by) - (cy - by) * (x - bx);
    float c = (ax - cx) * (y - cy) - (ay - cy) * (x - cx);
    return (a >= 0 && b >= 0 && c >= 0) || (a <= 0 && b <= 0 && c <= 0);
}

static int line(float x, float y, float ax, float ay, float bx, float by, float width) {
    float dx = bx - ax, dy = by - ay;
    float t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float ex = x - ax - t * dx, ey = y - ay - t * dy;
    return ex * ex + ey * ey < width * width / 4;
}

static int disc(float x, float y, float cx, float cy, float r) {
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) < r * r;
}

static int speaker(float x, float y) {
    return box(x, y, 0.04f, 0.35f, 0.22f, 0.65f) ||
           (x >= 0.18f && x < 0.46f && fabsf(y - 0.5f) < 0.15f + (x - 0.18f) * 0.8f);
}

static int wave(float x, float y, float r) {
    return x - 0.46f > fabsf(y - 0.5f) * 0.8f && disc(x, y, 0.46f, 0.5f, r + 0.045f) &&
           !disc(x, y, 0.46f, 0.5f, r - 0.045f);
}

static int loop(float x, float y) {
    int frame = box(x, y, 0.06f, 0.24f, 0.94f, 0.80f) && !box(x, y, 0.16f, 0.34f, 0.84f, 0.70f);
    /* Each arrow head stands in a gap */
    if(box(x, y, 0.50f, 0, 0.80f, 0.5f) || box(x, y, 0.20f, 0.5f, 0.50f, 1))
        frame = 0;
    return frame || triangle(x, y, 0.50f, 0.09f, 0.50f, 0.49f, 0.74f, 0.29f) ||
           triangle(x, y, 0.50f, 0.55f, 0.50f, 0.95f, 0.26f, 0.75f);
}

/* Four corners, pointing out or in */
static int corners(float x, float y, int in) {
    x = x < 0.5f ? x : 1 - x;
    y = y < 0.5f ? y : 1 - y;
    return in ? (box(x, y, 0.27f, 0.08f, 0.37f, 0.37f) || box(x, y, 0.08f, 0.27f, 0.37f, 0.37f)) :
                (box(x, y, 0.08f, 0.08f, 0.18f, 0.37f) || box(x, y, 0.08f, 0.08f, 0.37f, 0.18f));
}

static int symbol_covers(gui_symbol_t symbol, float x, float y) {
    switch(symbol) {
    case GUI_SYMBOL_PLAY:
        return triangle(x, y, 0.20f, 0.08f, 0.20f, 0.92f, 0.92f, 0.5f);
    case GUI_SYMBOL_PAUSE:
        return box(x, y, 0.18f, 0.12f, 0.40f, 0.88f) || box(x, y, 0.60f, 0.12f, 0.82f, 0.88f);
    case GUI_SYMBOL_STOP:
        return box(x, y, 0.16f, 0.16f, 0.84f, 0.84f);
    case GUI_SYMBOL_PREVIOUS:
        return box(x, y, 0.12f, 0.14f, 0.26f, 0.86f) || triangle(x, y, 0.90f, 0.14f, 0.90f, 0.86f, 0.28f, 0.5f);
    case GUI_SYMBOL_NEXT:
        return box(x, y, 0.74f, 0.14f, 0.88f, 0.86f) || triangle(x, y, 0.10f, 0.14f, 0.10f, 0.86f, 0.72f, 0.5f);
    case GUI_SYMBOL_SHUFFLE:
        return line(x, y, 0.06f, 0.27f, 0.24f, 0.27f, 0.10f) || line(x, y, 0.24f, 0.27f, 0.58f, 0.73f, 0.10f) ||
               line(x, y, 0.58f, 0.73f, 0.72f, 0.73f, 0.10f) || line(x, y, 0.06f, 0.73f, 0.24f, 0.73f, 0.10f) ||
               line(x, y, 0.24f, 0.73f, 0.58f, 0.27f, 0.10f) || line(x, y, 0.58f, 0.27f, 0.72f, 0.27f, 0.10f) ||
               triangle(x, y, 0.72f, 0.07f, 0.72f, 0.47f, 0.96f, 0.27f) ||
               triangle(x, y, 0.72f, 0.53f, 0.72f, 0.93f, 0.96f, 0.73f);
    case GUI_SYMBOL_REPEAT:
        return loop(x, y);
    case GUI_SYMBOL_REPEAT_ONE:
        return (loop(x, y) && !box(x, y, 0.30f, 0.36f, 0.70f, 0.68f)) || box(x, y, 0.47f, 0.40f, 0.57f, 0.66f);
    case GUI_SYMBOL_VOLUME:
        return speaker(x, y) || wave(x, y, 0.22f) || wave(x, y, 0.42f);
    case GUI_SYMBOL_MUTE:
        return speaker(x, y) || line(x, y, 0.60f, 0.35f, 0.92f, 0.65f, 0.09f) ||
               line(x, y, 0.60f, 0.65f, 0.92f, 0.35f, 0.09f);
    case GUI_SYMBOL_NOTE:
        return disc(x, y, 0.27f, 0.77f, 0.14f) || disc(x, y, 0.73f, 0.68f, 0.14f) ||
               box(x, y, 0.34f, 0.22f, 0.41f, 0.77f) || box(x, y, 0.80f, 0.13f, 0.87f, 0.68f) ||
               (x >= 0.34f && x < 0.87f && fabsf(y - 0.26f + (x - 0.34f) * 0.17f) < 0.07f);
    case GUI_SYMBOL_DISC:
        return disc(x, y, 0.5f, 0.5f, 0.5f);
    case GUI_SYMBOL_FULLSCREEN:
    case GUI_SYMBOL_WINDOW:
        return corners(x, y, symbol == GUI_SYMBOL_WINDOW);
    case GUI_SYMBOL_SUBTITLES:
        return (box(x, y, 0.02f, 0.14f, 0.98f, 0.86f) && !box(x, y, 0.11f, 0.23f, 0.89f, 0.77f)) ||
               box(x, y, 0.20f, 0.44f, 0.42f, 0.53f) || box(x, y, 0.49f, 0.44f, 0.80f, 0.53f) ||
               box(x, y, 0.20f, 0.60f, 0.55f, 0.69f) || box(x, y, 0.62f, 0.60f, 0.80f, 0.69f);
    default:
        return 0;
    }
}

/* Drawn once for each size and color, 4 x 4 samples in a pixel */
void gui_symbol_draw(gui_renderer_t *renderer, gui_symbol_t symbol, int x, int y, int size, uint32_t color) {
    static struct cached { gui_symbol_t symbol; int size; uint32_t color; uint8_t *rgba; } cache[64];
    struct cached *c = cache;
    while(c < cache + 64 && c->rgba && (c->symbol != symbol || c->size != size || c->color != color))
        c++;
    if(c == cache + 64)
        return;
    if(!c->rgba) {
        if(!(c->rgba = malloc((size_t)size * (size_t)size * 4)))
            return;
        c->symbol = symbol;
        c->size = size;
        c->color = color;
        uint8_t *p = c->rgba;
        for(int i = 0; i < size * size; i++, p += 4) {
            int n = 0;
            for(int s = 0; s < 16; s++)
                n += symbol_covers(symbol, ((float)(i % size) + (0.5f + (float)(s % 4)) / 4) / (float)size,
                                 ((float)(i / size) + (0.5f + (float)(s / 4)) / 4) / (float)size);
            p[0] = (uint8_t)(color >> 16);
            p[1] = (uint8_t)(color >> 8);
            p[2] = (uint8_t)color;
            p[3] = (uint8_t)(n * 255 / 16);
        }
    }
    gui_render_image(renderer, (gui_rect_t){x, y, size, size}, c->rgba, (uint32_t)size,
                     (gui_rect_t){0, 0, size, size});
}

static void button_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    gui_tool_button_t *b = (gui_tool_button_t *)widget;
    int x = r.x + r.w / 2, y = r.y + r.h / 2, hot = state & GUI_WIDGET_HOVERED;
    if(b->primary) {
        int d = r.w < r.h ? r.w : r.h;
        gui_symbol_draw(renderer, GUI_SYMBOL_DISC, x - d / 2, y - d / 2, d,
                  state & GUI_WIDGET_PRESSED ? 0x4C86D8 : hot ? 0x8ABBFF : b->accent);
    } else if(state & GUI_WIDGET_PRESSED) {
        gui_render_fill(renderer, r, 0x3A4658);
    }
    gui_symbol_draw(renderer, b->symbol, x - b->size / 2, y - b->size / 2, b->size,
              b->primary ? 0x171C25 : b->on ? b->accent : hot ? 0xFFFFFF : 0xB9C4D4);
}

static int button_event(gui_widget_t *widget, const gui_event_t *ev) {
    if(ev->type != GUI_BUTTON || ev->code != BTN_LEFT)
        return 0;
    if(!ev->value)
        ((gui_tool_button_t *)widget)->activate();
    return 1;
}

static const gui_widget_ops_t button_ops = { .paint = button_paint, .event = button_event };

void gui_tool_button_init(gui_tool_button_t *b, gui_symbol_t symbol, int size, const char *hint,
                          void (*activate)(void)) {
    *b = (gui_tool_button_t){ .symbol = symbol, .size = size, .hint = hint, .accent = 0x69A7FF,
                              .activate = activate };
    gui_widget_init(&b->widget, &button_ops, (gui_rect_t){0});
}

void gui_tool_button_set(gui_tool_button_t *b, gui_symbol_t symbol, int on) {
    if(b->symbol == symbol && b->on == on)
        return;
    b->symbol = symbol;
    b->on = on;
    gui_widget_invalidate(&b->widget);
}

const char *gui_tool_button_hint(const gui_widgets_t *tree) {
    return tree->hover && tree->hover->ops == &button_ops ? ((const gui_tool_button_t *)tree->hover)->hint : NULL;
}
