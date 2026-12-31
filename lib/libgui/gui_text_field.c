#include <gui_theme.h>
#include "gui_appearance.h"
#include <gui_controls.h>
#include <gui_edit.h>
#include <gui_text.h>
#include <input.h>
#include <keymap.h>
#include <myos.h>
#include <stdlib.h>
#include <string.h>
#include <vtscreen.h>

#define FIELD_PAD 6
#define FIELD_TEXT_H 12
static int field_scale(const gui_text_field_t *f){return f->skin.enabled&&f->skin.text_scale>0?f->skin.text_scale:1;}
static int field_left(const gui_text_field_t *f){return f->skin.enabled?f->skin.pad_left:FIELD_PAD;}
static int field_right(const gui_text_field_t *f){return f->skin.enabled?f->skin.pad_right:FIELD_PAD;}

/* Text as shown: password fields show one '*' per character. */
static void visible_text(const gui_text_field_t *field, size_t end, char *out, size_t size) {
    if(!size) return;
    size_t n = 0;
    if(field->flags & GUI_TEXT_FIELD_PASSWORD && !field->reveal) {
        for(size_t i = 0; i < end && n + 1 < size; i = gui_edit_next(field->text, field->length, i))
            out[n++] = '*';
    } else {
        n = end < size - 1 ? end : size - 1;
        memcpy(out, field->text, n);
    }
    out[n] = 0;
}

static int prefix_width(const gui_text_field_t *field, size_t end) {
    char shown[GUI_TEXT_FIELD_MAX + 1];
    visible_text(field, end, shown, sizeof(shown));
    return gui_text_width(shown, field_scale(field));
}

/* Keep the cursor inside the visible part of the field. */
static void reveal_cursor(gui_text_field_t *field) {
    int room = field->widget.bounds.w - field_left(field)-field_right(field);
    if(room < 1) room = 1;
    int x = prefix_width(field, field->cursor);
    if(x - field->scroll > room) field->scroll = x - room;
    if(x < field->scroll) field->scroll = x;
    if(field->scroll < 0) field->scroll = 0;
}

static void changed(gui_text_field_t *field) {
    reveal_cursor(field);
    gui_widget_invalidate(&field->widget);
    if(field->changed) field->changed(field->data);
}

static int selection(const gui_text_field_t *field, size_t *lo, size_t *hi) {
    *lo = field->cursor < field->anchor ? field->cursor : field->anchor;
    *hi = field->cursor < field->anchor ? field->anchor : field->cursor;
    return *lo < *hi;
}

static int insert(gui_text_field_t *field, uint32_t cp) {
    char bytes[4];
    field->dragged = 0;
    if((field->flags&GUI_TEXT_FIELD_READONLY)||!keymap_is_text(cp)) return 0;
    if(field->flags & GUI_TEXT_FIELD_ASCII && cp > 126) return 0;
    size_t n = (size_t)keymap_utf8(cp, bytes);
    if(!n || field->length + n >= field->capacity) return 0;
    memmove(field->text + field->cursor + n, field->text + field->cursor,
            field->length - field->cursor + 1);
    memcpy(field->text + field->cursor, bytes, n);
    field->length += n;
    field->cursor += n;
    field->anchor = field->cursor;
    return 1;
}

static void erase(gui_text_field_t *field, size_t from, size_t to) {
    field->dragged = 0;     /* The selection isn't what it was. */
    if(to > from) memmove(field->text + from, field->text + to, field->length - to + 1);
    size_t old_length=field->length;
    field->length -= to - from;
    if(field->flags&GUI_TEXT_FIELD_PASSWORD)explicit_bzero(field->text+field->length+1,old_length-field->length);
    field->cursor = field->anchor = from;
}

static int hidden(const gui_text_field_t *field) {
    return field->flags & GUI_TEXT_FIELD_PASSWORD && !field->reveal;
}

static int can(const gui_widget_t *widget, int command) {
    const gui_text_field_t *field = (const gui_text_field_t *)widget;
    size_t lo, hi;
    switch(command) {
    case GUI_EDIT_CUT:
        return !(field->flags&GUI_TEXT_FIELD_READONLY)&&selection(field,&lo,&hi)&&!hidden(field);
    case GUI_EDIT_COPY:
        return selection(field, &lo, &hi) && !hidden(field);
    case GUI_EDIT_DELETE:
        return !(field->flags&GUI_TEXT_FIELD_READONLY)&&selection(field, &lo, &hi);
    case GUI_EDIT_PASTE:
        return !(field->flags&GUI_TEXT_FIELD_READONLY)&&gui_clipboard_has_text();
    case GUI_EDIT_SELECT_ALL:
        return field->length != 0;
    }
    return 0;
}

/* Whether all of it had a place. */
static int insert_text(gui_text_field_t *field, const char *text, size_t n) {
    int all = 1;
    /* Line breaks at the end are only how the text was selected. */
    while(n > 0 && text[n - 1] == '\n') n--;
    for(size_t i = 0; i < n; ) {
        int len;
        uint32_t cp = utf8_decode(text + i, (int)(n - i), &len);
        all &= insert(field, cp == '\n' || cp == '\t' ? ' ' : cp);
        i += (size_t)len;
    }
    return all;
}

static int paste(gui_text_field_t *field) {
    size_t n, lo, hi;
    char *text = gui_clipboard_get(&n);
    if(!text) return 0;
    selection(field, &lo, &hi);
    erase(field, lo, hi);
    insert_text(field, text, n);
    explicit_bzero(text, n);    /* It may be a password. */
    free(text);
    changed(field);
    return 0;
}

static int run(gui_widget_t *widget, int command) {
    gui_text_field_t *field = (gui_text_field_t *)widget;
    size_t lo, hi;
    int selected = selection(field, &lo, &hi);
    if((field->flags&GUI_TEXT_FIELD_READONLY)&&(command==GUI_EDIT_CUT||command==GUI_EDIT_DELETE||command==GUI_EDIT_PASTE))return 0;
    switch(command) {
    case GUI_EDIT_CUT:
    case GUI_EDIT_COPY:
        if(!selected || hidden(field)) return 0;
        if(gui_clipboard_set(field->text + lo, hi - lo) < 0) return -1;
        if(command == GUI_EDIT_COPY) return 0;
        /* fall through */
    case GUI_EDIT_DELETE:
        if(!selected) return 0;
        erase(field, lo, hi);
        changed(field);
        return 0;
    case GUI_EDIT_PASTE:
        return paste(field);
    case GUI_EDIT_SELECT_ALL:
        field->anchor = 0;
        field->cursor = field->length;
        gui_widget_invalidate(widget);
        return 0;
    }
    return -1;
}

static int field_menu(gui_widget_t *widget, int x, int y) {
    return gui_edit_open_menu(widget, x, y, 0, can, run);
}

static void field_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    gui_text_field_t *field = (gui_text_field_t *)widget;
    int focused = state & GUI_WIDGET_FOCUSED;
    if(field->skin.enabled)gui_control_skin_paint(renderer,r,&field->skin,field->background,field->skin.border);
    else gui_render_rounded_box(renderer, r, 6, field->background,
                           focused ? field->focus_border : field->border);
    int scale=field_scale(field),text_h=FIELD_TEXT_H*scale;
    gui_rect_t saved = renderer->clip;
    gui_rect_t inner = {r.x + field_left(field), r.y + 1, r.w - field_left(field)-field_right(field), r.h - 2};
    if(inner.w <= 0 || inner.h <= 0) return;
    renderer->clip = gui_render_intersect(saved, inner);
    int y = r.y + (r.h - text_h) / 2;
    int x = inner.x - field->scroll;
    size_t lo, hi;
    /* Also while its own menu has the keyboard. */
    if(widget->tree->focus == widget && selection(field, &lo, &hi)) {
        int from = prefix_width(field, lo);
        gui_render_fill(renderer, (gui_rect_t){x + from, y - 2, prefix_width(field, hi) - from,
                        text_h + 4}, field->selection);
    }
    if(field->length) {
        char shown[GUI_TEXT_FIELD_MAX + 1];
        visible_text(field, field->length, shown, sizeof(shown));
        gui_render_text_clipped(renderer, x, y, inner.w + field->scroll, shown,
                                field->foreground, scale);
    } else if(field->placeholder) {
        gui_render_text(renderer, inner.x, y, inner.w, field->placeholder,
                        field->placeholder_color, scale);
    }
    size_t caret = field->drop_pos <= field->length ? field->drop_pos : field->cursor;
    if(!field->skin.disabled&&(focused || caret == field->drop_pos))
        gui_render_fill(renderer, (gui_rect_t){x + prefix_width(field, caret),
                        y - 1, 1, text_h + 2}, field->foreground);
    renderer->clip = saved;
}

/* The character boundary nearest to window x. */
static size_t cursor_at(gui_text_field_t *field, int64_t x) {
    x -= gui_widget_window_bounds(&field->widget).x + field_left(field) - field->scroll;
    size_t best = 0;
    int64_t distance = -1;
    for(size_t pos = 0;; pos = gui_edit_next(field->text, field->length, pos)) {
        int64_t d = x - prefix_width(field, pos);
        if(d < 0) d = -d;
        if(distance < 0 || d < distance) {
            distance = d;
            best = pos;
        }
        if(pos >= field->length) break;
    }
    return best;
}

static void drag_selection(gui_text_field_t *field) {
    size_t lo, hi;
    gui_buffer_t label = {.surface = MX_HANDLE_INVALID};
    selection(field, &lo, &hi);
    gui_drag_data_t data = {GUI_KIND_TEXT, field->text + lo, hi - lo};
    gui_drag_label(&label, field->text + lo, hi - lo);
    field->dragged = gui_widget_drag(&field->widget, &data, 1, (field->flags&GUI_TEXT_FIELD_READONLY)?GUI_DRAG_COPY:GUI_DRAG_COPY | GUI_DRAG_MOVE, &label,
                                     GUI_DRAG_LABEL_X, GUI_DRAG_LABEL_Y) == 0;
    gui_buffer_free(&label);
}

static void show_drop(gui_text_field_t *field, size_t pos) {
    if(field->drop_pos == pos) return;
    field->drop_pos = pos;
    gui_widget_invalidate(&field->widget);
}

static void drop_text(gui_text_field_t *field, size_t pos, unsigned action) {
    size_t n, lo, hi;
    selection(field, &lo, &hi);
    int inside = field->dragged && action == GUI_DRAG_MOVE;
    if(inside && pos >= lo && pos <= hi) return;
    char *text = gui_drop_read(&n);
    if(!text) return;
    if(inside) {
        erase(field, lo, hi);
        if(pos > hi) pos -= hi - lo;
    }
    field->cursor = pos;
    /* What had no place here stays where it was. */
    if(!insert_text(field, text, gui_edit_clean(text, n))) action = GUI_DRAG_COPY;
    gui_drop_finish(action);
    field->anchor = pos;
    explicit_bzero(text, n);
    free(text);
    gui_widget_focus(field->widget.tree, &field->widget);
    changed(field);
}

static int field_drag(gui_widget_t *widget, const gui_event_t *event) {
    gui_text_field_t *field = (gui_text_field_t *)widget;
    size_t pos, lo, hi;
    if((field->flags&GUI_TEXT_FIELD_READONLY)&&(event->type==GUI_DRAG_OVER||event->type==GUI_DROP))return 0;
    switch(event->type) {
    case GUI_DRAG_OVER: {
        unsigned action = gui_drag_take(event, GUI_KIND_TEXT, field->dragged ? GUI_DRAG_MOVE : GUI_DRAG_COPY);
        pos = cursor_at(field, event->x);
        selection(field, &lo, &hi);
        if(field->dragged && action == GUI_DRAG_MOVE && pos >= lo && pos <= hi) pos = (size_t)-1;
        show_drop(field, action ? pos : (size_t)-1);
        return action != 0;
    }
    case GUI_DRAG_LEAVE:
        show_drop(field, (size_t)-1);
        return 1;
    case GUI_DROP:
        show_drop(field, (size_t)-1);
        drop_text(field, cursor_at(field, event->x), event->code);
        return 1;
    case GUI_DRAG_END:
        if(!(field->flags&GUI_TEXT_FIELD_READONLY)&&field->dragged && event->code == GUI_DRAG_MOVE && selection(field, &lo, &hi)) {
            erase(field, lo, hi);
            changed(field);
        }
        field->dragged = 0;
        return 1;
    }
    return 0;
}

static int field_event(gui_widget_t *widget, const gui_event_t *event) {
    if(((gui_text_field_t *)widget)->skin.disabled)return 0;
    gui_text_field_t *field = (gui_text_field_t *)widget;
    int clicked = field->press.armed && event->type == GUI_BUTTON;
    if(gui_drag_began(&field->press, event)) {
        drag_selection(field);
        return 1;
    }
    if(clicked && event->code == BTN_LEFT && !event->value) {
        /* A click inside the selection, which stayed for a drag. */
        field->cursor = field->anchor = field->last_click_pos;
        gui_widget_invalidate(widget);
        return 1;
    }
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(event->value) {
            size_t pos = cursor_at(field, event->x);
            unsigned long now = ticks();
            int again = pos == field->last_click_pos && now - field->last_click <= GUI_EDIT_DOUBLE_CLICK_MS;
            size_t lo, hi;
            if(!again && selection(field, &lo, &hi) && pos >= lo && pos < hi && !hidden(field) &&
               !(event->mods & INPUT_MOD_SHIFT)) {
                field->press.armed = 1;
                field->last_click = now;
                field->last_click_pos = pos;
                return 1;
            }
            field->cursor = pos;
            if(!(event->mods & INPUT_MOD_SHIFT)) field->anchor = pos;
            if(again) {
                /* The words of a hidden password are nobody's business. */
                if(hidden(field)) run(widget, GUI_EDIT_SELECT_ALL);
                else gui_edit_word(field->text, field->length, pos, &field->anchor, &field->cursor);
                now = 0;
            }
            field->last_click = now;
            field->last_click_pos = pos;
            reveal_cursor(field);
            gui_widget_invalidate(widget);
        }
        return 1;
    }
    if(event->type == GUI_MOTION) {
        if(widget->tree->capture != widget) return 0;
        if(field->press.armed) return 1;
        size_t pos = cursor_at(field, event->x);
        /* The pointer trembling after a double click keeps the word. */
        if(pos == field->cursor || (!field->last_click && pos == field->last_click_pos)) return 1;
        field->cursor = pos;
        reveal_cursor(field);
        gui_widget_invalidate(widget);
        return 1;
    }
    if(event->type != GUI_KEY) return 0;
    /* Escape and Tab belong to the window (close, focus order). */
    if(event->code == KC_ESC || event->code == KC_TAB) return 0;
    if(!event->value) return 1;
    size_t old_cursor = field->cursor, old_anchor = field->anchor, lo, hi;
    int shift = event->mods & INPUT_MOD_SHIFT, selected = selection(field, &lo, &hi);
    int command = gui_edit_key(event);
    if((command == GUI_EDIT_COPY || command == GUI_EDIT_CUT) && !selected)
        command = 0;    /* Shift+Delete deletes; Ctrl+C may be for a label's selection. */
    if(command) {
        run(widget, command);
        return 1;
    }
    switch(event->code) {
    case KC_LEFT:
        if(selected && !shift) field->cursor = lo;
        else field->cursor = gui_edit_prev(field->text, field->cursor);
        break;
    case KC_RIGHT:
        if(selected && !shift) field->cursor = hi;
        else field->cursor = gui_edit_next(field->text, field->length, field->cursor);
        break;
    case KC_HOME:
        field->cursor = 0;
        break;
    case KC_END:
        field->cursor = field->length;
        break;
    case KC_BACKSPACE:
        if(field->flags&GUI_TEXT_FIELD_READONLY)return 1;
        if(selected) erase(field, lo, hi);
        else if(event->mods & INPUT_MOD_CTRL) erase(field, 0, field->cursor);
        else erase(field, gui_edit_prev(field->text, field->cursor), field->cursor);
        changed(field);
        return 1;
    case KC_DELETE:
        if(field->flags&GUI_TEXT_FIELD_READONLY)return 1;
        if(selected) erase(field, lo, hi);
        else erase(field, field->cursor, gui_edit_next(field->text, field->length, field->cursor));
        changed(field);
        return 1;
    case KC_ENTER:
        if(event->value == 1 && field->activate) field->activate(field->data);
        return 1;
    default:
        if(event->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) return 0;
        /* Keys without a character (arrows, page keys) stay with the window. */
        if(!keymap_is_text(event->ch)) return 0;
        if(field->flags&GUI_TEXT_FIELD_READONLY)return 1;
        if(selected) erase(field, lo, hi);
        if(insert(field, event->ch) || selected) changed(field);
        return 1;
    }
    if(!shift) field->anchor = field->cursor;
    if(field->cursor != old_cursor || field->anchor != old_anchor) {
        reveal_cursor(field);
        gui_widget_invalidate(widget);
    }
    return 1;
}

void gui_text_field_init(gui_text_field_t *field, gui_rect_t bounds,
                         char *buffer, size_t capacity, unsigned flags) {
    static const gui_widget_ops_t ops = {.paint = field_paint, .event = field_event,
                                         .focusable = 1};
    if(capacity > GUI_TEXT_FIELD_MAX + 1) capacity = GUI_TEXT_FIELD_MAX + 1;
    *field = (gui_text_field_t){
        .text = buffer, .capacity = capacity, .flags = flags,
        .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT, .border = GUI_STYLE_BORDER,
        .focus_border = GUI_STYLE_ACCENT, .placeholder_color = GUI_STYLE_HINT,
        .selection = GUI_EDIT_SELECTION, .last_click_pos = (size_t)-1,
        .drop_pos = (size_t)-1,
    };
    if(buffer && capacity) {
        buffer[capacity - 1] = 0;
        field->length = strlen(buffer);
        field->cursor = field->anchor = field->length;
    }
    gui_widget_init(&field->widget, &ops, bounds);
    gui_theme_apply_default(&field->widget, gui_style_text_field);
    field->widget.context_menu = field_menu;
    field->widget.drag = field_drag;
}

void gui_text_field_set_text(gui_text_field_t *field, const char *text) {
    if(!field->text || !field->capacity) return;
    size_t n = text ? strlen(text) : 0;
    if(n >= field->capacity) {
        n = field->capacity - 1;
        /* Never keep half of a UTF-8 sequence. */
        while(n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    }
    memset(field->text, 0, field->capacity);
    if(n) memcpy(field->text, text, n);
    field->length = field->cursor = field->anchor = n;
    field->scroll = 0;
    changed(field);
}

void gui_text_field_set_reveal(gui_text_field_t *field, int reveal) {
    field->reveal = !!reveal;
    field->scroll = 0;
    reveal_cursor(field);
    gui_widget_invalidate(&field->widget);
}
