#include <stdio.h>
#include <string.h>
#include <lib/gui.h>
#include <lib/errno.h>

static int wait_frame(gui_window_t *win) {
    for(int i = 0; i < 100; i++) {
        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0)
            return -1;
        if(r == 1 && ev.type == GUI_FRAME && ev.win == win->id)
            return 0;
    }
    errno = ETIMEDOUT;
    return -1;
}

static int fail(const char *what) {
    printf("GUI-E2E: FAIL: %s (errno=%d)\n", what, errno);
    gui_disconnect();
    return 1;
}

int main(void) {
    if(gui_connect() < 0)
        return fail("connect to compositor service");

    gui_window_t *a = gui_create("GUI E2E primary", 320, 200, 0);
    if(!a)
        return fail("create primary window");

    uint32_t first_id = a->id;
    int first_surface = a->surface;
    gui_fill(a, 0, 0, a->canvas.width, a->canvas.height, 0x203060);
    gui_fill(a, 12, 12, 80, 40, 0xE0A020);
    if(gui_damage(a, 0, 0, 0, 0) < 0 || wait_frame(a) < 0)
        return fail("initial surface composition/frame notification");

    if(gui_resize(a, 400, 260) < 0)
        return fail("replace window Surface");
    if(a->id != first_id || a->surface == first_surface ||
       a->canvas.width != 400 || a->canvas.height != 260)
        return fail("Window identity, Surface replacement or client buffer dimensions changed incorrectly");

    gui_fill(a, 0, 0, 400, 260, 0x204020);
    gui_fill(a, 20, 20, 120, 60, 0xD03030);
    if(gui_damage(a, 0, 0, 0, 0) < 0 || wait_frame(a) < 0)
        return fail("composition after Surface replacement");

    gui_window_t *b = gui_create("GUI E2E secondary", 180, 120, 0);
    if(!b)
        return fail("create second window");
    gui_fill(b, 0, 0, 180, 120, 0x503070);
    if(gui_damage(b, 0, 0, 0, 0) < 0 || wait_frame(b) < 0)
        return fail("second window composition");

    gui_destroy(b);
    gui_destroy(a);
    gui_disconnect();
    printf("GUI-E2E: PASS: service connect, create, compose, Surface replacement, second window, destroy\n");
    return 0;
}
