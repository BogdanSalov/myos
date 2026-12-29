#include <gui_theme.h>
#include "gui_appearance.h"
/* Switch and segmented choice widgets. Public API: gui_controls.h. */
#include <gui_controls.h>
#include <input.h>

static uint32_t muted(uint32_t a, uint32_t b) {
    return ((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
}

static void switch_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                         gui_rect_t r, unsigned state) {
    gui_switch_t *s = (gui_switch_t *)widget;
    int w = r.w < 34 ? r.w : 34, h = r.h < 18 ? r.h : 18;
    int y = r.y + (r.h - h) / 2;
    uint32_t track = s->checked ? s->on : s->off;
    if(s->disabled) track = muted(track, s->off);
    gui_render_rounded_fill(renderer, (gui_rect_t){r.x, y, w, h}, h / 2, track);
    int size = h - 4;
    if(size > w - 4) size = w - 4;
    if(size > 0) {
        int x = r.x + (s->checked ? w - size - 2 : 2);
        gui_render_rounded_fill(renderer, (gui_rect_t){x, y + (h - size) / 2, size, size}, size / 2,
                        s->disabled ? muted(s->knob, track) : s->knob);
    }
    if(s->label && r.w > w + 8)
        gui_render_text(renderer, r.x + w + 8, r.y + (r.h - 16) / 2, r.w - w - 8,
                        s->label, s->disabled ? muted(s->foreground, s->off) : s->foreground, 1);
    if(!s->disabled && (state & (GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED)))
        gui_render_outline(renderer, (gui_rect_t){r.x, y, w, h}, s->focus);
}

void gui_switch_set(gui_switch_t *s, int checked) {
    checked = !!checked;
    if(s->checked == checked) return;
    s->checked = checked;
    gui_widget_invalidate(&s->widget);
}

static int switch_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_switch_t *s = (gui_switch_t *)widget;
    if(s->disabled) return 0;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
    } else if(ev->type == GUI_KEY && (ev->code == KC_SPACE || ev->code == KC_ENTER)) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        if(ev->value != 1) return 1;
    } else {
        return 0;
    }
    gui_switch_set(s, !s->checked);
    if(s->changed) s->changed(s);
    return 1;
}

void gui_switch_init(gui_switch_t *s, gui_rect_t bounds, const char *label, int checked,
                     void (*changed)(gui_switch_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = switch_paint, .event = switch_event,
                                         .focusable = 1};
    *s = (gui_switch_t){.label = label, .checked = !!checked, .changed = changed, .data = data,
                        .off = GUI_STYLE_BORDER, .on = GUI_STYLE_ACCENT, .knob = GUI_STYLE_TEXT,
                        .foreground = GUI_STYLE_TEXT, .focus = GUI_STYLE_MUTED};
    gui_widget_init(&s->widget, &ops, bounds);
    gui_theme_apply_default(&s->widget, gui_style_switch);
}

/* Ceiling edges agree with floor(x * count / width) in hit testing. */
static int segment_edge(int width, int index, int count) {
    return (int)(((int64_t)width * index + count - 1) / count);
}

static void segmented_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                            gui_rect_t r, unsigned state) {
    gui_segmented_t *s = (gui_segmented_t *)widget;
    gui_render_fill(renderer, r, s->background);
    for(int i = 0; i < s->count; i++) {
        int left = segment_edge(r.w, i, s->count);
        int right = segment_edge(r.w, i + 1, s->count);
        if(right <= left) continue;
        gui_rect_t part = {r.x + left, r.y, right - left, r.h};
        int active = i == s->selected;
        uint32_t bg = active ? s->active : s->background;
        uint32_t fg = active ? s->active_foreground : s->foreground;
        if(s->disabled) {
            bg = muted(bg, s->background);
            fg = muted(fg, bg);
        }
        gui_render_fill(renderer, part, bg);
        if(i) gui_render_fill(renderer, (gui_rect_t){part.x, part.y, 1, part.h}, s->border);
        if(part.w > 12 && s->labels[i])
            gui_render_text(renderer, part.x + 6, part.y + (part.h - 16) / 2,
                            part.w - 12, s->labels[i], fg, 1);
        if(active && !s->disabled && (state & GUI_WIDGET_FOCUSED))
            gui_render_outline(renderer, part, s->focus);
    }
    gui_render_outline(renderer, r, !s->disabled && (state & GUI_WIDGET_HOVERED) ?
                       s->focus : s->border);
}

void gui_segmented_set(gui_segmented_t *s, int selected) {
    if(selected < 0 || selected >= s->count || selected == s->selected) return;
    s->selected = selected;
    gui_widget_invalidate(&s->widget);
}

static int segmented_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_segmented_t *s = (gui_segmented_t *)widget;
    if(s->disabled || !s->count) return 0;
    int index = s->selected;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
        gui_rect_t r = gui_widget_window_bounds(widget);
        int64_t x = (int64_t)ev->x - r.x, y = (int64_t)ev->y - r.y;
        if(x < 0 || x >= r.w || y < 0 || y >= r.h) return 1;
        index = (int)(x * s->count / r.w);
    } else if(ev->type == GUI_KEY) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        switch(ev->code) {
        case KC_LEFT:  if(index > 0) index--; break;
        case KC_RIGHT: if(index < s->count - 1) index++; break;
        case KC_HOME:  index = 0; break;
        case KC_END:   index = s->count - 1; break;
        default: return 0;
        }
        if(!ev->value) return 1;
    } else {
        return 0;
    }
    if(index != s->selected) {
        gui_segmented_set(s, index);
        if(s->changed) s->changed(s);
    }
    return 1;
}

void gui_segmented_init(gui_segmented_t *s, gui_rect_t bounds, const char *const *labels,
                        int count, int selected, void (*changed)(gui_segmented_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = segmented_paint, .event = segmented_event,
                                         .focusable = 1};
    if(!labels || count < 0) count = 0;
    if(selected < 0 || selected >= count) selected = count ? 0 : -1;
    *s = (gui_segmented_t){.labels = labels, .count = count, .selected = selected,
                           .changed = changed, .data = data, .background = GUI_STYLE_PANEL,
                           .active = GUI_STYLE_SELECTION, .foreground = GUI_STYLE_MUTED,
                           .active_foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER,
                           .focus = GUI_STYLE_ACCENT};
    gui_widget_init(&s->widget, &ops, bounds);
    gui_theme_apply_default(&s->widget, gui_style_segmented);
}
