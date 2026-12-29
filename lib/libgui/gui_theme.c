#include "gui_appearance.h"
/* Opt-in theme bindings and per-widget palette overrides. */
#include <gui_theme.h>
#include <gui_controls.h>
#include <gui_menubar.h>
#include "gui_components_internal.h"

static gui_style_binding_t *bindings;

void gui_theme_init(gui_theme_t *t, int light) {
    *t = (gui_theme_t){.palette = light ?
        (gui_palette_t){{0xFFFFFF,0xF1F4F8,0x182130,0x5A697C,0xB0BCCB,0x2865B8,0xC8DDF6,0xFFFFFF}} :
        (gui_palette_t){{GUI_STYLE_BACKGROUND,GUI_STYLE_SURFACE,GUI_STYLE_TEXT,GUI_STYLE_MUTED,GUI_STYLE_BORDER,GUI_STYLE_ACCENT,GUI_STYLE_SELECTION,GUI_STYLE_BACKGROUND}}};
}

gui_palette_t gui_style_resolve(const gui_theme_t *t, const gui_style_t *s) {
    gui_palette_t p = t->palette;
    if(s) for(unsigned i = 0; i < GUI_COLOR_COUNT; i++)
        if(s->mask & (1u << i)) p.colors[i] = s->palette.colors[i];
    return p;
}

static void apply(gui_style_binding_t *b) {
    gui_palette_t p = gui_style_resolve(b->theme, &b->style);
    b->apply(b->widget, &p);
    gui_widget_invalidate(b->widget);
}

void gui_theme_unbind(gui_style_binding_t *b) {
    gui_style_binding_t **link = &bindings;
    while(*link && *link != b) link = &(*link)->next;
    if(*link) {
        *link = b->next;
        *b = (gui_style_binding_t){0};
    }
}

int gui_theme_bind(gui_theme_t *t, gui_style_binding_t *b, gui_widget_t *w,
                   gui_style_apply_t fn, const gui_style_t *s) {
    if(!t || !b || !w || !w->tree || !fn) return -1;
    gui_style_t style = s ? *s : (gui_style_t){0};
    for(gui_style_binding_t *i = bindings; i; i = i->next)
        if(i != b && i->widget == w) return -1;
    gui_theme_unbind(b);
    *b = (gui_style_binding_t){.next = bindings, .widget = w, .theme = t, .style = style, .apply = fn};
    bindings = b;
    apply(b);
    return 0;
}

void gui_theme_clear(gui_theme_t *t) {
    for(gui_style_binding_t *b = bindings, *next; b; b = next) {
        next = b->next;
        if(b->theme == t) gui_theme_unbind(b);
    }
}

void gui_theme_set(gui_theme_t *t, const gui_palette_t *p) {
    if(!t || !p) return;
    t->palette = *p;
    for(gui_style_binding_t *b = bindings; b; b = b->next)
        if(b->theme == t) apply(b);
}

void gui_style_set(gui_style_binding_t *b, const gui_style_t *s) {
    for(gui_style_binding_t *i = bindings; i; i = i->next)
        if(i == b) {
            b->style = s ? *s : (gui_style_t){0};
            apply(b);
            return;
        }
}

void gui_theme_forget(gui_widget_t *w) {
    for(gui_style_binding_t *b = bindings; b; b = b->next)
        if(b->widget == w) { gui_theme_unbind(b); return; }
}

#define C(role) p->colors[GUI_COLOR_##role]
void gui_style_button(gui_widget_t *w, const gui_palette_t *p) {
    gui_button_t *s = (gui_button_t *)w;
    s->background = C(SURFACE); s->foreground = C(TEXT); s->highlight = C(ACCENT);
}
void gui_style_label(gui_widget_t *w, const gui_palette_t *p) { ((gui_label_t *)w)->color = C(TEXT); }
void gui_style_panel(gui_widget_t *w, const gui_palette_t *p) {
    gui_panel_t *s = (gui_panel_t *)w; s->background = C(BACKGROUND); s->border = C(BORDER);
}
void gui_style_text_field(gui_widget_t *w, const gui_palette_t *p) {
    gui_text_field_t *s = (gui_text_field_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT); s->border = C(BORDER);
    s->focus_border = C(ACCENT); s->placeholder_color = C(MUTED); s->selection = C(SELECTION);
}
void gui_style_check_box(gui_widget_t *w, const gui_palette_t *p) {
    gui_check_box_t *s = (gui_check_box_t *)w;
    s->box = C(SURFACE); s->mark = C(ACCENT); s->foreground = C(TEXT); s->highlight = C(ACCENT);
}
void gui_style_slider(gui_widget_t *w, const gui_palette_t *p) {
    gui_slider_t *s = (gui_slider_t *)w;
    s->track = C(BORDER); s->fill = C(ACCENT); s->handle = C(TEXT);
}
void gui_style_switch(gui_widget_t *w, const gui_palette_t *p) {
    gui_switch_t *s = (gui_switch_t *)w;
    s->off = C(BORDER); s->on = C(ACCENT); s->knob = C(ACCENT_TEXT);
    s->foreground = C(TEXT); s->focus = C(ACCENT);
}
void gui_style_segmented(gui_widget_t *w, const gui_palette_t *p) {
    gui_segmented_t *s = (gui_segmented_t *)w;
    s->background = C(SURFACE); s->active = C(ACCENT); s->foreground = C(TEXT);
    s->active_foreground = C(ACCENT_TEXT); s->border = C(BORDER); s->focus = C(ACCENT);
}
void gui_style_stepper(gui_widget_t *w, const gui_palette_t *p) {
    gui_stepper_t *s = (gui_stepper_t *)w;
    s->background = C(BACKGROUND); s->button = C(SURFACE); s->foreground = C(TEXT);
    s->border = C(BORDER); s->focus = C(ACCENT);
}
void gui_style_combo(gui_widget_t *w, const gui_palette_t *p) {
    gui_combo_t *s = (gui_combo_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT); s->border = C(BORDER); s->focus = C(ACCENT);
}
void gui_style_tree_view(gui_widget_t *w, const gui_palette_t *p) {
    gui_tree_view_t *s = (gui_tree_view_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT); s->selection = C(SELECTION); s->accent = C(ACCENT);
}
void gui_style_menubar(gui_widget_t *w, const gui_palette_t *p) {
    gui_menubar_t *s = (gui_menubar_t *)w;
    s->background = C(SURFACE); s->foreground = C(TEXT); s->hover = C(SELECTION);
    s->highlight = C(SELECTION); s->line = C(BORDER);
}
#undef C
