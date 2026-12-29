/* Window management: focus, popups, dialogs, the work area, window states */

#include <string.h>
#include <errno.h>
#include <myos.h>
#include "compositor.h"

#define REACH_TITLE     48      // so much of a title bar stays in the work area
#define REACH_CONTENTS  32      // the same for windows without one

/* ------------------------------------------------------------------------- */
/* The window list (GUI_WATCH): ordinary windows only                        */
/* ------------------------------------------------------------------------- */

static int state_of(const window_t *w) {
    return (w->fullscreen ? GUI_STATE_FULLSCREEN : 0) | (w->maximized ? GUI_STATE_MAXIMIZED : 0) |
           (w->minimized ? GUI_STATE_MINIMIZED : 0) | (w->tiled ? GUI_STATE_TILED : 0);
}

static void announce_to(client_t *c, int i) {
    if(i < 0 || !c->active || !c->watch)
        return;
    const window_t *w = &desk.win[i];
    if(!w->used || w->role != GUI_ROLE_WINDOW)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW;
    m.code = w->id;
    m.value = state_of(w) | (window_owner_of(desk.focus) == i ? GUI_WIN_FOCUSED : 0) |
              (w->urgent ? GUI_WIN_URGENT : 0);
    m.x = w->x;
    m.y = w->y;
    m.w = w->w;
    m.h = w->h;
    memcpy(m.text, w->title, GUI_TITLE_LEN);
    client_send(c, &m);
}

void policy_announce(int i) {
    for(int c = 0; c < client_capacity(); c++)
        announce_to(client_at(c), i);
}

void policy_announce_all(client_t *c) {
    for(int k = 0; k < desk.count; k++)     // bottom first
        announce_to(c, desk.order[k]);
}

static void announce_gone(uint32_t id) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_WINDOW_GONE;
    m.code = id;
    for(int c = 0; c < client_capacity(); c++)
        if(client_at(c)->active && client_at(c)->watch)
            client_send(client_at(c), &m);
}

static void send_state(int i) {
    window_send_simple(&desk.win[i], GUI_STATE, 0, 0, 0, state_of(&desk.win[i]));
    policy_announce(i);
}

/* ------------------------------------------------------------------------- */
/* Focus                                                                     */
/* ------------------------------------------------------------------------- */

/*
 * The user decides which window has the keyboard. A program may take it for
 * a surface of its own only from itself, when nobody has it, or for its first
 * window if the user did nothing since it was started (so it is what they wait
 * for). The shell always may
 */
int policy_may_focus(const client_t *c) {
    if(c->trusted || desk.focus < 0 || desk.win[desk.focus].owner == c)
        return 1;
    return !c->had_window && input.pressed <= c->connected;
}

void policy_focus(int i) {
    // A window held by a dialog: the keyboard goes to the dialog
    if(i >= 0 && desk.win[i].role != GUI_ROLE_POPUP) {
        int d = window_modal(i);
        if(d >= 0)
            i = d;
    }
    int old = desk.focus;
    if(i == old)
        return;
    if(old >= 0)
        window_send_simple(&desk.win[old], GUI_FOCUS, 0, 0, 0, 0);
    desk.focus = i;
    if(i >= 0)
        window_send_simple(&desk.win[i], GUI_FOCUS, 0, 0, 0, 1);
    int previous = window_popup_root(old), current = window_popup_root(i);
    if(window_owner_of(i) >= 0)
        desk.win[window_owner_of(i)].urgent = 0;
    if(previous >= 0) {
        policy_announce(window_owner_of(previous));
        damage_window(&desk.win[previous]);
    }
    if(current >= 0 && current != previous) {
        policy_announce(window_owner_of(current));
        damage_window(&desk.win[current]);
    }
}

// The keyboard to the newest open popup, else to the top window
static void refocus(void) {
    for(int k = desk.count - 1; k >= 0; k--) {
        const window_t *w = &desk.win[desk.order[k]];
        if(w->role == GUI_ROLE_POPUP && window_shown(w)) {
            policy_focus(desk.order[k]);
            return;
        }
    }
    policy_focus(window_top());
}

// Back to the window that had the keyboard before a popup took it
static void return_focus(uint32_t id) {
    int i = window_find(id);
    if(i >= 0 && window_shown(&desk.win[i]) && window_layer(desk.win[i].role) != LAYER_PANEL &&
       window_layer(desk.win[i].role) != LAYER_DESKTOP)
        policy_focus(i);
    else
        refocus();
}

void policy_attention(int i) {
    i = window_owner_of(i);
    if(i < 0 || desk.win[i].urgent || window_owner_of(desk.focus) == i)
        return;
    desk.win[i].urgent = 1;
    policy_announce(i);
}

/* ------------------------------------------------------------------------- */
/* Stacking                                                                  */
/* ------------------------------------------------------------------------- */

static void raise_one(int i) {
    if(window_order_pos(i) == desk.count - 1)
        return;
    int fullscreen = window_fullscreen_on_top();
    window_order_remove(i);
    window_order_append(i);
    if(fullscreen != window_fullscreen_on_top())
        damage_all();
    else
        damage_window(&desk.win[i]);
}

void policy_raise(int i) {
    if(!window_framed(&desk.win[i])) {
        raise_one(i);
        return;
    }
    // A window or dialog with its whole group of dialogs, their order kept
    int root = window_dialog_root(i), group[MAX_WINDOWS], n = 0;
    for(int k = 0; k < desk.count; k++)
        if(desk.order[k] != root && window_dialog_root(desk.order[k]) == root)
            group[n++] = desk.order[k];
    raise_one(root);
    for(int k = 0; k < n; k++)
        raise_one(group[k]);
}

void policy_place_behind(int i) {
    int pos = -1;
    window_order_remove(i);
    if(desk.win[i].role == GUI_ROLE_DIALOG) {   // right above its window and the dialogs there
        int root = window_dialog_root(i);
        for(int k = 0; k < desk.count; k++)
            if(window_dialog_root(desk.order[k]) == root)
                pos = k + 1;
    } else {                                    // below the window in use
        int top = window_owner_of(desk.focus);
        if(top >= 0 && desk.win[top].role == GUI_ROLE_WINDOW)
            pos = window_order_pos(top);
    }
    window_order_place(i, pos < 0 ? desk.count : pos);
}

/* ------------------------------------------------------------------------- */
/* Popups                                                                    */
/* ------------------------------------------------------------------------- */

static void dismiss_tree(int i) {
    window_t *w = &desk.win[i];
    w->dismissed = 1;
    window_send_simple(w, GUI_POPUP_DONE, 0, 0, 0, 0);
    input_forget_window(i);
    for(int k = 0; k < desk.capacity; k++)
        if(desk.win[k].used && desk.win[k].role == GUI_ROLE_POPUP && desk.win[k].parent == i &&
           !desk.win[k].dismissed)
            dismiss_tree(k);
}

/**
 * Popup i is not shown any more (a press outside, its parent changed or went):
 * the client gets GUI_POPUP_DONE and destroys it. Its own popups go with it,
 * the keyboard returns to where it was before the first of them
 */
void policy_dismiss(int i) {
    window_t *w = &desk.win[i];
    if(w->role != GUI_ROLE_POPUP || w->dismissed)
        return;
    dismiss_tree(i);
    damage_all();
    if(desk.focus >= 0 && window_popup_of(i, desk.focus))
        return_focus(w->ret_focus);
}

void policy_dismiss_children(int i) {
    for(int k = 0; k < desk.capacity; k++)
        if(desk.win[k].used && desk.win[k].role == GUI_ROLE_POPUP && desk.win[k].parent == i)
            policy_dismiss(k);
}

void policy_dismiss_unrelated(int i) {
    int owner = window_owner_of(i);
    for(int k = 0; k < desk.capacity; k++)
        if(desk.win[k].used && desk.win[k].role == GUI_ROLE_POPUP && window_owner_of(k) != owner)
            policy_dismiss(k);
}

/* ------------------------------------------------------------------------- */
/* Panels and the work area                                                  */
/* ------------------------------------------------------------------------- */

// The edge whose zone a panel keeps free: anchored to it and not to the opposite one
int policy_panel_edge(int a) {
    if((a & GUI_EDGE_TOP) && !(a & GUI_EDGE_BOTTOM)) return GUI_EDGE_TOP;
    if((a & GUI_EDGE_BOTTOM) && !(a & GUI_EDGE_TOP)) return GUI_EDGE_BOTTOM;
    if((a & GUI_EDGE_LEFT) && !(a & GUI_EDGE_RIGHT)) return GUI_EDGE_LEFT;
    if((a & GUI_EDGE_RIGHT) && !(a & GUI_EDGE_LEFT)) return GUI_EDGE_RIGHT;
    return 0;
}

// Anchored to both opposite edges: as long as the screen
void policy_panel_size(int a, int *w, int *h) {
    if((a & GUI_EDGE_LEFT) && (a & GUI_EDGE_RIGHT))
        *w = SCREEN_W;
    if((a & GUI_EDGE_TOP) && (a & GUI_EDGE_BOTTOM))
        *h = SCREEN_H;
}

// At its edges, centered along the free direction
void policy_panel_place(window_t *p, int w, int h) {
    int a = p->anchor;
    p->x = (a & GUI_EDGE_LEFT) ? 0 : (a & GUI_EDGE_RIGHT) ? SCREEN_W - w : (SCREEN_W - w) / 2;
    p->y = (a & GUI_EDGE_TOP) ? 0 : (a & GUI_EDGE_BOTTOM) ? SCREEN_H - h : (SCREEN_H - h) / 2;
}

void policy_clamp_popup(window_t *w) {
    if(w->x + w->w > SCREEN_W) w->x = SCREEN_W - w->w;
    if(w->y + w->h > SCREEN_H) w->y = SCREEN_H - w->h;
    if(w->x < 0) w->x = 0;
    if(w->y < 0) w->y = 0;
}

void policy_keep_reachable(window_t *w) {
    gui_rect_t a = desk.work;
    int title = window_decorated(w);
    int need = title ? REACH_TITLE : REACH_CONTENTS;
    int nx = need < w->w ? need : w->w, ny = need < w->h ? need : w->h;
    w->x = clamp_int(w->x, a.x + nx - w->w, a.x + a.w - nx);
    if(title)
        w->y = clamp_int(w->y, a.y + TITLE_H, a.y + a.h);
    else
        w->y = clamp_int(w->y, a.y + ny - w->h, a.y + a.h - ny);
}

void policy_keep_inside(window_t *w) {
    gui_rect_t a = desk.work;
    int border = window_decorated(w) ? BORDER : 0, title = border ? TITLE_H + BORDER : 0;
    int x = a.x + a.w - border - w->w, y = a.y + a.h - border - w->h;
    w->x = w->x > x ? x : w->x;
    w->y = w->y > y ? y : w->y;
    if(w->x < a.x + border) w->x = a.x + border;
    if(w->y < a.y + title) w->y = a.y + title;
}

// Where a maximized window goes: its contents inside the work area
static gui_rect_t max_box(const window_t *w) {
    return snap_contents(desk.work, GUI_MANAGE_MAXIMIZE, !(w->flags & GUI_FLAG_NODECOR));
}

static gui_rect_t tile_box(const window_t *w, int action) {
    return snap_contents(desk.work, action, !(w->flags & GUI_FLAG_NODECOR));
}

static void placement_resize(window_t *w, int width, int height) {
    w->placement_pending = 1;
    window_send_resize(w, width, height);
}

/**
 * The work area after a panel came, went or changed: maximized windows follow
 * it, the others stay in reach
 */
void policy_workarea(void) {
    int zone[GUI_EDGE_RIGHT + 1] = {0};
    for(int i = 0; i < desk.capacity; i++) {
        const window_t *p = &desk.win[i];
        int e = p->used && p->role == GUI_ROLE_PANEL ? policy_panel_edge(p->anchor) : 0;
        if(e && p->exclusive > zone[e])
            zone[e] = p->exclusive;
    }
    gui_rect_t a = { zone[GUI_EDGE_LEFT], zone[GUI_EDGE_TOP],
                     SCREEN_W - zone[GUI_EDGE_LEFT] - zone[GUI_EDGE_RIGHT],
                     SCREEN_H - zone[GUI_EDGE_TOP] - zone[GUI_EDGE_BOTTOM] };
    if(a.w < 64 || a.h < 64)    // panels that leave nothing: ignore their zones
        a = (gui_rect_t){0, 0, SCREEN_W, SCREEN_H};
    if(memcmp(&a, &desk.work, sizeof(a)) == 0)
        return;
    /* A pending snap preview used the old work area. Cancel that drag. */
    if(input.drag >= 0) input_forget_window(input.drag);
    if(input.sizing>=0) input_forget_window(input.sizing);
    desk.work = a;
    for(int i = 0; i < desk.capacity; i++) {
        window_t *w = &desk.win[i];
        if(!w->used || !window_framed(w))
            continue;
        if(!w->maximized && !w->tiled) {
            if(!w->fullscreen) {
                window_resize_cancel_anchor(w);
                policy_keep_reachable(w);
            }
            policy_announce(i);
            continue;
        }
        gui_rect_t r = w->tiled ? tile_box(w, w->tiled) : max_box(w);
        if(w->fullscreen) {     // back to this when it leaves the full screen
            w->saved_x = r.x;
            w->saved_y = r.y;
            w->saved_w = r.w;
            w->saved_h = r.h;
            continue;
        }
        w->x = r.x;
        w->y = r.y;
        placement_resize(w, r.w, r.h);
        policy_announce(i);
    }
    damage_all();
}

/* ------------------------------------------------------------------------- */
/* Window states                                                             */
/* ------------------------------------------------------------------------- */

/**
 * The whole screen for window i (on), or its window back (off). The client
 * gets GUI_STATE, then GUI_RESIZE: it answers with a buffer of that size
 */
void policy_fullscreen(int i, int on) {
    window_t *w = &desk.win[i];
    if(on == w->fullscreen || w->role != GUI_ROLE_WINDOW)
        return;
    int width, height;
    policy_dismiss_children(i);
    if(on) {
        w->saved_x = w->x;
        w->saved_y = w->y;
        w->saved_w = w->want_w;
        w->saved_h = w->want_h;
        w->x = w->y = 0;
        width = SCREEN_W;
        height = SCREEN_H;
        if(policy_may_focus(w->owner)) {
            policy_dismiss_unrelated(i);
            w->minimized = 0;
            policy_raise(i);
            policy_focus(i);
        } else
            policy_attention(i);
    } else {
        w->x = w->saved_x;
        w->y = w->saved_y;
        width = w->saved_w;
        height = w->saved_h;
    }
    w->fullscreen = on;
    input_forget_window(i);
    send_state(i);
    placement_resize(w, width, height);
    damage_all();
}

/**
 * The work area for window i (on), or its size and place before (off):
 * GUI_STATE, then GUI_RESIZE like policy_fullscreen
 */
void policy_maximize(int i, int on) {
    window_t *w = &desk.win[i];
    if(on == w->maximized || !window_resizable(w) || w->fullscreen)
        return;
    gui_rect_t r;
    policy_dismiss_children(i);
    if(on) {
        if(!w->tiled) {
            w->max_x = w->x;
            w->max_y = w->y;
            w->max_w = w->want_w;
            w->max_h = w->want_h;
        }
        w->tiled = 0;
        r = max_box(w);
    } else
        r = (gui_rect_t){w->max_x, w->max_y, w->max_w, w->max_h};
    w->x = r.x;
    w->y = r.y;
    w->maximized = on;
    input_forget_window(i);
    send_state(i);
    placement_resize(w, r.w, r.h);
    damage_all();
}

int policy_tile(int i, int action) {
    if(action < GUI_MANAGE_TILE_LEFT || action > GUI_MANAGE_TILE_BOTTOM_RIGHT) return EINVAL;
    if(i < 0 || i >= desk.capacity) return EINVAL;
    window_t *w = &desk.win[i];
    if(!w->used || w->role != GUI_ROLE_WINDOW || !window_resizable(w) ||
       w->fullscreen || window_modal(i) >= 0) return EPERM;
    gui_rect_t r = tile_box(w, action);
    if(r.w < 64 || r.h < 32) return EINVAL;
    if(w->tiled == action) return 0;
    policy_dismiss_children(i);
    if(!w->tiled && !w->maximized) {
        w->max_x = w->x; w->max_y = w->y;
        w->max_w = w->want_w; w->max_h = w->want_h;
    }
    w->maximized = 0;
    w->tiled = action;
    w->x = r.x; w->y = r.y;
    input_forget_window(i);
    send_state(i);
    placement_resize(w, r.w, r.h);
    damage_all();
    return 0;
}

void policy_restore(int i) {
    window_t *w = &desk.win[i];
    if(w->fullscreen) return;
    if(w->maximized) {
        policy_maximize(i, 0);
        return;
    }
    if(!w->tiled) return;
    policy_dismiss_children(i);
    w->x = w->max_x; w->y = w->max_y;
    w->tiled = 0;
    /* Reachability must be computed using the restored dimensions rather
     * than the old front buffer (which remains valid until the next commit). */
    window_t geometry = *w;
    geometry.w = w->max_w; geometry.h = w->max_h;
    policy_keep_reachable(&geometry);
    w->x = geometry.x; w->y = geometry.y;
    input_forget_window(i);
    send_state(i);
    placement_resize(w, w->max_w, w->max_h);
    damage_all();
}

void policy_minimize(int i, int on) {
    window_t *w = &desk.win[i];
    if(on == w->minimized || w->role != GUI_ROLE_WINDOW)
        return;
    if(on) {
        for(int k = 0; k < desk.capacity; k++)
            if(desk.win[k].used && window_dialog_root(k) == i) {
                policy_dismiss_children(k);
                input_forget_window(k);
            }
    }
    w->minimized = on;
    if(on && window_owner_of(desk.focus) == i)
        refocus();
    send_state(i);
    damage_all();
}

void policy_activate(int i) {
    policy_dismiss_unrelated(i);
    policy_minimize(i, 0);
    policy_raise(i);
    policy_focus(i);
}

void policy_remove(int i) {
    window_t *w = &desk.win[i];
    drag_forget_window(w->id);
    policy_dismiss_children(i);
    int role = w->role, parent = w->parent, focused = desk.focus == i;
    uint32_t id = w->id, ret = w->ret_focus;
    int orphans[MAX_WINDOWS], norphans = 0;
    for(int k = 0; k < desk.capacity; k++) {
        window_t *child = &desk.win[k];
        if(!child->used || child->parent != i)
            continue;
        if(child->role == GUI_ROLE_SUBSURFACE) {
            policy_remove(k);
            continue;
        }
        child->parent = -1;
        if(child->role == GUI_ROLE_DIALOG) {    // left alone: a window of its own
            child->role = GUI_ROLE_WINDOW;
            orphans[norphans++] = k;
        }
    }
    input_forget_window(i);
    if(w->owner) {
        w->owner->windows--;
        client_forget_window(w->owner, id);
    }
    for(int b = 0; b < GUI_BUFFERS; b++)
        buffer_unmap(&w->buf[b]);
    window_order_remove(i);
    scene_window_destroy(i);
    memset(w, 0, sizeof(*w));
    if(focused) {
        desk.focus = -1;
        if(role == GUI_ROLE_POPUP)
            return_focus(ret);
        else if(role == GUI_ROLE_DIALOG && parent >= 0 && window_shown(&desk.win[parent]))
            policy_focus(parent);           // (or its next dialog)
        else
            refocus();
    }
    if(role == GUI_ROLE_WINDOW)
        announce_gone(id);
    for(int k = 0; k < norphans; k++)
        policy_announce(orphans[k]);
    if(role == GUI_ROLE_PANEL)
        policy_workarea();
    damage_all();
}
