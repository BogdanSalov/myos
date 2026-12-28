#ifndef GUI_APP_H
#define GUI_APP_H
#include <gui_widget.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A small GUI-thread event loop over the existing compositor connection.
 * Windows, renderer, widget tree and registration storage are borrowed:
 * unregister before destroying any of them. The caller owns connection,
 * close policy, application state and native handles. No extra threads.
 * Paint callbacks must not modify registrations. Event callbacks may
 * unregister/destroy windows (no window access after a callback). */
typedef struct gui_app gui_app_t;
typedef struct gui_app_window gui_app_window_t;
typedef void (*gui_app_event_t)(const gui_event_t *, void *data);
enum { GUI_APP_AUTO_RESIZE = 1 };
struct gui_app_window {
    gui_app_window_t *next;
    gui_app_t *app;
    gui_widgets_t *tree;
    gui_renderer_t *renderer;
    void (*paint)(gui_window_t *, gui_renderer_t *);
    gui_app_event_t event;
    void *data;
    unsigned flags;
};
struct gui_app {
    gui_app_window_t *windows;
    gui_app_event_t unhandled;  /* Events not associated with a registered window. */
    void *data;
    int stepping;
};
void gui_app_init(gui_app_t *);
/* Registration must initially be zeroed. At most one per window. */
int gui_app_add_window(gui_app_t *, gui_app_window_t *, gui_widgets_t *, gui_renderer_t *,
                       void (*paint)(gui_window_t *, gui_renderer_t *),
                       gui_app_event_t, void *data, unsigned flags);
void gui_app_remove_window(gui_app_window_t *);
/* Dispatch a received event: resize/layout if opted in, widget input first,
 * then the application callback. Returns 1 if routed, 0 if unknown, -1 on
 * resize error. Use only outside a step or from the loop itself. */
int gui_app_dispatch(gui_app_t *, const gui_event_t *);
/* Paint all dirty windows that have no pending compositor frame, wait once
 * and route at most one GUI event. Native wait items are borrowed for this
 * call; their pending bits are returned for the caller to handle/ack.
 * Timer handles may be included. timeout_ms < 0 waits indefinitely.
 * Returns 1 on activity, 0 on timeout/interruption, -1 on error.
 * A failed repaint leaves its damage queued for the caller to retry.
 * Use automatic menu bars and file dialogs, or forward manual ones through
 * the unhandled callback. Do not call step recursively from callbacks. */
int gui_app_step(gui_app_t *, mx_wait_item_t *sources, uint32_t count, int timeout_ms);
#ifdef __cplusplus
}
#endif
#endif
