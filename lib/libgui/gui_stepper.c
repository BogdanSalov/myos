#include <gui_theme.h>
#include "gui_appearance.h"
/* Integer stepper widget. Public API: gui_controls.h. */
#include <gui_controls.h>
#include <input.h>
#include <stdio.h>

static int button_width(gui_rect_t r) {
    return r.w / 3 < 24 ? r.w / 3 : 24;
}

static uint32_t muted(uint32_t a, uint32_t b) {
    return ((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
}

static void stepper_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                          gui_rect_t r, unsigned state) {
    gui_stepper_t *s = (gui_stepper_t *)widget;
    int w = button_width(r), y = r.y + (r.h - 16) / 2;
    uint32_t fg = s->disabled ? muted(s->foreground, s->background) : s->foreground;
    uint32_t minus = s->disabled || s->value == s->min ? muted(s->foreground, s->button) : fg;
    uint32_t plus = s->disabled || s->value == s->max ? muted(s->foreground, s->button) : fg;
    gui_render_fill(renderer, r, s->background);
    gui_render_fill(renderer, (gui_rect_t){r.x, r.y, w, r.h}, s->button);
    gui_render_fill(renderer, (gui_rect_t){r.x + r.w - w, r.y, w, r.h}, s->button);
    if(w >= 8) {
        gui_render_text(renderer, r.x + (w - 8) / 2, y, 8, "-", minus, 1);
        gui_render_text(renderer, r.x + r.w - w + (w - 8) / 2, y, 8, "+", plus, 1);
    }
    char number[32];
    snprintf(number, sizeof(number), "%d", s->value);
    if(r.w - 2 * w > 8)
        gui_render_text(renderer, r.x + w + 4, y, r.w - 2 * w - 8, number, fg, 1);
    gui_render_outline(renderer, r, !s->disabled && (state & (GUI_WIDGET_HOVERED |
                       GUI_WIDGET_FOCUSED)) ? s->focus : s->border);
}

static int clamp_value(const gui_stepper_t *s, int64_t value) {
    if(value < s->min) return s->min;
    if(value > s->max) return s->max;
    return (int)value;
}

void gui_stepper_set(gui_stepper_t *s, int value) {
    value = clamp_value(s, value);
    if(value == s->value) return;
    s->value = value;
    gui_widget_invalidate(&s->widget);
}

static int stepper_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_stepper_t *s = (gui_stepper_t *)widget;
    if(s->disabled) return 0;
    int64_t value = s->value;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
        gui_rect_t r = gui_widget_window_bounds(widget);
        int64_t x = (int64_t)ev->x - r.x, y = (int64_t)ev->y - r.y;
        if(x < 0 || x >= r.w || y < 0 || y >= r.h) return 1;
        int w = button_width(r);
        if(x < w) value -= s->step;
        else if(x >= r.w - w) value += s->step;
    } else if(ev->type == GUI_WHEEL) {
        value += (int64_t)ev->value * s->step;
    } else if(ev->type == GUI_KEY) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        switch(ev->code) {
        case KC_LEFT: case KC_DOWN: value -= s->step; break;
        case KC_RIGHT: case KC_UP: value += s->step; break;
        case KC_HOME: value = s->min; break;
        case KC_END: value = s->max; break;
        default: return 0;
        }
        if(!ev->value) return 1;
    } else {
        return 0;
    }
    int next = clamp_value(s, value);
    if(next != s->value) {
        gui_stepper_set(s, next);
        if(s->changed) s->changed(s);
    }
    return 1;
}

void gui_stepper_init(gui_stepper_t *s, gui_rect_t bounds, int min, int max, int step, int value,
                      void (*changed)(gui_stepper_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = stepper_paint, .event = stepper_event,
                                         .focusable = 1};
    *s = (gui_stepper_t){.min = min, .max = max < min ? min : max, .step = step > 0 ? step : 1,
                         .changed = changed, .data = data, .background = GUI_STYLE_BACKGROUND,
                         .button = GUI_STYLE_SURFACE, .foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER,
                         .focus = GUI_STYLE_ACCENT};
    s->value = clamp_value(s, value);
    gui_widget_init(&s->widget, &ops, bounds);
    gui_theme_apply_default(&s->widget, gui_style_stepper);
}
