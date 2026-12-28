/* Frame-driven GUI loop. System wait and rendering stay in existing modules. */
#include <gui_app.h>
#include <errno.h>

void gui_app_init(gui_app_t *a) {
    *a = (gui_app_t){0};
}
int gui_app_add_window(gui_app_t *a, gui_app_window_t *w, gui_widgets_t *tree,
                       gui_renderer_t *renderer, void (*paint)(gui_window_t *, gui_renderer_t *),
                       gui_app_event_t event, void *data, unsigned flags) {
    if(!a || !w || w->app || !tree || !tree->window || !tree->redraw ||
       !renderer || !paint || (flags & ~GUI_APP_AUTO_RESIZE)) { errno = EINVAL; return -1; }
    for(gui_app_window_t *p = a->windows; p; p = p->next)
        if(p->tree->window == tree->window || p->tree->window->id == tree->window->id) {
            errno = EEXIST; return -1;
        }
    *w = (gui_app_window_t){.next = a->windows, .app = a, .tree = tree, .renderer = renderer,
                          .paint = paint, .event = event, .data = data, .flags = flags};
    a->windows = w;
    return 0;
}
void gui_app_remove_window(gui_app_window_t *w) {
    if(!w || !w->app) return;
    gui_app_window_t **p = &w->app->windows;
    while(*p && *p != w) p = &(*p)->next;
    if(*p) {
        *p = w->next;
        *w = (gui_app_window_t){0};
    }
}
int gui_app_dispatch(gui_app_t *a, const gui_event_t *ev) {
    if(!a || !ev) { errno = EINVAL; return -1; }
    for(gui_app_window_t *w = a->windows; w; w = w->next) {
        gui_widgets_t *tree = w->tree;
        if(!ev->win || ev->win != tree->window->id) continue;
        if(ev->type == GUI_RESIZE && (w->flags & GUI_APP_AUTO_RESIZE)) {
            if(gui_resize(tree->window, ev->w, ev->h) < 0) return -1;
            gui_widgets_layout(tree);
        }
        if(!gui_widgets_event(tree, ev) && w->event) w->event(ev, w->data);
        return 1;
    }
    if(a->unhandled) a->unhandled(ev, a->data);
    return 0;
}
static int step(gui_app_t *a, mx_wait_item_t *sources, uint32_t count, int timeout_ms) {
    for(gui_app_window_t *w = a->windows; w; w = w->next) {
        gui_widgets_t *tree = w->tree;
        if(gui_redraw_render(tree->redraw, tree->window, w->renderer, w->paint) < 0)
            return -1;
    }
    /* Redraw normally waits on GUI_FRAME; never repaint an in-flight buffer.
     * The fallback deadline covers damage that still needs a submission. */
    for(gui_app_window_t *w = a->windows; w; w = w->next)
        if(gui_redraw_pending(w->tree->redraw) && !w->tree->window->frame_pending &&
           (timeout_ms < 0 || timeout_ms > 16)) timeout_ms = 16;
    gui_event_t ev;
    int activity = 0;
    if(count) {
        int gui_ready;
        activity = gui_wait_sources(sources, count, timeout_ms, &gui_ready);
        if(activity <= 0 || !gui_ready) return activity;
        timeout_ms = 0;
    }
    int r = gui_event(&ev, timeout_ms);
    if(r < 0) return -1;
    if(r && gui_app_dispatch(a, &ev) < 0) return -1;
    return r || activity;
}
int gui_app_step(gui_app_t *a, mx_wait_item_t *sources, uint32_t count, int timeout_ms) {
    if(!a || (count && !sources) || count > MX_WAIT_MANY_MAX - 2) { errno = EINVAL; return -1; }
    if(a->stepping) { errno = EBUSY; return -1; }
    a->stepping = 1;
    int r = step(a, sources, count, timeout_ms);
    a->stepping = 0;
    return r;
}
