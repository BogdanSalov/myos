#include "gui_appearance.h"
/* RGB channel sliders and a hexadecimal preview. */
#include <gui_color_picker.h>
#include <input.h>
#include <stdio.h>

static int value(const gui_color_picker_t *s, int channel) {
    return (s->rgb >> ((2 - channel) * 8)) & 255;
}

void gui_color_picker_set(gui_color_picker_t *s, uint32_t rgb) {
    rgb &= 0xFFFFFF;
    if(s->rgb == rgb) return;
    s->rgb = rgb;
    gui_widget_invalidate(&s->widget);
}

static void change(gui_color_picker_t *s, int64_t v) {
    int n = v < 0 ? 0 : v > 255 ? 255 : (int)v;
    int shift = (2 - s->channel) * 8;
    uint32_t rgb = (s->rgb & ~(255u << shift)) | ((uint32_t)n << shift);
    if(rgb == s->rgb) return;
    gui_color_picker_set(s, rgb);
    if(s->changed) s->changed(s);
}

static int row_height(gui_rect_t b) { return b.h / 4; }
static int track_width(gui_rect_t b) { return b.w > 60 ? b.w - 60 : 0; }

static void paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    gui_color_picker_t *s = (gui_color_picker_t *)w;
    int h = row_height(b), tw = track_width(b);
    static const char *names[] = {"R", "G", "B"};
    static const uint32_t colors[] = {0xDB5555, 0x51BD70, 0x5995E8};
    gui_render_fill(r, b, s->background);
    if(h <= 0) return;
    for(int i = 0; i < 3; i++) {
        int y = b.y + h * i, v = value(s, i);
        if(b.w >= 18)
            gui_render_text(r, b.x + 5, y + (h - 16) / 2, 12, names[i], s->foreground, 1);
        if(tw > 0) {
            int x = b.x + 20, filled = (int)((int64_t)tw * v / 255);
            gui_render_fill(r, (gui_rect_t){x, y + h / 2 - 2, tw, 4}, s->border);
            gui_render_fill(r, (gui_rect_t){x, y + h / 2 - 2, filled, 4},
                            s->disabled ? s->border : colors[i]);
            int knob = (int)((int64_t)(tw - 1) * v / 255);
            gui_render_fill(r, (gui_rect_t){x + knob, y + h / 2 - 5, 2, 10}, s->foreground);
            char text[4];
            snprintf(text, sizeof(text), "%d", v);
            gui_render_text(r, x + tw + 4, y + (h - 16) / 2, 32, text, s->foreground, 1);
        }
        if(!s->disabled && (state & GUI_WIDGET_FOCUSED) && i == s->channel)
            gui_render_outline(r, (gui_rect_t){b.x, y, b.w, h}, s->focus);
    }
    int y = b.y + 3 * h;
    int swatch = b.w > 32 ? 28 : b.w;
    gui_render_fill(r, (gui_rect_t){b.x, y, swatch, b.h - 3 * h}, s->rgb);
    if(b.w > swatch + 8) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%06X", (unsigned)s->rgb);
        gui_render_text(r, b.x + swatch + 6, y + (h - 16) / 2, b.w - swatch - 6,
                        hex, s->foreground, 1);
    }
}

static int event(gui_widget_t *w, const gui_event_t *ev) {
    gui_color_picker_t *s = (gui_color_picker_t *)w;
    if(s->disabled) { s->dragging = 0; return 0; }
    if(ev->type == GUI_KEY) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        int step = ev->mods & INPUT_MOD_SHIFT ? 16 : 1;
        switch(ev->code) {
        case KC_UP: case KC_DOWN:
            if(ev->value) {
                s->channel = (s->channel + (ev->code == KC_UP ? 2 : 1)) % 3;
                gui_widget_invalidate(w);
            }
            return 1;
        case KC_LEFT: case KC_RIGHT: case KC_HOME: case KC_END:
            if(ev->value) change(s, ev->code == KC_HOME ? 0 : ev->code == KC_END ? 255 :
                                 value(s, s->channel) + (ev->code == KC_LEFT ? -step : step));
            return 1;
        default: return 0;
        }
    }
    if(ev->type != GUI_BUTTON && ev->type != GUI_MOTION && ev->type != GUI_WHEEL) return 0;
    if(ev->type == GUI_BUTTON && ev->code != BTN_LEFT) return 0;
    if(ev->type == GUI_BUTTON && !ev->value) { s->dragging = 0; return 1; }
    if(ev->type == GUI_MOTION && (!s->dragging || !w->tree || w->tree->capture != w)) {
        s->dragging = 0;
        return 0;
    }
    gui_rect_t b = gui_widget_window_bounds(w);
    int h = row_height(b), tw = track_width(b);
    if(h <= 0) return 0;
    if(ev->type != GUI_MOTION) {
        int64_t y = (int64_t)ev->y - b.y;
        s->dragging = 0;
        if(y < 0 || y >= 3 * h) return 0;
        s->channel = (int)(y / h);
        gui_widget_invalidate(w);
        if(ev->type == GUI_WHEEL) {
            change(s, value(s, s->channel) + (int64_t)ev->value);
            return 1;
        }
        s->dragging = tw > 0;
    }
    if(tw > 0) {
        int64_t x = (int64_t)ev->x - b.x - 20;
        change(s, tw > 1 ? x * 255 / (tw - 1) : 0);
    }
    return 1;
}

void gui_color_picker_init(gui_color_picker_t *s, gui_rect_t b, uint32_t rgb,
                           void (*changed)(gui_color_picker_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = paint, .event = event, .focusable = 1, .drags = 1};
    *s = (gui_color_picker_t){.rgb = rgb & 0xFFFFFF, .background = GUI_STYLE_BACKGROUND,
        .foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER, .focus = GUI_STYLE_ACCENT,
        .changed = changed, .data = data};
    gui_widget_init(&s->widget, &ops, b);
}
