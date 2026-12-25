/* The font of the title bars. Finding it means asking fontd, reading files and
 * parsing them: a thread does that, titles stay empty until it is done */

#include <pthread.h>
#include <gui_font.h>
#include <gui_text.h>
#include "compositor.h"

#define TITLE_FONT_SIZE 16
#define STACK_SIZE      (512 * 1024)

static pthread_t thread;
static mx_handle_t event = MX_HANDLE_INVALID, registry = MX_HANDLE_INVALID;
static gui_font_t *loading, *font;     // of the thread until it is joined; ready to use

static void *load(void *unused) {
    (void) unused;
    loading = gui_font_load(registry, 0);
    mx_object_signal(event, 0, MX_SIGNAL_SIGNALED);
    return NULL;
}

void title_load(void) {
    // A registry channel serves one call at a time: the thread gets its own
    if(mx_event_create(0, &event) != MX_OK)
        return;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, STACK_SIZE);
    if(mx_svc_clone(mx_startup_handle(0), &registry) != MX_OK ||
       pthread_create(&thread, &attr, load, NULL) != 0) {
        mx_handle_close(registry);
        mx_handle_close(event);
        event = MX_HANDLE_INVALID;
    }
    pthread_attr_destroy(&attr);
}

mx_handle_t title_event(void) {
    return event;
}

void title_loaded(void) {
    pthread_join(thread, NULL);
    mx_handle_close(event);
    mx_handle_close(registry);
    event = registry = MX_HANDLE_INVALID;
    if(loading && gui_font_set_size(loading, TITLE_FONT_SIZE) == GUI_FONT_OK) {
        font = loading;
        damage_all();
    }
}

int title_draw(gui_canvas_t *canvas, int x, int baseline, const char *s, uint32_t rgb) {
    return font && gui_font_draw(font, canvas, x, baseline, s, rgb) >= 0;
}
