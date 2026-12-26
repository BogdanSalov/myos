#ifndef SEAT_H
#define SEAT_H

#include <types.h>
#include <libsys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The seat: the screen and the input devices, given to one session at a time
 * by seatd (system/services/seatd). Client side: lib/libseat/seat.c, over libsys handles.
 *
 * A session owns one or more virtual terminals: consoled has 1..6, the
 * compositor 7, and seatd gives no others (a program that wants the whole
 * screen asks the compositor: GUI_FULLSCREEN). Ctrl+Alt+F1..F12 switches (seatd
 * sees every key on its way to the session, and keeps those); a session may
 * also ask with seat_switch (consoled: Alt+F1..F6).
 *
 *   seat_t seat;
 *   seat_open(&seat, 7, 1);                   // VT 7
 *   while(...) {
 *       wait for seat_handle(&seat) (MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED),
 *       seat.kbd / seat.mouse (MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED) and the
 *       rest (mx_waitset); input: while(input_read(seat.kbd, &msg) == 1) ...
 *       seat_event_t e;
 *       while(seat_dispatch(&seat, &e) == 1) {
 *           if(e.type == SEAT_EV_ENABLE)  ...seat.fb, seat.kbd, seat.mouse: draw
 *           if(e.type == SEAT_EV_DISABLE) { stop drawing; seat_ack_disable(&seat); }
 *       }
 *   }
 *
 * seatd is the service "seat" of init's registry (libsys/svc.h): seat_open
 * connects with the registry channel the program was started with (startup
 * handle 0: programs init spawns, the shells of consoled and what they
 * start). A program without one (forked, or started where no seatd runs)
 * connects to the input devices itself (mx_input_connect) and opens /dev/fb,
 * and the first VT is enabled at once; seat_switch between its own VTs
 * still works.
 *
 * Input comes as channels (kernel/include/shared/input.h): seat.kbd and seat.mouse.
 * Wait for MX_SIGNAL_READABLE (and PEER_CLOSED), read with input_read. On
 * ENABLE the session gets new ones; seatd forwards the devices' events to
 * them while it is shown and closes its ends when another session comes
 * (the old channels give what was queued, then PEER_CLOSED). The first
 * messages after ENABLE include an INPUT_MSG_INFO of each device (the
 * pointer's position). The session's /dev/fb open is made the master. On
 * DISABLE it must stop drawing at once (its mapping stays, but another
 * session draws now) and answer.
 *
 * Protocol: fixed size seat_msg_t messages on the channel from the registry.
 *   client -> seatd   SEAT_OPEN vt count     registers VTs vt..vt+count-1: 1 and
 *                                            up to 6, or 7 (vt 0: 7)
 *                     SEAT_SWITCH vt         show that VT
 *                     SEAT_DISABLED vt       answer to SEAT_DISABLE
 *   seatd -> client   SEAT_OPENED vt count   the VTs it got (count 0: refused)
 *                     SEAT_ENABLE vt devs    VT vt is shown; devs: SEAT_DEV_* bits
 *                                            of the handles attached, in that
 *                                            order (0: keep the ones it has)
 *                     SEAT_DISABLE vt        another session comes: stop drawing
 * The framebuffer is an fd handle (mx_handle_from_fd) with READ | WRITE,
 * DUPLICATE (for mx_handle_to_fd), TRANSFER and WAIT; seatd keeps its own
 * descriptor of the same open to move the fb master. The input devices are
 * channel ends with READ, WAIT and TRANSFER: no WRITE, so a session can't
 * inject events or talk to the devices. seatd never hands out its own
 * connections to the devices.
 */

#define SEAT_SERVICE    "seat"  // seatd's name in init's registry
#define SEAT_MAX_VT     12
#define SEAT_CONSOLE_VTS 6      // VT 1..6: consoled
#define SEAT_DESKTOP_VT 7       // the compositor; no other VT is given

#define SEAT_OPEN       1
#define SEAT_SWITCH     2
#define SEAT_DISABLED   3
#define SEAT_OPENED     10
#define SEAT_ENABLE     11
#define SEAT_DISABLE    12

#define SEAT_DEV_FB     1
#define SEAT_DEV_KBD    2
#define SEAT_DEV_MOUSE  4

typedef struct seat_msg {
    uint32_t type;
    int32_t vt;
    int32_t value;          // count, devs
    uint32_t reserved;
} seat_msg_t;

typedef struct seat {
    mx_handle_t ch;         // the channel to seatd; MX_HANDLE_INVALID: no seatd (devices opened directly)
    int first, count;       // the VTs of this session
    int vt;                 // the one shown, 0: none (disabled)
    int fb;                 // /dev/fb (-1: none yet)
    mx_handle_t kbd;        // input channels (kernel/include/shared/input.h), MX_HANDLE_INVALID:
    mx_handle_t mouse;      // none (not shown, or the device went away)
    int pending;            // a local event waits (no seatd)
} seat_t;

#define SEAT_EV_ENABLE  1   // vt is shown: draw it (devices may be new)
#define SEAT_EV_DISABLE 2   // stop drawing, then seat_ack_disable

typedef struct seat_event {
    int type;
    int vt;
} seat_event_t;

int seat_open(seat_t *s, int vt, int count);    // 0, -1 (errno)
mx_handle_t seat_handle(seat_t *s);             // to wait on, MX_HANDLE_INVALID without seatd
// Waits up to ms (< 0: forever) for something to dispatch: 1 yes, 0 not yet,
// -1 seatd went away. Without seatd: 1 if a local event waits, else 0 at once
int seat_poll(seat_t *s, int ms);
int seat_dispatch(seat_t *s, seat_event_t *e);  // 1 an event, 0 none now, -1 seatd went away
void seat_ack_disable(seat_t *s);
int seat_switch(seat_t *s, int vt);             // 0, -1
void seat_close(seat_t *s);
// An input channel ended (input_read gave -1): closes it, *h = MX_HANDLE_INVALID
void seat_input_gone(mx_handle_t *h);

#ifdef __cplusplus
}
#endif

#endif
