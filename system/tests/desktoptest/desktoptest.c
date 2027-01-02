/*
 * The compositor with a client and a shell. init.cfg (mode "desktop-test") and the
 * compositor start it in one of the modes at the end; test/desktop-e2e-test.sh boots it
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fb.h>
#include <input.h>
#include <fcntl.h>
#include <gui.h>
#include <sys/ioctl.h>
#include <myos.h>
#include <libsys.h>
#include "../../services/compositor/decoration.h"
#include "../common/inject.h"
#include "../common/test.h"

/*
 * The compositor: a client connects, makes a window, draws, gets keys and
 * clicks (injected into the kernel's input devices), then Ctrl+Alt+Backspace ends it
 */
static int gui_wait(gui_event_t *ev, uint32_t type, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end) {
        if(gui_event(ev, 50) == 1 && ev->type == type)
            return 1;
    }
    return 0;
}

// Waits up to a second until this pixel has the color, or hasn't it
static int screen_becomes(int fd, const fb_info_t *fi, int x, int y, uint32_t color, int has) {
    gui_event_t ev;
    uint32_t px = 0;
    for(int i = 0; i < 10; i++) {
        lseek(fd, (uint64_t) y * fi->pitch + (uint64_t) x * fi->bytes_per_pixel, SEEK_SET);
        read(fd, &px, 4);
        if(((px & 0xFFFFFF) == color) == has)
            return 1;
        gui_wait(&ev, GUI_FRAME, 100);
    }
    return 0;
}

static int drag_text_and(gui_window_t *w, const char *own) {
    gui_drag_data_t data[] = {{"application/x-test", own, 4}, {GUI_KIND_TEXT, "some text", 9}};
    return gui_drag_start(w, data, 2, GUI_DRAG_COPY | GUI_DRAG_MOVE, NULL, 0, 0);
}

// Drag and drop from w to a second window. The pointer is at 10, 7 in w
static void test_drag(gui_window_t *w, mx_handle_t kb, mx_handle_t ms) {
    gui_event_t ev;
    check("compositor: no drag without a pressed button", drag_text_and(w, "own") == 0 &&
          gui_wait(&ev, GUI_DRAG_END, 1000) && ev.win == w->id && ev.code == 0);
    gui_window_t *t = gui_create("target", 90, 60, 0);
    if(!t || gui_damage(t, 0, 0, 0, 0) < 0 || !gui_wait(&ev, GUI_FRAME, 1000)) {
        check("compositor: a window to drop into", 0);
        return;
    }
    // The corner of it that w doesn't cover: the press will raise w
    int dx = t->x + 80 - (w->x + 10), dy = t->y + 50 - (w->y + 7);
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    int pressed = gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == w->id;
    check("compositor: the source is under the pointer first", pressed && drag_text_and(w, "own") == 0 &&
          gui_wait(&ev, GUI_DRAG_OVER, 1000) && ev.win == w->id);
    INJECT(ms, EV(EV_REL, REL_X, dx), EV(EV_REL, REL_Y, dy), EV(EV_SYN, SYN_REPORT, 0));
    int over = gui_wait(&ev, GUI_DRAG_LEAVE, 1000) && ev.win == w->id &&
               gui_wait(&ev, GUI_DRAG_OVER, 1000) && ev.win == t->id && ev.x == 80 && ev.y == 50;
    check("compositor: then the other window, which gets names only", over && ev.code == (GUI_DRAG_COPY | GUI_DRAG_MOVE) &&
          strcmp(ev.text, "application/x-test " GUI_KIND_TEXT " ") == 0);
    gui_drag_answer(GUI_KIND_TEXT, GUI_DRAG_COPY);
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int dropped = gui_wait(&ev, GUI_DROP, 1000) && ev.win == t->id && ev.code == GUI_DRAG_COPY &&
                  strcmp(ev.text, GUI_KIND_TEXT) == 0;
    size_t size = 0;
    char *text = dropped ? gui_drop_read(&size) : NULL;
    check("compositor: a drop brings the kind it asked for", text && size == 9 && strcmp(text, "some text") == 0);
    free(text);
    gui_drop_finish(GUI_DRAG_COPY);
    check("compositor: the source learns what was done", gui_wait(&ev, GUI_DRAG_END, 1000) && ev.win == w->id &&
          ev.code == GUI_DRAG_COPY);

    // Back, and once more: Ctrl allows only a copy, a window that says nothing gets nothing
    INJECT(ms, EV(EV_REL, REL_X, -dx), EV(EV_REL, REL_Y, -dy), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    pressed = gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == w->id && drag_text_and(w, "own") == 0 &&
              gui_wait(&ev, GUI_DRAG_OVER, 1000);
    INJECT(kb, EV(EV_KEY, KC_LEFTCTRL, 1), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: Ctrl means copy", pressed && gui_wait(&ev, GUI_DRAG_OVER, 1000) && ev.code == GUI_DRAG_COPY);
    INJECT(kb, EV(EV_KEY, KC_LEFTCTRL, 0), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int ended = 0, got = 0;
    while(!ended && gui_event(&ev, 1000) == 1) {
        got |= ev.type == GUI_DROP;
        ended = ev.type == GUI_DRAG_END;
    }
    check("compositor: no drop where nobody wants it", ended && !got && ev.code == 0);

    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    pressed = gui_wait(&ev, GUI_BUTTON, 1000) && drag_text_and(w, "own") == 0 && gui_wait(&ev, GUI_DRAG_OVER, 1000);
    if(pressed)
        gui_drag_answer(GUI_KIND_TEXT, GUI_DRAG_MOVE);
    INJECT(kb, EV(EV_KEY, KC_ESC, 1), EV(EV_KEY, KC_ESC, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: Esc ends a drag", pressed && gui_wait(&ev, GUI_DRAG_END, 1000) && ev.code == 0);
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    gui_destroy(t);
}

static void test_compositor(void) {
    int up = 0;
    for(int i = 0; i < 100 && !up; i++) {
        up = gui_connect() == 0;
        if(!up)
            msleep(20);
    }
    check("compositor: connect to init-managed service", up);
    if(!up)
        return;
    gui_window_t *w = gui_create("test", 120, 80, 0);
    check("compositor: a window", w != NULL && w->id > 0 && w->canvas.width == 120 && w->canvas.height == 80 && w->canvas.pixels != NULL &&
          gui_window(w->id) == w);
    gui_event_t ev;
    if(w == NULL) {
        gui_disconnect();
        return;
    }
    gui_fill(w, 0, 0, 120, 80, 0x123456);
    gui_text(w, 4, 4, "hi", 0xFFFFFF, 1);
    check("compositor: damage, then a frame", gui_damage(w, 0, 0, 120, 80) == 0 && w->frame_pending &&
          gui_wait(&ev, GUI_FRAME, 1000) && !w->frame_pending);

    // Inject into the kernel devices; seatd forwards the events to the
    // compositor's active desktop session.
    mx_handle_t kb = MX_HANDLE_INVALID, ms = MX_HANDLE_INVALID;
    mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb);
    mx_input_connect(MX_INPUT_MOUSE, 0, &ms);
    INJECT(kb, { 0, EV_KEY, KC_A, 1, 'a', 0 }, EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: the focused window gets keys", gui_wait(&ev, GUI_KEY, 1000) && ev.win == w->id &&
          ev.code == KC_A && ev.value == 1 && ev.ch == 'a');
    INJECT(kb, EV(EV_KEY, KC_A, 0), EV(EV_SYN, SYN_REPORT, 0));
    // To the top left corner, then into the window
    INJECT(ms, EV(EV_REL, REL_X, -5000), EV(EV_REL, REL_Y, -5000), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_REL, REL_X, w->x + 10), EV(EV_REL, REL_Y, w->y + 7), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: motion in window coordinates", gui_wait(&ev, GUI_MOTION, 1000) && ev.x == 10 &&
          ev.y == 7);
    INJECT(kb, EV(EV_KEY, KC_LEFTSHIFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    gui_wait(&ev, GUI_KEY, 1000);
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int down = gui_wait(&ev, GUI_BUTTON, 1000) && ev.code == BTN_LEFT && ev.value == 1 && ev.x == 10;
    check("compositor: a click, with the modifier keys", down && ev.mods == INPUT_MOD_SHIFT &&
          gui_wait(&ev, GUI_BUTTON, 1000) && ev.value == 0);
    INJECT(kb, EV(EV_KEY, KC_LEFTSHIFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    test_drag(w, kb, ms);
    // Alt+F4 asks the window to close
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_KEY, KC_F4, 1), EV(EV_KEY, KC_F4, 0), EV(EV_KEY, KC_LEFTALT, 0),
           EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: Alt+F4 sends close", gui_wait(&ev, GUI_CLOSE, 1000) && ev.win == w->id);
    check("compositor: resize", gui_resize(w, 200, 100) == 0 && w->canvas.width == 200 && w->canvas.height == 100 &&
          gui_damage(w, 0, 0, 200, 100) == 0 && gui_wait(&ev, GUI_FRAME, 1000));
    // Full screen: the compositor says so, gives the size of the screen, and
    // copies this buffer to the screen
    fb_info_t fi;
    int fbr = open("/dev/fb", O_RDONLY);
    ioctl(fbr, FBIOGET_INFO, &fi);
    int st = gui_set_fullscreen(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) && ev.value == GUI_STATE_FULLSCREEN;
    check("compositor: full screen: GUI_STATE, the size of the screen", st && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == (int) fi.width && ev.h == (int) fi.height && gui_resize(w, ev.w, ev.h) == 0);
    gui_fill(w, 0, 0, w->canvas.width, w->canvas.height, 0x00ABCDEF);
    int shown = gui_damage(w, 0, 0, 0, 0) == 0 && gui_wait(&ev, GUI_FRAME, 1000);
    // The GUI_FRAME that came may be the one of the new buffer (gui_resize), sent
    // before this damage was drawn: the next frames bring it
    int plain = fi.bpp != 32 || screen_becomes(fbr, &fi, (int) fi.width - 2, (int) fi.height - 2, 0xABCDEF, 1);
    check("compositor: full screen: the buffer is on the screen", shown && plain);
    // The pointer is where the click was: one pixel right of and below its tip
    int px = w->x + 11, py = w->y + 9;
    check("compositor: the pointer hides over a window that wants it", fi.bpp != 32 ||
          (screen_becomes(fbr, &fi, px, py, 0xABCDEF, 0) && gui_show_pointer(w, 0) == 0 &&
           screen_becomes(fbr, &fi, px, py, 0xABCDEF, 1) && gui_show_pointer(w, 1) == 0 &&
           screen_becomes(fbr, &fi, px, py, 0xABCDEF, 0)));
    close(fbr);
    // A picture of the screen: this window everywhere, without the pointer over it
    gui_buffer_t pic;
    int same = gui_capture(0, 0, w->canvas.width, w->canvas.height, &pic) == 0;
    for(int i = 0; same && i < pic.w * pic.h; i++)
        same = fi.bpp != 32 || (pic.pixels[i] & 0xFFFFFF) == 0xABCDEF;
    check("compositor: a picture of the screen, without the pointer", same);
    gui_buffer_free(&pic);
    check("compositor: no picture of what is outside", gui_capture((int) fi.width - 9, 0, 10, 10, &pic) < 0 &&
          errno == EINVAL);
    check("compositor: back to a window", gui_set_fullscreen(w, 0) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_RESIZE, 1000) && ev.w == 200 && ev.h == 100);
    gui_resize(w, 200, 100);
    // Maximized: the work area (the whole screen without panels) minus the frame
    check("compositor: maximize", gui_set_maximized(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == (int) fi.width - 2 * BORDER && ev.h == (int) fi.height - 30 - TITLE_H - 2 * BORDER && gui_resize(w, ev.w, ev.h) == 0);
    check("compositor: restore", gui_set_maximized(w, 0) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_RESIZE, 1000) && ev.w == 200 && ev.h == 100 &&
          gui_resize(w, 200, 100) == 0 && gui_damage(w, 0, 0, 0, 0) == 0);
    // Only the compositor's shell gets panels and the window list
    gui_window_t *panel = gui_create_panel("bar", 100, 20, GUI_EDGE_BOTTOM, 20);
    check("compositor: a panel needs the shell's connection", panel == NULL && errno == EPERM);
    check("compositor: so does the window list", gui_watch_windows(1) == 0 && gui_wait(&ev, GUI_ERROR, 1000) &&
          ev.code == EPERM && ev.value == GUI_WATCH);
    // A popup: placed in its parent, has the keyboard, stays for a click on
    // the parent's contents, goes on a click elsewhere
    gui_window_t *pop = gui_create_popup(w, 10, 20, 60, 40);
    check("compositor: a popup", pop != NULL && pop->x == w->x + 10 && pop->y == w->y + 20);
    INJECT(kb, EV(EV_KEY, KC_B, 1), EV(EV_KEY, KC_B, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: the popup gets the keys", pop && gui_wait(&ev, GUI_KEY, 1000) && ev.win == pop->id);
    // the pointer is still in w
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    int kept = gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == w->id;
    while(gui_event(&ev, 100) == 1)
        kept = kept && ev.type != GUI_POPUP_DONE;
    check("compositor: a click in its parent keeps it", kept);
    // A popup of the popup (a context menu in a menu): a click in it is no click outside
    gui_window_t *sub = pop ? gui_create_popup(pop, 0, 0, 30, 30) : NULL;
    kept = sub && gui_damage(sub, 0, 0, 0, 0) == 0 && gui_wait(&ev, GUI_FRAME, 1000);   // on the screen: can be clicked
    INJECT(ms, EV(EV_REL, REL_X, 5), EV(EV_REL, REL_Y, 20), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    kept = kept && gui_wait(&ev, GUI_BUTTON, 1000) && ev.win == sub->id;
    while(gui_event(&ev, 100) == 1)
        kept = kept && ev.type != GUI_POPUP_DONE;
    check("compositor: a click in a popup of the popup keeps both", kept);
    gui_destroy(sub);
    // To the desktop in the bottom right corner
    INJECT(ms, EV(EV_REL, REL_X, 5000), EV(EV_REL, REL_Y, 5000), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ms, EV(EV_KEY, BTN_LEFT, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: a click elsewhere dismisses it", pop && gui_wait(&ev, GUI_POPUP_DONE, 1000) &&
          ev.win == pop->id);
    gui_destroy(pop);
    // Minimized by the program itself, back with GUI_MANAGE_ACTIVATE
    check("compositor: minimize", gui_minimize(w) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == GUI_STATE_MINIMIZED);
    check("compositor: activate", gui_manage(w->id, GUI_MANAGE_ACTIVATE) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
          ev.value == 0 && gui_wait(&ev, GUI_FOCUS, 1000) && ev.value == 1);
    check("compositor: no GUI_MANAGE on a window that isn't there", gui_manage(9999, GUI_MANAGE_CLOSE) == 0 &&
          gui_wait(&ev, GUI_ERROR, 1000) && ev.code == ENOENT);
    // Another window activated: the popup goes, the key held then is released
    // where it was pressed
    pop = gui_create_popup(w, 10, 20, 60, 40);
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_SYN, SYN_REPORT, 0));
    gui_wait(&ev, GUI_KEY, 1000);
    uint32_t pop_id = pop ? pop->id : 0;
    gui_window_t *other = gui_create("other", 50, 50, 0);
    check("compositor: a new window dismisses the popup of another one", pop && other &&
          gui_wait(&ev, GUI_POPUP_DONE, 1000) && ev.win == pop_id);
    INJECT(kb, EV(EV_KEY, KC_LEFTALT, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor: a release goes where the press went", gui_wait(&ev, GUI_KEY, 1000) &&
          ev.win == pop_id && ev.value == 0);
    if(pop)
        gui_destroy(pop);
    // More events than the channel holds, none read: the state comes through
    for(int i = 0; i < 200; i++)
        INJECT(kb, EV(EV_KEY, KC_A, 1), EV(EV_SYN, SYN_REPORT, 0), EV(EV_KEY, KC_A, 0), EV(EV_SYN, SYN_REPORT, 0));
    msleep(300);
    gui_set_maximized(other, 1);
    msleep(300);
    check("compositor: a state is not lost when the queue is full", gui_wait(&ev, GUI_STATE, 2000) &&
          ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000) && ev.win == other->id);
    gui_destroy(other);
    gui_destroy(w);
    /* Keep the registry connection for test_compositor_shell below. Reopening
     * it immediately here races the compositor's asynchronous peer-closed
     * cleanup and does not test anything needed by this desktop scenario. */

    mx_handle_close(kb);
    mx_handle_close(ms);
}

#define GUISHELL_READY  "/tmp/guishell.ready"
#define GUISHELL_RESULT "/tmp/guishell.result"
typedef struct desktop_result {
    int failed;
    unsigned long started;
} desktop_result_t;

/*
 * "desktoptest shell": started by the compositor as its shell (-s), with the
 * privileged connection: a panel, a popup above it, the window list. Waits for
 * the window "tracked" of test_compositor_shell to be maximized, minimizes and
 * activates it, sees it go. Writes how many checks failed to GUISHELL_RESULT
 */
static int mode_shell(int argc, char **argv) {
    (void) argc;
    (void) argv;
    int failed0 = test_failed;
    gui_event_t ev;
    check("compositor shell: the privileged connection", gui_connect() == 0 && getenv(GUI_HANDLE_ENV) == NULL);
    gui_window_t *p = gui_create_panel("bar", 100, 30, GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT, 30);
    int sw = 0, sh = 0;
    gui_screen_size(&sw, &sh);
    check("compositor shell: a panel as wide as the screen", p != NULL && gui_wait(&ev, GUI_RESIZE, 1000) &&
          ev.w == sw && ev.h == 30 && gui_resize(p, ev.w, ev.h) == 0);
    check("compositor shell: at the bottom", p != NULL && p->x == 0 && p->y == sh - 30);
    gui_window_t *pop = p ? gui_create_popup(p, 0, -100, 50, 100) : NULL;
    check("compositor shell: a popup above the panel", pop != NULL && pop->x == 0 && pop->y == sh - 130);
    gui_destroy(pop);
    check("compositor shell: the window list", gui_watch_windows(1) == 0);
    FILE *f = fopen(GUISHELL_READY, "w");
    if(f)
        fclose(f);
    uint32_t id = 0;
    int stage = 0, hotkeys = 0;
    unsigned long end = ticks() + 45000;
    while(stage < 4 && ticks() < end) {
        if(gui_event(&ev, 100) != 1)
            continue;
        if(ev.type == GUI_HOTKEY)
            hotkeys = hotkeys * 10 + (ev.code == KC_VOLUMEUP ? ev.value : 9);
        if(stage == 3 && ev.type == GUI_WINDOW_GONE && ev.code == id)
            stage = 4;
        if(ev.type != GUI_WINDOW || strcmp(ev.text, "tracked") != 0)
            continue;
        if(stage == 0 && (ev.value & GUI_STATE_MAXIMIZED)) {
            id = ev.code;
            gui_manage(id, GUI_MANAGE_MINIMIZE);
            stage = 1;
        } else if(stage == 1 && ev.code == id && (ev.value & GUI_STATE_MINIMIZED)) {
            gui_manage(id, GUI_MANAGE_ACTIVATE);
            stage = 2;
        } else if(stage == 2 && ev.code == id && !(ev.value & GUI_STATE_MINIMIZED) && (ev.value & GUI_WIN_FOCUSED)) {
            stage = 3;
        }
    }
    check("compositor shell: minimize and activate another program's window, see it go", stage == 4);
    check("compositor shell: a volume key comes as GUI_HOTKEY, pressed and repeated", hotkeys == 12);
    // Renamed when complete: the reader waits for the name
    f = fopen(GUISHELL_RESULT ".new", "w");
    if(f) {
        fprintf(f, "%d\n", test_failed - failed0);
        fclose(f);
        rename(GUISHELL_RESULT ".new", GUISHELL_RESULT);
    }
    while(gui_event(&ev, 1000) >= 0)      // until the compositor ends
        ;
    return 0;
}

static int wait_file(const char *path, int ms) {
    for(int i = 0; i < ms / 20; i++) {
        if(path_type(path) == STAT_FILE)
            return 1;
        msleep(20);
    }
    return 0;
}

/*
 * The compositor with a shell (compositor -s): the shell's panel keeps its
 * zone free of maximized windows, and it manages a window of another client
 */
static void compositor_quit(mx_handle_t kb) {
    INJECT(kb, EV(EV_KEY, KC_LEFTCTRL, 1), EV(EV_KEY, KC_LEFTALT, 1), EV(EV_KEY, KC_BACKSPACE, 1),
           EV(EV_KEY, KC_BACKSPACE, 0), EV(EV_KEY, KC_LEFTALT, 0), EV(EV_KEY, KC_LEFTCTRL, 0),
           EV(EV_SYN, SYN_REPORT, 0));
}

static void test_compositor_shell(void) {
    int ready = wait_file(GUISHELL_READY, 5000);
    check("compositor shell: init launched the privileged shell", ready);
    if(!ready)
        return;
    int connected = gui_connect() == 0;
    check("compositor shell: client connects through the service registry", connected);
    if(!connected)
        return;
    fb_info_t fi;
    int fbr = open("/dev/fb", O_RDONLY);
    int info_ok = fbr >= 0 && ioctl(fbr, FBIOGET_INFO, &fi) == 0;
    if(fbr >= 0)
        close(fbr);
    gui_event_t ev;
    gui_window_t *w = gui_create("tracked", 100, 80, 0);
    int st = info_ok && w && gui_set_maximized(w, 1) == 0 && gui_wait(&ev, GUI_STATE, 1000) &&
             ev.value == GUI_STATE_MAXIMIZED && gui_wait(&ev, GUI_RESIZE, 1000);
    check("compositor shell: a maximized window keeps out of the panel's zone",
          st && ev.w == (int) fi.width - 2 * BORDER && ev.h == (int) fi.height - 30 - TITLE_H - 2 * BORDER);
    if(st)
        gui_resize(w, ev.w, ev.h);
    check("compositor shell: the shell minimizes it", gui_wait(&ev, GUI_STATE, 3000) &&
          ev.value == (GUI_STATE_MAXIMIZED | GUI_STATE_MINIMIZED));
    check("compositor shell: and activates it", gui_wait(&ev, GUI_STATE, 3000) && ev.value == GUI_STATE_MAXIMIZED &&
          gui_wait(&ev, GUI_FOCUS, 1000) && ev.value == 1);
    mx_handle_t kb = MX_HANDLE_INVALID;
    int have_kb = mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb) == 0;
    check("compositor: test can inject keys", have_kb);
    // The volume key goes to the shell only, F5 to the window
    if(have_kb)
        INJECT(kb, EV(EV_KEY, KC_VOLUMEUP, 1), EV(EV_KEY, KC_VOLUMEUP, 2), EV(EV_KEY, KC_VOLUMEUP, 0),
               EV(EV_KEY, KC_F5, 1), EV(EV_KEY, KC_F5, 0), EV(EV_SYN, SYN_REPORT, 0));
    check("compositor shell: the window gets F5 but not the volume key",
          gui_wait(&ev, GUI_KEY, 1000) && ev.code == KC_F5 && ev.value == 1);
    if(w)
        gui_destroy(w);
    int result = -1;
    if(wait_file(GUISHELL_RESULT, 3000)) {
        FILE *f = fopen(GUISHELL_RESULT, "r");
        if(f) {
            char line[16] = "";
            fgets(line, sizeof(line), f);
            fclose(f);
            if(line[0] >= '0' && line[0] <= '9')
                result = atoi(line);
        }
    }
    check("compositor shell: privileged shell checks passed", result == 0);
    gui_disconnect();

    /*
     * init runs a verifier after the compositor exits. Save the client result
     * and the tick count before injecting Ctrl+Alt+Backspace: init may power
     * off immediately after the compositor returns, so this client must not
     * be responsible for printing the final PASS marker.
     */
    desktop_result_t saved_result = { test_failed, ticks() };
    FILE *saved = fopen("/tmp/desktop.result", "w");
    int wrote = saved && fwrite(&saved_result, sizeof(saved_result), 1, saved) == 1;
    if(saved)
        fclose(saved);
    if(!wrote)
        test_failed++;
    if(have_kb)
        compositor_quit(kb);
    if(have_kb)
        mx_handle_close(kb);
}

/* Runs by init after the compositor exits, before the desktop-test poweroff. */
static int mode_verify(int argc, char **argv) {
    (void) argc;
    (void) argv;
    desktop_result_t result = { -1, 0 };
    FILE *f = fopen("/tmp/desktop.result", "r");
    int read_ok = f && fread(&result, sizeof(result), 1, f) == 1;
    if(f)
        fclose(f);
    check("desktop client: saved all GUI assertions", read_ok && result.failed == 0);
    check("desktop compositor: Ctrl+Alt+Backspace stopped it promptly",
          read_ok && ticks() - result.started < 5000);
    printf("DESKTOP-E2E: %s (%d test_failed)\n", test_failed ? "FAIL" : "PASS", test_failed);
    return test_failed;
}

static int mode_client(int argc, char **argv) {
    (void) argc;
    (void) argv;
    test_compositor();
    test_compositor_shell();
    return test_failed;
}

// Not a part of systest: it needs the compositor that init.cfg starts for it
const test_group_t test_groups[] = {
    { 0 }
};

const test_mode_t test_modes[] = {
    { "client", mode_client },
    { "shell", mode_shell },
    { "verify", mode_verify },
    { 0 }
};
