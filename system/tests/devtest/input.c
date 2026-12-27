/*
 * Input devices: channels from mx_input_connect, injection, GET_INFO, lost events, waiting.
 * seatd: the service "seat" of init's registry; sessions, VT switches, the fb master, the
 * device handles and their revocation
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <system_calls.h>
#include <fb.h>
#include <input.h>
#include <fcntl.h>
#include <seat.h>
#include <sys/ioctl.h>
#include <myos.h>
#include <libsys.h>
#include "../common/inject.h"
#include "devtest.h"

// The next message of an input channel within ms: 1, 0 none, -1 gone
static int in_wait(mx_handle_t h, input_msg_t *m, int ms) {
    unsigned long end = ticks() + ms;
    while(1) {
        int r = input_read(h, m);
        if(r != 0)
            return r;
        long left = (long) (end - ticks());
        if(left <= 0)
            return 0;
        mx_object_wait_one(h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, MX_MSEC(left), NULL);
    }
}

// The next EVENTS message (INFO skipped) within ms: 1, else 0
static int in_events(mx_handle_t h, input_msg_t *m, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end)
        if(in_wait(h, m, (int) (end - ticks())) == 1 && m->type == INPUT_MSG_EVENTS)
            return 1;
    return 0;
}

static int has_syn_dropped(input_msg_t *m) {
    for(uint32_t i = 0; m->type == INPUT_MSG_EVENTS && i < m->count; i++)
        if(m->ev[i].type == EV_SYN && m->ev[i].code == SYN_DROPPED)
            return 1;
    return 0;
}

void test_input(void) {
    static input_msg_t m;
    mx_handle_t kb = MX_HANDLE_INVALID, ms = MX_HANDLE_INVALID, w = MX_HANDLE_INVALID, x;
    check("input: the keyboard, its INFO first", mx_input_connect(MX_INPUT_KEYBOARD, 0, &kb) == MX_OK &&
          in_wait(kb, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_KEYBOARD &&
          m.info.name[0]);
    check("input: the mouse, INFO with the pointer", mx_input_connect(MX_INPUT_MOUSE, 0, &ms) == MX_OK &&
          in_wait(ms, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_MOUSE &&
          m.info.x >= 0 && m.info.y >= 0 && m.info.readers >= 1);
    printf("mouse: %s, wheel %u\n", m.info.name, m.info.has_wheel);
    check("input: no such device, bad options, bad pointer", mx_input_connect(INPUT_DEVS, 0, &x) == MX_ERR_NOT_FOUND &&
          mx_input_connect(MX_INPUT_MOUSE, 1, &x) == MX_ERR_INVALID_ARGS &&
          syscall(SYS_INPUT_CONNECT, MX_INPUT_MOUSE, 0, 0x10, 0, 0) == -1 && errno == EFAULT);
    check("input: nothing queued", input_read(ms, &m) == 0);

    // Injected: one group, to every connection, stamped now
    mx_input_connect(MX_INPUT_MOUSE, 0, &w);
    in_wait(w, &m, 500);
    input_event_t g[3] = { EV(EV_REL, REL_X, 5), EV(EV_REL, REL_Y, -3), EV(EV_SYN, SYN_REPORT, 0) };
    int ok = input_inject(w, g, 3) == 0;
    check("input: inject events, another connection gets them", ok && in_wait(ms, &m, 1000) == 1 &&
          m.type == INPUT_MSG_EVENTS && m.count == 3 && m.ev[0].type == EV_REL && m.ev[0].code == REL_X &&
          m.ev[0].value == 5 && m.ev[1].code == REL_Y && m.ev[1].value == -3 && m.ev[2].type == EV_SYN &&
          m.ev[0].time_ns > 0 && m.ev[2].time_ns >= m.ev[0].time_ns);
    check("input: ... and so does the one that injected", in_wait(w, &m, 1000) == 1 && m.count == 3);
    uint32_t bad[2] = { INPUT_MSG_EVENTS, 2 };
    check("input: a bad message: EINVAL", mx_channel_write(w, bad, sizeof(bad), NULL, 0) == MX_ERR_INVALID_ARGS &&
          mx_channel_write(w, bad, 3, NULL, 0) == MX_ERR_INVALID_ARGS && input_inject(w, g, 65) == -1);
    mx_handle_t evh = MX_HANDLE_INVALID;
    mx_event_create(0, &evh);
    input_msg_t *im = &m;
    im->type = INPUT_MSG_EVENTS;
    im->count = 1;
    im->ev[0] = g[2];
    check("input: a handle in the message: refused, kept", mx_channel_write(w, im, INPUT_MSG_SIZE(1), &evh, 1) ==
          MX_ERR_INVALID_ARGS && mx_handle_close(evh) == MX_OK);
    check("input: GET_INFO is answered", input_get_info(ms) == 0 && in_wait(ms, &m, 500) == 1 &&
          m.type == INPUT_MSG_INFO && m.info.type == INPUT_TYPE_MOUSE);
    mx_handle_t ro = MX_HANDLE_INVALID;
    check("input: without WRITE it can't inject", mx_handle_replace(ms, MX_RIGHT_READ | MX_RIGHT_WAIT, &ro) == MX_OK &&
          input_inject(ro, g, 3) == -1 && errno == EACCES);
    ms = ro;

    // Lost events: a reader that doesn't read gets SYN_DROPPED in front of what fits again
    input_event_t big[INPUT_MSG_MAX_EVENTS];
    for(int i = 0; i < INPUT_MSG_MAX_EVENTS; i++) {
        input_event_t e = EV(EV_REL, REL_X, 1);
        big[i] = e;
    }
    for(int i = 0; i < 300; i++)
        input_inject(w, big, INPUT_MSG_MAX_EVENTS);
    msleep(200);
    int msgs = 0, dropped = 0;
    while(input_read(ms, &m) == 1) {
        msgs++;
        dropped |= has_syn_dropped(&m);
    }
    while(input_read(w, &m) == 1)
        ;
    input_inject(w, g, 3);
    for(int i = 0; i < 2 && !dropped && in_wait(ms, &m, 1000) == 1; i++)
        dropped |= has_syn_dropped(&m);
    check("input: a slow reader: at most 256 messages queued, then SYN_DROPPED", msgs <= 256 && msgs > 0 && dropped);
    while(in_wait(ms, &m, 100) == 1)
        ;

    // A wait wakes on an event (from a child, with a connection of its own)
    int pid = fork();
    if(pid == 0) {
        msleep(100);
        mx_handle_t k;
        if(mx_input_connect(MX_INPUT_KEYBOARD, 0, &k) != MX_OK)
            exit(1);
        input_event_t a[2] = { { 0, EV_KEY, KC_A, 1, 'a', 0 }, EV(EV_SYN, SYN_REPORT, 0) };
        exit(input_inject(k, a, 2) == 0 ? 0 : 1);
    }
    unsigned long t0 = ticks();
    mx_status_t st = mx_object_wait_one(kb, MX_SIGNAL_READABLE, MX_SEC(3), NULL);
    unsigned long dt = ticks() - t0;
    check("input: a wait wakes on an event", st == MX_OK && input_read(kb, &m) == 1 && m.type == INPUT_MSG_EVENTS &&
          m.ev[0].type == EV_KEY && m.ev[0].code == KC_A && m.ev[0].value == 1 && m.ev[0].ch == 'a' &&
          dt >= 50 && dt < 1000);
    fork_wait(pid);

    // Closed connections are dropped: the device counts its readers
    mx_handle_close(w);
    msleep(50);
    check("input: a closed connection is gone", mx_input_connect(MX_INPUT_MOUSE, 0, &x) == MX_OK &&
          in_wait(x, &m, 500) == 1 && m.type == INPUT_MSG_INFO && m.info.readers == 2);
    mx_handle_close(x);
    mx_handle_close(kb);
    mx_handle_close(ms);
    msleep(50);

    // Nothing lost
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    for(int i = 0; i < 50; i++) {
        if(mx_input_connect(i & 1 ? MX_INPUT_MOUSE : MX_INPUT_KEYBOARD, 0, &x) == MX_OK) {
            input_inject(x, &g[2], 1);
            mx_handle_close(x);
        }
    }
    msleep(100);
    mem_settled(&s0, &s1);
    check("input: connect/close 50 times, no memory lost", nothing_lost(&s0, &s1));
}

/*
 * seatd: the service "seat" of init's registry; sessions, VT switches, the fb
 * master, the device handles and their revocation
 */
static int seat_wait(seat_t *st, seat_event_t *e, int type, int ms) {
    unsigned long end = ticks() + ms;
    while(ticks() < end) {
        int r = seat_dispatch(st, e);
        if(r < 0)
            return 0;
        if(r == 1 && e->type == type)
            return 1;
        if(r == 1 && e->type == SEAT_EV_DISABLE)
            seat_ack_disable(st);
        if(r == 0)
            seat_poll(st, 50);
    }
    return 0;
}

// The rights of a handle (0 if it is not valid)
static mx_rights_t rights_of(mx_handle_t h) {
    mx_object_info_t in;
    return mx_object_get_info(h, &in) == MX_OK ? in.rights : 0;
}

void test_seat(void) {
    if(path_type("/dev/fb") != STAT_FILE || path_type("/system/services/seatd") != STAT_FILE) {
        printf("seatd: no /dev/fb, skipped\n");
        return;
    }
    // Without seatd (a forked child has no registry): the devices directly, the first VT at once
    int pid = fork();
    if(pid == 0) {
        seat_t a;
        seat_event_t e;
        int ok = seat_open(&a, 1, 2) == 0 && seat_handle(&a) == MX_HANDLE_INVALID && a.fb >= 0 &&
                 a.kbd != MX_HANDLE_INVALID && a.mouse != MX_HANDLE_INVALID && seat_dispatch(&a, &e) == 1 && e.type == SEAT_EV_ENABLE &&
                 e.vt == 1 && seat_switch(&a, 2) == 0 && seat_dispatch(&a, &e) == 1 && e.vt == 2 &&
                 seat_switch(&a, 5) == -1;
        seat_close(&a);
        exit(ok ? 0 : 1);
    }
    check("seat: no seatd: the devices directly", fork_wait(pid) == 0);

    mx_handle_t root, probe, reg, proc = MX_HANDLE_INVALID;
    if(mx_svc_root(&root) != MX_OK) {
        printf("seatd: no registry (not started by init), skipped\n");
        return;
    }
    if(mx_svc_connect(root, SEAT_SERVICE, &probe) == MX_OK) {
        mx_handle_close(probe);
        printf("seatd: one runs already, skipped\n");
        return;
    }
    char *sargv[] = {"/system/services/seatd", NULL};
    mx_spawn_t sp = {"/system/services/seatd", sargv, NULL, &reg, 1, 0, NULL};
    int up = mx_svc_clone(root, &reg) == MX_OK && mx_spawn(&sp, &proc) == MX_OK;
    mx_status_t cst = MX_ERR_NOT_FOUND;
    for(int i = 0; i < 100 && up && cst == MX_ERR_NOT_FOUND; i++) {
        cst = mx_svc_connect(root, SEAT_SERVICE, &probe);
        if(cst == MX_ERR_NOT_FOUND)
            msleep(20);
    }
    if(cst == MX_OK)
        mx_handle_close(probe);
    check("seatd: registers \"seat\" with init", up && cst == MX_OK);

    seat_t a, b, c;
    seat_event_t e;
    int ok = seat_open(&a, 1, 2) == 0 && seat_handle(&a) != MX_HANDLE_INVALID && a.first == 1 && a.count == 2;
    check("seatd: a session, shown at once (fb master, input)", ok && seat_wait(&a, &e, SEAT_EV_ENABLE, 2000) &&
          e.vt == 1 && a.fb >= 0 && a.kbd != MX_HANDLE_INVALID && a.mouse != MX_HANDLE_INVALID &&
          ioctl(a.fb, FBIO_IS_MASTER, NULL) == 1);
    mx_rights_t kr = rights_of(a.kbd);
    check("seatd: the input comes as a channel with READ, without WRITE",
          (kr & MX_RIGHT_READ) && (kr & MX_RIGHT_WAIT) && !(kr & MX_RIGHT_WRITE));
    static input_msg_t m;
    check("seatd: the session gets the mouse's INFO", in_wait(a.mouse, &m, 1000) == 1 && m.type == INPUT_MSG_INFO &&
          m.info.type == INPUT_TYPE_MOUSE);
    // Events of the kernel's devices go through seatd to the session shown
    mx_handle_t ik = MX_HANDLE_INVALID, im = MX_HANDLE_INVALID;
    mx_input_connect(MX_INPUT_KEYBOARD, 0, &ik);
    mx_input_connect(MX_INPUT_MOUSE, 0, &im);
    INJECT(im, EV(EV_REL, REL_X, 7), EV(EV_SYN, SYN_REPORT, 0));
    check("seatd: forwards the events to it", in_events(a.mouse, &m, 1000) && m.ev[0].code == REL_X &&
          m.ev[0].value == 7);
    check("seatd: a VT that is taken: refused", seat_open(&c, 2, 1) == -1);
    check("seatd: only the consoles and the desktop get the screen", seat_open(&c, 8, 1) == -1 &&
          seat_open(&c, 1, 7) == -1);
    // Kept aside: seat_dispatch closes them on DISABLE
    mx_handle_t amouse = a.mouse;
    a.mouse = MX_HANDLE_INVALID;
    check("seatd: a second session gets VT 7 and the screen", seat_open(&b, 0, 1) == 0 && b.first == 7 &&
          seat_wait(&a, &e, SEAT_EV_DISABLE, 2000) && seat_wait(&b, &e, SEAT_EV_ENABLE, 2000) && e.vt == 7 &&
          ioctl(b.fb, FBIO_IS_MASTER, NULL) == 1);
    seat_ack_disable(&a);
    INJECT(im, EV(EV_REL, REL_Y, 9), EV(EV_SYN, SYN_REPORT, 0));
    check("seatd: the events go to the new one", in_events(b.mouse, &m, 1000) && m.ev[0].code == REL_Y &&
          m.ev[0].value == 9);
    int gone = 0, got9 = 0, r;
    while((r = in_wait(amouse, &m, 1000)) == 1)
        for(uint32_t i = 0; m.type == INPUT_MSG_EVENTS && i < m.count; i++)
            got9 |= m.ev[i].code == REL_Y;
    gone = r < 0;
    check("seatd: the first one's channel is closed (PEER_CLOSED), nothing more came", gone && !got9);
    mx_handle_close(amouse);
    // Ctrl+Alt+F2: seatd switches, and keeps the F2 from the session
    mx_handle_t bkbd = b.kbd;
    b.kbd = MX_HANDLE_INVALID;
    INJECT(ik, EV(EV_KEY, KC_LEFTCTRL, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ik, EV(EV_KEY, KC_LEFTALT, 1), EV(EV_SYN, SYN_REPORT, 0));
    INJECT(ik, EV(EV_KEY, KC_F2, 1), EV(EV_SYN, SYN_REPORT, 0));
    int sw = seat_wait(&b, &e, SEAT_EV_DISABLE, 3000);
    seat_ack_disable(&b);
    check("seatd: Ctrl+Alt+F2 switches back to VT 2", sw && seat_wait(&a, &e, SEAT_EV_ENABLE, 3000) && e.vt == 2 &&
          a.kbd != MX_HANDLE_INVALID && ioctl(a.fb, FBIO_IS_MASTER, NULL) == 1);
    INJECT(ik, EV(EV_KEY, KC_F2, 0), EV(EV_KEY, KC_LEFTALT, 0), EV(EV_KEY, KC_LEFTCTRL, 0), EV(EV_SYN, SYN_REPORT, 0));
    int ctrl = 0, f2 = 0;
    while(in_wait(bkbd, &m, 1000) == 1)
        for(uint32_t i = 0; m.type == INPUT_MSG_EVENTS && i < m.count; i++) {
            ctrl |= m.ev[i].code == KC_LEFTCTRL;
            f2 |= m.ev[i].code == KC_F2;
        }
    check("seatd: ... the session had Ctrl, not the F2", ctrl && !f2);
    mx_handle_close(bkbd);
    check("seatd: ... the keys after it go to the new one", in_events(a.kbd, &m, 1000) && m.ev[0].code == KC_F2 &&
          m.ev[0].value == 0);
    mx_handle_close(ik);
    mx_handle_close(im);
    check("seatd: VT 1 of the same session keeps its devices", seat_switch(&a, 1) == 0 &&
          seat_wait(&a, &e, SEAT_EV_ENABLE, 2000) && e.vt == 1 && a.kbd != MX_HANDLE_INVALID);
    seat_close(&b);
    seat_close(&a);
    int32_t status = 0;
    check("seatd: ends when killed", proc != MX_HANDLE_INVALID && mx_process_kill(proc) == MX_OK &&
          mx_process_wait(proc, MX_MSEC(3000), &status) == MX_OK);
    mx_handle_close(proc);
    int fd = -1;
    for(int i = 0; i < 50 && fd < 0; i++) {
        fd = open("/dev/fb", O_RDWR);
        if(fd < 0)
            msleep(20);
    }
    check("seatd gone: the screen is free again", fd >= 0);
    close(fd);
    // Its name went with it
    check("seatd gone: \"seat\" is not registered", mx_svc_connect(root, SEAT_SERVICE, &probe) == MX_ERR_NOT_FOUND);
}
