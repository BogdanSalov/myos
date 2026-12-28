/* Grid and weighted linear containers. Public API: gui_layout.h. */
#include <gui_layout.h>
#include <limits.h>
#include <stdlib.h>

static const gui_widget_ops_t grid_ops = {0}, flex_ops = {0};
static int positive(int n) { return n > 0 ? n : 0; }
static int min_int(int a, int b) { return a < b ? a : b; }

static int children(gui_widget_t *w) {
    int n = 0;
    for(w = w->children; w; w = w->next) n++;
    return n;
}

/* Shrink padding and gaps before distributing the remaining space. */
static int room(int size, int n, int *pad, int *gap) {
    size = positive(size);
    *pad = min_int(positive(*pad), size / 2);
    size -= 2 * *pad;
    *gap = n > 1 ? min_int(positive(*gap), size / (n - 1)) : 0;
    return size - (n > 1 ? (n - 1) * *gap : 0);
}

static int edge(int available, int n, int i) {
    return (int)((int64_t)available * i / n);
}

static void grid_layout(gui_grid_t *g) {
    int n = children(&g->widget);
    if(!n) return;
    int cols = g->columns, rows = 1 + (n - 1) / cols;
    int px = g->padding, py = g->padding, gx = g->column_gap, gy = g->row_gap;
    int w = room(g->widget.bounds.w, cols, &px, &gx);
    int h = room(g->widget.bounds.h, rows, &py, &gy);
    int i = 0;
    for(gui_widget_t *child = g->widget.children; child; child = child->next, i++) {
        int x = i % cols, y = i / cols;
        int l = edge(w, cols, x), r = edge(w, cols, x + 1);
        int t = edge(h, rows, y), b = edge(h, rows, y + 1);
        gui_widget_set_bounds(child, (gui_rect_t){px + x * gx + l, py + y * gy + t, r - l, b - t});
    }
}

void gui_grid_init(gui_grid_t *g, gui_rect_t b, int columns, int padding, int gx, int gy) {
    *g = (gui_grid_t){.columns = columns > 0 ? columns : 1, .padding = positive(padding),
        .column_gap = positive(gx), .row_gap = positive(gy)};
    gui_widget_init(&g->widget, &grid_ops, b);
}

void gui_grid_set_columns(gui_grid_t *g, int columns) {
    g->columns = columns > 0 ? columns : 1;
    grid_layout(g);
    gui_widget_invalidate(&g->widget);
}

typedef struct { int size, cap, weight; } slot_t;

static void flex_layout(gui_flex_t *f) {
    int n = children(&f->widget);
    if(!n) return;
    int vertical = f->axis == GUI_VERTICAL;
    int p = f->padding, q = f->padding, gap = f->gap, no_gap = 0;
    int available = room(vertical ? f->widget.bounds.h : f->widget.bounds.w, n, &p, &gap);
    int cross = room(vertical ? f->widget.bounds.w : f->widget.bounds.h, 1, &q, &no_gap);
    slot_t local[32], *slots = n <= 32 ? local : calloc((size_t)n, sizeof(*slots));
    if(!slots) return; /* Keep the last valid geometry if allocation fails. */
    int64_t minima = 0;
    for(int i = 0; i < n; i++) {
        gui_flex_spec_t s = i < f->count ? f->specs[i] : (gui_flex_spec_t){0, -1, 1};
        int low = min_int(positive(s.min), available);
        int high = s.max < 0 ? available : min_int(positive(s.max), available);
        if(high < low) high = low;
        slots[i] = (slot_t){low, high, positive(s.weight)};
        minima += low;
    }
    if(minima > available) {
        /* Cumulative rounding without multiplying two potentially huge sums. */
        int left = available;
        int64_t need = minima;
        for(int i = 0; i < n; i++) {
            int size = slots[i].size;
            slots[i].size = need ? (int)((int64_t)left * size / need) : 0;
            left -= slots[i].size;
            need -= size;
        }
    } else {
        int left = available - (int)minima;
        while(left > 0) {
            int64_t weights = 0;
            for(int i = 0; i < n; i++)
                if(slots[i].size < slots[i].cap) weights += slots[i].weight;
            if(!weights) break;
            int before = left, share_left = left;
            for(int i = 0; i < n && weights; i++) {
                slot_t *s = &slots[i];
                if(!s->weight || s->size >= s->cap) continue;
                int share = (int)((int64_t)share_left * s->weight / weights);
                weights -= s->weight;
                share_left -= share;
                int add = min_int(share, s->cap - s->size);
                s->size += add;
                left -= add;
            }
            if(before == left) break;
        }
    }
    int pos = p, i = 0;
    for(gui_widget_t *w = f->widget.children; w; w = w->next, i++) {
        int size = slots[i].size;
        gui_widget_set_bounds(w, vertical ? (gui_rect_t){q, pos, cross, size} :
                                           (gui_rect_t){pos, q, size, cross});
        pos += size;
        if(i + 1 < n) pos += gap;
    }
    if(slots != local) free(slots);
}

void gui_flex_init(gui_flex_t *f, gui_rect_t b, int axis, int padding, int gap) {
    *f = (gui_flex_t){.axis = axis, .padding = positive(padding), .gap = positive(gap)};
    gui_widget_init(&f->widget, &flex_ops, b);
}

void gui_flex_set_specs(gui_flex_t *f, const gui_flex_spec_t *specs, int count) {
    f->specs = specs;
    f->count = specs ? positive(count) : 0;
    flex_layout(f);
    gui_widget_invalidate(&f->widget);
}

void gui_flex_grid_layout(gui_widget_t *w) {
    if(w->ops == &grid_ops) grid_layout((gui_grid_t *)w);
    else if(w->ops == &flex_ops) flex_layout((gui_flex_t *)w);
}
