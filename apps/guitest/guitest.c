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

    /* Deterministic multi-window compositor workload. */
    enum { BENCH_WINDOWS = 5, BENCH_ROUNDS = 24 };
    gui_window_t *bench[BENCH_WINDOWS] = {a, b, NULL, NULL, NULL};
    const int widths[BENCH_WINDOWS] = {400, 180, 220, 260, 200};
    const int heights[BENCH_WINDOWS] = {260, 120, 150, 180, 140};
    for(int i = 2; i < BENCH_WINDOWS; i++) {
        char title[GUI_TITLE_LEN];
        snprintf(title, sizeof(title), "Compositor bench %d", i);
        bench[i] = gui_create(title, widths[i], heights[i], 0);
        if(!bench[i])
            return fail("create benchmark window");
    }

    for(int i = 0; i < BENCH_WINDOWS; i++) {
        gui_fill(bench[i], 0, 0, widths[i], heights[i],
                 0x182838 + (uint32_t)i * 0x101010);
        if(gui_damage(bench[i], 0, 0, 0, 0) < 0 || wait_frame(bench[i]) < 0)
            return fail("initial multi-window composition");
    }

    unsigned updates = 0;
    for(int round = 0; round < BENCH_ROUNDS; round++) {
        for(int i = 0; i < BENCH_WINDOWS; i++) {
            uint32_t color = ((uint32_t)(round * 7 + i * 31) & 0xFF) << 16 |
                             ((uint32_t)(round * 13 + i * 17) & 0xFF) << 8 |
                             ((uint32_t)(round * 19 + i * 11) & 0xFF);
            gui_fill(bench[i], 0, 0, widths[i], heights[i], color);
            int inset = round % 32;
            gui_fill(bench[i], inset, inset, widths[i] - inset * 2,
                     heights[i] - inset * 2, color ^ 0x00FFFFFF);
            if(gui_damage(bench[i], 0, 0, 0, 0) < 0 || wait_frame(bench[i]) < 0)
                return fail("multi-window benchmark frame");
            updates++;
        }
    }

    /* Move a live window and wait for the compositor to rebuild its scene. */
    if(gui_move(bench[2], 120, 90) < 0 || wait_frame(bench[2]) < 0)
        return fail("scene composition after window move");

    /* Resize a live surface while the remaining windows stay active. */
    if(gui_resize(bench[2], 280, 190) < 0 ||
       bench[2]->canvas.width != 280 || bench[2]->canvas.height != 190)
        return fail("benchmark Surface resize");
    gui_fill(bench[2], 0, 0, 280, 190, 0x406080);
    if(gui_damage(bench[2], 0, 0, 0, 0) < 0 || wait_frame(bench[2]) < 0)
        return fail("composition after benchmark resize");

    printf("GUI-E2E: BENCH windows=%d rounds=%d updates=%u\n",
           BENCH_WINDOWS, BENCH_ROUNDS, updates);
    for(int i = BENCH_WINDOWS - 1; i >= 0; i--)
        gui_destroy(bench[i]);
    gui_disconnect();
    printf("GUI-E2E: PASS: service connect, create, compose, Surface replacement, multi-window benchmark, move, resize, destroy\n");
    return 0;
}
