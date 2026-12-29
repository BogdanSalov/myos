#include "gui_appearance.h"
/* Delayed, clipped tooltip overlay with no popup focus changes. */
#include <gui_tooltip.h>
#include <gui_text.h>
#include <limits.h>

static void hide(gui_tooltip_t *t) {
    if(t->visible) gui_redraw_add(t->tree->redraw, t->tree->window, t->bounds);
    t->visible = 0;
}

void gui_tooltip_init(gui_tooltip_t *t, gui_widgets_t *tree, uint32_t delay) {
    *t = (gui_tooltip_t){.tree = tree, .delay_ms = delay,
        .background = GUI_STYLE_PANEL, .foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER_STRONG};
}

void gui_tooltip_set(gui_tooltip_t *t, gui_widget_t *w, const char *text) {
    hide(t);
    t->target = w;
    t->text = text;
    t->tracking = 0;
}

static int hovered(const gui_tooltip_t *t) {
    if(!t->target || !t->text || !*t->text || !t->tree->active || t->tree->capture) return 0;
    for(gui_widget_t *w = t->tree->hover; w; w = w->parent)
        if(w == t->target) return gui_widget_shown(w);
    return 0;
}

int gui_tooltip_timeout(const gui_tooltip_t *t, uint64_t now) {
    if(!t->tracking || t->visible) return -1;
    uint64_t elapsed = now >= t->since ? now - t->since : 0;
    if(elapsed >= t->delay_ms) return 0;
    uint64_t left = t->delay_ms - elapsed;
    return left > INT_MAX ? INT_MAX : (int)left;
}

static int clamp(int64_t n, int max) { return n < 0 ? 0 : n > max ? max : (int)n; }

void gui_tooltip_update(gui_tooltip_t *t, uint64_t now) {
    if(!hovered(t)) { hide(t); t->tracking = 0; return; }
    if(!t->tracking) { t->tracking = 1; t->since = now; }
    if(now < t->since || now - t->since < t->delay_ms) return;
    int w = t->tree->window->canvas.width, h = t->tree->window->canvas.height;
    if(w <= 0 || h <= 0) { hide(t); return; }
    gui_rect_t b = gui_widget_window_bounds(t->target);
    int tw = clamp((int64_t)gui_text_width(t->text, 1) + 12, w);
    int th = h < 24 ? h : 24;
    int64_t y = (int64_t)b.y + b.h + 4;
    if(y + th > h) y = (int64_t)b.y - th - 4;
    gui_rect_t next = {clamp(b.x, w - tw), clamp(y, h - th), tw, th};
    if(t->visible && t->bounds.x == next.x && t->bounds.y == next.y &&
       t->bounds.w == next.w && t->bounds.h == next.h) return;
    hide(t);
    t->bounds = next;
    t->visible = 1;
    gui_redraw_add(t->tree->redraw, t->tree->window, next);
}

void gui_tooltip_paint(const gui_tooltip_t *t, gui_renderer_t *r) {
    if(!t->visible) return;
    gui_rect_t b = t->bounds;
    gui_rect_t old = r->clip;
    r->clip = gui_render_intersect(old, b);
    gui_render_fill(r, b, t->background);
    gui_render_outline(r, b, t->border);
    if(b.w > 12)
        gui_render_text(r, b.x + 6, b.y + (b.h - 16) / 2, b.w - 12, t->text, t->foreground, 1);
    r->clip = old;
}

uint64_t gui_tooltip_deadline(const gui_tooltip_t *t) {
    if(!t->tracking || t->visible) return GUI_DEADLINE_NONE;
    return t->since > UINT64_MAX - 1 - t->delay_ms ?
        UINT64_MAX - 1 : t->since + t->delay_ms;
}
