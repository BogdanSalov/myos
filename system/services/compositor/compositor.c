/*
 * compositor: the window server (protocol: lib/libgui/include/gui.h)
 *
 *   compositor [-r baseline|optimized] [-g on|off] [-t <sec>] [-s <shell>|caller|none] [program ...]
 *
 * Gets /dev/fb and the input devices from seatd as VT 7 (lib/libseat/include/seat.h:
 * the service "seat" of init's registry; without seatd it opens the devices
 * itself), registers the service "gui" and starts the programs given. Each
 * client has a kernel channel for the messages and gives its window buffers as
 * Surfaces, which are mapped here and composed on the screen with title bars,
 * frames and a mouse pointer. Everything is waited for in one wait set.
 *
 *  - left click: raises a window and gives it the keyboard; the title bar
 *    moves it (two clicks: maximize / restore), the bottom right corner of the
 *    frame resizes it (the client gets GUI_RESIZE and answers with a new
 *    buffer), the boxes on the right of the title minimize, maximize (the work
 *    area: the screen minus the panels' zones) and ask the client to close
 *  - the desktop shell: -s <program> (default "shell", "none": no shell) is
 *    started with a privileged channel: it may draw the desktop and make panels
 *    (anchored to screen edges, no frame, above the windows, an exclusive
 *    zone), watch the window list and activate / minimize / close any window.
 *    When it ends it is started again. "caller": the shell is the program that
 *    started the compositor and has the other end of startup handle 1; the
 *    compositor ends with that channel (the login screen, core/greeter)
 *    Popups (menus) of any client sit above everything, have the keyboard
 *    while open and go away on a press elsewhere or when another window is
 *    activated (GUI_POPUP_DONE)
 *  - dialogs (GUI_ROLE_DIALOG, e.g. file dialogs) belong to a window of the
 *    same client: they open over its middle, stay above it (raising either
 *    raises both) and are modal: the window gets no input while it has one,
 *    a click on it or its activation brings the dialog up instead
 *  - keys go to the focused window, mouse events to the window under the
 *    pointer (or the one a button was pressed in, until it is released). A
 *    program can't take the keyboard from another one the user works with:
 *    its window opens behind and is marked in the window list (policy.c)
 *    The volume and media keys and Print Screen go to the watchers (GUI_HOTKEY) instead, if there are any
 *  - full screen (GUI_FULLSCREEN, F11 in the programs that offer it): the
 *    window goes to 0,0 without a frame and gets the size of the screen; while
 *    it is the top window only its buffer is copied to the screen (and the
 *    pointer), nothing else is composed
 *  - Alt+Tab: next window (minimized ones too), Alt+F4: close the focused one,
 *    Ctrl+Alt+F1..F12: another VT (the consoles: F1..F6; the compositor stops
 *    drawing until it is shown again), Ctrl+Alt+Backspace: quit (also after
 *    -t seconds, and when the shell says so: Log out)
 *  - drag and drop: a client gives what the user drags out of its window as VMOs
 *    (GUI_DRAG_START); the window it is dropped on gets them, no other one sees
 *    more than the names of the kinds. Ctrl: copy, Shift: move, Esc: stop; a
 *    covered window comes up when the pointer rests over it (drag.c)
 *  - a client gets a picture of the screen with GUI_CAPTURE (/apps/screenshot,
 *    which the shell starts for Print Screen)
 *  - the characters of the keys (gui_event_t.ch) come from lib/libinput/keymap.c: the
 *    layouts of /config/input/keyboard.cfg, switched by Alt+Shift (or as configured) or by
 *    the shell (GUI_KEYBOARD); watchers get GUI_LAYOUT
 *
 * The clients see their channel close when the compositor ends; the consoles
 * come back. The modules are listed in compositor.h.
 */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <seat.h>
#include <myos.h>
#include "compositor.h"
#include "scheduler.h"

#define IDLE_MS         500
#define ERRORS_MAX      100     // failed waits in a row before giving up
#define ERROR_PAUSE_MS  20

options_t options = { .optimized = 1, .scene = 1 };

static seat_t seat;
static int enabled;             // we have the screen (seatd)


// Wait set cookies besides the client numbers
enum { W_SERVICE = MAX_CLIENTS, W_SEAT, W_KBD, W_MOUSE, W_SHELL, W_TITLE, W_COUNT };
typedef char waitset_capacity_check[W_COUNT == MX_WAIT_MANY_MAX ? 1 : -1];
#define READABLE    (MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED)

/* ------------------------------------------------------------------------- */
/* Clients                                                                   */
/* ------------------------------------------------------------------------- */

// The subject of a client (closed here) is this program's own, or the system's
static int same_subject(mx_handle_t subject) {
    if(subject == MX_HANDLE_INVALID)
        return 1;
    mx_subject_info_t own, client;
    int same = mx_subject_get_info(MX_HANDLE_INVALID, &own) == MX_OK &&
               mx_subject_get_info(subject, &client) == MX_OK && own.koid == client.koid;
    mx_handle_close(subject);
    return same;
}

// New connections: 0, -1 if init is gone
static int accept_clients(mx_handle_t service) {
    /* A connection flood must not starve rendering or established clients. */
    for(int accepted=0; accepted<32; accepted++) {
        mx_handle_t channel = MX_HANDLE_INVALID, subject;
        mx_status_t st = mx_svc_accept_client(service, 0, &channel, &subject);
        if(st == MX_ERR_PEER_CLOSED)
            return -1;
        if(st != MX_OK)
            return 0;           // no more (or not now: it is asked again)
        // A desktop is for the programs of one subject (and the system's)
        if(!same_subject(subject) || !client_add(channel, 0))
            mx_handle_close(channel);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Frames                                                                    */
/* ------------------------------------------------------------------------- */

// When this window's GUI_FRAME is due: with a composition, or slowly while it
// is not shown (its program shouldn't draw at full speed for nobody)
static unsigned long frame_due(const window_t *w, unsigned long last) {
    if(window_shown(w) && damage_pending()) return last + screen.clock.interval;
    return scheduler_deadline(last, w->framed, screen.clock.interval, window_shown(w));
}

// ms until draw_frame has something to do, at most limit
static int frame_timeout(unsigned long now, int limit) {
    if(!enabled)
        return limit;
    limit=animation_timeout(now,limit);
    unsigned long due = now + limit;
    if(damage_pending() && screen.clock.composed + screen.clock.interval < due)
        due = screen.clock.composed + screen.clock.interval;
    for(int i = 0; i < desk.capacity; i++)
        if(desk.win[i].used && desk.win[i].frame_wanted && frame_due(&desk.win[i], screen.clock.composed) < due)
            due = frame_due(&desk.win[i], screen.clock.composed);
    return due > now ? (int) (due - now) : 0;
}

static void draw_frame(unsigned long now) {
    if(!enabled)
        return;
    unsigned long last = screen.clock.composed;
    unsigned long interval = screen.clock.interval;
    animation_tick(now,interval);
    int rendered = 0;
    if(damage_pending() && now >= last + interval) {
        unsigned long start = ticks();
        rendered = render_compose()==0;
        frame_clock_record(&screen.clock, start, ticks(), options.optimized);
    }
    for(int i = 0; i < desk.capacity; i++) {
        window_t *w = &desk.win[i];
        if(!w->used || !w->frame_wanted ||
           (window_shown(w) ? (!rendered && (damage_pending() || now < last + interval || now < w->framed + interval)) :
            now < w->framed + HIDDEN_FRAME_MS))
            continue;
        gui_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = GUI_FRAME;
        m.ch = w->serial;
        window_send(w, &m);
        w->frame_wanted = 0;
        w->framed = ticks();
    }
}

/* ------------------------------------------------------------------------- */
/* Start and the event loop                                                  */
/* ------------------------------------------------------------------------- */

// What seatd says: shown again (new input channels) or left: 0, -1 seatd is gone
static int seat_events(void) {
    seat_event_t e;
    int r;
    while((r = seat_dispatch(&seat, &e)) == 1) {
        if(e.type == SEAT_EV_ENABLE) {
            enabled = 1;
            damage_all();
        } else {
            enabled = 0;
            input_release_all();
            seat_ack_disable(&seat);
        }
    }
    return r;
}

static int wait_for_screen(void) {
    while(!enabled) {
        if(seat_events() < 0 || (!enabled && seat_poll(&seat, -1) < 0))
            return -1;
    }
    return 0;
}

static void watch(mx_waitset_t *ws, mx_handle_t h, mx_signals_t signals, int cookie) {
    if(h != MX_HANDLE_INVALID)
        mx_waitset_add(ws, h, signals, (uint64_t) cookie);
}

// One round: waits, reads, draws. 0, -1: init or seatd are gone
static int loop_once(mx_handle_t service, int limit) {
    static int errors;
    if(seat_events() < 0)
        return -1;
    // Level-triggered: what is ready now (an input channel seatd took away
    // is PEER_CLOSED: closed, the next ENABLE brings new ones)
    mx_waitset_t ws;
    mx_waitset_init(&ws);
    watch(&ws, service, READABLE, W_SERVICE);
    watch(&ws, seat_handle(&seat), READABLE, W_SEAT);
    if(enabled) {
        watch(&ws, seat.kbd, READABLE, W_KBD);
        watch(&ws, seat.mouse, READABLE, W_MOUSE);
    }
    watch(&ws, launch_shell_process(), MX_SIGNAL_TERMINATED, W_SHELL);
    watch(&ws, title_event(), MX_SIGNAL_SIGNALED, W_TITLE);
    for(int i = 0; i < client_capacity(); i++)
        if(client_at(i)->active)
            watch(&ws, client_at(i)->h, READABLE | (client_at(i)->out_count ? MX_SIGNAL_WRITABLE : 0), i);

    unsigned long now = ticks();
    int restart = launch_poll(now);
    if(restart >= 0 && restart < limit)
        limit = restart;
    int carried = drag_poll(now);
    if(carried >= 0 && carried < limit)
        limit = carried;
    int timeout = seat.pending ? 0 : frame_timeout(now, limit);
    mx_wait_result_t res[W_COUNT];
    uint32_t count = 0;
    mx_status_t st = mx_waitset_wait(&ws, MX_MSEC(timeout), res, W_COUNT, &count);
    if(st == MX_OK || st == MX_ERR_TIMED_OUT)
        errors = 0;
    else if(st != MX_ERR_INTERRUPTED) {
        // Out of memory for a moment, a handle that just went: the next round
        // builds the set again
        if(++errors >= ERRORS_MAX) {
            printf("compositor: can't wait for events: %s\n", strerror(-st));
            return -1;
        }
        msleep(ERROR_PAUSE_MS);
    }
    for(uint32_t k = 0; k < count; k++) {
        int who = (int) res[k].cookie;
        if(who == W_SERVICE) {
            if(accept_clients(service) < 0) {
                printf("compositor: the service registry is gone\n");
                return -1;
            }
        } else if(who == W_KBD)
            input_read_seat(&seat, 1);
        else if(who == W_MOUSE)
            input_read_seat(&seat, 0);
        else if(who == W_TITLE)
            title_loaded();
        else if(who < client_capacity()) {
            if(res[k].pending & MX_SIGNAL_WRITABLE)
                client_flush(client_at(who));
            if(res[k].pending & READABLE)
                client_requests(client_at(who));
        }   // the seat and the shell: at the top of the next round
    }
    clients_drop_dead();
    draw_frame(ticks());
    window_notify_metrics();
    return 0;
}

int main(int argc, char **argv) {
    const char *shell = "shell", *programs[MAX_START];
    int seconds = 0, nprog = 0;
    for(int i = 1; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : "";
        if(strcmp(argv[i], "-r") == 0 &&
           (strcmp(value, "baseline") == 0 || strcmp(value, "optimized") == 0))
            options.optimized = strcmp(argv[++i], "optimized") == 0;
        else if(strcmp(argv[i], "-g") == 0 && (strcmp(value, "on") == 0 || strcmp(value, "off") == 0))
            options.scene = strcmp(argv[++i], "on") == 0;
        else if(strcmp(argv[i], "-t") == 0 && *value)
            seconds = atoi(argv[++i]);
        else if(strcmp(argv[i], "-s") == 0 && *value)
            shell = argv[++i];
        else if(argv[i][0] == '-') {
            printf("usage: compositor [-r baseline|optimized] [-g on|off] [-t sec] [-s shell|caller|none] "
                   "[program ...]\n");
            return 2;
        } else if(nprog < MAX_START)
            programs[nprog++] = argv[i];
    }
    signal(SIGPIPE, SIG_IGN);
    // The screen and the input devices: from seatd, shown at once
    if(seat_open(&seat, 0, 1) < 0) {
        printf("compositor: no seat: %s\n", strerror(errno));
        return 1;
    }
    if(wait_for_screen() < 0) {
        printf("compositor: seatd went away\n");
        return 1;
    }
    printf("compositor: renderer=%s scene=%s\n", options.optimized ? "optimized" : "baseline",
           options.scene ? "on" : "off");
    if(render_init(seat.fb) < 0) {
        seat_close(&seat);
        return 1;
    }
    if(seat.kbd == MX_HANDLE_INVALID && seat.mouse == MX_HANDLE_INVALID) {
        printf("compositor: no input devices\n");
        return 1;
    }
    desk.work = (gui_rect_t){0, 0, SCREEN_W, SCREEN_H};
    input_init();
    mx_handle_t root = mx_startup_handle(0), service;
    if(root == MX_HANDLE_INVALID || mx_svc_register(root, GUI_SERVICE_NAME, &service) != MX_OK) {
        printf("compositor: cannot register GUI service\n");
        return 1;
    }
    title_load();
    int caller = strcmp(shell, "caller") == 0;
    if(caller) {
        mx_handle_t channel = mx_startup_handle(1);
        if(channel == MX_HANDLE_INVALID || !client_add(channel, 1)) {
            printf("compositor: -s caller: no channel from the program that started it\n");
            return 1;
        }
    } else if(strcmp(shell, "none") != 0)
        launch_shell(shell);
    for(int i = 0; i < nprog; i++)
        launch_program(programs[i]);

    unsigned long end = seconds > 0 ? ticks() + seconds * 1000UL : 0;
    while(!input.quit && (!caller || clients[0].active)) {
        unsigned long now = ticks();
        // A test (-t) without a shell is over with its programs
        if(end && (now >= end || (strcmp(shell, "none") == 0 && launch_programs_ended())))
            break;
        if(loop_once(service, end && end - now < IDLE_MS ? (int) (end - now) : IDLE_MS) < 0)
            break;
    }

    for(int i = 0; i < client_capacity(); i++)
        client_drop(client_at(i));
    window_storage_close();
    client_storage_close();
    launch_wait_programs(500);      // a moment to see the end
    render_close();
    seat_close(&seat);              // seatd shows the consoles again
    return 0;
}
