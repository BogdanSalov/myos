/* The keyboard and the mouse: shortcuts, window dragging, events to clients */

#include <string.h>
#include <input.h>
#include <seat.h>
#include <myos.h>
#include "compositor.h"

#define DOUBLE_MS   400     // two clicks on a title this close: maximize / restore
#define KEYS        768
#define KEY_OURS    0xFFFFFFFFu     // the press was a shortcut of the compositor

input_state_t input = { .drag = -1, .sizing = -1, .grab = -1, .hover = -1 };

/* Which window got the press of each held key (its id, or KEY_OURS): the
 * release goes there too, wherever the keyboard is by then */
static uint32_t key_owner[KEYS];

static const uint16_t button_codes[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };

void input_init(void) {
    keymap_init(&input.keymap);
    input.x = SCREEN_W / 2;     // until the mouse's INFO comes with the first events
    input.y = SCREEN_H / 2;
}

static void clear_snap(void) {
    if(input.snap) {
        gui_rect_t b = input.snap_preview;
        damage_rect(b.x, b.y, b.w, b.h);
        input.snap = 0;
    }
}

void input_forget_window(int i) {
    if(input.drag == i) {
        clear_snap();
        input.drag = -1;
    }
    if(input.sizing == i) {
        input_damage_outline();
        input.sizing = -1;
    }
    if(input.grab == i) input.grab = -1;
    if(input.hover == i) input.hover = -1;
}

void input_announce_layout(client_t *c) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_LAYOUT;
    m.code = (uint32_t) input.keymap.group;
    m.value = keymap_group_count(&input.keymap);
    size_t used = 0;
    for(int g = 0; g < m.value; g++) {
        const char *label = keymap_group_label(&input.keymap, g);
        size_t n = strlen(label);
        if(used + n + 2 > GUI_TITLE_LEN)
            break;
        if(g)
            m.text[used++] = ',';
        memcpy(m.text + used, label, n);
        used += n;
    }
    for(int k = 0; k < client_capacity(); k++)
        if((!c || c == client_at(k)) && client_at(k)->active && client_at(k)->watch)
            client_send(client_at(k), &m);
}

/* ------------------------------------------------------------------------- */
/* Keyboard                                                                  */
/* ------------------------------------------------------------------------- */

static void send_key(int i, uint16_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_KEY;
    m.code = code;
    m.value = value;
    m.ch = value ? keymap_char(&input.keymap, code) : 0;
    m.mods = input.mods;
    window_send(&desk.win[i], &m);
}

// Alt+Tab: the bottom window (minimized ones too) comes to the top: all in turn
static void next_window(void) {
    int top = window_top();
    for(int k = 0; k < desk.count; k++) {
        int i = desk.order[k];
        if(desk.win[i].role == GUI_ROLE_WINDOW && i != top) {
            policy_activate(i);
            return;
        }
    }
}

static int function_key(uint16_t code) {
    return code >= KC_F1 && code <= KC_F10 ? code - KC_F1 + 1 :
           code == KC_F11 ? 11 : code == KC_F12 ? 12 : 0;
}

/* Meta+arrows place the active ordinary window. A modal stays in charge
 * of its parent and global placement does not interrupt a drag. */
static int placement_key(uint16_t code) {
    if(!(input.mods & INPUT_MOD_META) || (input.mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) ||
       drag_active() || input.drag >= 0 || input.sizing >= 0)
        return 0;
    if(code != KC_LEFT && code != KC_RIGHT && code != KC_UP && code != KC_DOWN) return 0;
    int i = desk.focus;
    if(i < 0 || desk.win[i].role != GUI_ROLE_WINDOW || window_modal(i) >= 0) return 0;
    window_t *w = &desk.win[i];
    if(w->fullscreen) return 0;
    if(!window_resizable(w) && (code != KC_DOWN || (input.mods & INPUT_MOD_SHIFT))) return 0;
    if(input.mods & INPUT_MOD_SHIFT) {
        int right = w->tiled == GUI_MANAGE_TILE_RIGHT || w->tiled == GUI_MANAGE_TILE_TOP_RIGHT ||
                    w->tiled == GUI_MANAGE_TILE_BOTTOM_RIGHT;
        int bottom = w->tiled == GUI_MANAGE_TILE_BOTTOM_LEFT || w->tiled == GUI_MANAGE_TILE_BOTTOM_RIGHT;
        if(code == KC_LEFT) right = 0;
        if(code == KC_RIGHT) right = 1;
        if(code == KC_UP) bottom = 0;
        if(code == KC_DOWN) bottom = 1;
        policy_tile(i, bottom ? (right ? GUI_MANAGE_TILE_BOTTOM_RIGHT : GUI_MANAGE_TILE_BOTTOM_LEFT) :
                               (right ? GUI_MANAGE_TILE_TOP_RIGHT : GUI_MANAGE_TILE_TOP_LEFT));
    } else if(code == KC_LEFT || code == KC_RIGHT)
        policy_tile(i, code == KC_LEFT ? GUI_MANAGE_TILE_LEFT : GUI_MANAGE_TILE_RIGHT);
    else if(code == KC_UP) policy_maximize(i, 1);
    else if(w->maximized || w->tiled) policy_restore(i);
    else policy_minimize(i, 1);
    return 1;
}

// A press that is a shortcut of ours: 1
static int shortcut(seat_t *seat, uint16_t code) {
    const uint32_t both = INPUT_MOD_CTRL | INPUT_MOD_ALT;
    if((input.mods & both) == both) {
        if(code == KC_BACKSPACE) {
            input.quit = 1;
            return 1;
        }
        // Another VT (seatd sees it too: asking twice does no harm)
        if(function_key(code)) {
            seat_switch(seat, function_key(code));
            return 1;
        }
    }
    if(code==KC_ESC && input.sizing>=0) {
        window_t *w=&desk.win[input.sizing];
        input_damage_outline();
        window_request_resize(w,input.size_start,input.size_edges);
        input.sizing=-1;
        return 1;
    }
    if(code == KC_ESC && drag_active()) {
        drag_cancel();
        return 1;
    }
    if(placement_key(code)) return 1;
    if((input.mods & INPUT_MOD_ALT) && code == KC_TAB) {
        next_window();
        return 1;
    }
    if((input.mods & INPUT_MOD_ALT) && code == KC_F4) {
        if(desk.focus >= 0 && desk.win[desk.focus].role == GUI_ROLE_POPUP)
            policy_dismiss(desk.focus);
        else if(desk.focus >= 0)
            window_send_simple(&desk.win[desk.focus], GUI_CLOSE, 0, 0, 0, 0);
        return 1;
    }
    return 0;
}

// Keys of the whole desktop go to the watchers (the shell): 1 if there is one
static int hotkey(const input_event_t *e) {
    if(e->code != KC_MUTE && e->code != KC_VOLUMEDOWN && e->code != KC_VOLUMEUP &&
       e->code != KC_NEXTSONG && e->code != KC_PLAYPAUSE && e->code != KC_PREVIOUSSONG &&
       e->code != KC_STOPCD && e->code != KC_SYSRQ)
        return 0;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_HOTKEY;
    m.code = e->code;
    m.value = e->value;
    m.mods = input.mods;
    int sent = 0;
    for(int k = 0; k < client_capacity(); k++)
        if(client_at(k)->active && client_at(k)->watch) {
            client_send(client_at(k), &m);
            sent = 1;
        }
    return sent;
}

static void key_event(seat_t *seat, const input_event_t *e) {
    if(e->code >= KEYS)
        return;
    input.mods = keymap_update(&input.keymap, e->code, e->value);
    if(input.keymap.changed) {
        input.keymap.changed = 0;
        input_announce_layout(NULL);
    }
    drag_mods();
    uint32_t *owner = &key_owner[e->code];
    int focus = desk.focus >= 0 && window_shown(&desk.win[desk.focus]) ? desk.focus : -1;
    if((e->value == 1 || (e->value == 2 && *owner == KEY_OURS)) && hotkey(e)) {
        *owner = KEY_OURS;
        return;
    }
    if(e->value == 1) {
        input.pressed = ticks();
        if(shortcut(seat, e->code)) {
            *owner = KEY_OURS;
            return;
        }
        *owner = focus >= 0 ? desk.win[focus].id : 0;
        if(focus >= 0)
            send_key(focus, e->code, 1);
        return;
    }
    int i = window_find(*owner);
    if(e->value == 0)
        *owner = 0;
    // Repeats only while the same window has the keyboard
    if(i >= 0 && (e->value == 0 || i == focus))
        send_key(i, e->code, e->value);
}

static void release_keys(void) {
    input.mods = keymap_release_all(&input.keymap);     // keeps the layout and the locks
    for(int code = 0; code < KEYS; code++) {
        int i = window_find(key_owner[code]);
        key_owner[code] = 0;
        if(i >= 0)
            send_key(i, (uint16_t) code, 0);
    }
}

/* ------------------------------------------------------------------------- */
/* Mouse                                                                     */
/* ------------------------------------------------------------------------- */

static void send_pointer(int i, uint32_t type, uint32_t code, int value) {
    const window_t *w = &desk.win[i];
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.x = input.x - w->x;
    m.y = input.y - w->y;
    m.code = code;
    m.value = value;
    m.mods = input.mods;
    window_send(w, &m);
}

void input_damage_outline(void) {
    gui_rect_t r=input.size_preview;
    damage_frame_of(r.x,r.y,r.w,r.h);
}

static void motion(void) {
    if(drag_active()) {
        drag_motion();
        return;
    }
    if(input.drag >= 0) {
        int i = input.drag;
        window_t *w = &desk.win[i];
        if(w->maximized || w->tiled) {
            int dx = input.x - input.drag_start_x, dy = input.y - input.drag_start_y;
            if(dx > -4 && dx < 4 && dy > -4 && dy < 4) return;
            int old_width = w->w > 0 ? w->w : 1;
            int offset = clamp_int(input.drag_dx, 0, old_width);
            int restored = w->max_w;
            int title_offset = input.drag_dy;
            policy_restore(i);
            input.drag = i;
            input.drag_dx = (int)((int64_t)offset * restored / old_width);
            input.drag_dy = title_offset;
        }
        damage_window(w);
        w->x = input.x - input.drag_dx;
        w->y = input.y - input.drag_dy;
        if(w->placement_pending) {
            window_t geometry = *w;
            geometry.w = w->want_w; geometry.h = w->want_h;
            policy_keep_reachable(&geometry);
            w->x = geometry.x; w->y = geometry.y;
        } else policy_keep_reachable(w);
        damage_window(w);
        int target = w->role == GUI_ROLE_WINDOW && window_resizable(w) ?
                     snap_target(desk.work, input.x, input.y) : 0;
        if(target) {
            gui_rect_t b = snap_contents(desk.work, target, !(w->flags & GUI_FLAG_NODECOR));
            if(b.w < 64 || b.h < 32) target = 0;
        }
        gui_rect_t preview = snap_frame(desk.work, target);
        if(target != input.snap || (target && memcmp(&preview, &input.snap_preview, sizeof(preview)))) {
            clear_snap();
            if(target) {
                input.snap = target;
                input.snap_preview = preview;
                damage_rect(preview.x, preview.y, preview.w, preview.h);
            }
        }
        return;
    }
    if(input.sizing >= 0) {
        window_t *w=&desk.win[input.sizing];
        gui_rect_t next=resize_geometry(input.size_start,input.size_edges,
            input.x-input.size_start_x,input.y-input.size_start_y);
        if(memcmp(&next,&input.size_preview,sizeof(next))) {
            input_damage_outline();
            input.size_preview=next;
            input_damage_outline();
        }
        unsigned long now=ticks();
        if(now-input.size_sent>=33 &&
           (next.w!=w->w || next.h!=w->h || next.x!=w->x || next.y!=w->y || w->placement_pending)) {
            window_request_resize(w,next,input.size_edges);
            input.size_sent=now;
        }
        return;
    }
    int part = AT_CONTENT;
    int i = input.grab >= 0 ? input.grab : window_at(input.x, input.y, &part);
    if(part != AT_CONTENT || (input.grab < 0 && window_modal(i) >= 0))
        i = -1;
    if(i != input.hover) {
        if(input.hover >= 0)
            send_pointer(input.hover, GUI_ENTER, 0, 0);
        if(i >= 0)
            send_pointer(i, GUI_ENTER, 0, 1);
        input.hover = i;
    }
    if(i >= 0)
        send_pointer(i, GUI_MOTION, input.buttons, 0);
}

void input_release_pointer(void) {
    if(input.hover >= 0)
        send_pointer(input.hover, GUI_ENTER, 0, 0);
    input.hover = -1;
    input.grab = -1;
}

void input_refresh(void) {
    motion();
}

static void move_pointer(int x, int y) {
    damage_pointer(input.x, input.y);
    input.x = clamp_int(x, 0, SCREEN_W - 1);
    input.y = clamp_int(y, 0, SCREEN_H - 1);
    damage_pointer(input.x, input.y);
    motion();
}

static void release(int b) {
    if(drag_active()) {
        if(b == 0)
            drag_release();
        return;
    }
    if(b == 0 && input.drag >= 0) {
        int i = input.drag, target = input.snap;
        clear_snap();
        input.drag = -1;
        if(target == GUI_MANAGE_MAXIMIZE) policy_maximize(i, 1);
        else if(target) policy_tile(i, target);
        policy_announce(i);        // the window list has positions too
    } else if(b == 0 && input.sizing >= 0) {
        window_t *w = &desk.win[input.sizing];
        gui_rect_t r=input.size_preview;
        if(r.w!=w->w || r.h!=w->h || r.x!=w->x || r.y!=w->y ||
           w->placement_pending)
            window_request_resize(w,r,input.size_edges);
        input_damage_outline();
        input.sizing = -1;
    } else if(input.grab >= 0) {
        send_pointer(input.grab, GUI_BUTTON, button_codes[b], 0);
        if(input.buttons == 0)
            input.grab = -1;
    }
}

static void press_title(int i) {
    static uint32_t last_id;
    static unsigned long last_ms;
    window_t *w = &desk.win[i];
    unsigned long now = ticks();
    int twice = last_id == w->id && now - last_ms < DOUBLE_MS;
    last_id = twice ? 0 : w->id;
    last_ms = now;
    if(twice && window_resizable(w))
        policy_maximize(i, !w->maximized);
    else {
        policy_dismiss_children(i);
        window_resize_cancel_anchor(w);
        input.drag = i;
        input.drag_dx = input.x - w->x;
        input.drag_dy = input.y - w->y;
        input.drag_start_x = input.x;
        input.drag_start_y = input.y;
    }
}

static void press(int b) {
    input.pressed = ticks();
    if(drag_active())
        return;
    if(input.grab >= 0) {
        send_pointer(input.grab, GUI_BUTTON, button_codes[b], 1);
        return;
    }
    if(input.drag >= 0 || input.sizing >= 0)
        return;
    int part;
    int i = window_at(input.x, input.y, &part);
    // A press outside the open popups closes them; on the contents of a
    // surface they belong to (the menu's button) they stay: its client decides.
    // A press on a popup's own popup (a menu opened from it) isn't outside either
    for(int k = 0; k < desk.capacity; k++)
        if(desk.win[k].used && desk.win[k].role == GUI_ROLE_POPUP &&
           !(i >= 0 && part == AT_CONTENT && (window_popup_of(i, k) || window_popup_of(k, i))))
            policy_dismiss(k);
    if(i < 0) {
        policy_focus(-1);
        return;
    }
    window_t *w = &desk.win[i];
    if(w->role != GUI_ROLE_POPUP && window_modal(i) >= 0) {
        policy_activate(window_dialog_root(i));     // held by a dialog: that comes up instead
        return;
    }
    if(window_framed(w)) {
        policy_raise(i);
        if(desk.focus < 0 || desk.win[desk.focus].role != GUI_ROLE_POPUP || window_popup_root(desk.focus) != i)
            policy_focus(i);        // (its open menu keeps the keyboard)
    } else if(w->role == GUI_ROLE_POPUP) {
        policy_raise(i);
    }   // a panel: no raise, the keyboard stays where it is
    if(part == AT_CONTENT) {
        input.grab = i;
        send_pointer(i, GUI_BUTTON, button_codes[b], 1);
        return;
    }
    if(b != 0)
        return;
    switch(part) {
        case AT_TITLE:
            press_title(i);
            break;
        case AT_GRIP:
            policy_dismiss_children(i);
            input.sizing=i;
            input.size_edges=window_resize_edges(w,input.x,input.y);
            input.size_start_x=input.x; input.size_start_y=input.y;
            input.size_start=input.size_preview=(gui_rect_t){w->x,w->y,w->w,w->h};
            input.size_sent=ticks()-33;
            input_damage_outline();
            break;
        case AT_CLOSE:
            window_send_simple(w, GUI_CLOSE, 0, 0, 0, 0);
            break;
        case AT_MAX:
            policy_maximize(i, !w->maximized);
            break;
        case AT_MIN:
            policy_minimize(i, 1);
            break;
    }
}

static void set_button(int b, int down) {
    int bit = 1 << b;
    if(!!(input.buttons & bit) == down)
        return;
    input.buttons ^= bit;
    if(down)
        press(b);
    else
        release(b);
}

static void release_buttons(void) {
    drag_cancel();              // nobody let it go on purpose
    clear_snap();               // no snap on a synthetic release
    if(input.sizing>=0) { input_damage_outline(); input.sizing=-1; }
    for(int b = 0; b < 3; b++)
        set_button(b, 0);
    input.drag = -1;
    input.grab = -1;
}

static void wheel(int value) {
    int part;
    int i = window_at(input.x, input.y, &part);
    if(i >= 0 && part == AT_CONTENT && window_modal(i) < 0)
        send_pointer(i, GUI_WHEEL, 0, value);
}

static void mouse_events(const input_event_t *ev, uint32_t n) {
    int dx = 0, dy = 0;
    for(uint32_t k = 0; k < n; k++) {
        const input_event_t *e = &ev[k];
        if(e->type == EV_REL && e->code == REL_X) {
            dx = clamp_int((int64_t) dx + e->value, -SCREEN_W, SCREEN_W);
            continue;
        }
        if(e->type == EV_REL && e->code == REL_Y) {
            dy = clamp_int((int64_t) dy + e->value, -SCREEN_H, SCREEN_H);
            continue;
        }
        // Anything else happens where the motion before it ended
        if(dx || dy) {
            move_pointer(input.x + dx, input.y + dy);
            dx = dy = 0;
        }
        if(e->type == EV_SYN && e->code == SYN_DROPPED)
            release_buttons();      // a release may be among the lost events
        else if(e->type == EV_REL && e->code == REL_WHEEL)
            wheel(e->value);
        else if(e->type == EV_KEY && (e->value == 0 || e->value == 1))
            for(int b = 0; b < 3; b++)
                if(e->code == button_codes[b])
                    set_button(b, e->value);
    }
    if(dx || dy)
        move_pointer(input.x + dx, input.y + dy);
}

/* ------------------------------------------------------------------------- */

void input_release_all(void) {
    release_keys();
    release_buttons();
    input.hover = -1;
}

// Everything an input channel has; closed once seatd closed its end
void input_read_seat(seat_t *seat, int keyboard) {
    static input_msg_t m;
    mx_handle_t *h = keyboard ? &seat->kbd : &seat->mouse;
    int r = 0;
    while(*h != MX_HANDLE_INVALID && (r = input_read(*h, &m)) == 1) {
        if(m.type == INPUT_MSG_INFO) {
            if(keyboard || m.info.type != INPUT_TYPE_MOUSE)
                continue;
            move_pointer(m.info.x, m.info.y);
            for(int b = 0; b < 3; b++)
                set_button(b, (m.info.buttons >> b) & 1);
        } else if(keyboard) {
            for(uint32_t k = 0; k < m.count; k++)
                if(m.ev[k].type == EV_KEY)
                    key_event(seat, &m.ev[k]);
                else if(m.ev[k].type == EV_SYN && m.ev[k].code == SYN_DROPPED)
                    release_keys();
        } else {
            mouse_events(m.ev, m.count);
        }
    }
    if(r < 0)
        seat_input_gone(h);
}
