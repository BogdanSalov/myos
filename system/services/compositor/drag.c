/* Drag and drop between windows (the protocol: lib/libgui/include/gui.h) */

#include <errno.h>
#include <string.h>
#include <input.h>
#include <myos.h>
#include "compositor.h"

#define ANSWER_MS   1000    // the button is up: so long may the window take to answer
#define RAISE_MS    700     // the pointer rests so long over a covered window: it comes up
#define BADGE       11      // the mark beside the pointer: copy, move, nothing

enum { IDLE, CARRIED, RELEASED };   // RELEASED: waits for the answer to the last GUI_DRAG_OVER

static struct {
    int state;
    drag_offer_t offer;
    char kinds[GUI_TITLE_LEN];      // their names, each with a space after it
    uint32_t actions;               // what the source allows
    uint32_t source, target;        // ids of windows, 0: none
    buffer_t picture;
    int hot_x, hot_y;               // the pointer in it
    int x, y;                       // of the pointer, while RELEASED: where that was
    uint32_t mods;
    uint32_t asked, answered;       // numbers of the last GUI_DRAG_OVER and of the last one answered
    uint32_t allowed;               // the actions it named
    uint32_t action;                // the answer: GUI_DRAG_*, 0: nothing
    int kind;                       // of offer
    int raised;                     // the target had its time to come up
    unsigned long since;            // ticks() when the target was entered, or the button released
} drag;

// The last GUI_DROP, until its GUI_DRAG_FINISH: ids of windows
static struct {
    uint32_t source, target;
} dropped;

/* ------------------------------------------------------------------------- */
/* What is offered                                                           */
/* ------------------------------------------------------------------------- */

void drag_offer_clear(drag_offer_t *o) {
    for(int k = 0; k < o->count; k++)
        mx_handle_close(o->item[k].vmo);
    memset(o, 0, sizeof(*o));
}

static int find_kind(const drag_offer_t *o, const char *name) {
    for(int k = 0; k < o->count; k++)
        if(strcmp(o->item[k].name, name) == 0)
            return k;
    return -1;
}

// The name of a kind: printable and without spaces. 0: it isn't one
static size_t name_length(const char *text) {
    size_t n = strnlen(text, GUI_TITLE_LEN);
    for(size_t i = 0; i < n; i++)
        if(text[i] <= ' ' || text[i] > '~')
            return 0;
    return n < GUI_TITLE_LEN ? n : 0;
}

// GUI_DRAG_DATA: 0 or an errno
int drag_add_data(client_t *c, const gui_msg_t *m, mx_handle_t vmo) {
    drag_offer_t *o = &c->offer;
    size_t used = 0, n = name_length(m->text);
    for(int k = 0; k < o->count; k++)
        used += strlen(o->item[k].name) + 1;
    if(!n || used + n + 1 >= GUI_TITLE_LEN || o->count == GUI_DRAG_KINDS || find_kind(o, m->text) >= 0 ||
       m->value < 0 || (uint32_t) m->value > GUI_DRAG_MAX_SIZE)
        return EINVAL;
    uint64_t size;
    mx_status_t st = mx_vmo_get_size(vmo, &size);
    if(st == MX_OK && (size < (uint64_t) m->value || size > 2ull * GUI_DRAG_MAX_SIZE))
        st = MX_ERR_INVALID_ARGS;
    // As it is now: the source can't change it once the user saw where it goes
    mx_handle_t copy;
    if(st == MX_OK)
        st = mx_vmo_create_child(vmo, MX_VMO_CHILD_SNAPSHOT, 0, size, &copy);
    if(st != MX_OK)
        return -st;
    drag_kind_t *kind = &o->item[o->count++];
    strcpy(kind->name, m->text);
    kind->vmo = copy;
    kind->size = (uint32_t) m->value;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The window under the pointer                                              */
/* ------------------------------------------------------------------------- */

int drag_active(void) {
    return drag.state != IDLE;
}

static void damage_drag(void) {
    if(drag.picture.pixels)
        damage_rect(drag.x - drag.hot_x, drag.y - drag.hot_y, drag.picture.w, drag.picture.h);
    damage_rect(drag.x + 10, drag.y + 10, BADGE + 2, BADGE + 2);
}

// The user decides with Ctrl and Shift, else the window may choose
static uint32_t allowed_actions(void) {
    if(input.mods & INPUT_MOD_CTRL)
        return drag.actions & GUI_DRAG_COPY;
    if(input.mods & INPUT_MOD_SHIFT)
        return drag.actions & GUI_DRAG_MOVE;
    return drag.actions;
}

static void send_over(int i) {
    const window_t *w = &desk.win[i];
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_DRAG_OVER;
    m.x = drag.x - w->x;
    m.y = drag.y - w->y;
    m.mods = drag.mods = input.mods;
    m.code = drag.allowed = allowed_actions();
    m.ch = ++drag.asked;
    memcpy(m.text, drag.kinds, sizeof(m.text));
    window_send(w, &m);
}

static void set_action(uint32_t action) {
    if(drag.action != action)
        damage_drag();
    drag.action = action;
}

static void leave(void) {
    int i = window_find(drag.target);
    if(i >= 0)
        window_send_simple(&desk.win[i], GUI_DRAG_LEAVE, 0, 0, 0, 0);
    drag.target = 0;
    set_action(0);
}

// The pointer moved, or the windows below it did
static void look_below(void) {
    int part, i = window_at(drag.x, drag.y, &part);
    if(i >= 0 && (part != AT_CONTENT || window_modal(i) >= 0))
        i = -1;
    uint32_t id = i >= 0 ? desk.win[i].id : 0;
    if(id != drag.target) {
        leave();
        drag.target = id;
        drag.raised = 0;
        drag.since = ticks();
    }
    if(i >= 0)
        send_over(i);
}

/* ------------------------------------------------------------------------- */
/* Start and end                                                             */
/* ------------------------------------------------------------------------- */

static void tell_source(uint32_t source, uint32_t action) {
    int i = window_find(source);
    if(i >= 0)
        window_send_simple(&desk.win[i], GUI_DRAG_END, 0, 0, action, 0);
}

static void finish_dropped(uint32_t action) {
    uint32_t source = dropped.source;
    dropped.source = dropped.target = 0;
    if(source)
        tell_source(source, action);
}

// GUI_DRAG_START of window i: 0 or an errno
int drag_start(client_t *c, int i, const gui_msg_t *m, mx_handle_t surface) {
    drag_offer_t offer = c->offer;
    memset(&c->offer, 0, sizeof(c->offer));
    int err = 0;
    buffer_t picture = {0};
    if(!offer.count || !m->code || (m->code & ~(uint32_t) (GUI_DRAG_COPY | GUI_DRAG_MOVE)))
        err = EINVAL;
    // Only what the user does with the mouse, and only while they do it
    else if(drag.state != IDLE || input.grab != i || !(input.buttons & 1))
        err = EAGAIN;
    else if(surface != MX_HANDLE_INVALID)
        err = m->w > GUI_DRAG_MAX_W || m->h > GUI_DRAG_MAX_H || m->x < -GUI_DRAG_MAX_W || m->x > GUI_DRAG_MAX_W ||
              m->y < -GUI_DRAG_MAX_H || m->y > GUI_DRAG_MAX_H ?
              EINVAL : buffer_map(surface, m->w, m->h, 0, &picture);
    if(err) {
        drag_offer_clear(&offer);
        return err;
    }
    // One is enough: who never answered its last drop did nothing with it
    finish_dropped(0);
    memset(&drag, 0, offsetof(typeof(drag), asked));    // the numbers go on
    drag.state = CARRIED;
    drag.offer = offer;
    for(int k = 0; k < offer.count; k++) {
        strcat(drag.kinds, offer.item[k].name);
        strcat(drag.kinds, " ");
    }
    drag.actions = m->code;
    drag.source = desk.win[i].id;
    drag.picture = picture;
    drag.hot_x = m->x;
    drag.hot_y = m->y;
    drag.x = input.x;
    drag.y = input.y;
    drag.action = 0;
    input_release_pointer();
    damage_drag();
    look_below();
    return 0;
}

static void end(void) {
    damage_drag();
    drag.state = IDLE;
    drag_offer_clear(&drag.offer);
    buffer_unmap(&drag.picture);
    drag.source = drag.target = 0;
    input_refresh();                // the pointer is somewhere: GUI_ENTER for that window
}

void drag_cancel(void) {
    if(drag.state == IDLE)
        return;
    uint32_t source = drag.source;
    leave();
    end();
    tell_source(source, 0);
}

// The button is up and the window's last answer is there (or its time is over)
static void drop(void) {
    int i = window_find(drag.target);
    if(i < 0 || !drag.action) {
        drag_cancel();
        return;
    }
    const drag_kind_t *kind = &drag.offer.item[drag.kind];
    window_t *w = &desk.win[i];
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_DROP;
    m.x = drag.x - w->x;
    m.y = drag.y - w->y;
    m.mods = drag.mods;
    m.code = drag.action;
    m.value = (int32_t) kind->size;
    strcpy(m.text, kind->name);
    mx_handle_t vmo;
    if(mx_handle_duplicate(kind->vmo, MX_RIGHT_READ | MX_RIGHT_MAP | MX_RIGHT_TRANSFER, &vmo) != MX_OK) {
        drag_cancel();
        return;
    }
    // The user goes on there, and it may have a question (a name that is taken)
    if(window_framed(w)) {
        policy_dismiss_unrelated(i);
        policy_raise(i);
        policy_focus(i);
    }
    dropped.source = drag.source;
    dropped.target = drag.target;
    m.win = w->id;
    client_send_handle(w->owner, &m, vmo);
    end();
}

/* ------------------------------------------------------------------------- */
/* While it lasts                                                            */
/* ------------------------------------------------------------------------- */

void drag_motion(void) {
    if(drag.state != CARRIED)
        return;
    damage_drag();
    drag.x = input.x;
    drag.y = input.y;
    damage_drag();
    look_below();
}

void drag_mods(void) {
    if(drag.state == CARRIED && ((input.mods ^ drag.mods) & (INPUT_MOD_CTRL | INPUT_MOD_SHIFT)))
        look_below();
}

void drag_release(void) {
    if(drag.state != CARRIED)
        return;
    int part, i = window_at(drag.x, drag.y, &part);
    if((i >= 0 && part == AT_CONTENT ? desk.win[i].id : 0) != drag.target)
        look_below();               // another window came there under the resting pointer
    drag.state = RELEASED;
    drag.since = ticks();
    if(!drag.target || drag.answered == drag.asked)
        drop();
}

// GUI_DRAG_ANSWER of window i: 0 or an errno. One that comes too late is no error
int drag_answer(int i, const gui_msg_t *m) {
    if(drag.state == IDLE || desk.win[i].id != drag.target || m->ch > drag.asked || m->ch <= drag.answered)
        return 0;
    int err = 0;
    uint32_t action = m->code;
    if(action) {
        int kind = name_length(m->text) ? find_kind(&drag.offer, m->text) : -1;
        if(kind < 0 || (action != GUI_DRAG_COPY && action != GUI_DRAG_MOVE))
            err = EINVAL;
        else
            drag.kind = kind;
        // (for an older GUI_DRAG_OVER it may be what was allowed then)
        if(err || !(action & drag.allowed))
            action = 0;
    }
    drag.answered = m->ch;
    set_action(action);
    if(drag.state == RELEASED && drag.answered == drag.asked)
        drop();
    return err;
}

// GUI_DRAG_FINISH of window i
int drag_finish(int i, const gui_msg_t *m) {
    if(desk.win[i].id == dropped.target)
        finish_dropped(m->code == GUI_DRAG_COPY || m->code == GUI_DRAG_MOVE ? m->code : 0);
    return 0;
}

void drag_forget_window(uint32_t id) {
    if(dropped.target == id)
        finish_dropped(0);
    if(dropped.source == id)
        dropped.source = 0;
    if(drag.state == IDLE)
        return;
    if(drag.source == id) {
        drag.source = 0;
        drag_cancel();
    } else if(drag.target == id) {
        drag.target = 0;
        set_action(0);
        if(drag.state == RELEASED)
            drag_cancel();
    }
}

int drag_poll(unsigned long now) {
    if(drag.state == RELEASED) {
        if(now - drag.since >= ANSWER_MS)
            drag_cancel();
        else
            return (int) (ANSWER_MS - (now - drag.since));
    }
    int i = drag.state == CARRIED && !drag.raised ? window_find(drag.target) : -1;
    if(i < 0 || !window_framed(&desk.win[i]))
        return -1;
    if(now - drag.since < RAISE_MS)
        return (int) (RAISE_MS - (now - drag.since));
    drag.raised = 1;
    policy_raise(i);
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Drawing: over everything, with the pointer                                */
/* ------------------------------------------------------------------------- */

const buffer_t *drag_picture(int *x, int *y) {
    *x = drag.x - drag.hot_x;
    *y = drag.y - drag.hot_y;
    return drag.state != IDLE && drag.picture.pixels ? &drag.picture : NULL;
}

// Rows of the mark, one bit for each pixel: a plus, an arrow, a bar
int drag_badge(gui_rect_t *place, uint32_t *color, const uint16_t **rows) {
    static const uint16_t plus[BADGE] = {0, 0, 0x020, 0x020, 0x020, 0x1FC, 0x020, 0x020, 0x020, 0, 0};
    static const uint16_t arrow[BADGE] = {0, 0, 0x020, 0x030, 0x038, 0x1FC, 0x038, 0x030, 0x020, 0, 0};
    static const uint16_t bar[BADGE] = {0, 0, 0, 0, 0x1FC, 0x1FC, 0x1FC, 0, 0, 0, 0};
    if(drag.state == IDLE)
        return 0;
    *place = (gui_rect_t){drag.x + 11, drag.y + 11, BADGE, BADGE};
    *color = drag.action == GUI_DRAG_COPY ? 0x2E9E50 : drag.action == GUI_DRAG_MOVE ? 0x3070D0 : 0xB04040;
    *rows = drag.action == GUI_DRAG_COPY ? plus : drag.action == GUI_DRAG_MOVE ? arrow : bar;
    return 1;
}
