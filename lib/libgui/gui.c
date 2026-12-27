/* Client side of the compositor protocol (lib/libgui/include/gui.h) */
#include <types.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <sys/mman.h>
#include <gui.h>
#include <libsys.h>
#include <gui_draw.h>
#include <gui_regions.h>
#include <gui_text.h>

static mx_handle_t sock = MX_HANDLE_INVALID;
static gui_window_t *windows = NULL;
static gui_msg_t *queue;
static size_t q_head, q_count, q_capacity;
static int screen_w = 0, screen_h = 0;

static int fail(mx_status_t st) {
    errno = -st;
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Messages                                                                  */
/* ------------------------------------------------------------------------- */

/* The compositor always reads: a full channel only takes a moment. The handle
 * is the channel's, or closed */
static int send_msg(const gui_msg_t *m, mx_handle_t handle) {
    mx_status_t st = MX_ERR_PEER_CLOSED;
    if(sock != MX_HANDLE_INVALID)
        while((st = mx_channel_write(sock, m, sizeof(*m), &handle, handle != MX_HANDLE_INVALID)) ==
              MX_ERR_SHOULD_WAIT)
            mx_object_wait_one(sock, MX_SIGNAL_WRITABLE | MX_SIGNAL_PEER_CLOSED, MX_TIME_INFINITE, NULL);
    if(st == MX_OK) return 0;
    mx_handle_close(handle);
    return fail(st);
}

static int read_msg(gui_msg_t *m, int timeout_ms) {
    mx_signals_t observed = 0;
    if(sock == MX_HANDLE_INVALID) return fail(MX_ERR_PEER_CLOSED);
    mx_status_t st = mx_object_wait_one(sock, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                                        timeout_ms < 0 ? MX_TIME_INFINITE : MX_MSEC(timeout_ms), &observed);
    if(st == MX_ERR_TIMED_OUT || st == MX_ERR_INTERRUPTED) return 0;
    if(st != MX_OK) return fail(st);
    uint32_t bytes = 0;
    st = mx_channel_read(sock, m, sizeof(*m), NULL, 0, &bytes, NULL);
    if(st != MX_OK) return fail(st);
    if(bytes != sizeof(*m)) { errno = EPROTO; return -1; }
    return 1;
}

/* text: at most size - 1 bytes of s, not ending inside a character */
static void copy_text(char *text, const char *s, size_t size) {
    size_t n = s ? strnlen(s, size - 1) : 0, start = n;
    if(n) memcpy(text, s, n);
    while(start > 0 && ((unsigned char)text[start - 1] & 0xC0) == 0x80) start--;
    if(start > 0 && (unsigned char)text[start - 1] >= 0xC0) {
        unsigned char lead = text[start - 1];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        if(n - (start - 1) < need) n = start - 1;
    }
    memset(text + n, 0, size - n);
}

/* ------------------------------------------------------------------------- */
/* Connection                                                                */
/* ------------------------------------------------------------------------- */

/* The shell's private channel, named by the compositor that started it */
static mx_handle_t startup_channel(void) {
    const char *index = getenv(GUI_HANDLE_ENV);
    if(!index) return MX_HANDLE_INVALID;
    mx_handle_t h = mx_startup_handle((uint32_t)atoi(index));
    unsetenv(GUI_HANDLE_ENV);       /* not for the programs it starts */
    mx_object_info_t info;
    if(h == MX_HANDLE_INVALID || mx_object_get_info(h, &info) != MX_OK || info.type != MX_OBJ_TYPE_CHANNEL)
        return MX_HANDLE_INVALID;
    return h;
}

/* The first messages on a new connection */
static int greet(void) {
    gui_msg_t m = {.type = GUI_HELLO, .code = GUI_PROTOCOL_VERSION};
    int r = send_msg(&m, MX_HANDLE_INVALID);
    while(r == 0) r = read_msg(&m, -1);
    if(r == 1 && m.type == GUI_WELCOME) {
        screen_w = m.w;
        screen_h = m.h;
        return 0;
    }
    int e = r < 0 ? errno : m.type == GUI_ERROR ? (int)m.code : EPROTO;
    gui_disconnect();
    errno = e;
    return -1;
}

int gui_connect_over(mx_handle_t channel) {
    gui_disconnect();
    sock = channel;
    return greet();
}

int gui_connect(void) {
    if(sock != MX_HANDLE_INVALID) return 0;
    sock = startup_channel();
    if(sock == MX_HANDLE_INVALID) {
        /* Every other process connects through init's service registry. */
        mx_handle_t root;
        if(mx_svc_root(&root) != MX_OK) { errno = ENOTCONN; return -1; }
        mx_status_t st = mx_svc_connect(root, GUI_SERVICE_NAME, &sock);
        if(st != MX_OK) {
            sock = MX_HANDLE_INVALID;
            return fail(st);
        }
    }
    return greet();
}

/* ------------------------------------------------------------------------- */
/* Buffers                                                                   */
/* ------------------------------------------------------------------------- */

void gui_buffer_free(gui_buffer_t *b) {
    if(b->pixels) munmap(b->pixels, (size_t)b->w * b->h * 4);
    mx_handle_close(b->surface);
    *b = (gui_buffer_t){.surface = MX_HANDLE_INVALID};
}

static int new_buffer(gui_buffer_t *b, int w, int h) {
    size_t size = (size_t)w * h * 4;
    mx_handle_t vmo;
    void *pixels;
    *b = (gui_buffer_t){.w = w, .h = h, .surface = MX_HANDLE_INVALID};
    mx_status_t st = mx_vmo_create(size, 0, &vmo);
    if(st != MX_OK) return fail(st);
    st = mx_surface_create(vmo, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4, MX_SURFACE_FORMAT_XRGB8888,
                           &b->surface);
    if(st == MX_OK) st = mx_vmo_map(vmo, NULL, 0, size, MX_VM_PERM_READ | MX_VM_PERM_WRITE, &pixels);
    mx_handle_close(vmo);           /* the mapping and the surface keep it */
    if(st != MX_OK) {
        gui_buffer_free(b);
        return fail(st);
    }
    b->pixels = pixels;
    return 0;
}

/* m (GUI_CREATE, GUI_BUFFER or GUI_CAPTURE) with b's surface */
static int send_buffer(gui_msg_t *m, gui_buffer_t *b) {
    mx_handle_t surface;
    m->w = b->w;
    m->h = b->h;
    mx_status_t st = mx_handle_duplicate(b->surface, MX_RIGHTS_SURFACE, &surface);
    if(st != MX_OK) return fail(st);
    if(send_msg(m, surface) < 0) return -1;
    b->sent = 1;
    return 0;
}

static int send_slot(gui_window_t *win, int slot) {
    gui_msg_t m = {.type = GUI_BUFFER, .win = win->id, .value = slot};
    return send_buffer(&m, &win->buf[slot]);
}

/* w x h pixels at x, y from one buffer to the same place in another */
static void copy_rect(gui_buffer_t *to, const gui_buffer_t *from, gui_rect_t r) {
    if(r.w > from->w - r.x) r.w = from->w - r.x;
    if(r.w > to->w - r.x) r.w = to->w - r.x;
    if(r.h > from->h - r.y) r.h = from->h - r.y;
    if(r.h > to->h - r.y) r.h = to->h - r.y;
    for(int y = r.y; r.w > 0 && y < r.y + r.h; y++)
        memcpy(to->pixels + (size_t)y * to->w + r.x, from->pixels + (size_t)y * from->w + r.x,
               (size_t)r.w * 4);
}

/* The canvas becomes buffer slot; a clip the program has set stays */
static void draw_in(gui_window_t *win, int slot) {
    gui_buffer_t *b = &win->buf[slot];
    win->draw = slot;
    if(b->w == win->canvas.width && b->h == win->canvas.height)
        win->canvas.pixels = b->pixels;
    else
        gui_canvas_init(&win->canvas, b->pixels, b->w, b->h, b->w);
}

/* The frame in the front buffer is on the screen, so the other one is free:
 * the next frame is drawn there, starting with the same contents. Without
 * memory for a second buffer the program goes on in the front one */
static void flip(gui_window_t *win) {
    int back = 1 - win->front;
    const gui_buffer_t *front = &win->buf[win->front];
    gui_buffer_t *b = &win->buf[back];
    if(win->draw != win->front) return;
    if(!b->pixels || b->w != front->w || b->h != front->h) {
        gui_buffer_t fresh;
        if(new_buffer(&fresh, front->w, front->h) < 0) return;
        gui_buffer_free(b);
        *b = fresh;
        if(send_slot(win, back) < 0) return;
        copy_rect(b, front, (gui_rect_t){0, 0, front->w, front->h});
    } else
        for(int i = 0; i < win->stale_count; i++)
            copy_rect(b, front, win->stale[i]);
    win->stale_count = 0;
    draw_in(win, back);
}

/* ------------------------------------------------------------------------- */
/* Events                                                                    */
/* ------------------------------------------------------------------------- */

gui_window_t *gui_window(uint32_t id) {
    for(gui_window_t *w = windows; w; w = w->next) if(w->id == id) return w;
    return NULL;
}

/* What an event means for the library itself */
static void handle(const gui_msg_t *m) {
    gui_window_t *w = gui_window(m->win);
    if(!w) return;
    if(m->type == GUI_FRAME && m->ch == w->serial) {
        w->frame_pending = 0;
        if(w->front >= 0) flip(w);
    } else if(m->type == GUI_ERROR && (m->value == GUI_BUFFER || m->value == GUI_DAMAGE)) {
        /* It didn't take this buffer and shows the other one: sent again with
         * the next damage */
        if(m->ch >= GUI_BUFFERS) return;
        w->buf[m->ch].sent = 0;
        w->front = w->buf[1 - m->ch].sent ? 1 - (int)m->ch : -1;
        w->frame_pending = 0;
    }
}

static int reserve_event(void) {
    if(q_count < q_capacity) return 0;
    size_t capacity = q_capacity ? q_capacity * 2 : 64;
    if(capacity < q_capacity || capacity > SIZE_MAX / sizeof(*queue)) {
        errno = ENOMEM;
        return -1;
    }
    gui_msg_t *next = malloc(capacity * sizeof(*next));
    if(!next) { errno = ENOMEM; return -1; }
    for(size_t i = 0; i < q_count; i++)
        next[i] = queue[(q_head + i) % q_capacity];
    free(queue);
    queue = next; q_head = 0; q_capacity = capacity;
    return 0;
}
static void enqueue(gui_msg_t *m) {
    queue[(q_head + q_count) % q_capacity] = *m;
    q_count++;
}
/* ------------------------------------------------------------------------- */
/* Windows                                                                   */
/* ------------------------------------------------------------------------- */

static void free_window(gui_window_t *w) {
    for(int i = 0; i < GUI_BUFFERS; i++) gui_buffer_free(&w->buf[i]);
    free(w);
}

void gui_disconnect(void) {
    while(windows) { gui_window_t *n = windows->next; free_window(windows); windows = n; }
    mx_handle_close(sock);
    sock = MX_HANDLE_INVALID;
    free(queue); queue = NULL; q_head = q_count = q_capacity = 0;
}

/* The answer to a request just sent: into m, or -1. Events that come before it
 * wait in the queue */
static int wait_answer(gui_msg_t *m, uint32_t request, uint32_t answer) {
    while(1) {
        if(reserve_event() < 0) {
            int e = errno; gui_disconnect(); errno = e; return -1;
        }
        int r = read_msg(m, -1);
        if(r < 0) { errno = ECONNRESET; return -1; }
        if(r == 0) continue;
        if(m->type == answer) return 0;
        if(m->type == GUI_ERROR && m->value == (int32_t)request) {
            errno = m->code ? (int)m->code : EINVAL; return -1;
        }
        handle(m); enqueue(m);
    }
}

static gui_window_t *create_surface(gui_msg_t *m, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return NULL; }
    if(gui_connect() < 0) return NULL;
    gui_window_t *win = calloc(1, sizeof(gui_window_t));
    if(win == NULL) { errno = ENOMEM; return NULL; }
    win->front = -1;
    m->type = GUI_CREATE;
    if(new_buffer(&win->buf[0], w, h) < 0 || send_buffer(m, &win->buf[0]) < 0 ||
       wait_answer(m, GUI_CREATE, GUI_CREATED) < 0) {
        int e = errno; free_window(win); errno = e; return NULL;
    }
    draw_in(win, 0);
    win->id = m->win; win->x = m->x; win->y = m->y;
    win->next = windows; windows = win; return win;
}
gui_window_t *gui_create(const char *title, int w, int h, int flags) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.code = flags; m.value = GUI_ROLE_WINDOW;
    copy_text(m.text, title, GUI_TITLE_LEN);
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_desktop(int w, int h) {
    gui_msg_t m = {.value = GUI_ROLE_DESKTOP};
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.value = GUI_ROLE_PANEL; m.x = anchor; m.y = exclusive;
    copy_text(m.text, title, GUI_TITLE_LEN);
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h) {
    if(parent == NULL) { errno = EINVAL; return NULL; }
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.value = GUI_ROLE_POPUP; m.ch = parent->id; m.x = x; m.y = y;
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_dialog(gui_window_t *parent, const char *title, int w, int h, int flags) {
    if(parent == NULL) { errno = EINVAL; return NULL; }
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.code = flags; m.value = GUI_ROLE_DIALOG; m.ch = parent->id;
    copy_text(m.text, title, GUI_TITLE_LEN);
    return create_surface(&m, w, h);
}
void gui_screen_size(int *w, int *h) { *w = screen_w; *h = screen_h; }
int gui_capture(int x, int y, int w, int h, gui_buffer_t *out) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    if(gui_connect() < 0 || new_buffer(out, w, h) < 0) return -1;
    gui_msg_t m = {.type = GUI_CAPTURE, .x = x, .y = y};
    if(send_buffer(&m, out) < 0 || wait_answer(&m, GUI_CAPTURE, GUI_CAPTURED) < 0) {
        int e = errno; gui_buffer_free(out); errno = e; return -1;
    }
    return 0;
}
void gui_destroy(gui_window_t *win) {
    if(win == NULL) return;
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DESTROY; m.win = win->id; send_msg(&m, MX_HANDLE_INVALID);
    for(gui_window_t **pp = &windows; *pp; pp = &(*pp)->next)
        if(*pp == win) { *pp = win->next; break; }
    free_window(win);
}
int gui_damage_regions(gui_window_t *win, const gui_rect_t *regions, int count) {
    if(!regions || count < 1 || count > GUI_DAMAGE_MAX) { errno = EINVAL; return -1; }
    gui_buffer_t *b = &win->buf[win->draw];
    gui_msg_t m = {.type = GUI_DAMAGE, .win = win->id, .value = win->draw, .code = count,
                   .ch = win->serial + 1};
    for(int i = 0; i < count; i++) {
        gui_rect_t r = regions[i];
        if(r.x < 0 || r.y < 0 || r.w <= 0 || r.h <= 0 || r.x > GUI_MAX_W - r.w || r.y > GUI_MAX_H - r.h) {
            errno = EINVAL;
            return -1;
        }
        m.regions[i] = (gui_damage_rect_t){r.x, r.y, r.w, r.h};
    }
    if(!b->sent) {
        /* A buffer the compositor didn't take: this time all of it is news */
        if(send_slot(win, win->draw) < 0) return -1;
        m.code = 1;
        m.regions[0] = (gui_damage_rect_t){0, 0, b->w, b->h};
    }
    if(send_msg(&m, MX_HANDLE_INVALID) < 0) return -1;
    win->serial++;
    win->front = win->draw;
    win->frame_pending = 1;
    for(uint32_t i = 0; i < m.code; i++) {
        gui_damage_rect_t r = m.regions[i];
        gui_region_add(win->stale, &win->stale_count, GUI_DAMAGE_MAX, (gui_rect_t){r.x, r.y, r.w, r.h});
    }
    return 0;
}

int gui_damage(gui_window_t *win, int x, int y, int w, int h) {
    gui_rect_t r = {x, y, w, h};
    if(w <= 0 || h <= 0) r = (gui_rect_t){0, 0, win->canvas.width, win->canvas.height};
    if(r.x < 0) { r.w += r.x; r.x = 0; }
    if(r.y < 0) { r.h += r.y; r.y = 0; }
    if(r.w > win->canvas.width - r.x) r.w = win->canvas.width - r.x;
    if(r.h > win->canvas.height - r.y) r.h = win->canvas.height - r.y;
    if(r.w <= 0 || r.h <= 0) return 0;      /* nothing of the window */
    return gui_damage_regions(win, &r, 1);
}

int gui_resize(gui_window_t *win, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    /* Into the place that isn't on the screen */
    int slot = win->front < 0 ? win->draw : 1 - win->front;
    gui_buffer_t fresh;
    if(new_buffer(&fresh, w, h) < 0) return -1;
    copy_rect(&fresh, &win->buf[win->draw], (gui_rect_t){0, 0, w, h});
    gui_buffer_free(&win->buf[slot]);
    win->buf[slot] = fresh;
    draw_in(win, slot);
    gui_clip_reset(win);
    win->stale_count = 0;           /* flip() makes a new second buffer of this size */
    return send_slot(win, slot);
}
int gui_move(gui_window_t *win, int x, int y) {
    if(win == NULL) { errno = EINVAL; return -1; }
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_MOVE; m.win = win->id; m.x = x; m.y = y;
    if(send_msg(&m, MX_HANDLE_INVALID) < 0) return -1;
    win->x = x; win->y = y;
    return 0;
}
int gui_set_title(gui_window_t *win, const char *title) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_TITLE; m.win = win->id;
    copy_text(m.text, title, GUI_TITLE_LEN); return send_msg(&m, MX_HANDLE_INVALID);
}
static int send_simple(uint32_t type, uint32_t win, uint32_t code, int value) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = type; m.win = win; m.code = code; m.value = value;
    return send_msg(&m, MX_HANDLE_INVALID);
}
int gui_set_fullscreen(gui_window_t *win, int on) { return send_simple(GUI_FULLSCREEN, win->id, 0, on ? 1 : 0); }
int gui_set_maximized(gui_window_t *win, int on) { return send_simple(GUI_MAXIMIZE, win->id, 0, on ? 1 : 0); }
int gui_show_pointer(gui_window_t *win, int on) { return send_simple(GUI_POINTER, win->id, 0, on ? 1 : 0); }
int gui_minimize(gui_window_t *win) { return send_simple(GUI_MANAGE, 0, win->id, GUI_MANAGE_MINIMIZE); }
int gui_watch_windows(int on) { return send_simple(GUI_WATCH, 0, 0, on ? 1 : 0); }
int gui_quit(void) { return send_simple(GUI_QUIT, 0, 0, 0); }
int gui_manage(uint32_t id, int action) { return send_simple(GUI_MANAGE, 0, id, action); }
int gui_set_keyboard_layout(int group) { return send_simple(GUI_KEYBOARD, 0, (uint32_t)group, 0); }
int gui_pending(void) { return q_count; }
mx_handle_t gui_handle(void) { return sock; }
static int next_event(gui_event_t *ev, int timeout_ms) {
    if(q_count) { *ev = queue[q_head]; q_head = (q_head + 1) % q_capacity; q_count--; return 1; }
    int r = read_msg(ev, timeout_ms);
    if(r == 1) handle(ev);
    return r;
}
static int (*event_filter)(const gui_event_t *);
void gui_set_event_filter(int (*filter)(const gui_event_t *)) { event_filter = filter; }
int gui_event(gui_event_t *ev, int timeout_ms) {
    int r = next_event(ev, timeout_ms);
    /* Not skipped but emptied: the program's loop has to draw what changed. */
    if(r == 1 && event_filter && event_filter(ev)) memset(ev, 0, sizeof(*ev));
    return r;
}


/* Legacy window drawing API: all state lives in win->canvas. */
void gui_clip_reset(gui_window_t *win) { if(win) gui_canvas_clip_reset(&win->canvas); }
int gui_clip_push(gui_window_t *win, int x, int y, int w, int h) { return win ? gui_canvas_clip_push(&win->canvas,x,y,w,h) : -1; }
int gui_clip_pop(gui_window_t *win) { return win ? gui_canvas_clip_pop(&win->canvas) : -1; }
void gui_pixel(gui_window_t *win, int x, int y, uint32_t rgb) { if(win) gui_canvas_pixel(&win->canvas,x,y,rgb); }
void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb) { if(win) gui_canvas_fill(&win->canvas,x,y,w,h,rgb); }
int gui_text(gui_window_t *win, int x, int y, const char *str, uint32_t rgb, int scale) { return win ? gui_canvas_text(&win->canvas,x,y,str,rgb,scale) : x; }
