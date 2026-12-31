/* The protocol (lib/libgui/include/gui.h): what the messages of a client do */

#include <errno.h>
#include <string.h>
#include "compositor.h"

#define BATCH       32      // requests of one client before the others' turn
#define EDGES       (GUI_EDGE_TOP | GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT)

static void set_title(window_t *w, const gui_msg_t *m) {
    memcpy(w->title, m->text, GUI_TITLE_LEN);
    w->title[GUI_TITLE_LEN - 1] = 0;
}

static int valid_size(int w, int h) {
    return w > 0 && h > 0 && w <= GUI_MAX_W && h <= GUI_MAX_H;
}

// May client c make a surface of this role now, and below which one
static int check_role(const client_t *c, const gui_msg_t *m, int *parent) {
    *parent = -1;
    switch(m->value) {
        case GUI_ROLE_WINDOW:
            return 0;
        case GUI_ROLE_SUBSURFACE:
            *parent = window_find_of(c, m->ch);
            if(*parent < 0 || m->x < -GUI_MAX_W || m->x > GUI_MAX_W ||
               m->y < -GUI_MAX_H || m->y > GUI_MAX_H)
                return EINVAL;
            return 0;
        case GUI_ROLE_DESKTOP:
            if(!c->trusted)
                return EPERM;
            if(m->w != SCREEN_W || m->h != SCREEN_H)
                return EINVAL;
            for(int k = 0; k < desk.capacity; k++)
                if(desk.win[k].used && desk.win[k].role == GUI_ROLE_DESKTOP)
                    return EBUSY;
            return 0;
        case GUI_ROLE_PANEL:
            if(!c->trusted)
                return EPERM;       // only the shell the compositor started
            return (m->x & EDGES) ? 0 : EINVAL;
        case GUI_ROLE_POPUP:        // of one of its own surfaces, shown
        case GUI_ROLE_DIALOG:       // of its own window or dialog
            *parent = window_find_of(c, m->ch);
            if(*parent < 0 || desk.win[*parent].role == GUI_ROLE_SUBSURFACE || !window_shown(&desk.win[*parent]))
                return EINVAL;
            if(m->value == GUI_ROLE_DIALOG)
                return window_framed(&desk.win[*parent]) ? 0 : EINVAL;
            // It takes the keyboard: not from another program's window
            return c->trusted || desk.focus < 0 || desk.win[desk.focus].owner == c ? 0 : EPERM;
        default:
            return EINVAL;
    }
}

// Where a new window goes; want_w, want_h: the size a panel gets
static void place(window_t *w, const gui_msg_t *m) {
    gui_rect_t a = desk.work;
    const window_t *p = w->parent >= 0 ? &desk.win[w->parent] : NULL;
    switch(w->role) {
        case GUI_ROLE_PANEL: {
            w->anchor = m->x & EDGES;
            int dim = (policy_panel_edge(w->anchor) & (GUI_EDGE_TOP | GUI_EDGE_BOTTOM)) ? SCREEN_H : SCREEN_W;
            w->exclusive = clamp_int(m->y, 0, dim / 2);
            policy_panel_size(w->anchor, &w->want_w, &w->want_h);
            policy_panel_place(w, w->want_w, w->want_h);
            break;
        }
        case GUI_ROLE_SUBSURFACE:
            w->x = m->x;
            w->y = m->y;
            break;
        case GUI_ROLE_POPUP:
            w->x = clamp_int((int64_t) p->x + m->x, 0, SCREEN_W);
            w->y = clamp_int((int64_t) p->y + m->y, 0, SCREEN_H);
            policy_clamp_popup(w);
            break;
        case GUI_ROLE_DIALOG:       // over the middle of its window, inside the work area
            w->x = p->x + (p->w - w->w) / 2;
            w->y = p->y + (p->h - w->h) / 3;
            if(w->x + w->w > a.x + a.w) w->x = a.x + a.w - w->w;
            if(w->y + w->h > a.y + a.h) w->y = a.y + a.h - w->h;
            if(w->x < a.x) w->x = a.x;
            if(w->y < a.y + TITLE_H) w->y = a.y + TITLE_H;
            break;
        case GUI_ROLE_WINDOW: {     // cascade from the top left of the work area, inside it
            int k = (w->id - 1) % 8;
            w->x = a.x + 60 + k * 48;
            w->y = a.y + 60 + TITLE_H + k * 40;
            if(w->x + w->w > a.x + a.w)
                w->x = a.w > w->w ? a.x + a.w - w->w : a.x;
            if(w->y + w->h > a.y + a.h)
                w->y = a.h > w->h + TITLE_H ? a.y + a.h - w->h : a.y + TITLE_H;
            break;
        }
    }
}

// GUI_CREATE: 0, or an errno for GUI_ERROR
static int create(client_t *c, const gui_msg_t *m, mx_handle_t surface) {
    int parent;
    if(!valid_size(m->w, m->h))
        return EINVAL;
    if((m->code & GUI_FLAG_CONFIGURE_SERIAL) && m->value == GUI_ROLE_SUBSURFACE)
        return EINVAL;
    int err = check_role(c, m, &parent);
    if(err)
        return err;
    if(parent>=0 && desk.win[parent].affine_set) return EBUSY;
    if(!c->trusted && (c->windows >= CLIENT_WINDOWS ||
                       desk.count >= MAX_WINDOWS - SHELL_WINDOWS))
        return ENOMEM;
    err = buffer_budget_check(c, NULL, m->w, m->h);
    if(err) return err;
    int slot = window_alloc();
    if(slot < 0) return ENOMEM;
    buffer_t buf;
    err = buffer_map(surface, m->w, m->h, 0, &buf);
    if(err)
        return err;
    window_t *w = &desk.win[slot];
    *w = (window_t){ .used = 1, .id = window_next_id(), .owner = c, .role = m->value, .front = -1,
                     .w = m->w, .h = m->h, .want_w = m->w, .want_h = m->h, .flags = m->code,
                     .parent = parent, .buf[0] = buf };
    c->windows++;
    set_title(w, m);
    place(w, m);
    int focus = policy_may_focus(c);
    if(w->role == GUI_ROLE_POPUP)
        w->ret_focus = desk.focus >= 0 ? desk.win[desk.focus].id : 0;
    window_order_append(slot);

    gui_msg_t a;
    memset(&a, 0, sizeof(a));
    a.type = GUI_CREATED;
    a.x = w->x;
    a.y = w->y;
    a.w = w->want_w;
    a.h = w->want_h;
    window_send(w, &a);
    if(w->want_w != w->w || w->want_h != w->h)
        window_send_resize(w, w->want_w, w->want_h);

    if(w->role == GUI_ROLE_PANEL) {
        policy_workarea();
    } else if(w->role != GUI_ROLE_DESKTOP && w->role != GUI_ROLE_SUBSURFACE) {
        if(w->role == GUI_ROLE_DIALOG)
            policy_dismiss_children(parent);
        if(focus) {
            policy_dismiss_unrelated(slot);
            if(w->role == GUI_ROLE_DIALOG)
                policy_raise(slot);         // with its window
            policy_focus(slot);             // a popup has the keyboard while it is open
        } else {
            policy_place_behind(slot);
            policy_attention(slot);
        }
    }
    if(w->role == GUI_ROLE_WINDOW) {
        c->had_window = 1;
        policy_announce(slot);
    }
    damage_all();
    return 0;
}

// GUI_BUFFER: a new buffer for a place that isn't on the screen
static int attach(window_t *w, const gui_msg_t *m, mx_handle_t surface) {
    if(m->value < 0 || m->value >= GUI_BUFFERS || !valid_size(m->w, m->h) ||
       (w->role == GUI_ROLE_DESKTOP && (m->w != SCREEN_W || m->h != SCREEN_H)))
        return EINVAL;
    if(m->value == w->front)
        return EBUSY;
    int err = buffer_budget_check(w->owner, &w->buf[m->value], m->w, m->h);
    if(err) return err;
    buffer_t buf;
    err = buffer_map(surface, m->w, m->h, 0, &buf);
    if(err)
        return err;
    buffer_unmap(&w->buf[m->value]);
    w->buf[m->value] = buf;
    return 0;
}

// GUI_DAMAGE: buffer m->value has the contents now; what changed in it
static int commit(int i, const gui_msg_t *m) {
    window_t *w = &desk.win[i];
    if(m->value < 0 || m->value >= GUI_BUFFERS || !w->buf[m->value].pixels)
        return EINVAL;
    const buffer_t *b = &w->buf[m->value];
    int whole = w->front < 0 || b->w != w->w || b->h != w->h;
    int own_size = b->w != w->want_w || b->h != w->want_h;
    int pending = (w->flags & GUI_FLAG_CONFIGURE_SERIAL) &&
                  w->configure_serial != w->configure_applied;
    int managed = w->tiled || w->maximized || w->fullscreen || w->placement_pending || pending || w->resize_edges;
    int matched=!own_size && (!pending || w->configure_acked == w->configure_serial);
    if(matched) {
        if(pending) w->configure_applied = w->configure_serial;
        w->placement_pending = 0;
    }
    if(whole) {
        if(input.sizing == i)
            input_damage_outline();
        damage_window(w);
        if(b->w != w->w || b->h != w->h) {
            window_resize_commit(w,b->w,b->h);
            w->w = b->w;
            w->h = b->h;
            if(w->viewport.w && ((int64_t)w->viewport.x+w->viewport.w > w->w ||
                                 (int64_t)w->viewport.y+w->viewport.h > w->h))
                w->viewport = (gui_rect_t){0};
            /* Display late buffers, but retain the most recent managed target. */
            if(!managed) { w->want_w = b->w; w->want_h = b->h; }
            if(w->role == GUI_ROLE_PANEL)
                policy_panel_place(w, w->w, w->h);
            else if(w->role == GUI_ROLE_POPUP)
                policy_clamp_popup(w);
            else if(window_framed(w) && !w->fullscreen && !w->maximized && !w->tiled) {
                if(!managed) {
                    if(own_size) policy_keep_inside(w);
                    policy_keep_reachable(w);
                }
            }
            policy_announce(i);
        }
    }
    if(matched) window_resize_cancel_anchor(w);
    int old_front = w->front;
    uint32_t old_serial = w->serial;
    w->front = m->value;
    w->serial = m->ch;
    /* The device frontend retires each submission before dispatch resumes.
     * Thus no CPU or GPU operation can still read the previous slot. */
    if(w->release_events && old_front >= 0 && old_front != w->front) {
        gui_msg_t release = {.type=GUI_BUFFER_RELEASE,.value=old_front,.ch=old_serial};
        window_send(w, &release);
    }
    w->frame_wanted = 1;
    if(whole) {
        damage_window(w);
        if(input.sizing == i)
            input_damage_outline();
        return 0;
    }
    for(unsigned n = 0; n < m->code && n < GUI_DAMAGE_MAX; n++) {
        gui_damage_rect_t r = m->regions[n];
        int x1 = r.x + r.w < w->w ? r.x + r.w : w->w, y1 = r.y + r.h < w->h ? r.y + r.h : w->h;
        if(r.x < x1 && r.y < y1)
            damage_contents(i, (gui_rect_t){r.x, r.y, x1 - r.x, y1 - r.y});
    }
    return 0;
}

static int move(int i, const gui_msg_t *m) {
    window_t *w = &desk.win[i];
    if(!window_framed(w) || w->fullscreen || w->maximized || w->tiled)
        return EPERM;
    if(input.sizing == i)
        input_damage_outline();
    damage_window(w);
    policy_dismiss_children(i);
    window_resize_cancel_anchor(w);
    w->x = m->x;
    w->y = m->y;
    policy_keep_reachable(w);
    policy_announce(i);
    damage_window(w);
    if(input.sizing == i)
        input_damage_outline();
    w->frame_wanted = 1;
    return 0;
}

// GUI_MANAGE: on any window for the shell, on its own ones for the others
static int manage(client_t *c, const gui_msg_t *m) {
    int i = window_find(m->code);
    if(i < 0 || desk.win[i].role != GUI_ROLE_WINDOW)
        return ENOENT;
    if(!c->trusted && desk.win[i].owner != c)
        return EPERM;
    switch(m->value) {
        case GUI_MANAGE_ACTIVATE:
            if(policy_may_focus(c))
                policy_activate(i);
            else
                policy_attention(i);
            return 0;
        case GUI_MANAGE_MINIMIZE:
            policy_minimize(i, 1);
            return 0;
        case GUI_MANAGE_TILE_LEFT:
        case GUI_MANAGE_TILE_RIGHT:
        case GUI_MANAGE_TILE_TOP_LEFT:
        case GUI_MANAGE_TILE_TOP_RIGHT:
        case GUI_MANAGE_TILE_BOTTOM_LEFT:
        case GUI_MANAGE_TILE_BOTTOM_RIGHT:
            return policy_tile(i, m->value);
        case GUI_MANAGE_MAXIMIZE:
            if(!window_resizable(&desk.win[i]) || desk.win[i].fullscreen || window_modal(i) >= 0) return EPERM;
            policy_maximize(i, 1);
            return 0;
        case GUI_MANAGE_RESTORE:
            if(desk.win[i].fullscreen || window_modal(i) >= 0) return EPERM;
            policy_restore(i);
            return 0;
        case GUI_MANAGE_CLOSE:
            if(window_modal(i) >= 0)
                policy_activate(i);     // its dialog first
            else
                window_send_simple(&desk.win[i], GUI_CLOSE, 0, 0, 0, 0);
            return 0;
        default:
            return EINVAL;
    }
}

// Requests about the whole session, not a window
static int session_request(client_t *c, const gui_msg_t *m) {
    if(m->type == GUI_MANAGE)
        return manage(c, m);
    if(!c->trusted)
        return EPERM;
    if(m->type == GUI_WATCH) {
        c->watch = m->value != 0;
        policy_announce_all(c);
        input_announce_layout(c);
        return 0;
    }
    if(m->type == GUI_QUIT) {
        input.quit = 1;
        return 0;
    }
    if(keymap_set_group(&input.keymap, (int) m->code) < 0)
        return EINVAL;
    if(input.keymap.changed) {
        input.keymap.changed = 0;
        input_announce_layout(NULL);
    }
    return 0;
}

// GUI_CAPTURE: that part of the screen into the client's Surface
static int capture(client_t *c, const gui_msg_t *m, mx_handle_t surface) {
    if(!valid_size(m->w, m->h) || m->x < 0 || m->y < 0 || m->x > SCREEN_W - m->w || m->y > SCREEN_H - m->h)
        return EINVAL;
    buffer_t buf;
    int err = buffer_map(surface, m->w, m->h, 1, &buf);
    if(err)
        return err;
    int result=render_capture((gui_rect_t){m->x, m->y, m->w, m->h}, buf.pixels);
    buffer_unmap(&buf);
    if(result<0) return -result;
    gui_msg_t a;
    memset(&a, 0, sizeof(a));
    a.type = GUI_CAPTURED;
    client_send(c, &a);
    return 0;
}

/* Validate the whole transaction before changing any state. No allocation or
 * fallible operations in the apply phase; all changes share one composition. */
int request_scene_apply(client_t *c, const gui_msg_t *m) {
    int indices[GUI_SCENE_MAX];
    if(!m->code || m->code > GUI_SCENE_MAX)
        return EINVAL;
    for(unsigned n = 0; n < m->code; n++) {
        const gui_scene_change_t *v = &m->scene_changes[n];
        int i = window_find_of(c, v->win);
        if(i < 0) return ENOENT;
        for(unsigned k = 0; k < n; k++)
            if(indices[k] == i) return EINVAL;
        indices[n] = i;
        const window_t *w = &desk.win[i];
        if(!v->flags || (v->flags & ~(GUI_SCENE_VISUAL | GUI_SCENE_BUFFER)))
            return EINVAL;
        if(v->flags & GUI_SCENE_VISUAL) {
            if(v->transform > GUI_TRANSFORM_270 ||
               v->x < -GUI_MAX_W || v->x > GUI_MAX_W || v->y < -GUI_MAX_H || v->y > GUI_MAX_H ||
               v->w > GUI_MAX_W || v->h > GUI_MAX_H || (!!v->w != !!v->h))
                return EINVAL;
            if(w->role != GUI_ROLE_SUBSURFACE &&
               (v->x || v->y || v->w || v->h || v->transform))
                return EINVAL;
        }
        if(v->flags & GUI_SCENE_BUFFER) {
            if(v->slot >= GUI_BUFFERS || !w->buf[v->slot].pixels)
                return EINVAL;
            if(v->slot == w->front || w->frame_wanted)
                return EBUSY;
        }
    }
    // All validation is complete. No rendering or client dispatch can run
    // between these updates: the event loop is single-threaded.
    // A child-only transaction affects only the old and new subtree bounds.
    // Root changes can affect policy and visibility across the desktop; keep
    // the conservative full repaint for those.
    int children_only = 1;
    for(unsigned n = 0; n < m->code; n++)
        if(desk.win[indices[n]].role != GUI_ROLE_SUBSURFACE)
            children_only = 0;
    if(children_only)
        for(unsigned n = 0; n < m->code; n++)
            damage_window(&desk.win[indices[n]]);
    for(unsigned n = 0; n < m->code; n++) {
        window_t *w = &desk.win[indices[n]];
        const gui_scene_change_t *v = &m->scene_changes[n];
        if(v->flags & GUI_SCENE_VISUAL) {
            animation_cancel(w);
            w->opacity_set = 1;
            w->opacity = v->opacity;
            if(w->role == GUI_ROLE_SUBSURFACE) {
                w->x = v->x; w->y = v->y;
                w->dst_w = v->w; w->dst_h = v->h;
                w->transform = v->transform;
            }
        }
        if(v->flags & GUI_SCENE_BUFFER) {
            const buffer_t *buf = &w->buf[v->slot];
            gui_msg_t update = {.type=GUI_DAMAGE,.value=v->slot,.ch=v->serial,.code=1};
            update.regions[0] = (gui_damage_rect_t){0,0,buf->w,buf->h};
            // commit() can only reject an invalid or unmapped slot, checked above.
            (void)commit(indices[n], &update);
        }
    }
    if(children_only) {
        for(unsigned n = 0; n < m->code; n++)
            damage_window(&desk.win[indices[n]]);
    } else damage_all();
    gui_msg_t a = {.type = GUI_SCENE_APPLIED};
    client_send(c, &a);
    return 0;
}

static int window_request(int i, const gui_msg_t *m, mx_handle_t surface) {
    window_t *w = &desk.win[i];
    if(w->role == GUI_ROLE_SUBSURFACE && m->type != GUI_BUFFER &&
       m->type != GUI_DAMAGE && m->type != GUI_DESTROY && m->type != GUI_BUFFER_CHECKED)
        return EPERM;
    switch(m->type) {
        case GUI_DRAG_START:
            return drag_start(w->owner, i, m, surface);
        case GUI_DRAG_ANSWER:
            return drag_answer(i, m);
        case GUI_DRAG_FINISH:
            return drag_finish(i, m);
        case GUI_BUFFER:
            return attach(w, m, surface);
        case GUI_BUFFER_CHECKED: {
            int err = attach(w, m, surface);
            if(!err) {
                gui_msg_t a = {.type=GUI_BUFFER_READY,.value=m->value};
                window_send(w, &a);
            }
            return err;
        }
        case GUI_SUBSCRIBE_METRICS:
            if(w->role!=GUI_ROLE_WINDOW&&w->role!=GUI_ROLE_DIALOG)return EPERM;
            if(m->value!=0&&m->value!=1)return EINVAL;
            w->metrics_subscribed=1;
            window_send_metrics(w,1);
            w->metrics_subscribed=m->value;
            return 0;
        case GUI_DAMAGE:
            return commit(i, m);
        case GUI_MOVE:
            return move(i, m);
        case GUI_TITLE:
            set_title(w, m);
            policy_announce(i);
            damage_window(w);
            return 0;
        case GUI_DESTROY:
            policy_remove(i);
            return 0;
        case GUI_FULLSCREEN:
            policy_fullscreen(i, m->value != 0);
            return 0;
        case GUI_MAXIMIZE:
            policy_maximize(i, m->value != 0);
            return 0;
        case GUI_POINTER:
            w->no_pointer = m->value == 0;
            damage_pointer(input.x, input.y);
            return 0;
        default:
            return EINVAL;
    }
}

int request_buffer_release(client_t *c, const gui_msg_t *m) {
    int i = window_find_of(c, m->win);
    if(i < 0) return ENOENT;
    desk.win[i].release_events = 1;
    gui_msg_t answer = {.type=GUI_BUFFER_RELEASE_READY};
    window_send(&desk.win[i], &answer);
    return 0;
}

int request_ack_configure(client_t *c, const gui_msg_t *m) {
    int i = window_find_of(c, m->win);
    if(i < 0) return ENOENT;
    window_t *w = &desk.win[i];
    if(!(w->flags & GUI_FLAG_CONFIGURE_SERIAL)) return ENOTSUP;
    if(!m->ch) return EINVAL;
    if(m->ch != w->configure_serial) return EAGAIN;
    w->configure_acked = m->ch;
    gui_msg_t answer = {.type=GUI_CONFIGURE_ACKED,.ch=m->ch};
    window_send(w, &answer);
    return 0;
}

static void hello(client_t *c, const gui_msg_t *m) {
    gui_msg_t a;
    if(m->code != GUI_PROTOCOL_VERSION) {
        client_send_error(c, EPROTONOSUPPORT, GUI_HELLO, 0, 0);
        c->dead = 1;
        return;
    }
    c->hello = 1;
    memset(&a, 0, sizeof(a));
    a.type = GUI_WELCOME;
    a.code = GUI_PROTOCOL_VERSION;
    a.mods = GUI_FEATURE_SCENE | GUI_FEATURE_WINDOW_TILE | GUI_FEATURE_REGIONS | GUI_FEATURE_BUFFER_RELEASE | GUI_FEATURE_CONFIGURE_SERIAL | GUI_FEATURE_VIEWPORT | GUI_FEATURE_SURFACE_FILTER | GUI_FEATURE_AFFINE | GUI_FEATURE_ANIMATION | GUI_FEATURE_WINDOW_METRICS;
    a.w = SCREEN_W;
    a.h = SCREEN_H;
    client_send(c, &a);
}

// handle: what came with it, a Surface or a VMO
static void request(client_t *c, const gui_msg_t *m, mx_handle_t handle) {
    int err, i = 0;
    switch(m->type) {
        case GUI_HELLO:
            hello(c, m);
            return;
        case GUI_SCENE_APPLY:
            err = request_scene_apply(c, m);
            break;
        case GUI_SURFACE_ANIMATE:
            err = request_surface_animation(c, m);
            break;
        case GUI_SURFACE_AFFINE:
            err = request_surface_affine(c, m);
            break;
        case GUI_VIEWPORT:
            err = request_viewport(c, m);
            break;
        case GUI_SURFACE_FILTER:
            err = request_surface_filter(c, m);
            break;
        case GUI_ACK_CONFIGURE:
            err = request_ack_configure(c, m);
            break;
        case GUI_ENABLE_BUFFER_RELEASE:
            err = request_buffer_release(c, m);
            break;
        case GUI_INPUT_REGION:
        case GUI_OPAQUE_REGION:
            err = request_surface_region(c, m);
            break;
        case GUI_CREATE:
            err = create(c, m, handle);
            break;
        case GUI_WATCH:
        case GUI_MANAGE:
        case GUI_KEYBOARD:
        case GUI_QUIT:
            err = session_request(c, m);
            break;
        case GUI_CAPTURE:
            err = capture(c, m, handle);
            break;
        case GUI_DRAG_DATA:
            err = drag_add_data(c, m, handle);
            break;
        default:
            i = window_find_of(c, m->win);
            err = i < 0 ? ENOENT : window_request(i, m, handle);
    }
    if(err)
        client_send_error(c, err, m->type, m->win, m->value);
}

void client_requests(client_t *c) {
    for(int n = 0; n < BATCH && c->active && !c->dead; n++) {
        gui_msg_t m;
        mx_handle_t handles[MX_CHANNEL_MAX_HANDLES];
        uint32_t bytes = 0, count = 0;
        m.type = 0;
        mx_status_t st = mx_channel_read(c->h, &m, sizeof(m), handles, MX_CHANNEL_MAX_HANDLES,
                                         &bytes, &count);
        if(st == MX_ERR_SHOULD_WAIT)
            return;
        // Something that isn't our protocol ends the connection
        int expected = m.type == GUI_CREATE || m.type == GUI_BUFFER || m.type == GUI_BUFFER_CHECKED || m.type == GUI_CAPTURE ||
                       m.type == GUI_DRAG_DATA || (m.type == GUI_DRAG_START && bytes == sizeof(m) && m.w > 0);
        if(st != MX_OK || bytes != sizeof(m) || count != (uint32_t) expected ||
           (!c->hello && m.type != GUI_HELLO))
            c->dead = 1;
        else
            request(c, &m, count ? handles[0] : MX_HANDLE_INVALID);
        if(st == MX_OK)
            for(uint32_t k = 0; k < count; k++)
                mx_handle_close(handles[k]);
    }
}
