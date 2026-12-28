/* Layout containers built on the existing widget tree and clipping. */
#include <gui_layout.h>
#include <input.h>
#include <stddef.h>
#include "gui_components_internal.h"

static int nonnegative(int n) { return n > 0 ? n : 0; }
static int clamp(int64_t n, int max) { return n < 0 ? 0 : n > max ? max : (int)n; }
static int scroll_hit(gui_widget_t *w, const gui_event_t *ev) { (void)w; (void)ev; return 0; }
static const gui_widget_ops_t box_ops = {0}, split_ops = {0};
static const gui_widget_ops_t scroll_ops = {.event = scroll_hit, .passive = 1, .ignores_state = 1};

static void box_layout(gui_box_t *box) {
    gui_rect_t b = box->widget.bounds;
    int main = nonnegative(box->axis == GUI_VERTICAL ? b.h : b.w);
    int cross = nonnegative(box->axis == GUI_VERTICAL ? b.w : b.h);
    int count = 0;
    for(gui_widget_t *w = box->widget.children; w; w = w->next) count++;
    if(!count) return;
    int p = clamp(box->padding, main / 2), q = clamp(box->padding, cross / 2);
    int gap = count > 1 ? clamp(box->gap, (main - 2 * p) / (count - 1)) : 0;
    int available = main - 2 * p - gap * (count - 1);
    int i = 0;
    for(gui_widget_t *w = box->widget.children; w; w = w->next, i++) {
        int start = p + i * gap + (int)((int64_t)available * i / count);
        int end = p + i * gap + (int)((int64_t)available * (i + 1) / count);
        gui_widget_set_bounds(w, box->axis == GUI_VERTICAL ?
            (gui_rect_t){q, start, cross - 2 * q, end - start} :
            (gui_rect_t){start, q, end - start, cross - 2 * q});
    }
}

void gui_box_init(gui_box_t *box, gui_rect_t b, int axis, int padding, int gap) {
    *box = (gui_box_t){.axis = axis, .padding = nonnegative(padding), .gap = nonnegative(gap)};
    gui_widget_init(&box->widget, &box_ops, b);
}

static int split_room(gui_split_view_t *s) {
    int n = nonnegative(s->axis == GUI_VERTICAL ? s->widget.bounds.h : s->widget.bounds.w);
    return n > 6 ? n - 6 : 0;
}

static int split_first(gui_split_view_t *s) {
    int room = split_room(s);
    int lo = clamp(s->min_first, room), hi = room - clamp(s->min_second, room);
    if(lo > hi) return (int)((int64_t)room * s->min_first /
                             ((int64_t)s->min_first + s->min_second));
    int n = (int)((int64_t)room * s->ratio / 1000);
    return n < lo ? lo : n > hi ? hi : n;
}

static void split_layout(gui_split_view_t *s) {
    int w = nonnegative(s->widget.bounds.w), h = nonnegative(s->widget.bounds.h);
    int room = split_room(s), first = split_first(s);
    int divider = (s->axis == GUI_VERTICAL ? h : w) - room;
    if(s->axis == GUI_VERTICAL) {
        gui_widget_set_bounds(&s->first, (gui_rect_t){0, 0, w, first});
        gui_widget_set_bounds(&s->divider, (gui_rect_t){0, first, w, divider});
        gui_widget_set_bounds(&s->second, (gui_rect_t){0, first + divider, w, room - first});
    } else {
        gui_widget_set_bounds(&s->first, (gui_rect_t){0, 0, first, h});
        gui_widget_set_bounds(&s->divider, (gui_rect_t){first, 0, divider, h});
        gui_widget_set_bounds(&s->second, (gui_rect_t){first + divider, 0, room - first, h});
    }
}

static gui_split_view_t *from_divider(gui_widget_t *w) {
    return (gui_split_view_t *)((char *)w - offsetof(gui_split_view_t, divider));
}

static void divider_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    gui_split_view_t *s = from_divider(w);
    gui_render_fill(r, b, state ? s->highlight : s->color);
}

void gui_split_view_set(gui_split_view_t *s, int ratio) {
    ratio = clamp(ratio, 1000);
    if(ratio == s->ratio) return;
    s->ratio = ratio;
    split_layout(s);
    gui_widget_invalidate(&s->widget);
}

static int divider_event(gui_widget_t *w, const gui_event_t *ev) {
    gui_split_view_t *s = from_divider(w);
    int room = split_room(s), ratio = s->ratio;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
    } else if(ev->type == GUI_MOTION) {
        if(!w->tree || w->tree->capture != w) return 0;
    } else if(ev->type == GUI_KEY) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        if(ev->code == KC_LEFT || ev->code == KC_UP) ratio -= 25;
        else if(ev->code == KC_RIGHT || ev->code == KC_DOWN) ratio += 25;
        else return 0;
        if(!ev->value) return 1;
        goto apply;
    } else return 0;
    if(room > 0) {
        gui_rect_t b = gui_widget_window_bounds(&s->widget);
        int64_t pos = s->axis == GUI_VERTICAL ? (int64_t)ev->y - b.y : (int64_t)ev->x - b.x;
        ratio = clamp((pos - 3) * 1000 / room, 1000);
    }
apply:
    if(clamp(ratio, 1000) != s->ratio) {
        gui_split_view_set(s, ratio);
        if(s->changed) s->changed(s);
    }
    return 1;
}

void gui_split_view_init(gui_split_view_t *s, gui_rect_t b, int axis, int ratio,
                         int min_first, int min_second, void (*changed)(gui_split_view_t *), void *data) {
    static const gui_widget_ops_t divider_ops = {.paint = divider_paint, .event = divider_event,
                                                .focusable = 1, .drags = 1};
    *s = (gui_split_view_t){.axis = axis, .ratio = clamp(ratio, 1000),
        .min_first = nonnegative(min_first), .min_second = nonnegative(min_second),
        .color = 0x354258, .highlight = 0x5A8FE0, .changed = changed, .data = data};
    gui_widget_init(&s->widget, &split_ops, b);
    gui_widget_init(&s->first, NULL, (gui_rect_t){0});
    gui_widget_init(&s->second, NULL, (gui_rect_t){0});
    gui_widget_init(&s->divider, &divider_ops, (gui_rect_t){0});
    split_layout(s);
}

int gui_split_view_attach(gui_widget_t *parent, gui_split_view_t *s) {
    if(gui_widget_attach(parent, &s->widget) < 0) return -1;
    if(gui_widget_attach(&s->widget, &s->first) < 0 ||
       gui_widget_attach(&s->widget, &s->second) < 0 ||
       gui_widget_attach(&s->widget, &s->divider) < 0) {
        gui_widget_detach(&s->widget);
        return -1;
    }
    return 0;
}

static void scroll_layout(gui_scroll_view_t *s) {
    int w = nonnegative(s->widget.bounds.w), h = nonnegative(s->widget.bounds.h);
    s->x = clamp(s->x, s->width > w ? s->width - w : 0);
    s->y = clamp(s->y, s->height > h ? s->height - h : 0);
    gui_widget_set_bounds(&s->content, (gui_rect_t){-s->x, -s->y, s->width, s->height});
}

void gui_scroll_view_init(gui_scroll_view_t *s, gui_rect_t b, int w, int h) {
    *s = (gui_scroll_view_t){.width = nonnegative(w), .height = nonnegative(h)};
    gui_widget_init(&s->widget, &scroll_ops, b);
    gui_widget_init(&s->content, NULL, (gui_rect_t){0});
    scroll_layout(s);
}

int gui_scroll_view_attach(gui_widget_t *parent, gui_scroll_view_t *s) {
    if(gui_widget_attach(parent, &s->widget) < 0) return -1;
    if(gui_widget_attach(&s->widget, &s->content) < 0) {
        gui_widget_detach(&s->widget);
        return -1;
    }
    return 0;
}

void gui_scroll_view_size(gui_scroll_view_t *s, int w, int h) {
    s->width = nonnegative(w); s->height = nonnegative(h);
    scroll_layout(s);
    gui_widget_invalidate(&s->widget);
}

void gui_scroll_view_set(gui_scroll_view_t *s, int x, int y) {
    int old_x = s->x, old_y = s->y;
    s->x = x; s->y = y;
    scroll_layout(s);
    if(s->x != old_x || s->y != old_y) gui_widget_invalidate(&s->widget);
}

void gui_container_layout(gui_widget_t *w) {
    if(w->ops == &box_ops) box_layout((gui_box_t *)w);
    else if(w->ops == &split_ops) split_layout((gui_split_view_t *)w);
    else if(w->ops == &scroll_ops) scroll_layout((gui_scroll_view_t *)w);
    else {
        gui_flex_grid_layout(w);
        gui_accordion_layout(w);
    }
}

int gui_container_wheel(gui_widget_t *w, const gui_event_t *ev) {
    for(; w; w = w->parent) {
        if(w->ops != &scroll_ops) continue;
        gui_scroll_view_t *s = (gui_scroll_view_t *)w;
        int x = s->x, y = s->y;
        int64_t delta = (int64_t)ev->value * 32;
        if(ev->mods & INPUT_MOD_SHIFT) x = clamp((int64_t)x - delta, s->width);
        else y = clamp((int64_t)y - delta, s->height);
        int old_x = s->x, old_y = s->y;
        gui_scroll_view_set(s, x, y);
        if(s->x != old_x || s->y != old_y) return 1;
    }
    return 0;
}
