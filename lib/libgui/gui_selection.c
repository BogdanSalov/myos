#include <gui_selection.h>
#include <errno.h>
#include <stdlib.h>

void gui_selection_init(gui_selection_t *s, int multiple) {
    *s = (gui_selection_t){.multiple = !!multiple};
}
void gui_selection_destroy(gui_selection_t *s) {
    free(s->ids);
    *s = (gui_selection_t){0};
}
void gui_selection_clear(gui_selection_t *s) {
    s->count = 0;
    s->current = s->anchor = 0;
}
static size_t index_of(const gui_selection_t *s, uint64_t id) {
    for(size_t i = 0; i < s->count; i++)
        if(s->ids[i] == id) return i;
    return s->count;
}
int gui_selection_contains(const gui_selection_t *s, uint64_t id) {
    return s && id && index_of(s, id) < s->count;
}
int gui_selection_current(const gui_selection_t *s, const gui_model_t *m) {
    return s ? gui_model_find(m, s->current) : -1;
}
void gui_selection_sync(gui_selection_t *s, const gui_model_t *m) {
    size_t n = 0;
    for(size_t i = 0; i < s->count; i++)
        if(gui_model_find(m, s->ids[i]) >= 0) s->ids[n++] = s->ids[i];
    s->count = n;
    if(!gui_selection_contains(s, s->current)) s->current = n ? s->ids[n - 1] : 0;
    if(gui_model_find(m, s->anchor) < 0) s->anchor = s->current;
}
static int reserve(gui_selection_t *s, size_t n) {
    if(n <= s->capacity) return 0;
    if(n > SIZE_MAX / sizeof(*s->ids)) { errno = ENOMEM; return -1; }
    size_t cap = s->capacity ? s->capacity : 8;
    while(cap < n) {
        if(cap > SIZE_MAX / sizeof(*s->ids) / 2) { cap = n; break; }
        cap *= 2;
    }
    uint64_t *ids = realloc(s->ids, cap * sizeof(*ids));
    if(!ids) return -1;
    s->ids = ids;
    s->capacity = cap;
    return 0;
}
static int range(gui_selection_t *s, const gui_model_t *m, int lo, int hi, uint64_t current, uint64_t anchor) {
    for(int i = lo; i <= hi; i++)
        if(!gui_model_id(m, i)) { errno = EINVAL; return -1; }
    size_t n = (size_t)(hi - lo) + 1;
    if(reserve(s, n) < 0) return -1;
    for(size_t i = 0; i < n; i++) s->ids[i] = gui_model_id(m, lo + (int)i);
    s->count = n;
    s->current = current;
    s->anchor = anchor;
    return 0;
}
int gui_selection_choose(gui_selection_t *s, const gui_model_t *m, int row, int mode) {
    if(!s || !m || row < -1 || row >= m->count ||
       mode < GUI_SELECT_REPLACE || mode > GUI_SELECT_RANGE) { errno = EINVAL; return -1; }
    if(row == -1) { gui_selection_clear(s); return 0; }
    uint64_t id = gui_model_id(m, row);
    if(!id) { errno = EINVAL; return -1; }
    if(!s->multiple) mode = GUI_SELECT_REPLACE;
    if(mode == GUI_SELECT_TOGGLE) {
        size_t i = index_of(s, id);
        if(i < s->count) {
            s->ids[i] = s->ids[--s->count];
            if(s->current == id) s->current = s->count ? s->ids[s->count - 1] : 0;
        } else {
            if(reserve(s, s->count + 1) < 0) return -1;
            s->ids[s->count++] = id;
            s->current = id;
        }
        s->anchor = id;
        return 0;
    }
    int at = mode == GUI_SELECT_RANGE ? gui_model_find(m, s->anchor) : -1;
    if(at < 0) at = row;
    return range(s, m, at < row ? at : row, at > row ? at : row, id, gui_model_id(m, at));
}
int gui_selection_all(gui_selection_t *s, const gui_model_t *m) {
    if(!s || !m) { errno = EINVAL; return -1; }
    if(!m->count) { gui_selection_clear(s); return 0; }
    if(!s->multiple) return gui_selection_choose(s, m, 0, GUI_SELECT_REPLACE);
    return range(s, m, 0, m->count - 1, gui_model_id(m, m->count - 1), gui_model_id(m, 0));
}
