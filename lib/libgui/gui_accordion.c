#include <gui_theme.h>
#include "gui_appearance.h"
/* Expandable section container, using ordinary widget clipping and focus. */
#include <gui_layout.h>
#include <input.h>
#include <limits.h>
#include <stddef.h>
#include "gui_components_internal.h"

static const gui_widget_ops_t accordion_ops = {0}, section_ops = {0};
static int positive(int n) { return n > 0 ? n : 0; }

static gui_accordion_t *owner(gui_accordion_section_t *s) {
    gui_widget_t *p = s->widget.parent;
    return p && p->ops == &accordion_ops ? (gui_accordion_t *)p : NULL;
}

static int header_height(gui_accordion_section_t *s) {
    gui_accordion_t *a = owner(s);
    return a ? a->header_height : 24;
}

static void section_layout(gui_accordion_section_t *s) {
    int w = positive(s->widget.bounds.w);
    int h = header_height(s);
    gui_widget_set_bounds(&s->header, (gui_rect_t){0, 0, w, h});
    gui_widget_set_bounds(&s->body, (gui_rect_t){0, h, w, s->expanded ? s->body_height : 0});
}

static void accordion_layout(gui_accordion_t *a) {
    int64_t y = 0;
    int w = positive(a->widget.bounds.w), limit = positive(a->widget.bounds.h);
    for(gui_widget_t *child = a->widget.children; child; child = child->next) {
        if(child->ops != &section_ops) continue;
        gui_accordion_section_t *s = (gui_accordion_section_t *)child;
        int64_t wanted = (int64_t)a->header_height + (s->expanded ? s->body_height : 0);
        int visible = y < limit ? (int)(wanted < limit - y ? wanted : limit - y) : 0;
        gui_widget_set_bounds(child, (gui_rect_t){0, y < limit ? (int)y : limit, w, visible});
        section_layout(s);
        y += wanted;
        if(y > limit) y = limit;
    }
}

void gui_accordion_layout(gui_widget_t *w) {
    if(w->ops == &accordion_ops) accordion_layout((gui_accordion_t *)w);
    else if(w->ops == &section_ops) section_layout((gui_accordion_section_t *)w);
}

static gui_accordion_section_t *from_header(gui_widget_t *w) {
    return (gui_accordion_section_t *)((char *)w - offsetof(gui_accordion_section_t, header));
}

static void header_paint(gui_widget_t *w, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    gui_accordion_section_t *s = from_header(w);
    gui_accordion_t *a = owner(s);
    if(!a) return;
    gui_render_rounded_box(r, b, 5, a->background,
        state & (GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED | GUI_WIDGET_PRESSED) ? a->highlight : a->border);
    if(b.w > 12)
        gui_render_text(r, b.x + 5, b.y + (b.h - 16) / 2, 10, s->expanded ? "-" : "+", a->foreground, 1);
    if(b.w > 26)
        gui_render_text(r, b.x + 20, b.y + (b.h - 16) / 2, b.w - 26, s->label, a->foreground, 1);
}

static void set_expanded(gui_accordion_section_t *s, int expanded) {
    s->expanded = !!expanded;
    gui_widget_set_hidden(&s->body, !s->expanded);
    gui_widget_invalidate(&s->header);
}

void gui_accordion_set(gui_accordion_section_t *s, int expanded) {
    gui_accordion_t *a = owner(s);
    if(a && expanded && a->exclusive)
        for(gui_widget_t *w = a->widget.children; w; w = w->next)
            if(w != &s->widget && w->ops == &section_ops)
                set_expanded((gui_accordion_section_t *)w, 0);
    set_expanded(s, expanded);
    if(a) accordion_layout(a);
    else section_layout(s);
}

void gui_accordion_set_height(gui_accordion_section_t *s, int height) {
    s->body_height = positive(height);
    gui_accordion_t *a = owner(s);
    if(a) accordion_layout(a);
    else section_layout(s);
}

static int header_event(gui_widget_t *w, const gui_event_t *ev) {
    gui_accordion_section_t *s = from_header(w);
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
    } else if(ev->type == GUI_KEY && (ev->code == KC_ENTER || ev->code == KC_SPACE)) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        if(ev->value != 1) return 1;
    } else return 0;
    gui_accordion_set(s, !s->expanded);
    if(s->changed) s->changed(s);
    return 1;
}

void gui_accordion_init(gui_accordion_t *a, gui_rect_t b, int height, int exclusive) {
    *a = (gui_accordion_t){.header_height = height >= 16 ? height : 24, .exclusive = !!exclusive,
        .background = GUI_STYLE_SURFACE, .foreground = GUI_STYLE_TEXT, .highlight = GUI_STYLE_ACCENT, .border = GUI_STYLE_BORDER};
    gui_widget_init(&a->widget, &accordion_ops, b);
    gui_theme_apply_default(&a->widget, gui_style_accordion);
}

void gui_accordion_section_init(gui_accordion_section_t *s, const char *label, int height,
                                int expanded, void (*changed)(gui_accordion_section_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = header_paint, .event = header_event, .focusable = 1};
    *s = (gui_accordion_section_t){.label = label, .body_height = positive(height),
        .expanded = !!expanded, .changed = changed, .data = data};
    gui_widget_init(&s->widget, &section_ops, (gui_rect_t){0});
    gui_widget_init(&s->header, &ops, (gui_rect_t){0});
    gui_widget_init(&s->body, NULL, (gui_rect_t){0});
    gui_widget_set_hidden(&s->body, !expanded);
}

int gui_accordion_add(gui_accordion_t *a, gui_accordion_section_t *s) {
    if(gui_widget_attach(&a->widget, &s->widget) < 0) return -1;
    if(gui_widget_attach(&s->widget, &s->header) < 0 ||
       gui_widget_attach(&s->widget, &s->body) < 0) {
        gui_widget_detach(&s->widget);
        return -1;
    }
    gui_accordion_set(s, s->expanded);
    return 0;
}
