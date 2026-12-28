/* Optional capture/target/bubble handlers, without changing the widget ABI. */
#include <gui_event_route.h>
#include "gui_components_internal.h"

static gui_event_listener_t *listeners;

void gui_event_unlisten(gui_event_listener_t *l) {
    gui_event_listener_t **link = &listeners;
    while(*link && *link != l) link = &(*link)->next;
    if(*link) {
        *link = l->next;
        *l = (gui_event_listener_t){0};
    }
}

int gui_event_listen(gui_event_listener_t *l, gui_widget_t *w, unsigned phases,
                     gui_event_listener_fn fn, void *data) {
    phases &= GUI_EVENT_CAPTURE | GUI_EVENT_TARGET | GUI_EVENT_BUBBLE;
    if(!l || !w || !w->tree || !phases || !fn) return -1;
    gui_event_unlisten(l);
    *l = (gui_event_listener_t){.widget = w, .phases = phases, .callback = fn, .data = data};
    gui_event_listener_t **end = &listeners;
    while(*end) end = &(*end)->next;
    *end = l;
    return 0;
}

void gui_event_forget(gui_widget_t *w) {
    for(gui_event_listener_t *l = listeners, *next; l; l = next) {
        next = l->next;
        if(l->widget == w) gui_event_unlisten(l);
    }
}

static int notify(gui_widget_t *w, const gui_event_t *ev, unsigned phase) {
    for(gui_event_listener_t *l = listeners; l; l = l->next)
        if(l->widget == w && (l->phases & phase) && l->callback(w, ev, phase, l->data)) return 1;
    return 0;
}

int gui_event_route(gui_widgets_t *tree, gui_widget_t *target, const gui_event_t *ev) {
    if(!listeners)
        return target && target->ops && target->ops->event && target->ops->event(target, ev);
    gui_widget_t *route[32];
    int n = 0;
    for(gui_widget_t *w = target ? target : &tree->root; w && n < 32; w = w->parent)
        route[n++] = w;
    for(int i = n - 1; i > 0; i--)
        if(notify(route[i], ev, GUI_EVENT_CAPTURE)) return 1;
    if(notify(route[0], ev, GUI_EVENT_TARGET)) return 1;
    if(target && target->ops && target->ops->event && target->ops->event(target, ev)) return 1;
    /* The built-in handler may detach/free widgets. Detach removes their
     * hooks, so only look up route addresses; never dereference them here. */
    for(int i = 1; i < n; i++)
        if(notify(route[i], ev, GUI_EVENT_BUBBLE)) return 1;
    return 0;
}
