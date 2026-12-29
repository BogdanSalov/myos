#include <gui_theme.h>
#include "gui_appearance.h"
/* A preorder tree model with visible-row scrolling. */
#include <gui_controls.h>
#include <input.h>

static int has_children(const gui_tree_view_t *t, int i) {
    return i >= 0 && i < t->count - 1 && t->items[i + 1].depth > t->items[i].depth;
}

/* Jump over the descendants of a collapsed node. */
static int next_visible(const gui_tree_view_t *t, int i) {
    int next = i + 1;
    if(!t->items[i].expanded)
        while(next < t->count && t->items[next].depth > t->items[i].depth) next++;
    return next;
}

static int visible_count(const gui_tree_view_t *t) {
    int n = 0;
    for(int i = 0; i < t->count; i = next_visible(t, i)) n++;
    return n;
}

static int model_at(const gui_tree_view_t *t, int row) {
    if(row < 0) return -1;
    for(int i = 0; i < t->count; i = next_visible(t, i))
        if(!row--) return i;
    return -1;
}

static int row_at(const gui_tree_view_t *t, int index) {
    int row = 0;
    for(int i = 0; i < t->count; i = next_visible(t, i), row++)
        if(i == index) return row;
    return -1;
}

static int rows(const gui_tree_view_t *t) {
    int h = t->widget.bounds.h;
    return h > 0 ? 1 + (h - 1) / t->row_height : 0;
}

static void reveal(gui_tree_view_t *t) {
    t->offset = gui_list_reveal(t->offset, row_at(t, t->selected), visible_count(t), rows(t));
}

int gui_tree_view_update(gui_tree_view_t *t, gui_tree_item_t *items, int count) {
    if(count < 0 || (count && !items)) return -1;
    for(int i = 0; i < count; i++)
        if(items[i].depth < 0 || items[i].depth > 31 ||
           (i == 0 ? items[i].depth != 0 : items[i].depth > items[i - 1].depth + 1)) return -1;
    t->items = items;
    t->count = count;
    if(row_at(t, t->selected) < 0) t->selected = -1;
    reveal(t);
    gui_widget_invalidate(&t->widget);
    return 0;
}

void gui_tree_view_select(gui_tree_view_t *t, int index) {
    if(index != -1 && row_at(t, index) < 0) return;
    if(index == t->selected) return;
    t->selected = index;
    reveal(t);
    gui_widget_invalidate(&t->widget);
}

void gui_tree_view_expand(gui_tree_view_t *t, int index, int expanded) {
    if(!has_children(t, index)) return;
    expanded = !!expanded;
    if(!!t->items[index].expanded == expanded) return;
    t->items[index].expanded = expanded;
    if(t->selected >= 0 && row_at(t, t->selected) < 0)
        t->selected = row_at(t, index) >= 0 ? index : -1;
    reveal(t);
    gui_widget_invalidate(&t->widget);
}

static void tree_paint(gui_widget_t *widget, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    gui_tree_view_t *t = (gui_tree_view_t *)widget;
    gui_render_fill(r, b, t->background);
    int offset = gui_list_scroll(t->offset, visible_count(t), rows(t));
    int i = model_at(t, offset);
    for(int row = 0; i >= 0 && i < t->count && row < rows(t); row++, i = next_visible(t, i)) {
        gui_rect_t line = {b.x, b.y + row * t->row_height, b.w, t->row_height};
        if(gui_render_intersect(line, r->clip).w == 0) continue;
        if(i == t->selected) gui_render_rounded_fill(r, (gui_rect_t){line.x+2,line.y+1,line.w-4,line.h-2}, 4, t->selection);
        int indent = 6 + 16 * t->items[i].depth;
        int y = line.y + (line.h - 16) / 2;
        if(has_children(t, i) && b.w > indent + 10)
            gui_render_text(r, b.x + indent, y, 10, t->items[i].expanded ? "-" : "+", t->accent, 1);
        if(b.w > indent + 16)
            gui_render_text(r, b.x + indent + 16, y, b.w - indent - 16,
                            t->items[i].label, t->foreground, 1);
    }
    if(state & GUI_WIDGET_FOCUSED) gui_render_outline(r, b, t->accent);
}

static int tree_event(gui_widget_t *widget, const gui_event_t *ev) {
    gui_tree_view_t *t = (gui_tree_view_t *)widget;
    int n = visible_count(t), old = t->selected;
    t->offset = gui_list_scroll(t->offset, n, rows(t));
    if(ev->type == GUI_WHEEL) {
        int next = gui_list_scroll((int64_t)t->offset - (int64_t)ev->value * 3, n, rows(t));
        if(next == t->offset) return 0;
        t->offset = next;
        gui_widget_invalidate(widget);
        return 1;
    }
    int index = old, toggle = -1, expand = 0;
    if(ev->type == GUI_BUTTON && ev->code == BTN_LEFT) {
        if(ev->value) return 1;
        gui_rect_t b = gui_widget_window_bounds(widget);
        int64_t x = (int64_t)ev->x - b.x, y = (int64_t)ev->y - b.y;
        if(x < 0 || x >= b.w || y < 0 || y >= b.h) return 1;
        int64_t row = t->offset + y / t->row_height;
        index = row < n ? model_at(t, (int)row) : -1;
        if(index < 0) return 1;
        int indent = 6 + 16 * t->items[index].depth;
        if(has_children(t, index) && x >= indent && x < indent + 16) {
            toggle = index;
            expand = !t->items[index].expanded;
        }
    } else if(ev->type == GUI_KEY) {
        if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_META)) return 0;
        int row = row_at(t, old);
        switch(ev->code) {
        case KC_UP: index = model_at(t, row > 0 ? row - 1 : 0); break;
        case KC_DOWN: index = model_at(t, row < n - 1 ? row + 1 : row); break;
        case KC_HOME: index = model_at(t, 0); break;
        case KC_END: index = model_at(t, n - 1); break;
        case KC_RIGHT:
            if(has_children(t, old)) {
                if(!t->items[old].expanded) { toggle = old; expand = 1; }
                else index = old + 1;
            }
            break;
        case KC_LEFT:
            if(has_children(t, old) && t->items[old].expanded) { toggle = old; expand = 0; }
            else if(old >= 0 && t->items[old].depth)
                for(int i = old - 1; i >= 0; i--)
                    if(t->items[i].depth < t->items[old].depth) { index = i; break; }
            break;
        case KC_SPACE: case KC_ENTER:
            if(has_children(t, old) && ev->value == 1) { toggle = old; expand = !t->items[old].expanded; }
            break;
        default: return 0;
        }
        if(!ev->value) return 1;
    } else return 0;
    gui_tree_view_select(t, index);
    if(toggle >= 0) gui_tree_view_expand(t, toggle, expand);
    if((t->selected != old || toggle >= 0) && t->changed) t->changed(t);
    return 1;
}

void gui_tree_view_init(gui_tree_view_t *t, gui_rect_t b, int row_height,
                        void (*changed)(gui_tree_view_t *), void *data) {
    static const gui_widget_ops_t ops = {.paint = tree_paint, .event = tree_event, .focusable = 1};
    *t = (gui_tree_view_t){.selected = -1, .row_height = row_height >= 16 ? row_height : 20,
        .background = GUI_STYLE_BACKGROUND, .foreground = GUI_STYLE_TEXT, .selection = GUI_STYLE_SELECTION,
        .accent = GUI_STYLE_ACCENT, .changed = changed, .data = data};
    gui_widget_init(&t->widget, &ops, b);
    gui_theme_apply_default(&t->widget, gui_style_tree_view);
}
