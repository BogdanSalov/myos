#include <gui_theme.h>
#include "gui_appearance.h"
#include <gui_table.h>
#include <gui_edit.h>
#include <gui_redraw.h>
#include <gui_text.h>
#include <input.h>
#include <myos.h>
#include <string.h>
#include <errno.h>
#include "gui_components_internal.h"

static const gui_widget_ops_t table_ops;

#define PAD          6
#define SCROLLBAR_W  8
#define DOUBLE_MS    400

static int body_top(const gui_table_t *t) {
    return t->header_height;
}

int gui_table_visible_rows(const gui_table_t *t) {
    return gui_list_rows(t->widget.bounds.h - body_top(t), t->row_height);
}

static int max_offset(const gui_table_t *t) {
    int rows = gui_table_visible_rows(t);
    return t->count > rows ? t->count - rows : 0;
}

static void set_offset(gui_table_t *t, int64_t offset) {
    int o = gui_list_scroll(offset, t->count, gui_table_visible_rows(t));
    if(o == t->offset) return;
    t->offset = o;
    gui_widget_invalidate(&t->widget);
}

void gui_table_reveal(gui_table_t *t, int row) {
    set_offset(t, gui_list_reveal(t->offset, row, t->count, gui_table_visible_rows(t)));
}

void gui_table_set_selected(gui_table_t *t, int row) {
    if(row < -1 || row >= t->count) row = -1;
    if(t->selection_model) {
        if(gui_selection_choose(t->selection_model, t->model, row, GUI_SELECT_REPLACE) < 0) return;
        gui_table_sync_selection(t);
        return;
    }
    if(row == t->selected) return;
    t->selected = row;
    gui_widget_invalidate(&t->widget);
    if(row >= 0) gui_table_reveal(t, row);
}

static void set_count(gui_table_t *t, int count) {
    t->count = count > 0 ? count : 0;
    if(t->selected >= t->count) t->selected = t->count - 1;
    t->offset = gui_list_scroll(t->offset, t->count, gui_table_visible_rows(t));
    t->last_click = -1;
    gui_widget_invalidate(&t->widget);
}

void gui_table_set_count(gui_table_t *t, int count) {
    if(!t->model) set_count(t, count);
}

void gui_table_sync_selection(gui_table_t *t) {
    if(!t->selection_model) return;
    int old = t->selected;
    t->selected = gui_selection_current(t->selection_model, t->model);
    gui_widget_invalidate(&t->widget);
    if(t->selected >= 0 && t->selected != old) gui_table_reveal(t, t->selected);
}

static void model_changed(gui_model_observer_t *o, int kind, int first, int count) {
    gui_table_t *t = o->data;
    if(kind == GUI_MODEL_RESET) {
        int old = t->selected;
        set_count(t, t->model->count);
        if(t->selection_model) {
            t->selected = old;
            gui_selection_sync(t->selection_model, t->model);
            gui_table_sync_selection(t);
        }
    } else if(t->widget.tree) {
        /* Only damage the visible changed rows, not the header or other widgets. */
        gui_rect_t b = gui_widget_window_bounds(&t->widget);
        int lo = first > t->offset ? first : t->offset;
        int end = first + count, visible = gui_table_visible_rows(t);
        int hi = end - t->offset < visible ? end - t->offset : visible;
        if(hi > lo - t->offset)
            gui_redraw_add(t->widget.tree->redraw, t->widget.tree->window,
                (gui_rect_t){b.x, b.y + body_top(t) + (lo - t->offset) * t->row_height,
                             b.w, (hi - (lo - t->offset)) * t->row_height});
    }
}

int gui_table_bind_model(gui_table_t *t, gui_model_t *m, gui_selection_t *s) {
    if(!t || !m || t->model) { errno = EINVAL; return -1; }
    if(gui_model_observe(m, &t->model_observer, model_changed, t) < 0) return -1;
    t->model = m;
    t->selection_model = s;
    model_changed(&t->model_observer, GUI_MODEL_RESET, 0, m->count);
    return 0;
}

void gui_table_unbind_model(gui_table_t *t) {
    if(!t || !t->model || gui_model_unobserve(&t->model_observer) < 0) return;
    t->model = NULL;
    t->selection_model = NULL;
    gui_widget_invalidate(&t->widget);
}

void gui_table_forget(gui_widget_t *w) {
    if(w->ops == &table_ops) gui_table_unbind_model((gui_table_t *)w);
}

static void get_cell(gui_table_t *t, int row, int col, char *out, size_t size, uint32_t *color) {
    if(t->model && t->model->cell) t->model->cell(t->model->data, row, col, out, size, color);
    else if(t->cell) t->cell(t, row, col, out, size, color);
}

/* Column c's left edge and width inside a table of width w. */
static void column_span(const gui_table_t *t, int w, int c, int *x, int *cw) {
    int fixed = 0, flexible = 0;
    for(int i = 0; i < t->column_count; i++) {
        if(t->columns[i].width > 0) fixed += t->columns[i].width;
        else flexible++;
    }
    int left = w - SCROLLBAR_W - fixed, share = flexible ? left / flexible : 0;
    if(share < 40) share = 40;
    int pos = 0;
    for(int i = 0; i < c; i++)
        pos += t->columns[i].width > 0 ? t->columns[i].width : share;
    *x = pos;
    *cw = t->columns[c].width > 0 ? t->columns[c].width : share;
}

static void cell_text(gui_renderer_t *renderer, int x, int y, int w, int align,
                      const char *s, uint32_t color) {
    if(w <= 2 * PAD || !s[0]) return;
    int avail = w - 2 * PAD;
    if(align == GUI_ALIGN_RIGHT) {
        int tw = gui_text_width(s, 1);
        if(tw < avail) {
            gui_render_text(renderer, x + w - PAD - tw, y, tw + 1, s, color, 1);
            return;
        }
    }
    gui_render_text(renderer, x + PAD, y, avail, s, color, 1);
}

/* A small triangle after a title: up for ascending, down for descending. */
static void sort_mark(gui_renderer_t *renderer, int x, int y, int down, uint32_t color) {
    for(int i = 0; i < 4; i++) {
        int row = down ? i : 3 - i;
        gui_render_fill(renderer, (gui_rect_t){x + i, y + row, 7 - 2 * i, 1}, color);
    }
}

static void table_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    gui_table_t *t = (gui_table_t *)widget;
    gui_rect_t saved = renderer->clip;
    gui_render_fill(renderer, r, t->background);

    if(t->header_height > 0) {
        gui_rect_t head = {r.x, r.y, r.w, t->header_height};
        gui_render_fill(renderer, head, t->header_background);
        gui_render_fill(renderer, (gui_rect_t){r.x, r.y + t->header_height - 1, r.w, 1}, t->line);
        int ty = r.y + (t->header_height - 15) / 2;
        for(int c = 0; c < t->column_count; c++) {
            int x, w;
            column_span(t, r.w, c, &x, &w);
            gui_rect_t cell = {r.x + x, r.y, w, t->header_height};
            renderer->clip = gui_render_intersect(saved, cell);
            const char *title = t->columns[c].title ? t->columns[c].title : "";
            int mark = c == t->sort_column && t->sortable;
            int tw = gui_text_width(title, 1);
            int tx = t->columns[c].align == GUI_ALIGN_RIGHT ? cell.x + w - PAD - tw - (mark ? 10 : 0)
                                                           : cell.x + PAD;
            if(tx < cell.x + PAD) tx = cell.x + PAD;
            gui_render_text(renderer, tx, ty, w - 2 * PAD - (mark ? 10 : 0), title,
                            t->header_foreground, 1);
            if(mark)
                sort_mark(renderer, tx + (tw < w - 2 * PAD - 10 ? tw : w - 2 * PAD - 10) + 4,
                          r.y + t->header_height / 2 - 2, t->sort_descending, t->header_foreground);
            if(c > 0)
                gui_render_fill(renderer, (gui_rect_t){cell.x, r.y + 4, 1, t->header_height - 8}, t->line);
        }
        renderer->clip = saved;
    }

    int top = r.y + body_top(t), h = t->row_height;
    int visible = gui_table_visible_rows(t);
    if(t->count == 0) {
        if(t->empty_text)
            gui_render_text(renderer, r.x + 12, top + 10, r.w - 24, t->empty_text, t->muted, 1);
        return;
    }
    int first = (saved.y - top) / h, end = (saved.y + saved.h - top + h - 1) / h;
    if(first < 0) first = 0;
    if(end > visible) end = visible;
    uint32_t selection = (state & GUI_WIDGET_FOCUSED) ? t->selection : t->selection_inactive;
    char text[256];
    for(int row = first; row < end && t->offset + row < t->count; row++) {
        int index = t->offset + row;
        gui_rect_t line = {r.x, top + row * h, r.w - SCROLLBAR_W, h};
        gui_rect_t rclip = gui_render_intersect(saved, line);
        if(rclip.w <= 0) continue;
        renderer->clip = rclip;
        if(t->selection_model ? gui_selection_contains(t->selection_model, gui_model_id(t->model, index)) :
                                index == t->selected) gui_render_rounded_fill(renderer, (gui_rect_t){line.x+2,line.y+1,line.w-4,line.h-2}, 4, selection);
        else if(row & 1) gui_render_fill(renderer, line, t->stripe);
        int ty = line.y + (h - 15) / 2;
        for(int c = 0; c < t->column_count; c++) {
            int x, w;
            column_span(t, r.w, c, &x, &w);
            gui_rect_t cell = {r.x + x, line.y, w, h};
            renderer->clip = gui_render_intersect(rclip, cell);
            if(renderer->clip.w <= 0) continue;
            uint32_t color = t->foreground;
            text[0] = 0;
            get_cell(t, index, c, text, sizeof(text), &color);
            text[sizeof(text) - 1] = 0;
            cell_text(renderer, cell.x, ty, w, t->columns[c].align, text, color);
        }
    }
    renderer->clip = saved;

    if(visible < t->count && r.w > SCROLLBAR_W) {
        int track_h = r.h - body_top(t);
        int thumb_h = (int)((int64_t)track_h * visible / t->count);
        if(thumb_h < 16) thumb_h = track_h < 16 ? track_h : 16;
        int pos = (int)((int64_t)(track_h - thumb_h) * t->offset / max_offset(t));
        gui_render_fill(renderer, (gui_rect_t){r.x + r.w - SCROLLBAR_W, top, SCROLLBAR_W, track_h}, t->track);
        gui_render_rounded_fill(renderer, (gui_rect_t){r.x + r.w - SCROLLBAR_W + 2, top + pos,
                                               SCROLLBAR_W - 4, thumb_h}, 3, t->thumb);
    }
}

int gui_table_row_at(const gui_table_t *t, int x, int y) {
    if(!t->widget.tree) return -1;
    gui_rect_t r = gui_widget_window_bounds((gui_widget_t *)&t->widget);
    int64_t dy = (int64_t)y - r.y - body_top(t);
    if(x < r.x || x >= (int64_t)r.x + r.w - SCROLLBAR_W || dy < 0) return -1;
    int row = (int)(dy / t->row_height);
    if(row >= gui_table_visible_rows(t)) return -1;
    return t->offset + row < t->count ? t->offset + row : -1;
}

static void user_select(gui_table_t *t, int64_t row, unsigned mods) {
    if(t->count == 0) return;
    if(row < 0) row = 0;
    if(row >= t->count) row = t->count - 1;
    int old = t->selected;
    if(t->selection_model) {
        int mode = mods & INPUT_MOD_SHIFT ? GUI_SELECT_RANGE :
                   mods & INPUT_MOD_CTRL ? GUI_SELECT_TOGGLE : GUI_SELECT_REPLACE;
        if(gui_selection_choose(t->selection_model, t->model, row, mode) < 0) return;
        gui_table_sync_selection(t);
        if(t->select && (old != t->selected || t->selection_model->multiple)) t->select(t, t->selected);
    } else {
        gui_table_set_selected(t, row);
        if(old != t->selected && t->select) t->select(t, t->selected);
    }
}

/* Scroll bar drag: the thumb's middle follows the pointer. */
static void drag_to(gui_table_t *t, int y) {
    gui_rect_t r = gui_widget_window_bounds(&t->widget);
    int track_h = r.h - body_top(t);
    int64_t span = max_offset(t);
    if(track_h <= 0 || span <= 0) return;
    int64_t pos = (int64_t)y - r.y - body_top(t);
    set_offset(t, pos * (span + 1) / track_h);
}

static void header_click(gui_table_t *t, int x) {
    if(!t->sortable) return;
    gui_rect_t r = gui_widget_window_bounds(&t->widget);
    for(int c = 0; c < t->column_count; c++) {
        int cx, cw;
        column_span(t, r.w, c, &cx, &cw);
        if(x < r.x + cx || x >= r.x + cx + cw) continue;
        if(t->sort_column == c) t->sort_descending = !t->sort_descending;
        else {
            t->sort_column = c;
            t->sort_descending = t->columns[c].align == GUI_ALIGN_RIGHT;
        }
        gui_widget_invalidate(&t->widget);
        if(t->sort) t->sort(t, c);
        return;
    }
}

/* The cells of the selected row as shown, separated by tabs. */
static void copy_row(gui_table_t *t) {
    char text[GUI_TABLE_MAX_COLUMNS * 256];
    size_t n = 0;
    for(int c = 0; c < t->column_count; c++) {
        uint32_t color = t->foreground;
        if(c) text[n++] = '\t';
        text[n] = 0;
        get_cell(t, t->selected, c, text + n, 255, &color);
        text[n + 254] = 0;
        n += strlen(text + n);
    }
    gui_clipboard_set(text, n);
}

static int table_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_table_t *t = (gui_table_t *)widget;
    gui_rect_t r = gui_widget_window_bounds(widget);
    if(ev->type == GUI_WHEEL) {
        set_offset(t, (int64_t)t->offset - (int64_t)ev->value * 3);
        return 1;
    }
    if(ev->type == GUI_MOTION) {
        if(t->dragging) drag_to(t, ev->y);
        return 1;
    }
    if(ev->type == GUI_BUTTON) {
        if(ev->code != BTN_LEFT) return 0;
        if(!ev->value) {
            t->dragging = 0;
            return 1;
        }
        if(ev->y < r.y + body_top(t)) {
            header_click(t, ev->x);
            return 1;
        }
        if(ev->x >= r.x + r.w - SCROLLBAR_W) {
            if(gui_table_visible_rows(t) < t->count) {
                t->dragging = 1;
                drag_to(t, ev->y);
            }
            return 1;
        }
        int row = gui_table_row_at(t, ev->x, ev->y);
        if(row < 0) return 1;
        unsigned long now = ticks();
        if(!(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT)) && row == t->last_click && now - t->last_click_time <= DOUBLE_MS) {
            t->last_click = -1;
            user_select(t, row, 0);
            if(t->activate) t->activate(t, row);
        } else {
            t->last_click = ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT) ? -1 : row;
            t->last_click_time = now;
            user_select(t, row, ev->mods);
        }
        return 1;
    }
    if(ev->type != GUI_KEY || !ev->value) return 0;
    if(gui_edit_key(ev) == GUI_EDIT_COPY && t->selected >= 0) {
        copy_row(t);
        return 1;
    }
    if(t->selection_model && t->selection_model->multiple && gui_edit_key(ev) == GUI_EDIT_SELECT_ALL) {
        if(gui_selection_all(t->selection_model, t->model) == 0) {
            gui_table_sync_selection(t);
            if(t->select) t->select(t, t->selected);
        }
        return 1;
    }
    int page = gui_table_visible_rows(t);
    if(page < 1) page = 1;
    int cur = t->selected;
    switch(ev->code) {
        case KC_UP: user_select(t, cur < 0 ? 0 : cur - 1, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_DOWN: user_select(t, cur + 1, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_PAGEUP: user_select(t, (int64_t)cur - page, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_PAGEDOWN: user_select(t, cur < 0 ? page - 1 : (int64_t)cur + page, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_HOME: user_select(t, 0, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_END: user_select(t, t->count - 1, ev->mods & INPUT_MOD_SHIFT); return 1;
        case KC_ENTER:
            if(cur >= 0 && t->activate && ev->value == 1) t->activate(t, cur);
            return 1;
    }
    return 0;
}

static const gui_widget_ops_t table_ops = {.paint = table_paint, .event = table_event,
                                           .focusable = 1, .drags = 1};

void gui_table_init(gui_table_t *t, const gui_table_column_t *columns, int column_count,
                    void *data) {
    if(column_count > GUI_TABLE_MAX_COLUMNS) column_count = GUI_TABLE_MAX_COLUMNS;
    *t = (gui_table_t){
        .columns = columns, .column_count = column_count > 0 ? column_count : 0,
        .selected = -1, .row_height = 22, .header_height = 24,
        .sort_column = -1, .data = data, .last_click = -1,
        .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT,
        .header_background = GUI_STYLE_PANEL, .header_foreground = GUI_STYLE_MUTED,
        .selection = GUI_STYLE_SELECTION, .selection_inactive = GUI_STYLE_SURFACE,
        .stripe = GUI_STYLE_STRIPE, .line = GUI_STYLE_BORDER, .track = GUI_STYLE_PANEL,
        .thumb = GUI_STYLE_BORDER_STRONG, .muted = GUI_STYLE_HINT,
    };
    gui_widget_init(&t->widget, &table_ops, (gui_rect_t){0});
    gui_theme_apply_default(&t->widget, gui_style_table);
}
