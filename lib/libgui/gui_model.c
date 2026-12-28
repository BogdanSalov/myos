#include <gui_model.h>
#include <errno.h>

void gui_model_init(gui_model_t *m, int count, uint64_t (*id)(void *, int),
                    void (*cell)(void *, int, int, char *, size_t, uint32_t *), void *data) {
    *m = (gui_model_t){.count = count > 0 ? count : 0, .id = id, .cell = cell, .data = data};
}
uint64_t gui_model_id(const gui_model_t *m, int row) {
    if(!m || row < 0 || row >= m->count) return 0;
    return m->id ? m->id(m->data, row) : (uint64_t)row + 1;
}
int gui_model_find(const gui_model_t *m, uint64_t id) {
    if(!m || !id) return -1;
    if(!m->id) return id <= (uint64_t)m->count ? (int)(id - 1) : -1;
    for(int i = 0; i < m->count; i++)
        if(gui_model_id(m, i) == id) return i;
    return -1;
}
int gui_model_observe(gui_model_t *m, gui_model_observer_t *o,
                       void (*changed)(gui_model_observer_t *, int, int, int), void *data) {
    if(!m || !o || !changed || o->model || m->notifying) { errno = EINVAL; return -1; }
    *o = (gui_model_observer_t){.model = m, .next = m->observers, .changed = changed, .data = data};
    m->observers = o;
    return 0;
}
int gui_model_unobserve(gui_model_observer_t *o) {
    if(!o || !o->model) return 0;
    gui_model_t *m = o->model;
    if(m->notifying) { errno = EBUSY; return -1; }
    gui_model_observer_t **p = &m->observers;
    while(*p && *p != o) p = &(*p)->next;
    if(!*p) { errno = EINVAL; return -1; }
    *p = o->next;
    *o = (gui_model_observer_t){0};
    return 0;
}
static void notify(gui_model_t *m, int kind, int first, int count) {
    m->notifying = 1;
    for(gui_model_observer_t *o = m->observers; o; o = o->next)
        o->changed(o, kind, first, count);
    m->notifying = 0;
}
int gui_model_reset(gui_model_t *m, int count) {
    if(!m || count < 0 || m->notifying) { errno = EINVAL; return -1; }
    m->count = count;
    notify(m, GUI_MODEL_RESET, 0, count);
    return 0;
}
int gui_model_rows_changed(gui_model_t *m, int first, int count) {
    if(!m || m->notifying || first < 0 || count < 0 || first > m->count || count > m->count - first) {
        errno = EINVAL; return -1;
    }
    if(count) notify(m, GUI_MODEL_ROWS_CHANGED, first, count);
    return 0;
}
