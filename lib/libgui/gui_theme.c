#include "gui_appearance.h"
/* Opt-in theme bindings and per-widget palette overrides. */
#include <gui_theme.h>
#include <gui_controls.h>
#include <gui_menubar.h>
#include <gui_table.h>
#include <gui_text_area.h>
#include <gui_layout.h>
#include "gui_components_internal.h"

static gui_style_binding_t *bindings;
static gui_palette_t default_palette;
static int default_initialized, default_custom;

const gui_palette_t *gui_theme_default(void) {
    if(!default_initialized) {
        gui_theme_t t;
        gui_theme_init(&t, 0);
        default_palette = t.palette;
        default_initialized = 1;
    }
    return &default_palette;
}

void gui_theme_set_default(const gui_palette_t *p) {
    if(p) { default_palette = *p; default_initialized = 1; default_custom = 1; }
    else { default_initialized = 0; default_custom = 0; }
}

void gui_theme_apply_default(gui_widget_t *w, gui_style_apply_t fn) {
    if(default_custom && w && fn) fn(w, gui_theme_default());
}

void gui_theme_set_mode(gui_theme_t *t, int light) {
    if(!t) return;
    gui_theme_t next;
    gui_theme_init(&next, light);
    gui_theme_set(t, &next.palette);
}

static uint32_t mix(uint32_t a, uint32_t b) {
    return ((a & 0xfefefeu) >> 1) + ((b & 0xfefefeu) >> 1);
}

void gui_theme_set_accent(gui_theme_t *t, uint32_t rgb) {
    if(!t) return;
    gui_palette_t p = t->palette;
    rgb &= 0xffffffu;
    p.colors[GUI_COLOR_ACCENT] = rgb;
    unsigned y = 299*((rgb>>16)&255) + 587*((rgb>>8)&255) + 114*(rgb&255);
    p.colors[GUI_COLOR_ACCENT_TEXT] = y >= 145000 ? 0x101820u : 0xffffffu;
    p.colors[GUI_COLOR_SELECTION] = mix(p.colors[GUI_COLOR_BACKGROUND], rgb);
    gui_theme_set(t, &p);
}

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
    s->border = C(BORDER);
    if(s->variant == GUI_BUTTON_PRIMARY) {
        s->background = C(ACCENT); s->foreground = C(ACCENT_TEXT);
        s->highlight = C(TEXT); s->border = C(ACCENT);
    } else if(s->variant == GUI_BUTTON_DANGER) {
        s->background = 0xA82E40u; s->foreground = 0xFFFFFFu;
        s->highlight = 0xE88992u; s->border = 0xA82E40u;
    } else if(s->variant == GUI_BUTTON_GHOST) {
        s->background = C(BACKGROUND); s->border = C(BACKGROUND);
    }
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
    s->off = C(BORDER); s->on = C(ACCENT); s->knob = C(TEXT);
    s->foreground = C(TEXT); s->focus = C(ACCENT);
}
void gui_style_segmented(gui_widget_t *w, const gui_palette_t *p) {
    gui_segmented_t *s = (gui_segmented_t *)w;
    s->background = C(SURFACE); s->active = C(SELECTION); s->foreground = C(TEXT);
    s->active_foreground = C(TEXT); s->border = C(BORDER); s->focus = C(ACCENT);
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
void gui_style_tabs(gui_widget_t *w, const gui_palette_t *p) {
    gui_tabs_t *s = (gui_tabs_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(MUTED);
    s->active_background = C(SURFACE); s->active_foreground = C(TEXT);
    s->accent = C(ACCENT); s->line = C(BORDER); s->hover = C(SELECTION);
}
void gui_style_list_view(gui_widget_t *w, const gui_palette_t *p) {
    gui_list_view_t *s = (gui_list_view_t *)w;
    s->selection = C(SELECTION); s->stripe = mix(C(BACKGROUND), C(SURFACE));
    s->track = C(BACKGROUND); s->thumb = C(BORDER);
}
void gui_style_meter(gui_widget_t *w, const gui_palette_t *p) {
    gui_meter_t *s = (gui_meter_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT);
    s->border = C(BORDER); /* keep the caller's semantic fill */
}
void gui_style_table(gui_widget_t *w, const gui_palette_t *p) {
    gui_table_t *s = (gui_table_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT);
    s->header_background = C(SURFACE); s->header_foreground = C(MUTED);
    s->selection = C(SELECTION); s->selection_inactive = C(SURFACE);
    s->stripe = mix(C(BACKGROUND), C(SURFACE)); s->line = C(BORDER);
    s->track = C(BACKGROUND); s->thumb = C(BORDER); s->muted = C(MUTED);
}
void gui_style_text_area(gui_widget_t *w, const gui_palette_t *p) {
    gui_text_area_t *s = (gui_text_area_t *)w;
    s->background = C(BACKGROUND); s->foreground = C(TEXT);
    s->muted = C(MUTED); s->gutter = C(SURFACE); s->selection = C(SELECTION);
    s->caret = C(TEXT); s->focus_border = C(ACCENT);
}
void gui_style_accordion(gui_widget_t *w, const gui_palette_t *p) {
    gui_accordion_t *s = (gui_accordion_t *)w;
    s->background = C(SURFACE); s->foreground = C(TEXT);
    s->highlight = C(ACCENT); s->border = C(BORDER);
}
#undef C
