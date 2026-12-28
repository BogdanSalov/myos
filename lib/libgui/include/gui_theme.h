#ifndef GUI_THEME_H
#define GUI_THEME_H
#include <gui_widget.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    GUI_COLOR_BACKGROUND, GUI_COLOR_SURFACE, GUI_COLOR_TEXT, GUI_COLOR_MUTED,
    GUI_COLOR_BORDER, GUI_COLOR_ACCENT, GUI_COLOR_SELECTION, GUI_COLOR_ACCENT_TEXT,
    GUI_COLOR_COUNT
};
typedef struct { uint32_t colors[GUI_COLOR_COUNT]; } gui_palette_t;
typedef struct { unsigned mask; gui_palette_t palette; } gui_style_t;
typedef struct { gui_palette_t palette; } gui_theme_t;
typedef void (*gui_style_apply_t)(gui_widget_t *, const gui_palette_t *);
typedef struct gui_style_binding gui_style_binding_t;
struct gui_style_binding {
    gui_style_binding_t *next;
    gui_widget_t *widget;
    gui_theme_t *theme;
    gui_style_t style;
    gui_style_apply_t apply;
};
void gui_theme_init(gui_theme_t *, int light);
gui_palette_t gui_style_resolve(const gui_theme_t *, const gui_style_t *);
/* Bind an attached widget using caller-owned storage. Apply callbacks must
 * only set appearance fields, not mutate the tree or bindings. A detach
 * automatically unbinds. Explicitly unbind before releasing binding/theme
 * storage (or clear the theme). No global default changes existing widgets. */
int gui_theme_bind(gui_theme_t *, gui_style_binding_t *, gui_widget_t *,
                   gui_style_apply_t, const gui_style_t *);
void gui_theme_unbind(gui_style_binding_t *);
void gui_theme_clear(gui_theme_t *);
void gui_theme_set(gui_theme_t *, const gui_palette_t *);
void gui_style_set(gui_style_binding_t *, const gui_style_t *);
/* Typed adapters: pass only a widget initialized as the named control. */
void gui_style_button(gui_widget_t *, const gui_palette_t *);
void gui_style_label(gui_widget_t *, const gui_palette_t *);
void gui_style_panel(gui_widget_t *, const gui_palette_t *);
void gui_style_text_field(gui_widget_t *, const gui_palette_t *);
void gui_style_check_box(gui_widget_t *, const gui_palette_t *);
void gui_style_slider(gui_widget_t *, const gui_palette_t *);
void gui_style_switch(gui_widget_t *, const gui_palette_t *);
void gui_style_segmented(gui_widget_t *, const gui_palette_t *);
void gui_style_stepper(gui_widget_t *, const gui_palette_t *);
void gui_style_combo(gui_widget_t *, const gui_palette_t *);
void gui_style_tree_view(gui_widget_t *, const gui_palette_t *);
void gui_style_menubar(gui_widget_t *, const gui_palette_t *);
#ifdef __cplusplus
}
#endif
#endif
