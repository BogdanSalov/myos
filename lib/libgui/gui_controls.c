#include <gui_theme.h>
#include "gui_appearance.h"
#include <gui_controls.h>
#include <input.h>
#include <gui_edit.h>
#include <gui_text.h>
#include <myos.h>
#include <string.h>

/* Width of the first end bytes of a label. */
static int label_x(const gui_label_t *label, size_t end) {
    char part[512];
    if(end > sizeof(part) - 1) end = sizeof(part) - 1;
    memcpy(part, label->text, end);
    part[end] = 0;
    return gui_text_width(part, 1);
}

/* The program may have changed the text since: never beyond its end. */
static int label_selection(const gui_label_t *label, size_t *lo, size_t *hi) {
    if(!label->text || !label->widget.tree || label->widget.tree->selection != &label->widget)
        return 0;
    size_t length = strlen(label->text);
    *lo = label->cursor < label->anchor ? label->cursor : label->anchor;
    *hi = label->cursor < label->anchor ? label->anchor : label->cursor;
    if(*hi > length) *hi = length;
    return *lo < *hi;
}

static void label_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_label_t *label = (gui_label_t *)widget;
    size_t lo, hi;
    if(label_selection(label, &lo, &hi)) {
        int x = label_x(label, lo);
        gui_render_fill(renderer, (gui_rect_t){r.x + x, r.y, label_x(label, hi) - x, r.h},
                        GUI_EDIT_SELECTION);
    }
    gui_render_text(renderer, r.x, r.y, r.w, label->text, label->color, 1);
}

static size_t label_pos(gui_label_t *label, int x) {
    x -= gui_widget_window_bounds(&label->widget).x;
    size_t length = strlen(label->text), pos = 0;
    int before = 0;
    while(pos < length) {
        size_t next = gui_edit_next(label->text, length, pos);
        int w = label_x(label, next);
        if(w >= x) return x - before < w - x ? pos : next;
        before = w;
        pos = next;
    }
    return length;
}

static int label_can(const gui_widget_t *widget, int command) {
    size_t lo, hi;
    return command == GUI_EDIT_SELECT_ALL ||
           (command == GUI_EDIT_COPY && label_selection((const gui_label_t *)widget, &lo, &hi));
}

static int label_run(gui_widget_t *widget, int command) {
    gui_label_t *label = (gui_label_t *)widget;
    size_t lo, hi;
    if(command == GUI_EDIT_SELECT_ALL && label->text) {
        label->anchor = 0;
        label->cursor = strlen(label->text);
        widget->tree->selection = widget;
        gui_widget_invalidate(widget);
    } else if(command == GUI_EDIT_COPY && label_selection(label, &lo, &hi)) {
        return gui_clipboard_set(label->text + lo, hi - lo);
    }
    return 0;
}

/* Only with a selection: else the click is for the menu of the window. */
static int label_menu(gui_widget_t *widget, int x, int y) {
    size_t lo, hi;
    return label_selection((gui_label_t *)widget, &lo, &hi) &&
           gui_edit_open_menu(widget, x, y, 1, label_can, label_run);
}

static int label_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_label_t *label = (gui_label_t *)widget;
    size_t lo, hi;
    if(event->type == GUI_KEY)
        return gui_edit_key(event) == GUI_EDIT_COPY && label_selection(label, &lo, &hi) &&
               (label_run(widget, GUI_EDIT_COPY), 1);
    if(!label->text) return 0;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT && event->value) {
        size_t pos = label_pos(label, event->x);
        unsigned long now = ticks();
        label->cursor = label->anchor = pos;
        if(pos == label->last_click_pos && now - label->last_click <= GUI_EDIT_DOUBLE_CLICK_MS) {
            gui_edit_word(label->text, strlen(label->text), pos, &label->anchor, &label->cursor);
            now = 0;
        }
        label->last_click = now;
        label->last_click_pos = pos;
        widget->tree->selection = widget;
        gui_widget_invalidate(widget);
        return 0;   /* A click on the label is still the window's. */
    }
    if(event->type == GUI_MOTION && widget->tree->capture == widget) {
        size_t pos = label_pos(label, event->x);
        /* The pointer trembling after a double click keeps the word. */
        if(pos == label->cursor || (!label->last_click && pos == label->last_click_pos)) return 1;
        label->cursor = pos;
        gui_widget_invalidate(widget);
        return 1;
    }
    return 0;
}

void gui_label_init(gui_label_t *label, gui_rect_t r, const char *text, uint32_t color) {
    static const gui_widget_ops_t ops = {.paint = label_paint, .event = label_event,
                                         .ignores_state = 1, .passive = 1};
    *label = (gui_label_t){.text = text, .color = color, .last_click_pos = (size_t)-1};
    gui_widget_init(&label->widget, &ops, r);
    label->widget.context_menu = label_menu;
}

static void list_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                       gui_rect_t r, unsigned state) {
    gui_list_view_t *list = (gui_list_view_t *)widget;
    int height = list->row_height;
    int visible = gui_list_rows(r.h, height);
    if(!visible) return;

    gui_rect_t saved = renderer->clip;
    int first = (saved.y - r.y) / height;
    int end = (saved.y - r.y + saved.h + height - 1) / height;
    if(end > visible) end = visible;
    for(int row = first; row < end && row < list->count - list->offset; row++) {
        int index = list->offset + row;
        gui_rect_t rect = {r.x, r.y + row * height, r.w, height};
        renderer->clip = gui_render_intersect(saved, rect);
        int selected = gui_list_view_is_selected(list,index);
        int hot = (state & GUI_WIDGET_HOVERED) && index==list->hot_row;
        if(selected || hot || (row & 1))
            gui_render_rounded_fill(renderer,(gui_rect_t){rect.x+list->inset,rect.y+1,
                rect.w-2*list->inset,height-2},4,selected?list->selection:hot?GUI_STYLE_HOVER:list->stripe);
        if(list->paint_row) list->paint_row(renderer, rect, index, selected);
    }
    renderer->clip = saved;
    if(list->scrollbar && visible < list->count && r.w >= 6) {
        int track_h = visible * height;
        int thumb_h = (int)((int64_t)track_h * visible / list->count);
        if(thumb_h < 12) thumb_h = track_h < 12 ? track_h : 12;
        int offset = (int)((int64_t)(track_h - thumb_h) * list->offset /
                           (list->count - visible));
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - 5, r.y, 2, track_h}, list->track);
        gui_render_rounded_fill(renderer, (gui_rect_t){r.x + r.w - 6, r.y + offset, 4, thumb_h}, 2, list->thumb);
    }
}

int gui_list_view_row_at(const gui_list_view_t *list, int x, int y) {
    if(!list->widget.tree) return -1;
    gui_rect_t r = gui_widget_window_bounds((gui_widget_t *)&list->widget);
    int64_t dy = (int64_t)y - r.y;
    if(x < r.x || x >= (int64_t)r.x + r.w || dy < 0 ||
       dy / list->row_height >= gui_list_rows(r.h, list->row_height))
        return -1;
    int row = (int)(dy / list->row_height);
    return row < list->count - list->offset ? list->offset + row : -1;
}

int gui_list_view_is_selected(const gui_list_view_t *l,int row) {
    return row>=0 && row<l->count && (l->is_selected?l->is_selected(l->selection_data,row):row==l->selected);
}

static int list_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_list_view_t *list = (gui_list_view_t *)widget;
    if(gui_drag_began(&list->press, event) && list->drag_row) {
        list->drag_row(list->pressed);
        return 1;
    }
    if(event->type==GUI_MOTION) {
        int hot=gui_list_view_row_at(list,event->x,event->y);
        if(hot!=list->hot_row) { list->hot_row=hot; gui_widget_invalidate(widget); }
        return 0;
    }
    if(event->type != GUI_BUTTON || event->code != BTN_LEFT) return 0;
    if(!event->value) return 1;
    int index = gui_list_view_row_at(list, event->x, event->y);
    list->press.armed = index >= 0 && list->drag_row;
    list->pressed = index;
    if(list->select_modified) list->select_modified(list->selection_data,index,event->mods);
    else if(index>=0 && list->select_row) list->select_row(index);
    return 1;
}

void gui_list_view_init(gui_list_view_t *list, int row_height,
                        void (*paint_row)(gui_renderer_t *, gui_rect_t, int, int),
                        void (*select_row)(int)) {
    static const gui_widget_ops_t ops = {.paint = list_paint, .event = list_event};
    *list = (gui_list_view_t){.row_height = row_height > 0 ? row_height : 1,
                             .selected = -1, .hot_row=-1, .paint_row = paint_row, .select_row = select_row};
    gui_widget_init(&list->widget, &ops, (gui_rect_t){0});
    gui_theme_apply_default(&list->widget, gui_style_list_view);
}

void gui_list_view_update(gui_list_view_t *list, int count, int offset, int selected) {
    list->count = count > 0 ? count : 0;
    list->offset = gui_list_scroll(offset, list->count,
        gui_list_rows(list->widget.bounds.h, list->row_height));
    list->selected = selected;
}

static void check_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    gui_check_box_t *check = (gui_check_box_t *)widget;
    int size=check->skin.enabled?(r.h<r.w?r.h:r.w):(r.h<14?r.h:14);
    gui_rect_t box = {r.x, r.y + (r.h - size) / 2, size, size};
    if(check->skin.enabled){gui_control_skin_t skin=check->skin;if(check->radio)skin.radius=size/2;gui_control_skin_paint(renderer,box,&skin,check->box,skin.border);}
    else gui_render_rounded_box(renderer, box, 4, check->box, state & (GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED)
                                      ? check->highlight : check->foreground);
    if(check->checked && size > 6)
        gui_render_rounded_fill(renderer, (gui_rect_t){box.x + 3, box.y + 3, size - 6, size - 6}, check->radio?(size-6)/2:2,
                        check->mark);
    if(check->label && r.w > size + 6)
        gui_render_text(renderer, r.x + size + 6, r.y + (r.h - 12) / 2,
                        r.w - size - 6, check->label, check->foreground, 1);
}

static void check_toggle(gui_check_box_t *check) {
    check->checked = !check->checked;
    gui_widget_invalidate(&check->widget);
    if(check->toggled) check->toggled(check->data);
}

static int check_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_check_box_t *check = (gui_check_box_t *)widget;
    if(check->skin.disabled)return 0;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(!event->value) check_toggle(check);
        return 1;
    }
    if(event->type == GUI_KEY && (event->code == KC_SPACE || event->code == KC_ENTER)) {
        if(event->value == 1) check_toggle(check);
        return 1;
    }
    return 0;
}

void gui_check_box_init(gui_check_box_t *check, gui_rect_t r, const char *label, int checked,
                        void (*toggled)(void *), void *data) {
    static const gui_widget_ops_t ops = {.paint = check_paint, .event = check_event,
                                         .focusable = 1};
    *check = (gui_check_box_t){.label = label, .checked = !!checked,
                               .box = GUI_STYLE_BACKGROUND, .mark = GUI_STYLE_ACCENT,
                               .foreground = GUI_STYLE_TEXT, .highlight = GUI_STYLE_ACCENT,
                               .toggled = toggled, .data = data};
    gui_widget_init(&check->widget, &ops, r);
    gui_theme_apply_default(&check->widget, gui_style_check_box);
}

static void image_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_image_t *image = (gui_image_t *)widget;
    gui_render_fill(renderer, r, image->background);
    if(!image->rgba || !image->width || !image->height || r.w <= 0 || r.h <= 0) return;
    uint64_t w = image->width, h = image->height;
    gui_rect_t source = {0, 0, w, h}, dst = r;
    if(image->fit == GUI_IMAGE_COVER) {
        if(w * r.h > h * r.w) {
            source.w = h * r.w / r.h;
            if(source.w < 1) source.w = 1;
            source.x = (w - source.w) / 2;
        } else {
            source.h = w * r.h / r.w;
            if(source.h < 1) source.h = 1;
            source.y = (h - source.h) / 2;
        }
    } else if(image->fit == GUI_IMAGE_CONTAIN) {
        if(w * r.h > h * r.w) {
            dst.h = h * r.w / w;
            if(dst.h < 1) dst.h = 1;
            dst.y += (r.h - dst.h) / 2;
        } else {
            dst.w = w * r.h / h;
            if(dst.w < 1) dst.w = 1;
            dst.x += (r.w - dst.w) / 2;
        }
    }
    gui_render_image(renderer, dst, image->rgba, image->width, source);
}

void gui_image_init(gui_image_t *image, gui_rect_t r, const uint8_t *rgba,
                    uint32_t width, uint32_t height, int fit, uint32_t background) {
    static const gui_widget_ops_t ops = {.paint = image_paint, .ignores_state = 1};
    *image = (gui_image_t){.rgba = rgba, .width = width, .height = height,
                          .fit = fit, .background = background};
    gui_widget_init(&image->widget, &ops, r);
}

static void panel_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_panel_t *panel = (gui_panel_t *)widget;
    gui_render_fill(renderer, r, panel->background);
    if(panel->borders & GUI_PANEL_TOP)
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y, r.w, 1}, panel->border);
    if(panel->borders & GUI_PANEL_BOTTOM)
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y + r.h - 1, r.w, 1}, panel->border);
    if(panel->borders & GUI_PANEL_LEFT)
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y, 1, r.h}, panel->border);
    if(panel->borders & GUI_PANEL_RIGHT)
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - 1, r.y, 1, r.h}, panel->border);
}

void gui_panel_init(gui_panel_t *panel, uint32_t background, uint32_t border, unsigned borders) {
    static const gui_widget_ops_t ops = {.paint = panel_paint, .ignores_state = 1};
    *panel = (gui_panel_t){.background = background, .border = border, .borders = borders};
    gui_widget_init(&panel->widget, &ops, (gui_rect_t){0});
}

static void meter_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    (void)state;
    gui_meter_t *m = (gui_meter_t *)widget;
    gui_render_fill(renderer, r, m->background);
    int w = (int)((int64_t)(r.w - 2) * m->permille / 1000);
    if(w > 0) gui_render_fill(renderer, (gui_rect_t){r.x + 1, r.y + 1, w, r.h - 2}, m->fill);
    gui_render_outline(renderer, r, m->border);
    if(m->text[0] && r.w > 12)
        gui_render_text(renderer, r.x + 6, r.y + (r.h - 15) / 2, r.w - 12, m->text, m->foreground, 1);
}

void gui_meter_init(gui_meter_t *m, uint32_t fill) {
    static const gui_widget_ops_t ops = {.paint = meter_paint, .ignores_state = 1};
    *m = (gui_meter_t){.fill = fill, .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT,
                       .border = GUI_STYLE_BORDER};
    gui_widget_init(&m->widget, &ops, (gui_rect_t){0});
    gui_theme_apply_default(&m->widget, gui_style_meter);
}

void gui_meter_set(gui_meter_t *m, int permille, const char *text) {
    if(permille < 0) permille = 0;
    if(permille > 1000) permille = 1000;
    if(!text) text = "";
    if(permille == m->permille && strncmp(text, m->text, sizeof(m->text) - 1) == 0) return;
    m->permille = permille;
    strncpy(m->text, text, sizeof(m->text) - 1);
    m->text[sizeof(m->text) - 1] = 0;
    gui_widget_invalidate(&m->widget);
}

static int tab_width(const gui_tabs_t *tabs, gui_rect_t r, int i) {
    int w=gui_text_width(tabs->labels[i] ? tabs->labels[i] : "",1)+28;
    if(!tabs->add_requested && !tabs->close_requested) return w;
    w+=tabs->close_requested?22:0;
    if(w<112)w=112;
    if(w>220)w=220;
    int room=r.w-4-(tabs->add_requested?34:0)-2*tabs->count;
    int limit=tabs->count?room/tabs->count:room;
    if(limit<1)limit=1;
    return w<limit?w:limit;
}
static int tabs_end(const gui_tabs_t *tabs, gui_rect_t r) {
    int x=r.x+4;
    for(int i=0;i<tabs->count;i++)x+=tab_width(tabs,r,i)+2;
    return x;
}
static int tabs_close_at(const gui_tabs_t *tabs,gui_rect_t r,int i,int x) {
    int pos=r.x+4;
    for(int j=0;j<i;j++)pos+=tab_width(tabs,r,j)+2;
    int w=tab_width(tabs,r,i);
    return tabs->close_requested && w>=26 && x>=pos+w-24;
}
void gui_tabs_set_actions(gui_tabs_t *tabs,void (*add)(gui_tabs_t *),
                          void (*close)(gui_tabs_t *,int)) {
    tabs->add_requested=add;tabs->close_requested=close;
    gui_widget_invalidate(&tabs->widget);
}

int gui_tabs_at(const gui_tabs_t *tabs, int x, int y) {
    if(!tabs->widget.tree) return -1;
    gui_rect_t r = gui_widget_window_bounds((gui_widget_t *)&tabs->widget);
    if(y < r.y || y >= r.y + r.h || x < r.x || x >= r.x+r.w) return -1;
    int pos = r.x + 4;
    for(int i = 0; i < tabs->count; i++) {
        int w = tab_width(tabs,r,i);
        if(x >= pos && x < pos + w) return i;
        pos += w + 2;
    }
    return -1;
}

static void tabs_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                       gui_rect_t r, unsigned state) {
    gui_tabs_t *tabs = (gui_tabs_t *)widget;
    gui_render_fill(renderer, r, tabs->background);
    gui_render_fill(renderer, (gui_rect_t){r.x, r.y + r.h - 1, r.w, 1}, tabs->line);
    int x = r.x + 4;
    for(int i = 0; i < tabs->count; i++) {
        int w = tab_width(tabs,r,i);
        gui_rect_t tab = {x, r.y + 3, w, r.h - 3};
        int active = i == tabs->selected;
        if(active) {
            gui_render_rounded_fill(renderer, tab, 5, tabs->active_background);
            if(tab.w>10)gui_render_fill(renderer, (gui_rect_t){tab.x + 5, tab.y + tab.h - 3, tab.w - 10, 2}, tabs->accent);
            if(state & GUI_WIDGET_FOCUSED)
                gui_render_outline(renderer, tab, tabs->accent);
        } else if((state & GUI_WIDGET_HOVERED) && i==tabs->hot_tab) {
            gui_render_rounded_fill(renderer,tab,5,tabs->hover);
        }
        uint32_t fg=active?tabs->active_foreground:tabs->foreground;
        int text_width=w-20-(tabs->close_requested?24:0);
        if(text_width>0)gui_render_text(renderer,x+14,tab.y+(tab.h-15)/2+1,text_width,tabs->labels[i],fg,1);
        if(tabs->close_requested && w>=26)
            gui_render_text(renderer,x+w-19,tab.y+(tab.h-15)/2+1,16,"x",fg,1);
        x += w + 2;
    }
    if(tabs->add_requested && x+28<=r.x+r.w) {
        gui_rect_t plus={x,r.y+3,28,r.h-6};
        gui_render_rounded_fill(renderer,plus,5,tabs->active_background);
        gui_render_text(renderer,x+10,r.y+(r.h-15)/2+1,16,"+",tabs->active_foreground,1);
    }
}

void gui_tabs_select(gui_tabs_t *tabs, int index) {
    if(index < 0 || index >= tabs->count || index == tabs->selected) return;
    int old = tabs->selected;
    if(old >= 0 && tabs->pages[old]) gui_widget_set_hidden(tabs->pages[old], 1);
    tabs->selected = index;
    if(tabs->pages[index]) gui_widget_set_hidden(tabs->pages[index], 0);
    gui_widget_invalidate(&tabs->widget);
    if(tabs->changed) tabs->changed(tabs, index);
}

static int tabs_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_tabs_t *tabs = (gui_tabs_t *)widget;
    if(ev->type==GUI_MOTION) {
        int hot=gui_tabs_at(tabs,ev->x,ev->y);
        if(hot!=tabs->hot_tab) { tabs->hot_tab=hot; gui_widget_invalidate(widget); }
        return 0;
    }
    if(ev->type == GUI_BUTTON) {
        if(ev->value && (ev->code==BTN_LEFT || ev->code==BTN_MIDDLE)) {
            int i=gui_tabs_at(tabs,ev->x,ev->y);
            gui_rect_t r=gui_widget_window_bounds(widget);
            if(i>=0) {
                if(tabs->close_requested && (ev->code==BTN_MIDDLE || tabs_close_at(tabs,r,i,ev->x)))
                    tabs->close_requested(tabs,i);
                else if(ev->code==BTN_LEFT)gui_tabs_select(tabs,i);
            } else if(ev->code==BTN_LEFT && tabs->add_requested) {
                int x=tabs_end(tabs,r);
                if(ev->x>=x && ev->x<x+28 && x+28<=r.x+r.w)tabs->add_requested(tabs);
            }
        }
        return 1;
    }
    if(ev->type == GUI_KEY && ev->value && !(ev->mods & (INPUT_MOD_CTRL|INPUT_MOD_ALT))) {
        if(ev->code==KC_HOME || ev->code==KC_END) {
            gui_tabs_select(tabs,ev->code==KC_HOME?0:tabs->count-1); return 1;
        }
        if(ev->code == KC_LEFT) {
            gui_tabs_select(tabs, tabs->selected > 0 ? tabs->selected - 1 : tabs->count - 1);
            return 1;
        }
        if(ev->code == KC_RIGHT) {
            gui_tabs_select(tabs, tabs->selected + 1 < tabs->count ? tabs->selected + 1 : 0);
            return 1;
        }
    }
    return 0;
}

void gui_tabs_init(gui_tabs_t *tabs, void (*changed)(gui_tabs_t *, int), void *data) {
    static const gui_widget_ops_t ops = {.paint = tabs_paint, .event = tabs_event,
                                         .focusable = 1};
    *tabs = (gui_tabs_t){.selected = -1,.hot_tab=-1,
                         .changed = changed, .data = data,
                         .background = GUI_STYLE_PANEL, .foreground = GUI_STYLE_MUTED,
                         .active_background = GUI_STYLE_SURFACE, .active_foreground = GUI_STYLE_TEXT,
                         .accent = GUI_STYLE_ACCENT, .line = GUI_STYLE_BORDER, .hover = GUI_STYLE_HOVER};
    gui_widget_init(&tabs->widget, &ops, (gui_rect_t){0});
    gui_theme_apply_default(&tabs->widget, gui_style_tabs);
}

int gui_tabs_add(gui_tabs_t *tabs, const char *label, gui_widget_t *page) {
    if(tabs->count >= GUI_TABS_MAX) return -1;
    tabs->labels[tabs->count] = label;
    tabs->pages[tabs->count] = page;
    if(page) gui_widget_set_hidden(page, tabs->count != 0);
    if(tabs->selected < 0) tabs->selected = 0;
    int index=tabs->count++;
    gui_widget_invalidate(&tabs->widget);
    return index;
}

#define SLIDER_KNOB 10

static int slider_x(const gui_slider_t *slider, gui_rect_t r) {
    int room = r.w - SLIDER_KNOB;
    return slider->max > 0 && room > 0 ? (int)((int64_t)slider->value * room / slider->max) : 0;
}

static void slider_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                         gui_rect_t r, unsigned state) {
    gui_slider_t *slider = (gui_slider_t *)widget;
    int x = slider_x(slider, r), y = r.y + r.h / 2;
    int active = !slider->disabled &&
                 ((state & (GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED)) || slider->dragging);
    gui_render_rounded_fill(renderer, (gui_rect_t){r.x, y - 2, r.w, 4}, 2, slider->track);
    gui_render_rounded_fill(renderer, (gui_rect_t){r.x, y - 2, x + SLIDER_KNOB / 2, 4}, 2, slider->disabled?GUI_STYLE_BORDER_STRONG:slider->fill);
    if(slider->disabled) return;
    /* A round handle out of three boxes */
    int size = active ? SLIDER_KNOB + 2 : SLIDER_KNOB, left = r.x + x - (size - SLIDER_KNOB) / 2;
    gui_render_rounded_fill(renderer, (gui_rect_t){left, y - size / 2, size, size}, size / 2, slider->handle);
}

static void slider_change(gui_slider_t *slider, int64_t value, int final) {
    value = value < 0 ? 0 : value > slider->max ? slider->max : value;
    if(value == slider->value && !final) return;
    slider->value = (int)value;
    gui_widget_invalidate(&slider->widget);
    if(slider->changed) slider->changed(slider, final);
}

static int slider_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_slider_t *slider = (gui_slider_t *)widget;
    if(slider->disabled) return 0;
    if(event->type == GUI_WHEEL) {
        slider_change(slider, (int64_t)slider->value + (int64_t)event->value * slider->step, 1);
        return 1;
    }
    if(event->type == GUI_KEY) {
        if(event->code != KC_LEFT && event->code != KC_RIGHT && event->code!=KC_HOME && event->code!=KC_END && event->code!=KC_PAGEUP && event->code!=KC_PAGEDOWN) return 0;
        if(event->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) return 0;
        if(event->value) {
            int64_t page=slider->max/10;
            if(page<slider->step) page=slider->step;
            int64_t value=slider->value;
            switch(event->code) {
            case KC_HOME: value=0; break;
            case KC_END: value=slider->max; break;
            case KC_PAGEUP: value+=page; break;
            case KC_PAGEDOWN: value-=page; break;
            case KC_LEFT: value-=slider->step; break;
            default: value+=slider->step; break;
            }
            slider_change(slider,value,1);
        }
        return 1;
    }
    if(event->type == GUI_BUTTON && event->code != BTN_LEFT) return 0;
    if(event->type == GUI_BUTTON && event->value) slider->dragging = 1;
    if(!slider->dragging) return event->type == GUI_MOTION;
    gui_rect_t r = gui_widget_window_bounds(widget);
    int room = r.w - SLIDER_KNOB, released = event->type == GUI_BUTTON && !event->value;
    if(released) slider->dragging = 0;
    if(room > 0)
        slider_change(slider, ((int64_t)(event->x - r.x - SLIDER_KNOB / 2) * slider->max + room / 2) / room,
                      released);
    return 1;
}

void gui_slider_init(gui_slider_t *slider, int max, int step,
                     void (*changed)(gui_slider_t *, int final), void *data) {
    static const gui_widget_ops_t ops = {.paint = slider_paint, .event = slider_event,
                                         .focusable = 1, .drags = 1};
    *slider = (gui_slider_t){.max = max > 0 ? max : 0, .step = step > 0 ? step : 1,
                             .track = GUI_STYLE_BORDER, .fill = GUI_STYLE_ACCENT, .handle = GUI_STYLE_TEXT,
                             .changed = changed, .data = data};
    gui_widget_init(&slider->widget, &ops, (gui_rect_t){0});
    gui_theme_apply_default(&slider->widget, gui_style_slider);
}

void gui_slider_set(gui_slider_t *slider, int value) {
    /* The drag ended without its release: the window lost the pointer */
    if(slider->dragging && slider->widget.tree && slider->widget.tree->capture != &slider->widget)
        slider->dragging = 0;
    value = value < 0 ? 0 : value > slider->max ? slider->max : value;
    if(slider->dragging || value == slider->value) return;
    slider->value = value;
    gui_widget_invalidate(&slider->widget);
}
