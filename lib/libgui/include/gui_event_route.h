#ifndef GUI_EVENT_ROUTE_H
#define GUI_EVENT_ROUTE_H
#include <gui_widget.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { GUI_EVENT_CAPTURE = 1, GUI_EVENT_TARGET = 2, GUI_EVENT_BUBBLE = 4 };
typedef int (*gui_event_listener_fn)(gui_widget_t *current, const gui_event_t *, unsigned phase, void *data);
typedef struct gui_event_listener gui_event_listener_t;
struct gui_event_listener {
    gui_event_listener_t *next;
    gui_widget_t *widget;
    unsigned phases;
    gui_event_listener_fn callback;
    void *data;
};
/* Hooks for ordinary routed keyboard/pointer events. Capture runs root-to-
 * parent, target before its built-in handler, bubble parent-to-root only
 * if not consumed. Nonzero stops propagation/default handling. Core focus,
 * Tab, capture bookkeeping, context menus and DnD retain their behavior.
 * Hooks must not mutate the tree, listeners or recursively dispatch events.
 * Caller owns listener storage; detach removes listeners automatically.
 * Unlisten explicitly before releasing listener storage, including root hooks. */
int gui_event_listen(gui_event_listener_t *, gui_widget_t *, unsigned phases,
                     gui_event_listener_fn, void *data);
void gui_event_unlisten(gui_event_listener_t *);
#ifdef __cplusplus
}
#endif
#endif
