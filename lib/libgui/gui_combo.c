#include <gui_theme.h>
#include "gui_appearance.h"
/* Noneditable combo box, using the existing popup-menu service. */
#include <gui_controls.h>
#include <gui_menu.h>
#include <input.h>
#include "gui_components_internal.h"

static void combo_paint(gui_widget_t *widget, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    gui_combo_t *s = (gui_combo_t *)widget;
    if(s->skin.enabled)gui_control_skin_paint(r,b,&s->skin,s->background,s->skin.border);
    else gui_render_rounded_box(r, b, 6, s->background,
        !s->disabled && (state & (GUI_WIDGET_FOCUSED | GUI_WIDGET_HOVERED)) ? s->focus : s->border);
    uint32_t fg = s->disabled ? 0x78879A : s->foreground;
    int scale=s->skin.enabled&&s->skin.text_scale>0?s->skin.text_scale:1;
    int pad=s->skin.enabled?s->skin.pad_left:6;
    if(s->selected >= 0 && s->selected<s->count && b.w > pad+22)
        gui_render_text(r, b.x + pad, b.y + (b.h - 16*scale) / 2, b.w - pad-22,
                        s->labels[s->selected], fg, scale);
    if(b.w >= 18 && b.h >= 8)
        for(int i = 0; i < 4; i++)
            gui_render_fill(r, (gui_rect_t){b.x + b.w - 14 + i, b.y + b.h / 2 - 2 + i,
                                           7 - 2 * i, 1}, fg);
}

void gui_combo_set(gui_combo_t *s, int index) {
    if(index < 0 || index >= s->count || index == s->selected) return;
    s->selected = index;
    gui_widget_invalidate(&s->widget);
}

static void choose(int index, void *data) {
    gui_combo_t *s = data;
    if(!gui_widget_shown(&s->widget) || s->disabled || index < 0 ||
       index >= s->count || index == s->selected) return;
    gui_combo_set(s, index);
    if(s->changed) s->changed(s);
}

static void open_combo(gui_combo_t *s) {
    if(!s->count || !gui_widget_shown(&s->widget)) return;
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    for(int i = 0; i < s->count; i++)
        items[i] = (gui_menu_item_t){.label = s->labels[i], .id = i,
            .flags = GUI_MENU_LITERAL | (i == s->selected ? GUI_MENU_CHECKED : 0)};
    gui_rect_t b = gui_widget_window_bounds(&s->widget);
    gui_menu_open(s->widget.tree->window, b.x, b.y + b.h, items, s->count, choose, s);
}

static int combo_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_combo_t *s = (gui_combo_t *)widget;
    if(s->disabled || !s->count) return 0;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(!ev->value) open_combo(s);
        return 1;
    }
    if(ev->type != GUI_KEY || (ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)))
        return 0;
    int index = s->selected;
    switch(ev->code) {
    case KC_SPACE: case KC_ENTER:
        if(ev->value == 1) open_combo(s);
        return 1;
    case KC_UP: if(index > 0) index--; break;
    case KC_DOWN: if(index < s->count - 1) index++; break;
    case KC_HOME: index = 0; break;
    case KC_END: index = s->count - 1; break;
    default: return 0;
    }
    if(ev->value) choose(index, s);
    return 1;
}

static const gui_widget_ops_t combo_ops = {.paint = combo_paint, .event = combo_event, .focusable = 1};

void gui_combo_init(gui_combo_t *s, gui_rect_t b, const char *const *labels, int count,
                    int selected, void (*changed)(gui_combo_t *), void *data) {
    if(!labels || count < 0) count = 0;
    if(count > GUI_MENU_MAX_ITEMS) count = GUI_MENU_MAX_ITEMS;
    if(selected < 0 || selected >= count) selected = count ? 0 : -1;
    *s = (gui_combo_t){.labels = labels, .count = count, .selected = selected,
        .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER,
        .focus = GUI_STYLE_ACCENT, .changed = changed, .data = data};
    gui_widget_init(&s->widget, &combo_ops, b);
    gui_theme_apply_default(&s->widget, gui_style_combo);
}

/* Close only library menus owned by a hidden/detached widget. */
void gui_widget_cancel_menus(gui_widget_t *widget) {
    if(widget->ops == &combo_ops) gui_menu_cancel(choose, widget);
    gui_edit_cancel_menu(widget);
    gui_menubar_cancel_widget(widget);
    for(gui_widget_t *child = widget->children; child; child = child->next)
        gui_widget_cancel_menus(child);
}
