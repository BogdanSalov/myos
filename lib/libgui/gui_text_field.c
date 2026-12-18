#include <gui_controls.h>
#include <gui_text.h>
#include <input.h>
#include <string.h>

#define FIELD_PAD 6
#define FIELD_TEXT_H 12

/* Byte length of the UTF-8 sequence that starts with c (1 for stray bytes). */
static size_t utf8_len(unsigned char c) {
    if(c >= 0xF0 && c < 0xF8) return 4;
    if(c >= 0xE0) return c < 0xF0 ? 3 : 1;
    if(c >= 0xC0) return 2;
    return 1;
}

static size_t prev_boundary(const char *s, size_t pos) {
    if(pos == 0) return 0;
    pos--;
    while(pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

static size_t next_boundary(const char *s, size_t len, size_t pos) {
    if(pos >= len) return len;
    pos += utf8_len((unsigned char)s[pos]);
    return pos > len ? len : pos;
}

static size_t encode_utf8(uint32_t cp, char out[4]) {
    if(cp < 0x80) { out[0] = (char)cp; return 1; }
    if(cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if(cp >= 0xD800 && cp < 0xE000) return 0;
    if(cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if(cp < 0x110000) {
        out[0] = (char)(0xF0 | cp >> 18);
        out[1] = (char)(0x80 | (cp >> 12 & 0x3F));
        out[2] = (char)(0x80 | (cp >> 6 & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;
}

/* Text as shown: password fields show one '*' per character. */
static void visible_text(const gui_text_field_t *field, size_t end, char *out, size_t size) {
    if(!size) return;
    size_t n = 0;
    if(field->flags & GUI_TEXT_FIELD_PASSWORD && !field->reveal) {
        for(size_t i = 0; i < end && n + 1 < size; i = next_boundary(field->text, field->length, i))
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
    return gui_text_width(shown, 1);
}

/* Keep the cursor inside the visible part of the field. */
static void reveal_cursor(gui_text_field_t *field) {
    int room = field->widget.bounds.w - 2 * FIELD_PAD;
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

static int insert(gui_text_field_t *field, uint32_t cp) {
    char bytes[4];
    if(cp < 32 || cp == 127 || (cp >= 0x80 && cp < 0xA0)) return 0;
    if(field->flags & GUI_TEXT_FIELD_ASCII && cp > 126) return 0;
    size_t n = encode_utf8(cp, bytes);
    if(!n || field->length + n >= field->capacity) return 0;
    memmove(field->text + field->cursor + n, field->text + field->cursor,
            field->length - field->cursor + 1);
    memcpy(field->text + field->cursor, bytes, n);
    field->length += n;
    field->cursor += n;
    return 1;
}

static void erase(gui_text_field_t *field, size_t from, size_t to) {
    if(to <= from) return;
    memmove(field->text + from, field->text + to, field->length - to + 1);
    field->length -= to - from;
    field->cursor = from;
}

static void field_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                        gui_rect_t r, unsigned state) {
    gui_text_field_t *field = (gui_text_field_t *)widget;
    int focused = state & GUI_WIDGET_FOCUSED;
    gui_render_fill(renderer, r, field->background);
    gui_render_outline(renderer, r, focused ? field->focus_border : field->border);
    gui_rect_t saved = renderer->clip;
    gui_rect_t inner = {r.x + FIELD_PAD, r.y + 1, r.w - 2 * FIELD_PAD, r.h - 2};
    if(inner.w <= 0 || inner.h <= 0) return;
    renderer->clip = gui_render_intersect(saved, inner);
    int y = r.y + (r.h - FIELD_TEXT_H) / 2;
    int x = inner.x - field->scroll;
    if(field->length) {
        char shown[GUI_TEXT_FIELD_MAX + 1];
        visible_text(field, field->length, shown, sizeof(shown));
        gui_render_text_clipped(renderer, x, y, inner.w + field->scroll, shown,
                                field->foreground, 1);
    } else if(field->placeholder && !focused) {
        gui_render_text(renderer, inner.x, y, inner.w, field->placeholder,
                        field->placeholder_color, 1);
    }
    if(focused)
        gui_render_fill(renderer, (gui_rect_t){x + prefix_width(field, field->cursor),
                        y - 1, 1, FIELD_TEXT_H + 2}, field->foreground);
    renderer->clip = saved;
}

static size_t cursor_at(gui_text_field_t *field, int64_t x) {
    size_t best = 0;
    int64_t distance = -1;
    for(size_t pos = 0;; pos = next_boundary(field->text, field->length, pos)) {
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

static int field_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_text_field_t *field = (gui_text_field_t *)widget;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(event->value) {
            int64_t x = event->x;
            for(gui_widget_t *node = widget; node->parent; node = node->parent)
                x -= node->bounds.x;
            field->cursor = cursor_at(field, x - FIELD_PAD + field->scroll);
            reveal_cursor(field);
            gui_widget_invalidate(widget);
        }
        return 1;
    }
    if(event->type != GUI_KEY) return 0;
    /* Escape and Tab belong to the window (close, focus order). */
    if(event->code == KC_ESC || event->code == KC_TAB) return 0;
    if(!event->value) return 1;
    size_t old_cursor = field->cursor;
    switch(event->code) {
    case KC_LEFT:
        field->cursor = prev_boundary(field->text, field->cursor);
        break;
    case KC_RIGHT:
        field->cursor = next_boundary(field->text, field->length, field->cursor);
        break;
    case KC_HOME:
        field->cursor = 0;
        break;
    case KC_END:
        field->cursor = field->length;
        break;
    case KC_BACKSPACE:
        if(event->mods & INPUT_MOD_CTRL) erase(field, 0, field->cursor);
        else erase(field, prev_boundary(field->text, field->cursor), field->cursor);
        changed(field);
        return 1;
    case KC_DELETE:
        erase(field, field->cursor, next_boundary(field->text, field->length, field->cursor));
        changed(field);
        return 1;
    case KC_ENTER:
        if(event->value == 1 && field->activate) field->activate(field->data);
        return 1;
    default:
        if(event->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) return 0;
        /* Keys without a character (arrows, page keys) stay with the window. */
        if(event->ch < 32 || (event->ch >= 0x80 && event->ch < 0xA0)) return 0;
        if(insert(field, event->ch)) changed(field);
        return 1;
    }
    if(field->cursor != old_cursor) {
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
        .background = 0x141A24, .foreground = 0xEDF2FA, .border = 0x354258,
        .focus_border = 0x5A8FE0, .placeholder_color = 0x7D8AA0,
    };
    if(buffer && capacity) {
        buffer[capacity - 1] = 0;
        field->length = strlen(buffer);
        field->cursor = field->length;
    }
    gui_widget_init(&field->widget, &ops, bounds);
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
    field->length = field->cursor = n;
    field->scroll = 0;
    changed(field);
}

void gui_text_field_set_reveal(gui_text_field_t *field, int reveal) {
    field->reveal = !!reveal;
    field->scroll = 0;
    reveal_cursor(field);
    gui_widget_invalidate(&field->widget);
}
