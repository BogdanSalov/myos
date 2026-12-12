#ifndef SEAT_H
#define SEAT_H

#include "../types.h"

/*
 * The seat: the screen and the input devices, given to one session at a time
 * by seatd (apps/seatd). Client side: lib/seat.c.
 *
 * A session owns one or more virtual terminals: consoled has 1..6, the
 * compositor 7, and seatd gives no others (a program that wants the whole
 * screen asks the compositor: GUI_FULLSCREEN). Ctrl+Alt+F1..F12 switches (seatd watches the keyboard); a
 * session may also ask with seat_switch (consoled: Alt+F1..F6).
 *
 *   seat_t seat;
 *   seat_open(&seat, 7, 1);                   // VT 7
 *   while(...) {
 *       poll seat_fd(&seat) with the rest
 *       seat_event_t e;
 *       while(seat_dispatch(&seat, &e) == 1) {
 *           if(e.type == SEAT_EV_ENABLE)  ...seat.fb, seat.kbd, seat.mouse: draw
 *           if(e.type == SEAT_EV_DISABLE) { stop drawing; seat_ack_disable(&seat); }
 *       }
 *   }
 *
 * On ENABLE the session gets new input descriptors (the old ones were revoked:
 * read fails with ENODEV) and its /dev/fb open is made the master. On DISABLE it
 * must stop drawing at once (its mapping stays, but another session draws now)
 * and answer. Without seatd (not running) seat_open opens the devices itself and
 * the first VT is enabled at once; seat_switch between its own VTs still works.
 *
 * Protocol (fixed size messages on the stream socket SEAT_SOCKET):
 *   client -> seatd   SEAT_OPEN vt count     registers VTs vt..vt+count-1: 1 and
 *                                            up to 6, or 7 (vt 0: 7)
 *                     SEAT_SWITCH vt         show that VT
 *                     SEAT_DISABLED vt       answer to SEAT_DISABLE
 *   seatd -> client   SEAT_OPENED vt count   the VTs it got (count 0: refused)
 *                     SEAT_ENABLE vt devs    VT vt is shown; devs: SEAT_DEV_* bits
 *                                            of the descriptors attached, in that
 *                                            order (0: keep the ones it has)
 *                     SEAT_DISABLE vt        another session comes: stop drawing
 */

#define SEAT_SOCKET     "/tmp/.seatd"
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
    int sock;               // -1: no seatd (the devices were opened directly)
    int first, count;       // the VTs of this session
    int vt;                 // the one shown, 0: none (disabled)
    int fb, kbd, mouse;     // the devices (-1: none yet / revoked)
    int pending;            // a local event waits (no seatd)
} seat_t;

#define SEAT_EV_ENABLE  1   // vt is shown: draw it (devices may be new)
#define SEAT_EV_DISABLE 2   // stop drawing, then seat_ack_disable

typedef struct seat_event {
    int type;
    int vt;
} seat_event_t;

int seat_open(seat_t *s, int vt, int count);    // 0, -1 (errno)
int seat_fd(seat_t *s);                         // to poll, -1 without seatd
int seat_dispatch(seat_t *s, seat_event_t *e);  // 1 an event, 0 none now, -1 seatd went away
void seat_ack_disable(seat_t *s);
int seat_switch(seat_t *s, int vt);             // 0, -1
void seat_close(seat_t *s);

#endif
