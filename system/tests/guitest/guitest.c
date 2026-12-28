#include <stdio.h>
#include <string.h>
#include <gui.h>
#include <gui_timing.h>
#include <gui_file_dialog.h>
#include <libsys.h>
#include <errno.h>

static int wait_frame(gui_window_t *win) {
    /* QEMU's multi-window stress test can be heavily delayed by framebuffer
     * composition under CI. Keep waiting for the actual frame notification,
     * rather than failing after an arbitrary 10-second scheduling window. */
    unsigned unrelated = 0;
    for(int i = 0; i < 300; i++) {
        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0)
            return -1;
        if(r == 1) {
            if(ev.type == GUI_FRAME && ev.win == win->id)
                return 0;
            unrelated++;
        }
    }
    printf("GUI-E2E: frame timeout win=%u unrelated_events=%u\n",
           win ? win->id : 0, unrelated);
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

    /* A single native wait can wake on GUI, a timer or another object. */
    mx_handle_t timer = MX_HANDLE_INVALID, event = MX_HANDLE_INVALID;
    if(mx_timer_create(0, &timer) != MX_OK || mx_event_create(0, &event) != MX_OK)
        return fail("create native wait objects");
    mx_wait_item_t sources[] = {
        {.handle = timer, .waitfor = MX_SIGNAL_SIGNALED},
        {.handle = event, .waitfor = MX_SIGNAL_SIGNALED}
    };
    if(mx_object_signal(event, 0, MX_SIGNAL_SIGNALED) != MX_OK ||
       gui_timer_schedule(timer, gui_monotonic_ms() + 25) != MX_OK)
        return fail("arm native wait objects");
    int got_timer = 0, got_event = 0;
    for(int i = 0; i < 50 && (!got_timer || !got_event); i++) {
        int gui_ready;
        if(gui_wait_sources(sources, 2, 100, &gui_ready) < 0)
            return fail("wait for GUI and native objects");
        if(sources[0].pending & MX_SIGNAL_SIGNALED) {
            got_timer = 1;
            if(mx_timer_ack(timer, NULL) != MX_OK) return fail("ack timer");
        }
        if(sources[1].pending & MX_SIGNAL_SIGNALED) {
            got_event = 1;
            if(mx_object_signal(event, MX_SIGNAL_SIGNALED, 0) != MX_OK) return fail("clear event");
        }
        if(gui_ready) {
            gui_event_t ev;
            int n;
            while((n = gui_event(&ev, 0)) == 1) {}
            if(n < 0) return fail("drain GUI events");
        }
    }
    if(!got_timer || !got_event || gui_timer_schedule(timer, GUI_DEADLINE_NONE) != MX_OK)
        return fail("native wait did not signal");
    mx_handle_close(timer); mx_handle_close(event);
    gui_buffer_t invalid;
    if(gui_buffer_create(&invalid, -1, 32) != -1 || errno != EINVAL ||
       invalid.surface != MX_HANDLE_INVALID || invalid.pixels)
        return fail("reject invalid surface dimensions");
    uint32_t first_id = a->id;
    const uint32_t *first_pixels = a->canvas.pixels;
    gui_fill(a, 0, 0, a->canvas.width, a->canvas.height, 0x203060);
    gui_fill(a, 12, 12, 80, 40, 0xE0A020);
    if(gui_damage(a, 0, 0, 0, 0) < 0 || wait_frame(a) < 0)
        return fail("initial surface composition/frame notification");

    if(gui_resize(a, 400, 260) < 0)
        return fail("replace window Surface");
    if(a->id != first_id || a->canvas.pixels == first_pixels ||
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

    /* File dialog constructors use the compositor's real modal surfaces.
     * The parent owns the dialog lifetime; closing it must also clear watches. */
    gui_window_t *owner = gui_create("File dialog owner", 320, 200, 0);
    if(!owner) return fail("create file dialog owner");
    gui_fill(owner, 0, 0, 320, 200, 0x202830);
    if(gui_damage(owner, 0, 0, 0, 0) < 0 || wait_frame(owner) < 0)
        return fail("show file dialog owner");
    static const gui_file_filter_t filters[] = {{"Text", "*.txt"}};
    if(gui_open_file(owner, "/", filters, 1, NULL, NULL) < 0 || !gui_file_dialog_is_open())
        return fail("open modal file chooser");
    if(gui_select_folder(owner, "/", NULL, NULL) != -1 || errno != EBUSY)
        return fail("reject concurrent file chooser");
    gui_file_dialog_close();
    if(gui_file_dialog_is_open()) return fail("close file chooser");
    if(gui_save_file(owner, "/", "Test.txt", filters, 1, NULL, NULL) < 0)
        return fail("open save dialog");
    gui_file_dialog_close();
    if(gui_select_folder(owner, "/", NULL, NULL) < 0)
        return fail("open folder chooser");
    gui_destroy(owner);
    if(gui_file_dialog_is_open()) return fail("destroy parent's file chooser");

    /* Stress workload: many overlapping windows, repeated movement and resize. */
    enum { BENCH_WINDOWS = 12, BENCH_ROUNDS = 12 };
    gui_window_t *bench[BENCH_WINDOWS] = {a, b};
    int widths[BENCH_WINDOWS], heights[BENCH_WINDOWS];
    int screen_w = 1024, screen_h = 768;
    gui_screen_size(&screen_w, &screen_h);
    for(int i = 0; i < BENCH_WINDOWS; i++) {
        widths[i] = 150 + (i % 4) * 24;
        heights[i] = 100 + (i % 3) * 22;
    }
    widths[0] = 400; heights[0] = 260;
    widths[1] = 180; heights[1] = 120;
    for(int i = 2; i < BENCH_WINDOWS; i++) {
        char title[GUI_TITLE_LEN];
        snprintf(title, sizeof(title), "Scene stress %d", i);
        bench[i] = gui_create(title, widths[i], heights[i], 0);
        if(!bench[i])
            return fail("create stress window");
    }

    for(int i = 0; i < BENCH_WINDOWS; i++) {
        int max_x = screen_w - widths[i] - 4;
        int max_y = screen_h - heights[i] - 28;
        int x = max_x > 0 ? (i * 67) % max_x : 0;
        int y = max_y > 0 ? (i * 43) % max_y : 0;
        if(gui_move(bench[i], x, y) < 0)
            return fail("initial stress window placement");
        gui_fill(bench[i], 0, 0, widths[i], heights[i],
                 0x182838 + (uint32_t)i * 0x101010);
        if(gui_damage(bench[i], 0, 0, 0, 0) < 0 || wait_frame(bench[i]) < 0)
            return fail("initial multi-window composition");
    }

    unsigned updates = 0, moves = 0, resizes = 0;
    for(int round = 0; round < BENCH_ROUNDS; round++) {
        for(int i = 0; i < BENCH_WINDOWS; i++) {
            int max_x = screen_w - widths[i] - 4;
            int max_y = screen_h - heights[i] - 28;
            int x = max_x > 0 ? (i * 53 + round * 29) % max_x : 0;
            int y = max_y > 0 ? (i * 37 + round * 17) % max_y : 0;
            if(gui_move(bench[i], x, y) < 0 || wait_frame(bench[i]) < 0)
                return fail("stress window move");
            moves++;

            if((round % 4) == 0 && i == (round / 4) % BENCH_WINDOWS) {
                int base_w = 150 + (i % 4) * 24;
                int base_h = 100 + (i % 3) * 22;
                int nw = widths[i] == base_w ? base_w + 24 : base_w;
                int nh = heights[i] == base_h ? base_h + 18 : base_h;
                if(gui_resize(bench[i], nw, nh) < 0)
                    return fail("stress Surface resize");
                widths[i] = nw;
                heights[i] = nh;
                resizes++;
            }

            uint32_t color = ((uint32_t)(round * 7 + i * 31) & 0xFF) << 16 |
                             ((uint32_t)(round * 13 + i * 17) & 0xFF) << 8 |
                             ((uint32_t)(round * 19 + i * 11) & 0xFF);
            gui_fill(bench[i], 0, 0, widths[i], heights[i], color);
            int inset = round % 12;
            gui_fill(bench[i], inset, inset, widths[i] - inset * 2,
                     heights[i] - inset * 2, color ^ 0x00FFFFFF);
            if(gui_damage(bench[i], 0, 0, 0, 0) < 0 || wait_frame(bench[i]) < 0)
                return fail("multi-window stress frame");
            updates++;
        }
    }

    printf("GUI-E2E: BENCH windows=%d rounds=%d updates=%u moves=%u resizes=%u\n",
           BENCH_WINDOWS, BENCH_ROUNDS, updates, moves, resizes);
    for(int i = BENCH_WINDOWS - 1; i >= 0; i--)
        gui_destroy(bench[i]);
    gui_disconnect();
    printf("GUI-E2E: PASS: service connect, create, compose, Surface replacement, multi-window benchmark, move, resize, destroy\n");
    return 0;
}
