/*
 * compositor: the window server (protocol: lib/libgui/include/gui.h)
 *
 *   compositor [-r baseline|optimized] [-g on|off] [-P sample-rate] [-t <sec>] [-s <shell>|none] [program ...]
 *
 * Gets /dev/fb and the input devices from seatd as VT 7 (lib/libseat/include/seat.h:
 * the service "seat" of init's registry, reached with the registry channel
 * the compositor was started with, e.g. from a console's shell; without one
 * it opens the devices itself) and starts the programs
 * given. Each client receives a private kernel channel and shared Surface;
 * the compositor maps the VMO-backed pages and composes the windows.
 * together on the screen with a title bar, a frame and a mouse pointer.
 * Everything is waited for in one libsys wait set: the seat and client channels.
 *
 *  - left click: raises a window and gives it the keyboard; the title bar
 *    moves it (two clicks: maximize / restore), the bottom right corner
 *    resizes it (the client gets GUI_RESIZE and answers with a new buffer),
 *    the boxes on the right of the title minimize, maximize (the work area:
 *    the screen minus the panels' zones) and ask the client to close (GUI_CLOSE)
 *  - the desktop shell: -s <program> (default "shell", "none": no shell) is
 *    started with a privileged channel: it may draw the desktop and make panels
 *    (anchored to screen edges, no frame, above the windows, an exclusive
 *    zone), watch the window list and activate / minimize / close any window.
 *    Popups (menus) of any client sit above everything, have the keyboard
 *    while open and go away on a press elsewhere (GUI_POPUP_DONE)
 *  - dialogs (GUI_ROLE_DIALOG, e.g. file dialogs) belong to a window of the
 *    same client: they open over its middle, stay above it (raising either
 *    raises both) and are modal: the window gets no input while it has one,
 *    a click on it or its activation brings the dialog up instead
 *  - keys go to the focused window, mouse events to the window under the
 *    pointer (or the one a button was pressed in, until it is released)
 *  - full screen (GUI_FULLSCREEN, F11 in the programs that offer it): the
 *    window goes to 0,0 without a frame and gets the size of the screen; while
 *    it is the top window only its buffer is copied to the screen (and the
 *    pointer), nothing else is composed
 *  - Alt+Tab: next window (minimized ones too), Alt+F4: close the focused one,
 *    Ctrl+Alt+F1..F12: another VT (the consoles: F1..F6; the compositor stops
 *    drawing until it is shown again), Ctrl+Alt+Backspace: quit (also after
 *    -t seconds)
 *  - the characters of the keys (gui_event_t.ch) come from lib/libinput/keymap.c: the
 *    layouts of /config/keyboard.cfg, switched by Alt+Shift (or as configured) or by
 *    the shell (GUI_KEYBOARD); watchers get GUI_LAYOUT
 *
 * The clients see their channel close when the compositor ends; the consoles
 * come back.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gui_pixels.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <fb.h>
#include <input.h>
#include <gui.h>
#include <handle.h>
#include <gui_draw.h>
#include <gui_text.h>
#include <keymap.h>
#include <seat.h>
#include <libsys.h>
#include <time.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <myos.h>
#include "compositor_internal.h"

#define MAX_CLIENTS 16
#define MAX_WINDOWS 32
#define MAX_START   8
#define TITLE_H     24
#define BORDER      2
#define CLOSE_W     18          // a box on the right of the title (close, maximize, minimize)
#define GRIP        14          // the resize corner
#define DOUBLE_MS   400         // two clicks on a title this close: maximize / restore

fb_info_t fb;
uint8_t *screen, *back;
int fast32;
static client_t clients[MAX_CLIENTS];
window_t wins[MAX_WINDOWS];
int order[MAX_WINDOWS], nwin = 0;   // stacking, bottom first (each role is a layer)
int focus = -1;                      // window index with the keyboard
static uint32_t next_id = 1;
int cx, cy;                          // the pointer
static int dirty = 1;
int renderer_optimized = 1; /* 0: full-redraw baseline, 1: partial redraw */
int scenegraph_enabled = 1; /* independent A/B switch for SceneGraph/composition cache */

int raster_clip_enabled, raster_clip_x0, raster_clip_y0, raster_clip_x1, raster_clip_y1;
uint64_t last_compose_pixels, last_compose_bytes;
int last_compose_partial;
static int drag = -1, drag_dx, drag_dy;     // moving a window
int sizing = -1, size_w, size_h;     // resizing: the new size so far
static int grab = -1;                       // a button was pressed in this window
static int hover = -1;
int wa_x, wa_y, wa_w, wa_h;          // work area: the screen minus the panels' zones
static seat_t seat;
static mx_handle_t gui_service = MX_HANDLE_INVALID;
int enabled = 0;                     // we have the screen (seatd)
uint32_t *title_pixels;
gui_canvas_t title_canvas;

/* Cumulative renderer telemetry. ticks() is expressed in milliseconds. */


/* Most expensive visible surface in the most recent composition. */
uint32_t last_compose_slowest_id;
int last_compose_slowest_role;
char last_compose_slowest_title[GUI_TITLE_LEN];
uint64_t last_compose_slowest_ns, last_compose_slowest_surface_ns;
uint64_t last_compose_background_ns, last_compose_surfaces_ns;
uint64_t last_compose_overlays_ns, last_compose_present_ns, last_wait_ns;

static void mark_full_dirty(void) {
    dirty = 1;
    compositor_damage_mark_full();
}

static void mark_pointer_damage(int x, int y) {
    if(!renderer_optimized) { mark_full_dirty(); return; }
    compositor_damage_add_window(x - 1, y - 1, 14, 18, 0,
                                 fb.width, fb.height, 0, 0);
    dirty = 1;
}

static void mark_damage_rect(const window_t *w) {
    compositor_damage_add_window(w->x, w->y, w->w, w->h,
        compositor_window_decorated(w),
        fb.width, fb.height, BORDER, TITLE_H);
    dirty = 1;
}


/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */





/* Title text uses the shared system TrueType font when available.  The
 * temporary RGB canvas keeps font rasterization independent of framebuffer
 * pixel layout. */


/* Optimized renderer only: pre-fault the buffers before measurement.
 * The baseline deliberately retains the historical lazy first-frame cost. */
static void warm_framebuffers(void) {
    unsigned long start = ticks();
    memset(back, 0, fb.size);
    memset(screen, 0, fb.size);
    printf("compositor: framebuffer warmup renderer=optimized bytes=%llu elapsed_ms=%llu\n",
           (unsigned long long)fb.size,
           (unsigned long long)(ticks() - start));
}

/* ------------------------------------------------------------------------- */
/* Windows                                                                   */
/* ------------------------------------------------------------------------- */

int top_window() {
    for(int k = nwin - 1; k >= 0; k--) {
        window_t *w = &wins[order[k]];
        if(w->role == GUI_ROLE_WINDOW && !w->minimized)
            return order[k];
    }
    return -1;
}

// A full screen window on top covers the panels too
int fullscreen_on_top() {
    int t = top_window();
    return t >= 0 && wins[t].fullscreen;
}

// Drawn and gets input
int shown(window_t *w) {
    if(!w->used || w->minimized || w->dismissed)
        return 0;
    if(w->role == GUI_ROLE_DIALOG && w->parent >= 0)
        return shown(&wins[w->parent]);
    return (w->role != GUI_ROLE_PANEL && w->role != GUI_ROLE_DESKTOP) || !fullscreen_on_top();
}

/* GUI_FRAME is a completion notification, not a best-effort input event.
 * Keep it pending until the client channel accepts it. A full channel must
 * never make the client wait forever for a frame that was already composed. */
static unsigned long frame_notify_retries;
static unsigned long frame_notify_sent;

static int frame_notifications_pending(void) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].frame_wanted)
            return 1;
    return 0;
}

static void flush_frame_notifications(void) {
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &wins[i];
        if(!w->used || !w->frame_wanted)
            continue;
        if(compositor_client_send_simple(w, GUI_FRAME, 0, 0, 0, 0) == 0) {
            w->frame_wanted = 0;
            frame_notify_sent++;
        } else {
            frame_notify_retries++;
        }
    }
}

// The surface a popup belongs to in the end (a window or a panel)
int root_of(int i) {
    for(int n = 0; i >= 0 && wins[i].role == GUI_ROLE_POPUP && n < MAX_WINDOWS; n++)
        i = wins[i].parent;
    return i;
}

// t is popup p or one of the surfaces p belongs to
static int related(int t, int p) {
    for(int n = 0; p >= 0 && n <= MAX_WINDOWS; n++) {
        if(p == t)
            return 1;
        p = wins[p].role == GUI_ROLE_POPUP ? wins[p].parent : -1;
    }
    return 0;
}

// The window a dialog belongs to in the end (itself for other surfaces)
static int dialog_root(int i) {
    for(int n = 0; i >= 0 && n < MAX_WINDOWS && wins[i].role == GUI_ROLE_DIALOG &&
                   wins[i].parent >= 0; n++)
        i = wins[i].parent;
    return i;
}

// The ordinary window a surface belongs to: through its popups and dialogs
static int window_of(int i) {
    for(int n = 0; i >= 0 && n <= MAX_WINDOWS; n++) {
        if(wins[i].role == GUI_ROLE_POPUP)
            i = wins[i].parent;
        else if(wins[i].role == GUI_ROLE_DIALOG && wins[i].parent >= 0)
            i = wins[i].parent;
        else
            break;
    }
    return i;
}

// The dialog that has window (or dialog) i in its hold: the topmost shown
// dialog of i, then the topmost of that one... -1 if i has none
static int modal_dialog(int i) {
    int d = -1;
    for(int n = 0; i >= 0 && n < MAX_WINDOWS; n++) {
        int next = -1;
        for(int k = nwin - 1; k >= 0 && next < 0; k--) {
            window_t *w = &wins[order[k]];
            if(w->role == GUI_ROLE_DIALOG && w->parent == i && shown(w))
                next = order[k];
        }
        if(next < 0)
            break;
        d = i = next;
    }
    return d;
}

static int state_of(window_t *w) {
    return (w->fullscreen ? GUI_STATE_FULLSCREEN : 0) | (w->maximized ? GUI_STATE_MAXIMIZED : 0) |
           (w->minimized ? GUI_STATE_MINIMIZED : 0);
}

/* The window list (GUI_WATCH): ordinary windows only */
static void announce_to(int c, int i) {
    window_t *w = &wins[i];
    if(w->role != GUI_ROLE_WINDOW || !clients[c].active || !clients[c].watch)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW;
    m.code = w->id;
    m.value = state_of(w) | (focus >= 0 && window_of(focus) == i ? GUI_WIN_FOCUSED : 0);
    m.x = w->x;
    m.y = w->y;
    m.w = w->w;
    m.h = w->h;
    memcpy(m.text, w->title, GUI_TITLE_LEN);
    h_channel_write(clients[c].h, &m, sizeof(m), 0, 0);
}

static void announce(int i) {
    for(int c = 0; c < MAX_CLIENTS; c++)
        announce_to(c, i);
}

static void announce_gone(uint32_t id) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW_GONE;
    m.code = id;
    for(int c = 0; c < MAX_CLIENTS; c++)
        if(clients[c].active && clients[c].watch)
            h_channel_write(clients[c].h, &m, sizeof(m), 0, 0);
}

static keymap_t km;

/* The keyboard layouts (GUI_LAYOUT) to one watcher, or all with c < 0 */
static void announce_layout(int c) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_LAYOUT;
    m.code = (uint32_t)km.group;
    m.value = keymap_group_count(&km);
    size_t used = 0;
    for(int g = 0; g < m.value; g++) {
        const char *label = keymap_group_label(&km, g);
        size_t n = strlen(label);
        if(used + n + 2 > GUI_TITLE_LEN)
            break;
        if(g)
            m.text[used++] = ',';
        memcpy(m.text + used, label, n);
        used += n;
    }
    for(int k = 0; k < MAX_CLIENTS; k++)
        if((c < 0 || k == c) && clients[k].active && clients[k].watch)
            h_channel_write(clients[k].h, &m, sizeof(m), 0, 0);
}

static void send_state(int i) {
    compositor_client_send_simple(&wins[i], GUI_STATE, 0, 0, 0, state_of(&wins[i]));
    announce(i);
}

static void set_focus(int i) {
    // A window held by a dialog: the keyboard goes to the dialog
    if(i >= 0 && wins[i].role != GUI_ROLE_POPUP) {
        int d = modal_dialog(i);
        if(d >= 0)
            i = d;
    }
    if(i == focus)
        return;
    int old = focus;
    if(old >= 0 && wins[old].used)
        compositor_client_send_simple(&wins[old], GUI_FOCUS, 0, 0, 0, 0);
    focus = i;
    if(i >= 0)
        compositor_client_send_simple(&wins[i], GUI_FOCUS, 0, 0, 0, 1);
    int previous = old >= 0 && wins[old].used ? root_of(old) : -1;
    int current = root_of(i);
    if(previous >= 0) {
        announce(window_of(previous));
        mark_damage_rect(&wins[previous]);
    }
    if(current >= 0 && current != previous) {
        announce(window_of(current));
        mark_damage_rect(&wins[current]);
    }
}

// The keyboard to the newest open popup, else to the top window
static void refocus() {
    for(int k = nwin - 1; k >= 0; k--) {
        if(wins[order[k]].role == GUI_ROLE_POPUP && shown(&wins[order[k]])) {
            set_focus(order[k]);
            return;
        }
    }
    set_focus(top_window());
}

// Back to the window that had the keyboard before a popup took it
static void return_focus(uint32_t id) {
    int r = compositor_client_find_id(wins, id);
    if(r >= 0 && shown(&wins[r]) && wins[r].role != GUI_ROLE_PANEL && wins[r].role != GUI_ROLE_DESKTOP)
        set_focus(r);
    else
        refocus();
}

static void raise_one(int i) {
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k >= nwin - 1) return;
    int fullscreen = fullscreen_on_top();
    for(; k < nwin - 1; k++)
        order[k] = order[k + 1];
    order[nwin - 1] = i;
    if(fullscreen != fullscreen_on_top()) mark_full_dirty();
    else mark_damage_rect(&wins[i]);
}

// To the top: a window or dialog with its whole group of dialogs (their order kept)
static void raise_window(int i) {
    if(wins[i].role != GUI_ROLE_WINDOW && wins[i].role != GUI_ROLE_DIALOG) {
        raise_one(i);
        return;
    }
    int r = dialog_root(i), group[MAX_WINDOWS], n = 0;
    for(int k = 0; k < nwin; k++)
        if(order[k] != r && wins[order[k]].role == GUI_ROLE_DIALOG && dialog_root(order[k]) == r)
            group[n++] = order[k];
    raise_one(r);
    for(int k = 0; k < n; k++)
        raise_one(group[k]);
}

// No more pointer state for window i (gone, hidden or moved by the compositor)
static void forget_pointer(int i) {
    if(drag == i) drag = -1;
    if(sizing == i) sizing = -1;
    if(grab == i) grab = -1;
    if(hover == i) hover = -1;
}

/**
 * Popup i is not shown any more (a press outside, its parent changed or went):
 * the client gets GUI_POPUP_DONE and destroys it. Its own popups go too
 */
static void dismiss(int i) {
    window_t *w = &wins[i];
    if(w->role != GUI_ROLE_POPUP || w->dismissed)
        return;
    w->dismissed = 1;
    compositor_client_send_simple(w, GUI_POPUP_DONE, 0, 0, 0, 0);
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && wins[k].parent == i)
            dismiss(k);
    forget_pointer(i);
    if(focus == i)
        return_focus(w->ret_focus);
    mark_full_dirty();
}

static void dismiss_children(int i) {
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && wins[k].parent == i)
            dismiss(k);
}

/* Panels: where they are and what they keep free */

// The edge whose zone a panel keeps free: anchored to it and not to the opposite one
static int panel_edge(int a) {
    if((a & GUI_EDGE_TOP) && !(a & GUI_EDGE_BOTTOM)) return GUI_EDGE_TOP;
    if((a & GUI_EDGE_BOTTOM) && !(a & GUI_EDGE_TOP)) return GUI_EDGE_BOTTOM;
    if((a & GUI_EDGE_LEFT) && !(a & GUI_EDGE_RIGHT)) return GUI_EDGE_LEFT;
    if((a & GUI_EDGE_RIGHT) && !(a & GUI_EDGE_LEFT)) return GUI_EDGE_RIGHT;
    return 0;
}

// Anchored to both opposite edges: as long as the screen
static void panel_size(int a, int *w, int *h) {
    if((a & GUI_EDGE_LEFT) && (a & GUI_EDGE_RIGHT))
        *w = fb.width;
    if((a & GUI_EDGE_TOP) && (a & GUI_EDGE_BOTTOM))
        *h = fb.height;
    if(*w > GUI_MAX_W) *w = GUI_MAX_W;
    if(*h > GUI_MAX_H) *h = GUI_MAX_H;
}

// Position of a panel of w x h: at its edges, centered along the free direction
static void panel_place(window_t *p, int w, int h) {
    int a = p->anchor;
    p->x = (a & GUI_EDGE_LEFT) ? 0 : (a & GUI_EDGE_RIGHT) ? (int) fb.width - w : ((int) fb.width - w) / 2;
    p->y = (a & GUI_EDGE_TOP) ? 0 : (a & GUI_EDGE_BOTTOM) ? (int) fb.height - h : ((int) fb.height - h) / 2;
}

// Where a maximized window goes: its contents inside the work area
static void max_box(window_t *w, int *x, int *y, int *mw, int *mh) {
    int d = !(w->flags & GUI_FLAG_NODECOR);
    *x = wa_x + (d ? BORDER : 0);
    *y = wa_y + (d ? TITLE_H + BORDER : 0);
    *mw = wa_w - (d ? 2 * BORDER : 0);
    *mh = wa_h - (d ? TITLE_H + 2 * BORDER : 0);
    if(*mw < 1) *mw = 1;
    if(*mh < 1) *mh = 1;
    if(*mw > GUI_MAX_W) *mw = GUI_MAX_W;
    if(*mh > GUI_MAX_H) *mh = GUI_MAX_H;
}

static void send_resize(window_t *w, int nw, int nh) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_RESIZE;
    m.w = nw;
    m.h = nh;
    compositor_client_send(w, &m);
}

/**
 * The work area after a panel came, went or changed: maximized windows follow it
 */
static void update_workarea() {
    int zone[16] = {0};
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *p = &wins[i];
        int e = p->used && p->role == GUI_ROLE_PANEL ? panel_edge(p->anchor) : 0;
        if(e && p->exclusive > zone[e])
            zone[e] = p->exclusive;
    }
    int x = zone[GUI_EDGE_LEFT], y = zone[GUI_EDGE_TOP];
    int w = (int) fb.width - x - zone[GUI_EDGE_RIGHT];
    int h = (int) fb.height - y - zone[GUI_EDGE_BOTTOM];
    if(w < 64 || h < 64) {      // panels that leave nothing: ignore their zones
        x = y = 0;
        w = fb.width;
        h = fb.height;
    }
    if(x == wa_x && y == wa_y && w == wa_w && h == wa_h)
        return;
    wa_x = x;
    wa_y = y;
    wa_w = w;
    wa_h = h;
    for(int i = 0; i < MAX_WINDOWS; i++) {
        window_t *m = &wins[i];
        if(!m->used || m->role != GUI_ROLE_WINDOW || !m->maximized)
            continue;
        int nx, ny, nw, nh;
        max_box(m, &nx, &ny, &nw, &nh);
        if(m->fullscreen) {         // back to this when it leaves the full screen
            m->saved_x = nx;
            m->saved_y = ny;
            m->saved_w = nw;
            m->saved_h = nh;
            continue;
        }
        m->x = nx;
        m->y = ny;
        if(nw != m->w || nh != m->h)
            send_resize(m, nw, nh);
        announce(i);
    }
    mark_full_dirty();
}

/**
 * The whole screen for window i (on), or its window back (off). The client
 * gets GUI_STATE, then GUI_RESIZE: it answers with a buffer of that size
 */
static void set_fullscreen(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->fullscreen || w->role != GUI_ROLE_WINDOW)
        return;
    int nw, nh;
    dismiss_children(i);
    if(on) {
        w->saved_x = w->x;
        w->saved_y = w->y;
        w->saved_w = w->w;
        w->saved_h = w->h;
        w->x = w->y = 0;
        nw = fb.width;
        nh = fb.height;
        w->minimized = 0;
        raise_window(i);
        set_focus(i);
    } else {
        w->x = w->saved_x;
        w->y = w->saved_y;
        nw = w->saved_w;
        nh = w->saved_h;
    }
    w->fullscreen = on;
    forget_pointer(i);
    send_state(i);
    send_resize(w, nw, nh);
    mark_full_dirty();
}

/**
 * The work area for window i (on), or its size and place before (off):
 * GUI_STATE, then GUI_RESIZE like set_fullscreen
 */
static void set_maximized(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->maximized || !compositor_window_resizable(w) || w->fullscreen)
        return;
    int nw, nh;
    dismiss_children(i);
    if(on) {
        w->max_x = w->x;
        w->max_y = w->y;
        w->max_w = w->w;
        w->max_h = w->h;
        max_box(w, &w->x, &w->y, &nw, &nh);
    } else {
        w->x = w->max_x;
        w->y = w->max_y;
        nw = w->max_w;
        nh = w->max_h;
    }
    w->maximized = on;
    forget_pointer(i);
    send_state(i);
    if(nw != w->w || nh != w->h)
        send_resize(w, nw, nh);
    mark_full_dirty();
}

static void set_minimized(int i, int on) {
    window_t *w = &wins[i];
    if(on == w->minimized || w->role != GUI_ROLE_WINDOW)
        return;
    w->minimized = on;
    if(on) {
        for(int k = 0; k < MAX_WINDOWS; k++)
            if(wins[k].used && (k == i || (wins[k].role == GUI_ROLE_DIALOG && dialog_root(k) == i))) {
                dismiss_children(k);
                forget_pointer(k);
            }
        if(focus >= 0 && window_of(focus) == i)
            refocus();
    }
    send_state(i);
    mark_full_dirty();
}

// Shown, on top, with the keyboard (the taskbar, Alt+Tab)
static void activate(int i) {
    set_minimized(i, 0);
    raise_window(i);
    set_focus(i);
}

static void remove_window(int i) {
    window_t *w = &wins[i];
    int role = w->role;
    client_t *owner = w->owner;
    uint32_t id = w->id, ret = w->ret_focus;
    int parent = w->parent;
    if(owner && owner->window_count > 0)
        owner->window_count--;
    dismiss_children(i);
    for(int k = 0; k < MAX_WINDOWS; k++)
        if(wins[k].used && (wins[k].role == GUI_ROLE_POPUP || wins[k].role == GUI_ROLE_DIALOG) &&
           wins[k].parent == i)
            wins[k].parent = -1;    // a dialog left alone stays as a window of its own
    forget_pointer(i);
    if(w->buf)
        munmap(w->buf, (size_t) w->w * w->h * 4);
    if(w->kernel_window > 0)
        h_close(w->kernel_window);
    int k = 0;
    while(k < nwin && order[k] != i)
        k++;
    if(k < nwin) {
        for(; k < nwin - 1; k++)
            order[k] = order[k + 1];
        nwin--;
    }
    /* Preserve telemetry when a client destroys its surface before shutdown. */
    compositor_profile_report_window(w);
    memset(w, 0, sizeof(*w));
    if(focus == i) {
        focus = -1;
        if(role == GUI_ROLE_POPUP)
            return_focus(ret);
        else if(role == GUI_ROLE_DIALOG && parent >= 0 && shown(&wins[parent]))
            set_focus(parent);      // (or its next dialog)
        else
            refocus();
    }
    if(role == GUI_ROLE_WINDOW)
        announce_gone(id);
    if(role == GUI_ROLE_PANEL)
        update_workarea();
    mark_full_dirty();
}

/**
 * Maps the VMO backing of a transferred Surface: NULL if its layout is invalid
 */
static uint32_t *map_buffer(int surface, int w, int h) {
    h_surface_info_t info;
    if(h_surface_info(surface, &info) < 0 || info.width != (uint32_t)w ||
       info.height != (uint32_t)h || info.format != H_SURFACE_FORMAT_XRGB8888 ||
       info.stride != (uint32_t)w * 4 || info.size != (uint64_t)w * h * 4)
        return NULL;
    int vmo = h_surface_get_vmo(surface, H_RIGHT_READ | H_RIGHT_MAP);
    if(vmo < 0) return NULL;
    uint32_t *p = h_vmo_map(vmo, NULL, info.size, PROT_READ, 0, 0);
    int saved = errno;
    h_close(vmo);
    errno = saved;
    return p == MAP_FAILED ? NULL : p;
}
static int create_kernel_window(int surface) { return h_window_create(surface); }
static int replace_kernel_surface(int window, int surface) { return h_window_set_surface(window, surface); }

// Keeps a popup on the screen
static void clamp_popup(window_t *w) {
    if(w->x + w->w > (int) fb.width) w->x = (int) fb.width - w->w;
    if(w->y + w->h > (int) fb.height) w->y = (int) fb.height - w->h;
    if(w->x < 0) w->x = 0;
    if(w->y < 0) w->y = 0;
}

enum { AT_NONE, AT_CONTENT, AT_TITLE, AT_CLOSE, AT_MAX, AT_MIN, AT_GRIP, AT_FRAME };

// The topmost surface under the pointer, searched in reverse painting order.
static int window_at(int x, int y, int *part) {
    for(int layer = LAYER_COUNT - 1; layer >= 0; layer--) {
        for(int k = nwin - 1; k >= 0; k--) {
            window_t *w = &wins[order[k]];
            if(compositor_layer(w->role) != layer || !shown(w))
                continue;
            int fx, fy, fw, fh;
            compositor_window_frame_box(w, &fx, &fy, &fw, &fh);
            if(x < fx || x >= fx + fw || y < fy || y >= fy + fh)
                continue;
            if(compositor_window_resizable(w) && compositor_window_decorated(w) && !w->maximized && x >= fx + fw - GRIP && y >= fy + fh - GRIP)
                *part = AT_GRIP;
            else if(x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h)
                *part = AT_CONTENT;
            else if(compositor_window_decorated(w) && y < w->y && y >= w->y - TITLE_H) {
                *part = AT_TITLE;
                for(int n = 0; n < compositor_window_boxes(w); n++)
                    if(x >= compositor_window_box_x(w, n) && x < compositor_window_box_x(w, n) + CLOSE_W)
                        *part = n == 0 ? AT_CLOSE : (n == 1 && compositor_window_resizable(w)) ? AT_MAX : AT_MIN;
            } else
                *part = AT_FRAME;
            return order[k];
        }
    }
    *part = AT_NONE;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Clients                                                                   */
/* ------------------------------------------------------------------------- */

static void drop_client(int c) {
    clients[c].watch = 0;
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(wins[i].used && wins[i].owner == &clients[c])
            remove_window(i);
    clients[c].active = 0;
    clients[c].trusted = 0;
    clients[c].window_count = 0;
    mx_handle_close(clients[c].h);
    clients[c].h = MX_HANDLE_INVALID;
}

/**
 * GUI_CREATE of client c with a transferred Surface: 0, or an errno for GUI_ERROR
 */
static int create_surface(int c, gui_msg_t *m, int surface) {
    int role = m->value, parent = -1;
    if(surface < 0 || m->w <= 0 || m->h <= 0 || m->w > GUI_MAX_W || m->h > GUI_MAX_H)
        return EINVAL;
    if(role == GUI_ROLE_DESKTOP) {
        if(!clients[c].trusted)
            return EPERM;
        if(m->w != (int)fb.width || m->h != (int)fb.height)
            return EINVAL;
        for(int k = 0; k < MAX_WINDOWS; k++)
            if(wins[k].used && wins[k].role == GUI_ROLE_DESKTOP)
                return EBUSY;
    } else if(role == GUI_ROLE_PANEL) {
        if(!clients[c].trusted)
            return EPERM;           // only the shell the compositor started
        if((m->x & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT)) == 0)
            return EINVAL;
    } else if(role == GUI_ROLE_POPUP) {
        parent = compositor_client_find_window(wins, &clients[c], m->ch);     // one of its own surfaces, shown
        if(parent < 0 || !shown(&wins[parent]))
            return EINVAL;
    } else if(role == GUI_ROLE_DIALOG) {
        parent = compositor_client_find_window(wins, &clients[c], m->ch);     // its own window or dialog
        if(parent < 0 || !shown(&wins[parent]) ||
           (wins[parent].role != GUI_ROLE_WINDOW && wins[parent].role != GUI_ROLE_DIALOG))
            return EINVAL;
    } else if(role != GUI_ROLE_WINDOW) {
        return EINVAL;
    }
    int slot = -1;
    for(int k = 0; k < MAX_WINDOWS && slot < 0; k++)
        if(!wins[k].used)
            slot = k;
    if(slot < 0)
        return ENOMEM;
    uint32_t *buf = map_buffer(surface, m->w, m->h);
    if(buf == NULL)
        return EINVAL;
    int kernel_window = create_kernel_window(surface);
    if(kernel_window < 0) {
        int err = errno;
        munmap(buf, (size_t) m->w * m->h * 4);
        return err ? err : EINVAL;
    }
    window_t *w = &wins[slot];
    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->id = next_id++;
    w->profile_render_min_ns = UINT64_MAX;
    w->profile_surface_min_ns = UINT64_MAX;
    w->owner = &clients[c];
    clients[c].window_count++;
    w->role = role;
    w->w = m->w;
    w->h = m->h;
    w->buf = buf;
    w->kernel_window = kernel_window;
    w->flags = m->code;
    w->parent = parent;
    memcpy(w->title, m->text, GUI_TITLE_LEN);
    w->title[GUI_TITLE_LEN - 1] = 0;
    int want_w = w->w, want_h = w->h;
    if(role == GUI_ROLE_PANEL) {
        w->anchor = m->x & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT);
        int dim = (panel_edge(w->anchor) & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM)) ? (int) fb.height : (int) fb.width;
        w->exclusive = m->y < 0 ? 0 : m->y > dim / 2 ? dim / 2 : m->y;
        panel_size(w->anchor, &want_w, &want_h);
        panel_place(w, want_w, want_h);
    } else if(role == GUI_ROLE_POPUP) {
        w->x = wins[parent].x + m->x;
        w->y = wins[parent].y + m->y;
        clamp_popup(w);
        w->ret_focus = focus >= 0 ? wins[focus].id : 0;
    } else if(role == GUI_ROLE_DIALOG) {
        // Over the middle of the parent, inside the work area
        window_t *p = &wins[parent];
        w->x = p->x + (p->w - w->w) / 2;
        w->y = p->y + (p->h - w->h) / 3;
        if(w->x + w->w > wa_x + wa_w) w->x = wa_x + wa_w - w->w;
        if(w->y + w->h > wa_y + wa_h) w->y = wa_y + wa_h - w->h;
        if(w->x < wa_x) w->x = wa_x;
        if(w->y < wa_y + TITLE_H) w->y = wa_y + TITLE_H;
    } else if(role == GUI_ROLE_WINDOW) {
        // Cascade from the top left of the work area, inside it
        int k = (w->id - 1) % 8;
        w->x = wa_x + 60 + k * 48;
        w->y = wa_y + 60 + TITLE_H + k * 40;
        if(w->x + w->w > wa_x + wa_w)
            w->x = wa_w > w->w ? wa_x + wa_w - w->w : wa_x;
        if(w->y + w->h > wa_y + wa_h)
            w->y = wa_h > w->h + TITLE_H ? wa_y + wa_h - w->h : wa_y + TITLE_H;
    }
    order[nwin++] = slot;
    gui_msg_t a;
    memset(&a, 0, sizeof(a));
    a.type = GUI_CREATED;
    a.x = w->x;
    a.y = w->y;
    a.w = want_w;
    a.h = want_h;
    a.code = fb.width;
    a.value = fb.height;
    compositor_client_send(w, &a);
    if(want_w != w->w || want_h != w->h)
        send_resize(w, want_w, want_h);
    if(role == GUI_ROLE_DIALOG) {
        dismiss_children(parent);
        raise_window(slot);         // with its parent
    }
    if(role == GUI_ROLE_PANEL)
        update_workarea();
    else if(role != GUI_ROLE_DESKTOP)
        set_focus(slot);            // a popup takes the keyboard while it is open
    if(role == GUI_ROLE_WINDOW)
        announce(slot);
    mark_full_dirty();
    return 0;
}

/**
 * A request of client c: 0, or -1 if it is gone (or broke the protocol)
 */
static int client_request(int c) {
    gui_msg_t m;
    int32_t handles[H_CHANNEL_MAX_HANDLES];
    uint32_t bytes = 0, nhandles = 0;
    mx_status_t st = h_channel_read(clients[c].h, &m, sizeof(m), handles,
                                    H_CHANNEL_MAX_HANDLES, &bytes, &nhandles);
    if(st < 0) return errno == EAGAIN ? 0 : -1;
    if(bytes != sizeof(m)) {
        for(uint32_t k = 0; k < nhandles; k++) h_close(handles[k]);
        return -1;
    }
    int surface = nhandles == 1 ? handles[0] : -1;
    if((m.type == GUI_CREATE || m.type == GUI_BUFFER) ? nhandles != 1 : nhandles != 0) {
        for(uint32_t k = 0; k < nhandles; k++) h_close(handles[k]);
        return -1;
    }
    int i = (m.type == GUI_CREATE) ? -1 : compositor_client_find_window(wins, &clients[c], m.win);
    int err = 0;
    switch(m.type) {
        case GUI_CREATE:
            err = create_surface(c, &m, surface);
            break;
        case GUI_BUFFER: {
            uint32_t *buf = NULL;
            if(i < 0 || surface < 0 || m.w <= 0 || m.h <= 0 || m.w > GUI_MAX_W || m.h > GUI_MAX_H ||
               (wins[i].role == GUI_ROLE_DESKTOP &&
                (m.w != (int)fb.width || m.h != (int)fb.height)) ||
               (buf = map_buffer(surface, m.w, m.h)) == NULL) {
                err = EINVAL;
                break;
            }
            window_t *w = &wins[i];
            if(replace_kernel_surface(w->kernel_window, surface) < 0) {
                err = errno ? errno : EINVAL;
                munmap(buf, (size_t) m.w * m.h * 4);
                break;
            }
            mark_damage_rect(w);
            munmap(w->buf, (size_t) w->w * w->h * 4);
            w->buf = buf;
            w->w = m.w;
            w->h = m.h;
            if(w->role == GUI_ROLE_PANEL)
                panel_place(w, w->w, w->h);
            else if(w->role == GUI_ROLE_POPUP)
                clamp_popup(w);
            w->frame_wanted = 1;
            mark_damage_rect(w);
            break;
        }
        case GUI_DAMAGE:
            if(i >= 0) {
                wins[i].frame_wanted = 1;
                if(!renderer_optimized || compositor_damage_requires_full()) mark_full_dirty();
                else {
                    window_t *w = &wins[i];
                    unsigned count = m.code <= GUI_DAMAGE_MAX ? m.code : 0;
                    for(unsigned n = 0; n < (count ? count : 1); n++) {
                        int64_t x0 = count ? m.regions[n].x : m.x;
                        int64_t y0 = count ? m.regions[n].y : m.y;
                        int64_t x1 = x0 + (count ? m.regions[n].w : m.w);
                        int64_t y1 = y0 + (count ? m.regions[n].h : m.h);
                        if(x0 < 0) x0 = 0;
                        if(y0 < 0) y0 = 0;
                        if(x1 > w->w) x1 = w->w;
                        if(y1 > w->h) y1 = w->h;
                        if(x0 >= x1 || y0 >= y1) {
                            mark_full_dirty();
                            break;
                        }
                        compositor_damage_add_window(w->x + (int)x0, w->y + (int)y0,
                            (int)(x1 - x0), (int)(y1 - y0), 0,
                            fb.width, fb.height, 0, 0);
                        dirty = 1;
                    }
                }
            }
            break;
        case GUI_MOVE:
            if(i >= 0 && (wins[i].role == GUI_ROLE_WINDOW || wins[i].role == GUI_ROLE_DIALOG)) {
                /* Redraw both the old and new window bounds. Their union is
                 * the minimal safe damage region for a move; forcing a full
                 * screen redraw here defeats the optimized renderer. */
                mark_damage_rect(&wins[i]);
                wins[i].x = m.x;
                wins[i].y = m.y;
                mark_damage_rect(&wins[i]);
                wins[i].frame_wanted = 1;
            } else if(i >= 0) err = EPERM;
            break;
        case GUI_TITLE:
            if(i >= 0) {
                memcpy(wins[i].title, m.text, GUI_TITLE_LEN);
                wins[i].title[GUI_TITLE_LEN - 1] = 0;
                announce(i);
                mark_damage_rect(&wins[i]);
            }
            break;
        case GUI_DESTROY:
            if(i >= 0)
                remove_window(i);
            break;
        case GUI_FULLSCREEN:
            if(i >= 0)
                set_fullscreen(i, m.value != 0);
            break;
        case GUI_MAXIMIZE:
            if(i >= 0)
                set_maximized(i, m.value != 0);
            break;
        case GUI_WATCH:
            if(!clients[c].trusted) {
                err = EPERM;
                break;
            }
            clients[c].watch = m.value != 0;
            for(int k = 0; k < nwin; k++)       // what there is now, bottom first
                announce_to(c, order[k]);
            announce_layout(c);
            break;
        case GUI_KEYBOARD:
            if(!clients[c].trusted) {
                err = EPERM;
                break;
            }
            if(keymap_set_group(&km, (int)m.code) < 0) {
                err = EINVAL;
                break;
            }
            if(km.changed) {
                km.changed = 0;
                announce_layout(-1);
            }
            break;
        case GUI_MANAGE: {
            int t = compositor_client_find_id(wins, m.code);
            if(t < 0 || wins[t].role != GUI_ROLE_WINDOW) {
                err = ENOENT;
                break;
            }
            if(!clients[c].trusted && wins[t].owner != &clients[c]) {
                err = EPERM;
                break;
            }
            if(m.value == GUI_MANAGE_ACTIVATE)
                activate(t);
            else if(m.value == GUI_MANAGE_MINIMIZE)
                set_minimized(t, 1);
            else if(m.value == GUI_MANAGE_CLOSE && modal_dialog(t) >= 0)
                activate(t);        // its dialog first
            else if(m.value == GUI_MANAGE_CLOSE)
                compositor_client_send_simple(&wins[t], GUI_CLOSE, 0, 0, 0, 0);
            else
                err = EINVAL;
            break;
        }
        default:
            err = EINVAL;
    }
    if(err)
        compositor_client_send_error(&clients[c], err, m.type);
    if(surface >= 0 && (m.type == GUI_CREATE || m.type == GUI_BUFFER))
        h_close(surface);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The screen                                                                */
/* ------------------------------------------------------------------------- */



/* Submitted surface area is counted per surface, so overlapping windows
 * contribute more than once. This is workload, not visible/occlusion area. */
/*
 * Optimized renderer only: subtract opaque surfaces drawn later in Z order
 * from the current surface, then blit only the remaining horizontal spans.
 * The baseline renderer deliberately keeps its original full-surface blit.
 */
static uint64_t scene_hash_bytes(uint64_t h, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    for(size_t i = 0; i < size; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}
#define SCENE_HASH_FIELD(h, v) do { __typeof__(v) scene_value = (v); \
    (h) = scene_hash_bytes((h), &scene_value, sizeof(scene_value)); } while(0)

static uint64_t scene_signature(void) {
    uint64_t h = 1469598103934665603ULL;
    SCENE_HASH_FIELD(h, nwin);
    SCENE_HASH_FIELD(h, focus);
    SCENE_HASH_FIELD(h, sizing);
    for(int k = 0; k < nwin; k++) {
        int index = order[k];
        SCENE_HASH_FIELD(h, index);
        if(index < 0 || index >= MAX_WINDOWS) continue;
        window_t *w = &wins[index];
        SCENE_HASH_FIELD(h, w->used);
        SCENE_HASH_FIELD(h, w->id);
        SCENE_HASH_FIELD(h, w->role);
        SCENE_HASH_FIELD(h, w->x); SCENE_HASH_FIELD(h, w->y);
        SCENE_HASH_FIELD(h, w->w); SCENE_HASH_FIELD(h, w->h);
        SCENE_HASH_FIELD(h, w->buf);
        SCENE_HASH_FIELD(h, w->flags);
        SCENE_HASH_FIELD(h, w->fullscreen);
        SCENE_HASH_FIELD(h, w->maximized);
        SCENE_HASH_FIELD(h, w->minimized);
        SCENE_HASH_FIELD(h, w->dismissed);
        h = scene_hash_bytes(h, w->title, sizeof(w->title));
    }
    return h;
}

/* Window enumeration and signature stay local; cache lifecycle is in scene module. */
void scene_update(void) {
    uint64_t signature = scene_signature();
    if(!compositor_scene_cache_begin(signature)) return;

    for(int layer = 0; layer < LAYER_COUNT; layer++) {
        for(int k = 0; k < nwin; k++) {
            int index = order[k];
            if(index < 0 || index >= MAX_WINDOWS) continue;
            window_t *w = &wins[index];
            if(!shown(w) || compositor_layer(w->role) != layer) continue;
            compositor_scene_node_t node;
            memset(&node, 0, sizeof(node));
            node.index = index; node.layer = layer; node.order_pos = k;
            node.decorated = compositor_window_decorated(w); node.resizable = compositor_window_resizable(w);
            node.x = w->x; node.y = w->y; node.w = w->w; node.h = w->h;
            compositor_scene_cache_add_node(&node);
        }
    }
    compositor_scene_cache_finish((int)fb.width, (int)fb.height);
}


/* One timing record per visible surface; includes its frame decorations. */

/* Input                                                                     */
/* ------------------------------------------------------------------------- */

static uint32_t mods = 0;
static int quit = 0;
static int buttons = 0;

static void key_event(input_event_t *e) {
    mods = keymap_update(&km, e->code, e->value);
    if(km.changed) {
        km.changed = 0;
        announce_layout(-1);
    }
    int ctrl_alt = (mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) == (INPUT_MOD_CTRL | INPUT_MOD_ALT);
    if(e->value == 1 && ctrl_alt && e->code == KC_P) {
        compositor_profile_set_sample_rate(compositor_profile_sample_rate_value == 64 ? 16 :
                                            compositor_profile_sample_rate_value == 16 ? 1 :
                                            compositor_profile_sample_rate_value == 1 ? 256 : 64);
        printf("compositor: profiler sample rate=%u (1=maximum detail)\n",
               compositor_profile_sample_rate_value);
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_R) {
        renderer_optimized = !renderer_optimized;
        mark_full_dirty();
        printf("compositor: renderer switched to %s\n",
               renderer_optimized ? "optimized" : "baseline");
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_G) {
        scenegraph_enabled = !scenegraph_enabled;
        compositor_scene_cache_invalidate(!scenegraph_enabled);
        mark_full_dirty();
        printf("compositor: scenegraph/cache %s (Ctrl+Alt+G toggles; renderer remains %s)\n",
               scenegraph_enabled ? "enabled" : "disabled",
               renderer_optimized ? "optimized" : "baseline");
        return;
    }
    if(e->value == 1 && ctrl_alt && e->code == KC_BACKSPACE) {
        quit = 1;
        return;
    }
    // Ctrl+Alt+Fn: another VT (seatd sees it too: asking twice does no harm)
    int f = (e->code >= KC_F1 && e->code <= KC_F10) ? e->code - KC_F1 + 1 :
            e->code == KC_F11 ? 11 : e->code == KC_F12 ? 12 : 0;
    if(e->value == 1 && ctrl_alt && f) {
        seat_switch(&seat, f);
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_TAB) {
        // The bottom window (minimized ones too) comes to the top: all in turn
        int t = top_window();
        for(int k = 0; k < nwin; k++) {
            int i = order[k];
            if(wins[i].role == GUI_ROLE_WINDOW && i != t) {
                activate(i);
                break;
            }
        }
        return;
    }
    if(e->value == 1 && (mods & INPUT_MOD_ALT) && e->code == KC_F4) {
        if(focus >= 0 && wins[focus].role == GUI_ROLE_POPUP)
            dismiss(focus);
        else if(focus >= 0)
            compositor_client_send_simple(&wins[focus], GUI_CLOSE, 0, 0, 0, 0);
        return;
    }
    if(focus >= 0) {
        gui_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = GUI_KEY;
        m.code = e->code;
        m.value = e->value;
        m.ch = e->value ? keymap_char(&km, e->code) : 0;
        m.mods = mods;
        compositor_client_send(&wins[focus], &m);
    }
}

static void damage_resize_outline(void) {
    window_t *w = &wins[sizing];
    compositor_damage_add_window(w->x, w->y, size_w, size_h, 1,
                                 fb.width, fb.height, BORDER, TITLE_H);
    dirty = 1;
}

static void motion() {
    if(drag >= 0) {
        mark_damage_rect(&wins[drag]);
        wins[drag].x = cx - drag_dx;
        wins[drag].y = cy - drag_dy;
        mark_damage_rect(&wins[drag]);
        return;
    }
    if(sizing >= 0) {
        window_t *w = &wins[sizing];
        damage_resize_outline();
        size_w = cx - w->x;
        size_h = cy - w->y;
        if(size_w < 64) size_w = 64;
        if(size_h < 32) size_h = 32;
        if(size_w > GUI_MAX_W) size_w = GUI_MAX_W;
        if(size_h > GUI_MAX_H) size_h = GUI_MAX_H;
        damage_resize_outline();
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab < 0 && (part != AT_CONTENT || modal_dialog(i) >= 0))
        i = -1;
    if(i != hover) {
        if(hover >= 0 && wins[hover].used)
            compositor_client_send_simple(&wins[hover], GUI_ENTER, 0, 0, 0, 0);
        if(i >= 0)
            compositor_client_send_simple(&wins[i], GUI_ENTER, cx - wins[i].x, cy - wins[i].y, 0, 1);
        hover = i;
    }
    if(i >= 0)
        compositor_client_send_simple(&wins[i], GUI_MOTION, cx - wins[i].x, cy - wins[i].y, buttons, 0);
}

static void button_event(input_event_t *e) {
    int bit = e->code == BTN_LEFT ? 1 : e->code == BTN_RIGHT ? 2 : e->code == BTN_MIDDLE ? 4 : 0;
    if(e->value)
        buttons |= bit;
    else
        buttons &= ~bit;
    if(e->value == 0) {
        if(e->code == BTN_LEFT && drag >= 0) {
            announce(drag);         // the window list has positions too
            drag = -1;
            return;
        }
        if(e->code == BTN_LEFT && sizing >= 0) {
            window_t *w = &wins[sizing];
            if(size_w != w->w || size_h != w->h) {
                gui_msg_t m;
                memset(&m, 0, sizeof(m));
                m.type = GUI_RESIZE;
                m.w = size_w;
                m.h = size_h;
                compositor_client_send(w, &m);
            }
            damage_resize_outline();
            sizing = -1;
            return;
        }
        if(grab >= 0) {
            compositor_client_send_simple(&wins[grab], GUI_BUTTON, cx - wins[grab].x, cy - wins[grab].y, e->code, 0);
            if(buttons == 0)
                grab = -1;
        }
        return;
    }
    int part;
    int i = grab >= 0 ? grab : window_at(cx, cy, &part);
    if(grab >= 0) {
        part = AT_CONTENT;
    } else {
        // A press outside the open popups closes them; on the contents of a
        // surface they belong to (the menu's button) they stay: its client decides
        for(int k = 0; k < MAX_WINDOWS; k++)
            if(wins[k].used && wins[k].role == GUI_ROLE_POPUP && !wins[k].dismissed &&
               !(i >= 0 && part == AT_CONTENT && related(i, k)))
                dismiss(k);
    }
    if(i < 0) {
        set_focus(-1);
        return;
    }
    if(grab < 0 && wins[i].role != GUI_ROLE_POPUP && modal_dialog(i) >= 0) {
        activate(dialog_root(i));   // held by a dialog: that comes up instead
        return;
    }
    window_t *w = &wins[i];
    if(w->role == GUI_ROLE_WINDOW || w->role == GUI_ROLE_DIALOG) {
        raise_window(i);
        if(focus < 0 || wins[focus].role != GUI_ROLE_POPUP || root_of(focus) != i)
            set_focus(i);       // (its open menu keeps the keyboard)
    } else if(w->role == GUI_ROLE_POPUP) {
        raise_window(i);
    }   // a panel: no raise, the keyboard stays where it is
    if(e->code == BTN_LEFT && part == AT_TITLE) {
        static uint32_t last_id;
        static unsigned long last_ms;
        unsigned long now = ticks();
        if(last_id == w->id && now - last_ms < DOUBLE_MS && compositor_window_resizable(w)) {
            set_maximized(i, !w->maximized);
            last_id = 0;
        } else if(!w->maximized) {
            drag = i;
            drag_dx = cx - w->x;
            drag_dy = cy - w->y;
            last_id = w->id;
            last_ms = now;
        } else {
            last_id = w->id;
            last_ms = now;
        }
    } else if(e->code == BTN_LEFT && part == AT_GRIP) {
        sizing = i;
        size_w = w->w;
        size_h = w->h;
        damage_resize_outline();
    } else if(e->code == BTN_LEFT && part == AT_CLOSE) {
        compositor_client_send_simple(w, GUI_CLOSE, 0, 0, 0, 0);
    } else if(e->code == BTN_LEFT && part == AT_MAX) {
        set_maximized(i, !w->maximized);
    } else if(e->code == BTN_LEFT && part == AT_MIN) {
        set_minimized(i, 1);
    } else if(part == AT_CONTENT) {
        grab = i;
        compositor_client_send_simple(w, GUI_BUTTON, cx - w->x, cy - w->y, e->code, 1);
    }
}

static void mouse_events(input_event_t *ev, int n);

// Everything an input channel has; closed once seatd closed its end
static void read_input(mx_handle_t *h, int keyboard) {
    static input_msg_t m;
    int r = 0;
    while(*h != MX_HANDLE_INVALID && (r = input_read(*h, &m)) == 1) {
        if(m.type == INPUT_MSG_INFO) {
            if(!keyboard && m.info.type == INPUT_TYPE_MOUSE) {
                mark_pointer_damage(cx, cy);
                cx = m.info.x < 0 ? 0 : m.info.x >= (int) fb.width ? (int) fb.width - 1 : m.info.x;
                cy = m.info.y < 0 ? 0 : m.info.y >= (int) fb.height ? (int) fb.height - 1 : m.info.y;
                mark_pointer_damage(cx, cy);
                static const int codes[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
                for(int b = 0; b < 3; b++) {
                    int mask = 1 << b;
                    if(!!(buttons & mask) != !!(m.info.buttons & mask)) {
                        input_event_t event;
                        memset(&event, 0, sizeof(event));
                        event.type = EV_KEY; event.code = codes[b];
                        event.value = !!(m.info.buttons & mask);
                        button_event(&event);
                    }
                }
                motion();
            }
        } else if(keyboard) {
            for(uint32_t i = 0; i < m.count; i++)
                if(m.ev[i].type == EV_KEY)
                    key_event(&m.ev[i]);
        } else {
            mouse_events(m.ev, (int) m.count);
        }
    }
    if(r < 0)
        seat_input_gone(h);
}

static void mouse_events(input_event_t *ev, int n) {
    int moved = 0;
    int old_cx = cx, old_cy = cy;
    for(int i = 0; i < n; i++) {
        input_event_t *e = &ev[i];
        if(e->type == EV_REL && (e->code == REL_X || e->code == REL_Y)) {
            if(e->code == REL_X)
                cx += e->value;
            else
                cy += e->value;
            if(cx < 0) cx = 0;
            if(cy < 0) cy = 0;
            if(cx >= (int) fb.width) cx = fb.width - 1;
            if(cy >= (int) fb.height) cy = fb.height - 1;
            moved = 1;
        } else if(e->type == EV_SYN && moved) {
            motion();
            mark_pointer_damage(old_cx, old_cy);
            mark_pointer_damage(cx, cy);
            old_cx = cx; old_cy = cy;
            moved = 0;
        } else if(e->type == EV_KEY) {
            if(moved) {
                motion();
                mark_pointer_damage(old_cx, old_cy);
                mark_pointer_damage(cx, cy);
                old_cx = cx; old_cy = cy;
                moved = 0;
            }
            button_event(e);
        } else if(e->type == EV_REL && e->code == REL_WHEEL) {
            int part;
            int w = window_at(cx, cy, &part);
            if(w >= 0 && part == AT_CONTENT && modal_dialog(w) < 0)
                compositor_client_send_simple(&wins[w], GUI_WHEEL, cx - wins[w].x, cy - wins[w].y, 0, e->value);
        }
    }
    if(moved) {
        motion();
        mark_pointer_damage(old_cx, old_cy);
        mark_pointer_damage(cx, cy);
    }
}

/* ------------------------------------------------------------------------- */
/* Start                                                                     */
/* ------------------------------------------------------------------------- */

static const char *resolve_program(const char *name, char *out, size_t capacity) {
    if(strchr(name, '/')) return name;
    const char *path = getenv("PATH");
    while(path && *path) {
        const char *end = strchr(path, ':');
        size_t dirlen = end ? (size_t)(end - path) : strlen(path);
        int n = snprintf(out, capacity, "%.*s/%s", (int)dirlen, path, name);
        if(n > 0 && (size_t)n < capacity && access(out, 0) == 0)
            return out;
        if(!end) break;
        path = end + 1;
    }
    return name;
}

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

/**
 * Starts cmd ("term"). shell: with a connection of its own, made here
 * (a kernel channel endpoint), which is privileged: panels,
 * the window list (lib/libgui/include/gui.h). Nobody else can get such a connection
 */
extern char **environ;

/* Spawn with startup handles [registry, GUI channel]. */
static int start_program(char *cmd, int shell) {
    static char copy[MAX_START + 1][128];
    static int used = 0;
    if(used > MAX_START) return -1;
    char *s = copy[used++];
    strncpy(s, cmd, 127);
    s[127] = 0;
    char *argv[16];
    int argc = 0;
    while(*s && argc < 15) {
        while(*s == ' ') *s++ = 0;
        if(!*s) break;
        argv[argc++] = s;
        while(*s && *s != ' ') s++;
    }
    argv[argc] = 0;
    if(argc == 0) return -1;

    int slot = -1;
    int pair[2] = { H_INVALID, H_INVALID };
    if(shell) {
        for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
            if(!clients[i].active) slot = i;
        if(slot < 0 || h_channel_create(0, pair) < 0)
            return -1;
    }

    mx_handle_t child_registry = MX_HANDLE_INVALID;
    mx_handle_t root = mx_startup_handle(0);
    if(root == MX_HANDLE_INVALID || mx_svc_clone(root, &child_registry) != MX_OK) {
        if(shell) { h_close(pair[0]); h_close(pair[1]); }
        return -1;
    }
    int32_t child_handles[2] = { child_registry, pair[1] };
    uint32_t nhandles = shell ? 2 : 1;
    char resolved[256];
    const char *exec_path = resolve_program(argv[0], resolved, sizeof(resolved));
    int process = h_process_spawn(exec_path, argv, environ, child_handles, nhandles, H_SPAWN_NEW_PGROUP);
    if(process < 0) {
        h_close(child_registry);
        if(shell) { h_close(pair[0]); h_close(pair[1]); }
        return -1;
    }
    h_close(process);
    if(shell) {
        clients[slot].active = 1;
        clients[slot].window_count = 0;
        clients[slot].h = pair[0];
        clients[slot].trusted = 1;
        clients[slot].watch = 0;
    }
    return 0;
}

// Wait set cookies besides the client numbers
#define W_SERVICE   (-5)
#define W_KBD       (-2)
#define W_MOUSE     (-3)
#define W_SEAT      (-4)

int main(int argc, char **argv) {
    int seconds = 0;
    keymap_init(&km);       // layouts from /config/keyboard.cfg
    char *shell = "shell";
    char *programs[MAX_START];
    int nprog = 0;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
            const char *mode = argv[++i];
            if(strcmp(mode, "baseline") == 0) renderer_optimized = 0;
            else if(strcmp(mode, "optimized") == 0) renderer_optimized = 1;
            else {
                printf("compositor: invalid renderer mode: %s\n", mode);
                return 2;
            }
        } else if(strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
            const char *mode = argv[++i];
            if(strcmp(mode, "on") == 0) scenegraph_enabled = 1;
            else if(strcmp(mode, "off") == 0) scenegraph_enabled = 0;
            else { printf("compositor: invalid scenegraph mode: %s\n", mode); return 2; }
        } else if(strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if(strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            int rate = atoi(argv[++i]);
            if(rate < 1 || rate > 4096) {
                printf("compositor: profile sample rate must be 1..4096\n");
                return 2;
            }
            compositor_profile_set_sample_rate((uint32_t)rate);
        }
        else if(strcmp(argv[i], "-w") == 0) {
            fprintf(stderr, "compositor: configure wallpaper in /config/shell.cfg\n");
            return 2;
        } else if(strcmp(argv[i], "-s") == 0 && i + 1 < argc)
            shell = argv[++i];
        else if(nprog < MAX_START)
            programs[nprog++] = argv[i];
    }
    // The screen and the input devices: from seatd, shown at once
    if(seat_open(&seat, 0, 1) < 0) {
        printf("compositor: no seat: %s\n", strerror(errno));
        return 1;
    }
    seat_event_t se;
    while(1) {
        int r = seat_dispatch(&seat, &se);
        if(r < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
        if(r == 1 && se.type == SEAT_EV_ENABLE)
            break;
        if(r == 1 && se.type == SEAT_EV_DISABLE)
            seat_ack_disable(&seat);
        if(r == 0 && seat_poll(&seat, -1) < 0) {
            printf("compositor: seatd went away\n");
            return 1;
        }
    }
    enabled = 1;
    printf("compositor: renderer=%s (Ctrl+Alt+R toggles)\n",
           renderer_optimized ? "optimized" : "baseline");
    if(seat.fb < 0 || ioctl(seat.fb, FBIOGET_INFO, &fb) < 0) {
        printf("compositor: /dev/fb: %s\n", strerror(errno));
        return 1;
    }
    wa_w = fb.width;
    wa_h = fb.height;
    fast32 = gui_fb_is_xrgb(&fb);
    screen = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_SHARED, seat.fb, 0);
    back = mmap(NULL, fb.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if(screen == MAP_FAILED || back == MAP_FAILED) {
        printf("compositor: mmap: %s\n", strerror(errno));
        return 1;
    }
    title_pixels = malloc((size_t)fb.width * TITLE_H * sizeof(uint32_t));
    if(title_pixels)
        gui_canvas_init(&title_canvas, title_pixels, (int)fb.width, TITLE_H,
                        (int)fb.width);
    if(seat.kbd == MX_HANDLE_INVALID && seat.mouse == MX_HANDLE_INVALID) {
        printf("compositor: no input devices\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    // The mouse's INFO (it comes with the first events) moves it to the kernel's pointer
    cx = fb.width / 2;
    cy = fb.height / 2;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].active = 0;
        clients[i].window_count = 0;
        clients[i].h = MX_HANDLE_INVALID;
        clients[i].trusted = clients[i].watch = 0;
    }
    mx_handle_t root = mx_startup_handle(0);
    if(root == MX_HANDLE_INVALID || mx_svc_register(root, GUI_SERVICE_NAME, &gui_service) != MX_OK) {
        printf("compositor: cannot register GUI service\n");
        return 1;
    }
    if(renderer_optimized)
        warm_framebuffers();
    else
        printf("compositor: framebuffer warmup skipped renderer=baseline\n");
    if(strcmp(shell, "none") != 0)
        start_program(shell, 1);
    for(int i = 0; i < nprog; i++)
        start_program(programs[i], 0);

    unsigned long start = ticks();
    unsigned long end = seconds > 0 ? start + seconds * 1000UL : 0, last = 0;
    stats.started_ms = stats.last_report_ms = start;
    int frames = 0;
    while(!quit && (end == 0 || ticks() < end)) {
        // seatd: shown again (new input descriptors) or left (stop drawing)
        int sr;
        while((sr = seat_dispatch(&seat, &se)) == 1) {
            if(se.type == SEAT_EV_ENABLE) {
                mods = keymap_release_all(&km);     // keeps the layout and the locks
                enabled = 1;
                mark_full_dirty();
            } else {
                enabled = 0;
                seat_ack_disable(&seat);
            }
        }
        if(sr < 0)
            break;
        // Level-triggered: what is ready now (an input channel seatd took away
        // is PEER_CLOSED: closed, the next ENABLE brings new ones)
        mx_waitset_t ws;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, gui_service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SERVICE);
        if(enabled && seat.kbd != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.kbd, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_KBD);
        if(enabled && seat.mouse != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat.mouse, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_MOUSE);
        if(seat_handle(&seat) != MX_HANDLE_INVALID)
            mx_waitset_add(&ws, seat_handle(&seat), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) W_SEAT);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].active)
                mx_waitset_add(&ws, clients[i].h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, (uint64_t) i);
        // At most a frame every 16 ms
        unsigned long now = ticks();
        int frame_wait = dirty && enabled;
        int timeout = frame_wait ? (now - last >= 16 ? 0 : (int) (16 - (now - last))) : 500;
        /* Retry back-pressured frame notifications promptly even without
         * another damage event; the client may have drained its channel. */
        if(frame_notifications_pending() && timeout > 4)
            timeout = 4;
        if(seat.pending)
            timeout = 0;
        mx_wait_result_t res[4 + MAX_CLIENTS];
        uint32_t nres = 0;
        uint64_t wait_start_ns = profile_now_ns();
        mx_status_t ws_st = mx_waitset_wait(&ws, MX_MSEC(timeout), res, 4 + MAX_CLIENTS, &nres);
        uint64_t wait_end_ns = profile_now_ns();
        last_wait_ns = wait_end_ns >= wait_start_ns ? wait_end_ns - wait_start_ns : 0;
        stats.wait_ns_total += last_wait_ns;
        if(last_wait_ns > stats.wait_ns_max) stats.wait_ns_max = last_wait_ns;
        stats.wait_samples++;
        if(ws_st == MX_OK) stats.wait_ready_wakes++;
        else if(ws_st == MX_ERR_TIMED_OUT) stats.wait_timeout_wakes++;
        if(frame_wait) {
            uint64_t requested_ns = (uint64_t)timeout * 1000000ULL;
            uint64_t overshoot_ns = last_wait_ns > requested_ns ? last_wait_ns - requested_ns : 0;
            stats.wait_frame_ns_total += last_wait_ns;
            stats.wait_frame_timeout_ns_total += requested_ns;
            stats.wait_frame_overshoot_ns_total += overshoot_ns;
            if(last_wait_ns > stats.wait_frame_ns_max) stats.wait_frame_ns_max = last_wait_ns;
            if(overshoot_ns > stats.wait_frame_overshoot_max) stats.wait_frame_overshoot_max = overshoot_ns;
            stats.wait_frame_samples++;
        } else {
            stats.wait_idle_ns_total += last_wait_ns;
            if(last_wait_ns > stats.wait_idle_ns_max) stats.wait_idle_ns_max = last_wait_ns;
            stats.wait_idle_samples++;
        }
        if(ws_st != MX_OK && ws_st != MX_ERR_TIMED_OUT && ws_st != MX_ERR_INTERRUPTED &&
           ws_st != MX_ERR_CANCELED)
            break;
        for(uint32_t k = 0; k < nres; k++) {
            int who = (int) (int64_t) res[k].cookie;
            if(who == W_SERVICE) {
                for(;;) {
                    mx_handle_t channel = MX_HANDLE_INVALID, subject;
                    mx_status_t st = mx_svc_accept_client(gui_service, MX_MSEC(0), &channel, &subject);
                    if(st == MX_ERR_TIMED_OUT)
                        break;
                    if(st != MX_OK) {
                        quit = 1;
                        break;
                    }
                    int slot = -1;
                    for(int i = 0; i < MAX_CLIENTS && slot < 0; i++)
                        if(!clients[i].active) slot = i;
                    // A desktop is for the programs of one subject (and the system's)
                    if(!same_subject(subject)) slot = -1;
                    if(slot < 0) {
                        mx_handle_close(channel);
                        continue;
                    }
                    clients[slot].active = 1;
                    clients[slot].window_count = 0;
                    clients[slot].h = channel;
                    clients[slot].trusted = 0;
                    clients[slot].watch = 0;
                }
                continue;
            } else if(who == W_SEAT) {
                continue;       // read at the top of the loop
            } else if(who == W_KBD) {
                read_input(&seat.kbd, 1);
            } else if(who == W_MOUSE) {
                read_input(&seat.mouse, 0);
            } else if(clients[who].active && client_request(who) < 0) {
                int c = who;
                if(drag >= 0 && wins[drag].owner == &clients[c]) drag = -1;
                if(sizing >= 0 && wins[sizing].owner == &clients[c]) sizing = -1;
                if(grab >= 0 && wins[grab].owner == &clients[c]) grab = -1;
                if(hover >= 0 && wins[hover].owner == &clients[c]) hover = -1;
                drop_client(c);
            }
        }
        // Programs we started that ended
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        now = ticks();
        if(dirty && enabled && now - last >= 16) {
            uint64_t render_start_ns = profile_now_ns();
            uint64_t precompose_ns = render_start_ns >= wait_end_ns ? render_start_ns - wait_end_ns : 0;
            stats.precompose_ns_total += precompose_ns;
            if(precompose_ns > stats.precompose_ns_max) stats.precompose_ns_max = precompose_ns;
            stats.precompose_samples++;
            uint64_t render_start = ticks();
            compositor_render_compose();
            uint64_t render_end_ns = profile_now_ns();
            uint64_t render_elapsed_ns = render_end_ns >= render_start_ns ?
                                         render_end_ns - render_start_ns : 0;
            if(render_end_ns >= render_start_ns) {
                if(last_compose_partial) stats.partial_redraw_ns += render_elapsed_ns;
                else stats.full_redraw_ns += render_elapsed_ns;
            }
            uint64_t rendered_ns = profile_now_ns();
            uint64_t rendered = ticks();
            uint64_t render_time = rendered >= render_start ? rendered - render_start : 0;
            uint64_t interval = stats.last_frame_ms && rendered >= stats.last_frame_ms ?
                                rendered - stats.last_frame_ms : 0;
            /* A slow compose (>33 ms) or a stalled frame interval (>50 ms). */
            if(render_elapsed_ns > 33000000ULL || (interval && interval > 50000000ULL)) {
                const char *cause = render_elapsed_ns > 33000000ULL ? "compose" : "frame_gap";
                printf("compositor: frame outlier cause=%s render_ns=%llu interval_ms=%llu "
                       "slowest_window_id=%u role=%d title=%.24s window_ns=%llu surface_ns=%llu "
                       "wait_ns=%llu bg_ns=%llu surfaces_ns=%llu overlays_ns=%llu present_ns=%llu\n",
                       cause, (unsigned long long)render_elapsed_ns,
                       (unsigned long long)interval,
                       last_compose_slowest_id, last_compose_slowest_role,
                       last_compose_slowest_title,
                       (unsigned long long)last_compose_slowest_ns,
                       (unsigned long long)last_compose_slowest_surface_ns,
                       (unsigned long long)last_wait_ns,
                       (unsigned long long)last_compose_background_ns,
                       (unsigned long long)last_compose_surfaces_ns,
                       (unsigned long long)last_compose_overlays_ns,
                       (unsigned long long)last_compose_present_ns);
            }
            compositor_profile_record_frame(rendered_ns, render_elapsed_ns);
            stats.frames++;
            stats.render_ms += render_time;
            if(render_time <= 1) stats.frame_le_1ms++;
            else if(render_time <= 4) stats.frame_le_4ms++;
            else if(render_time <= 8) stats.frame_le_8ms++;
            else if(render_time <= 16) stats.frame_le_16ms++;
            else if(render_time <= 33) stats.frame_le_33ms++;
            else stats.frame_gt_33ms++;
            if(stats.frames == 1 || render_time < stats.render_min_ms) stats.render_min_ms = render_time;
            if(render_time > stats.render_max_ms) stats.render_max_ms = render_time;
            if(stats.last_frame_ms) {
                stats.frame_interval_ms += interval;
                if(stats.frames == 2 || interval < stats.frame_min_ms) stats.frame_min_ms = interval;
                if(interval > stats.frame_max_ms) stats.frame_max_ms = interval;
            }
            stats.last_frame_ms = rendered;
            if(last_compose_pixels > stats.max_compose_pixels)
                stats.max_compose_pixels = last_compose_pixels;
            stats.pixels_composed += last_compose_pixels;
            stats.bytes_written += last_compose_bytes;
            frames++;
            last = rendered;
            dirty = 0;
        }
        /* Also runs on idle iterations to retry any notification that could
         * not be queued immediately after the previous composition. */
        flush_frame_notifications();
        now = ticks();
        if(now - stats.last_report_ms >= 5000 && stats.frames) {
            compositor_profile_report("periodic", now, (int)fb.width, (int)fb.height, renderer_optimized, scenegraph_enabled);
            compositor_profile_report_windows(wins, MAX_WINDOWS);
            stats.last_report_ms = now;
        }
    }

    compositor_profile_report("final", ticks(), (int)fb.width, (int)fb.height, renderer_optimized, scenegraph_enabled);
    compositor_profile_report_windows(wins, MAX_WINDOWS);
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].active)
            drop_client(i);
    // Give the started programs a moment to see the end
    for(int i = 0; i < 50; i++) {
        int status;
        if(waitpid(-1, &status, WNOHANG) < 0)
            break;
        msleep(10);
    }
    munmap(back, fb.size);
    munmap(screen, fb.size);
    seat_close(&seat);      // seatd shows the consoles again
    printf("compositor: %d frames\n", frames);
    return 0;
}
