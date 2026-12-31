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
#include "gui_components_internal.h"

static mx_handle_t sock = MX_HANDLE_INVALID;
static gui_window_t *windows = NULL;
typedef struct {
    gui_msg_t m;
    mx_handle_t handle;         /* what came with it (GUI_DROP), else MX_HANDLE_INVALID */
} received_t;
static received_t *queue;
static size_t q_head, q_count, q_capacity;
static int screen_w = 0, screen_h = 0;
static uint32_t features;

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
    if(sock != MX_HANDLE_INVALID) {
        for(;;) {
            st = mx_channel_write(sock, m, sizeof(*m), &handle, handle != MX_HANDLE_INVALID);
            if(st != MX_ERR_SHOULD_WAIT) break;
            mx_signals_t observed = 0;
            st = mx_object_wait_one(sock, MX_SIGNAL_WRITABLE | MX_SIGNAL_PEER_CLOSED,
                                    MX_TIME_INFINITE, &observed);
            if(st == MX_ERR_INTERRUPTED) continue;
            if(st != MX_OK) break;
            if(observed & MX_SIGNAL_PEER_CLOSED) { st = MX_ERR_PEER_CLOSED; break; }
        }
    }
    if(st == MX_OK) return 0;
    mx_handle_close(handle);
    return fail(st);
}

/* handle: gets what came with the message; it is the caller's then */
static int read_msg(gui_msg_t *m, mx_handle_t *handle, int timeout_ms) {
    mx_signals_t observed = 0;
    if(sock == MX_HANDLE_INVALID) return fail(MX_ERR_PEER_CLOSED);
    mx_status_t st = mx_object_wait_one(sock, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,
                                        timeout_ms < 0 ? MX_TIME_INFINITE : MX_MSEC(timeout_ms), &observed);
    if(st == MX_ERR_TIMED_OUT || st == MX_ERR_INTERRUPTED) return 0;
    if(st != MX_OK) return fail(st);
    uint32_t bytes = 0, handles = 0;
    mx_handle_t received[MX_CHANNEL_MAX_HANDLES];
    *handle = MX_HANDLE_INVALID;
    st = mx_channel_read(sock, m, sizeof(*m), received, MX_CHANNEL_MAX_HANDLES, &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT) return 0;
    if(st != MX_OK) return fail(st);
    int valid = bytes == sizeof(*m) && handles == (uint32_t)(m->type == GUI_DROP);
    if(valid && m->type == GUI_DROP) {
        uint64_t size;
        valid = m->value >= 0 && (uint32_t)m->value <= GUI_DRAG_MAX_SIZE &&
                mx_vmo_get_size(received[0], &size) == MX_OK && size >= (uint32_t)m->value;
    }
    if(!valid) {
        for(uint32_t i = 0; i < handles; i++) mx_handle_close(received[i]);
        errno = EPROTO;
        return -1;
    }
    *handle = handles ? received[0] : MX_HANDLE_INVALID;
    if(m->type == GUI_DROP || m->type == GUI_DRAG_OVER ||
       m->type == GUI_WINDOW || m->type == GUI_LAYOUT)
        m->text[GUI_TITLE_LEN - 1] = 0;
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
    /* Handle zero is the service registry, never the compositor. */
    uint32_t slot = 0;
    int valid = *index != 0;
    for(const char *p = index; *p && valid; p++) {
        if(*p < '0' || *p > '9' || slot > (UINT32_MAX - (uint32_t)(*p - '0')) / 10)
            valid = 0;
        else slot = slot * 10 + (uint32_t)(*p - '0');
    }
    unsetenv(GUI_HANDLE_ENV);       /* not for the programs it starts */
    if(!valid || !slot) return MX_HANDLE_INVALID;
    mx_handle_t h = mx_startup_handle(slot);
    mx_object_info_t info;
    if(h == MX_HANDLE_INVALID || mx_object_get_info(h, &info) != MX_OK || info.type != MX_OBJ_TYPE_CHANNEL)
        return MX_HANDLE_INVALID;
    return h;
}

/* The first messages on a new connection */
static int greet(void) {
    gui_msg_t m = {.type = GUI_HELLO, .code = GUI_PROTOCOL_VERSION};
    mx_handle_t none = MX_HANDLE_INVALID;
    int r = send_msg(&m, MX_HANDLE_INVALID);
    while(r == 0) r = read_msg(&m, &none, -1);
    mx_handle_close(none);
    if(r == 1 && m.type == GUI_WELCOME && m.code == GUI_PROTOCOL_VERSION &&
       m.w > 0 && m.h > 0) {
        screen_w = m.w;
        screen_h = m.h;
        features = m.mods;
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

int gui_buffer_create(gui_buffer_t *b, int w, int h) {
    if(!b) return fail(MX_ERR_INVALID_ARGS);
    *b = (gui_buffer_t){.surface = MX_HANDLE_INVALID};
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H)
        return fail(MX_ERR_INVALID_ARGS);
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
    /* The compositor only maps window/drag buffers for reading. Screenshot
     * capture is the sole request that grants it write access. */
    mx_rights_t rights = MX_RIGHT_READ | MX_RIGHT_MAP | MX_RIGHT_TRANSFER;
    if(m->type == GUI_CAPTURE) rights |= MX_RIGHT_WRITE;
    mx_status_t st = mx_handle_duplicate(b->surface, rights, &surface);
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
        if(gui_buffer_create(&fresh, front->w, front->h) < 0) return;
        gui_buffer_free(b);
        *b = fresh;
        copy_rect(b, front, (gui_rect_t){0, 0, front->w, front->h});
        /* On servers with checked attachments, defer IPC until damage:
         * flip() also runs inside wait_answer(), so it must not wait itself. */
        if(!(features & GUI_FEATURE_SCENE)) send_slot(win, back);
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
    if(m->type==GUI_WINDOW_METRICS){
        w->metrics=(gui_window_metrics_t){.x=m->x,.y=m->y,.width=m->w,.height=m->h,
            .avail_width=(int)m->code,.avail_height=m->value,.screen_width=(int)m->ch,.screen_height=(int)m->mods};
        w->metrics_valid=1;
    } else if(m->type == GUI_FRAME && m->ch == w->serial) {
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
    received_t *next = malloc(capacity * sizeof(*next));
    if(!next) { errno = ENOMEM; return -1; }
    for(size_t i = 0; i < q_count; i++)
        next[i] = queue[(q_head + i) % q_capacity];
    free(queue);
    queue = next; q_head = 0; q_capacity = capacity;
    return 0;
}
static void enqueue(const gui_msg_t *m, mx_handle_t handle) {
    queue[(q_head + q_count) % q_capacity] = (received_t){*m, handle};
    q_count++;
}

/* ------------------------------------------------------------------------- */
/* Drag and drop                                                             */
/* ------------------------------------------------------------------------- */

static uint32_t drag_source;    /* window of a drag that started here */
static struct {
    uint32_t over, over_number; /* window of a GUI_DRAG_OVER without its answer */
    uint32_t drop;              /* window of a GUI_DROP that isn't finished */
    mx_handle_t vmo;            /* its contents */
    size_t size;
} dnd = {.vmo = MX_HANDLE_INVALID};

int gui_drag_answer(const char *kind, unsigned action) {
    if(!dnd.over) { errno = EINVAL; return -1; }
    gui_msg_t m = {.type = GUI_DRAG_ANSWER, .win = dnd.over, .ch = dnd.over_number, .code = action};
    copy_text(m.text, kind, GUI_TITLE_LEN);
    dnd.over = 0;
    return send_msg(&m, MX_HANDLE_INVALID);
}

void gui_drop_finish(unsigned action) {
    if(!dnd.drop) return;
    gui_msg_t m = {.type = GUI_DRAG_FINISH, .win = dnd.drop, .code = action};
    dnd.drop = 0;
    send_msg(&m, MX_HANDLE_INVALID);
}

char *gui_drop_read(size_t *size) {
    uint64_t done = 0;
    if(!size) { errno = EINVAL; return NULL; }
    *size = 0;
    char *data = dnd.vmo != MX_HANDLE_INVALID ? malloc(dnd.size + 1) : NULL;
    if(!data) return NULL;
    if(mx_vmo_read(dnd.vmo, data, 0, dnd.size, &done) != MX_OK || done != dnd.size) {
        free(data);
        return NULL;
    }
    data[dnd.size] = 0;
    *size = dnd.size;
    return data;
}

/* What the program didn't say about the event before: no */
static void settle_drag(void) {
    if(dnd.over) gui_drag_answer(NULL, 0);
    gui_drop_finish(0);
    mx_handle_close(dnd.vmo);
    dnd.vmo = MX_HANDLE_INVALID;
}

/* The program gets m now; h came with it */
static void note_drag(gui_msg_t *m, mx_handle_t h) {
    if(m->type == GUI_DRAG_OVER) {
        dnd.over = m->win;
        dnd.over_number = m->ch;
    } else if(m->type == GUI_DROP) {
        dnd.drop = m->win;
        dnd.vmo = h;
        dnd.size = (size_t)m->value;
        return;
    } else if(m->type == GUI_ERROR && m->value == GUI_DRAG_START) {
        /* Too late, the button is up: over before it began */
        *m = (gui_msg_t){.type = GUI_DRAG_END, .win = m->win};
    }
    if(m->type == GUI_DRAG_END && drag_source == m->win) drag_source = 0;
    mx_handle_close(h);
}

uint32_t gui_drag_source(void) { return drag_source; }

static int send_drag_data(const gui_drag_data_t *d) {
    mx_handle_t vmo;
    uint64_t done = 0;
    if(!d->kind || !d->data || !d->size || d->size > GUI_DRAG_MAX_SIZE ||
       strlen(d->kind) >= GUI_TITLE_LEN) return fail(MX_ERR_INVALID_ARGS);
    mx_status_t st = mx_vmo_create(d->size, 0, &vmo);
    if(st != MX_OK) return fail(st);
    st = mx_vmo_write(vmo, d->data, 0, d->size, &done);
    if(st == MX_OK && done != d->size) st = MX_ERR_NO_MEMORY;
    if(st != MX_OK) {
        mx_handle_close(vmo);
        return fail(st);
    }
    /* Snapshot creation in the compositor requires READ and DUPLICATE;
     * TRANSFER moves the handle. No write or map right is needed there. */
    mx_handle_t readonly;
    st = mx_handle_duplicate(vmo, MX_RIGHT_READ | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER, &readonly);
    mx_handle_close(vmo);
    if(st != MX_OK) return fail(st);
    gui_msg_t m = {.type = GUI_DRAG_DATA, .value = (int32_t)d->size};
    copy_text(m.text, d->kind, GUI_TITLE_LEN);
    return send_msg(&m, readonly);
}

int gui_drag_start(gui_window_t *win, const gui_drag_data_t *data, int count, unsigned actions,
                   gui_buffer_t *picture, int x, int y) {
    if(!win || !data || drag_source || count < 1 || count > GUI_DRAG_KINDS) { errno = EINVAL; return -1; }
    int sent = 0;
    while(sent < count && send_drag_data(&data[sent]) == 0) sent++;
    if(!sent) return -1;            /* (else the kinds that could be sent) */
    gui_msg_t m = {.type = GUI_DRAG_START, .win = win->id, .code = actions, .x = x, .y = y};
    if(!picture || !picture->pixels || send_buffer(&m, picture) < 0) {
        m.w = m.h = 0;
        if(send_msg(&m, MX_HANDLE_INVALID) < 0) return -1;
    }
    drag_source = win->id;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Windows                                                                   */
/* ------------------------------------------------------------------------- */

static void free_window(gui_window_t *w) {
    for(int i = 0; i < GUI_BUFFERS; i++) gui_buffer_free(&w->buf[i]);
    free(w);
}

void gui_disconnect(void) {
    gui_file_dialog_stop_watch();
    while(windows) { gui_window_t *n = windows->next; free_window(windows); windows = n; }
    mx_handle_close(sock);
    sock = MX_HANDLE_INVALID;
    features = 0;
    for(size_t i = 0; i < q_count; i++) mx_handle_close(queue[(q_head + i) % q_capacity].handle);
    mx_handle_close(dnd.vmo);
    memset(&dnd, 0, sizeof(dnd));
    dnd.vmo = MX_HANDLE_INVALID;
    drag_source = 0;
    free(queue); queue = NULL; q_head = q_count = q_capacity = 0;
}

/* The answer to a request just sent: into m, or -1. Events that come before it
 * wait in the queue */
static int wait_answer(gui_msg_t *m, uint32_t request, uint32_t answer) {
    while(1) {
        mx_handle_t h = MX_HANDLE_INVALID;
        if(reserve_event() < 0) {
            int e = errno; gui_disconnect(); errno = e; return -1;
        }
        int r = read_msg(m, &h, -1);
        if(r < 0) { errno = ECONNRESET; return -1; }
        if(r == 0) continue;
        if(m->type == answer) { mx_handle_close(h); return 0; }
        if(m->type == GUI_ERROR && m->value == (int32_t)request) {
            mx_handle_close(h);
            errno = m->code ? (int)m->code : EINVAL; return -1;
        }
        handle(m); enqueue(m, h);
    }
}

static gui_window_t *create_surface(gui_msg_t *m, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return NULL; }
    if(gui_connect() < 0) return NULL;
    if((m->code & GUI_FLAG_CONFIGURE_SERIAL) &&
       !(features & GUI_FEATURE_CONFIGURE_SERIAL)) { errno = ENOTSUP; return NULL; }
    if((m->value == GUI_ROLE_SUBSURFACE || (m->code & GUI_FLAG_ARGB)) &&
       !(features & GUI_FEATURE_SCENE)) { errno = ENOTSUP; return NULL; }
    gui_window_t *win = calloc(1, sizeof(gui_window_t));
    if(win == NULL) { errno = ENOMEM; return NULL; }
    win->front = -1;
    m->type = GUI_CREATE;
    if(gui_buffer_create(&win->buf[0], w, h) < 0 || send_buffer(m, &win->buf[0]) < 0 ||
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
gui_window_t *gui_create_subsurface(gui_window_t *parent, int x, int y, int w, int h, int flags) {
    if(!parent) { errno = EINVAL; return NULL; }
    gui_msg_t m = {.value=GUI_ROLE_SUBSURFACE, .ch=parent->id, .x=x, .y=y, .code=flags};
    return create_surface(&m, w, h);
}

uint32_t gui_features(void) { return features; }

int gui_scene_commit(const gui_scene_change_t *changes, int count) {
    if(!changes || count < 1 || count > GUI_SCENE_MAX) { errno = EINVAL; return -1; }
    if(!(features & GUI_FEATURE_SCENE)) { errno = ENOTSUP; return -1; }
    gui_msg_t m = {.type=GUI_SCENE_APPLY, .code=count};
    gui_window_t *win[GUI_SCENE_MAX];
    memcpy(m.scene_changes, changes, (size_t)count*sizeof(*changes));
    for(int n = 0; n < count; n++) {
        gui_scene_change_t *v = &m.scene_changes[n];
        win[n] = gui_window(v->win);
        if(!win[n] || !v->flags || (v->flags & ~(GUI_SCENE_VISUAL | GUI_SCENE_BUFFER))) {
            errno = EINVAL; return -1;
        }
        for(int k=0; k<n; k++) if(win[k]==win[n]) { errno=EINVAL; return -1; }
        v->slot = 0; v->serial = 0;
        if(v->flags & GUI_SCENE_BUFFER) {
            gui_window_t *w = win[n];
            if(w->frame_pending || w->draw == w->front) { errno=EBUSY; return -1; }
            v->slot = w->draw;
            v->serial = w->serial + 1;
        }
    }
    // Attach every participating buffer with an acknowledgement. Legacy
    // GUI_BUFFER is asynchronous and an earlier failed attachment may have
    // left a different buffer in that slot. Never commit that stale mapping.
    for(int n = 0; n < count; n++) {
        if(!(m.scene_changes[n].flags & GUI_SCENE_BUFFER)) continue;
        int slot = m.scene_changes[n].slot;
        uint32_t id = m.scene_changes[n].win;
        gui_msg_t attach = {.type=GUI_BUFFER_CHECKED,.win=id,.value=slot};
        if(send_buffer(&attach, &win[n]->buf[slot]) < 0 ||
           wait_answer(&attach, GUI_BUFFER_CHECKED, GUI_BUFFER_READY) < 0) {
            gui_window_t *live = gui_window(id);
            if(live) live->buf[slot].sent = 0;
            return -1;
        }
        win[n]->buf[slot].sent = 1;
    }
    gui_msg_t answer;
    if(send_msg(&m, MX_HANDLE_INVALID) < 0 ||
       wait_answer(&answer, GUI_SCENE_APPLY, GUI_SCENE_APPLIED) < 0)
        return -1;
    for(int n = 0; n < count; n++)
        if(m.scene_changes[n].flags & GUI_SCENE_BUFFER) {
            gui_window_t *w = win[n];
            w->serial = m.scene_changes[n].serial;
            w->front = w->draw = m.scene_changes[n].slot;
            w->frame_pending = 1;
            w->stale_count = 1;
            w->stale[0] = (gui_rect_t){0,0,w->buf[w->draw].w,w->buf[w->draw].h};
        }
    return 0;
}

int gui_scene_apply(const gui_scene_change_t *changes, int count) {
    if(!changes || count < 1 || count > GUI_SCENE_MAX) { errno=EINVAL; return -1; }
    gui_scene_change_t visual[GUI_SCENE_MAX];
    memcpy(visual, changes, (size_t)count*sizeof(*changes));
    for(int n=0; n<count; n++) visual[n].flags=GUI_SCENE_VISUAL;
    return gui_scene_commit(visual, count);
}

static int set_surface_region(gui_window_t *win, uint32_t type,
                              const gui_rect_t *rects, int count) {
    if(!win || count < -1 || count > GUI_SURFACE_REGIONS_MAX ||
       (count > 0 && !rects)) { errno = EINVAL; return -1; }
    if(!(features & GUI_FEATURE_REGIONS)) { errno = ENOTSUP; return -1; }
    gui_msg_t m = {.type=type, .win=win->id, .code=count < 0 ? 0 : (uint32_t)count,
                   .value=count < 0};
    for(int i=0; i<count; i++) {
        gui_rect_t r = rects[i];
        if(r.x < 0 || r.y < 0 || r.w <= 0 || r.h <= 0 ||
           (int64_t)r.x+r.w > GUI_MAX_W || (int64_t)r.y+r.h > GUI_MAX_H) {
            errno = EINVAL; return -1;
        }
        m.regions[i] = (gui_damage_rect_t){r.x,r.y,r.w,r.h};
    }
    gui_msg_t answer;
    return send_msg(&m, MX_HANDLE_INVALID) < 0 ||
           wait_answer(&answer, type, GUI_REGION_READY) < 0 ? -1 : 0;
}

int gui_set_input_region(gui_window_t *win, const gui_rect_t *rects, int count) {
    return set_surface_region(win, GUI_INPUT_REGION, rects, count);
}

int gui_set_opaque_region(gui_window_t *win, const gui_rect_t *rects, int count) {
    return set_surface_region(win, GUI_OPAQUE_REGION, rects, count);
}

int gui_set_viewport(gui_window_t *win, const gui_rect_t *source) {
    if(!win) { errno=EINVAL; return -1; }
    if(!(features & GUI_FEATURE_VIEWPORT)) { errno=ENOTSUP; return -1; }
    gui_msg_t m = {.type=GUI_VIEWPORT,.win=win->id};
    if(source) {
        if(source->x<0 || source->y<0 || source->w<=0 || source->h<=0 ||
           (int64_t)source->x+source->w>GUI_MAX_W ||
           (int64_t)source->y+source->h>GUI_MAX_H) { errno=EINVAL; return -1; }
        m.x=source->x; m.y=source->y; m.w=source->w; m.h=source->h;
    }
    return send_msg(&m, MX_HANDLE_INVALID)<0 ||
           wait_answer(&m, GUI_VIEWPORT, GUI_VIEWPORT_READY)<0 ? -1 : 0;
}

int gui_set_surface_filter(gui_window_t *win, int filter) {
    if(!win || (filter!=GUI_FILTER_NEAREST && filter!=GUI_FILTER_LINEAR)) {
        errno=EINVAL; return -1;
    }
    if(!(features & GUI_FEATURE_SURFACE_FILTER)) { errno=ENOTSUP; return -1; }
    gui_msg_t m={.type=GUI_SURFACE_FILTER,.win=win->id,.value=filter};
    return send_msg(&m,MX_HANDLE_INVALID)<0 ||
           wait_answer(&m,GUI_SURFACE_FILTER,GUI_SURFACE_FILTER_READY)<0 ? -1 : 0;
}

int gui_set_surface_affine(gui_window_t *win, const gui_affine_t *matrix) {
    if(!win) { errno=EINVAL; return -1; }
    if(!(features & GUI_FEATURE_AFFINE)) { errno=ENOTSUP; return -1; }
    gui_msg_t m={.type=GUI_SURFACE_AFFINE,.win=win->id,.value=matrix!=NULL};
    if(matrix) memcpy(m.text,matrix,sizeof(*matrix));
    return send_msg(&m,MX_HANDLE_INVALID)<0 ||
           wait_answer(&m,GUI_SURFACE_AFFINE,GUI_SURFACE_AFFINE_READY)<0 ? -1 : 0;
}

int gui_animate_surface(gui_window_t *win, unsigned flags, int x, int y,
                        int opacity, int duration_ms, int easing, uint32_t cookie) {
    if(!win) { errno=EINVAL; return -1; }
    if(!(features & GUI_FEATURE_ANIMATION)) { errno=ENOTSUP; return -1; }
    gui_msg_t m={.type=GUI_SURFACE_ANIMATE,.win=win->id,.code=flags,
                 .x=x,.y=y,.value=opacity,.w=duration_ms,.h=easing,.ch=cookie};
    return send_msg(&m,MX_HANDLE_INVALID)<0 ||
           wait_answer(&m,GUI_SURFACE_ANIMATE,GUI_ANIMATION_READY)<0 ? -1 : 0;
}

int gui_enable_buffer_release(gui_window_t *win) {
    if(!win) { errno=EINVAL; return -1; }
    if(!(features & GUI_FEATURE_BUFFER_RELEASE)) { errno=ENOTSUP; return -1; }
    gui_msg_t m = {.type=GUI_ENABLE_BUFFER_RELEASE,.win=win->id};
    return send_msg(&m, MX_HANDLE_INVALID) < 0 ||
           wait_answer(&m, GUI_ENABLE_BUFFER_RELEASE, GUI_BUFFER_RELEASE_READY) < 0 ? -1 : 0;
}

void gui_screen_size(int *w, int *h) { *w = screen_w; *h = screen_h; }
int gui_subscribe_window_metrics(gui_window_t *win){
    if(!win){errno=EINVAL;return -1;}
    if(!(features&GUI_FEATURE_WINDOW_METRICS)){errno=ENOTSUP;return -1;}
    gui_msg_t m={.type=GUI_SUBSCRIBE_METRICS,.win=win->id,.value=1};
    if(send_msg(&m,MX_HANDLE_INVALID)<0||wait_answer(&m,GUI_SUBSCRIBE_METRICS,GUI_WINDOW_METRICS)<0)return -1;
    handle(&m);return win->metrics_valid?0:-1;
}
int gui_get_window_metrics(const gui_window_t *win,gui_window_metrics_t *out){
    if(!win||!out||!win->metrics_valid)return -1;
    *out=win->metrics;return 0;
}
int gui_capture(int x, int y, int w, int h, gui_buffer_t *out) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    if(gui_connect() < 0 || gui_buffer_create(out, w, h) < 0) return -1;
    gui_msg_t m = {.type = GUI_CAPTURE, .x = x, .y = y};
    if(send_buffer(&m, out) < 0 || wait_answer(&m, GUI_CAPTURE, GUI_CAPTURED) < 0) {
        int e = errno; gui_buffer_free(out); errno = e; return -1;
    }
    return 0;
}
void gui_destroy(gui_window_t *win) {
    if(win == NULL) return;
    gui_file_dialog_parent_destroyed(win);
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DESTROY; m.win = win->id; send_msg(&m, MX_HANDLE_INVALID);
    if(drag_source == win->id) drag_source = 0;
    if(dnd.over == win->id) dnd.over = 0;
    if(dnd.drop == win->id) dnd.drop = 0;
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
        if(features & GUI_FEATURE_SCENE) {
            uint32_t id = win->id;
            int slot = win->draw;
            gui_msg_t attach = {.type=GUI_BUFFER_CHECKED,.win=id,.value=slot};
            if(send_buffer(&attach, b) < 0 ||
               wait_answer(&attach, GUI_BUFFER_CHECKED, GUI_BUFFER_READY) < 0) {
                gui_window_t *live = gui_window(id);
                if(live) live->buf[slot].sent = 0;
                return -1;
            }
            /* Other queued events may have been handled while waiting.
             * Never submit a slot other than the canvas we just attached. */
            if(gui_window(id) != win || win->draw != slot) {
                errno = EAGAIN;
                return -1;
            }
        } else if(send_slot(win, win->draw) < 0) return -1;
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

int gui_ack_configure(gui_window_t *win, uint32_t serial) {
    if(!win || !serial) { errno=EINVAL; return -1; }
    if(!(features & GUI_FEATURE_CONFIGURE_SERIAL)) { errno=ENOTSUP; return -1; }
    gui_msg_t m = {.type=GUI_ACK_CONFIGURE,.win=win->id,.ch=serial};
    return send_msg(&m, MX_HANDLE_INVALID) < 0 ||
           wait_answer(&m, GUI_ACK_CONFIGURE, GUI_CONFIGURE_ACKED) < 0 ? -1 : 0;
}

int gui_resize(gui_window_t *win, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    /* Into the place that isn't on the screen */
    int slot = win->front < 0 ? win->draw : 1 - win->front;
    gui_buffer_t fresh;
    if(gui_buffer_create(&fresh, w, h) < 0) return -1;
    copy_rect(&fresh, &win->buf[win->draw], (gui_rect_t){0, 0, w, h});
    gui_buffer_free(&win->buf[slot]);
    win->buf[slot] = fresh;
    draw_in(win, slot);
    gui_clip_reset(win);
    win->stale_count = 0;           /* flip() makes a new second buffer of this size */
    /* Keep resize local until damage, just like a fresh back buffer in flip.
     * A checked attach immediately before commit is the single authority. */
    if(features & GUI_FEATURE_SCENE) return 0;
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
int gui_manage(uint32_t id, int action) {
    if(action >= GUI_MANAGE_TILE_LEFT && action <= GUI_MANAGE_RESTORE &&
       !(features & GUI_FEATURE_WINDOW_TILE)) { errno = ENOTSUP; return -1; }
    return send_simple(GUI_MANAGE, 0, id, action);
}
int gui_set_keyboard_layout(int group) { return send_simple(GUI_KEYBOARD, 0, (uint32_t)group, 0); }
int gui_pending(void) { return q_count; }
mx_handle_t gui_handle(void) { return sock; }

/* Wait on the GUI channel, internal service notifications and application
 * handles together. Queued events must not be hidden by a blocking wait. */
int gui_wait_sources_for(mx_wait_item_t *sources, uint32_t count, mx_duration_t timeout, int *gui_ready) {
    if(!gui_ready || count > MX_WAIT_MANY_MAX - 2 || (count && !sources))
        return fail(MX_ERR_INVALID_ARGS);
    *gui_ready = 0;
    if(sock == MX_HANDLE_INVALID) return fail(MX_ERR_PEER_CLOSED);
    mx_wait_item_t items[MX_WAIT_MANY_MAX] = {
        {.handle = sock, .waitfor = MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED}
    };
    mx_handle_t watch = gui_file_dialog_watch_handle();
    uint32_t first = 1;
    if(watch != MX_HANDLE_INVALID)
        items[first++] = (mx_wait_item_t){.handle = watch, .waitfor = GUI_FILE_WATCH_SIGNALS};
    for(uint32_t i = 0; i < count; i++) {
        sources[i].pending = 0;
        if(sources[i].flags || !sources[i].waitfor || sources[i].handle == sock ||
           (watch != MX_HANDLE_INVALID && sources[i].handle == watch))
            return fail(MX_ERR_INVALID_ARGS);
        items[first + i] = sources[i];
    }
    mx_status_t st = mx_object_wait_many(items, first + count,
        q_count ? 0 : timeout < 0 ? MX_TIME_INFINITE : timeout);
    if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED)
        return fail(st);
    *gui_ready = q_count != 0;
    int ready = *gui_ready;
    if(st == MX_OK) {
        for(uint32_t i = 0; i < first; i++)
            if(items[i].pending & items[i].waitfor) *gui_ready = ready = 1;
        for(uint32_t i = 0; i < count; i++) {
            sources[i].pending = items[first + i].pending;
            if(sources[i].pending & sources[i].waitfor) ready = 1;
        }
    }
    return ready;
}

int gui_wait_sources(mx_wait_item_t *sources, uint32_t count, int timeout_ms, int *gui_ready) {
    return gui_wait_sources_for(sources, count, timeout_ms < 0 ? MX_TIME_INFINITE : MX_MSEC(timeout_ms), gui_ready);
}

static int next_event(gui_event_t *ev, int timeout_ms) {
    mx_handle_t h = MX_HANDLE_INVALID;
    int r = 1;
    settle_drag();
    if(q_count) {
        *ev = queue[q_head].m;
        h = queue[q_head].handle;
        q_head = (q_head + 1) % q_capacity;
        q_count--;
    } else {
        if(gui_file_dialog_watch_handle() != MX_HANDLE_INVALID) {
            int ready;
            r = gui_wait_sources(NULL, 0, timeout_ms, &ready);
            if(r <= 0) return r;
            if(gui_file_dialog_service_watch()) {
                *ev = (gui_event_t){.type = GUI_NONE};
                return 1;
            }
            timeout_ms = 0;
        }
        r = read_msg(ev, &h, timeout_ms);
        if(r == 1) handle(ev);
    }
    if(r == 1) note_drag(ev, h);
    return r;
}
static int (*event_filter)(const gui_event_t *);
void gui_set_event_filter(int (*filter)(const gui_event_t *)) { event_filter = filter; }
int gui_event(gui_event_t *ev, int timeout_ms) {
    int r = next_event(ev, timeout_ms);
    /* Not skipped but emptied: the program's loop has to draw what changed. */
    if(r == 1 && event_filter && event_filter(ev)) memset(ev, 0, sizeof(*ev));
    if(r == 1 && gui_file_dialog_auto_event(ev)) memset(ev, 0, sizeof(*ev));
    return r;
}


/* Legacy window drawing API: all state lives in win->canvas. */
void gui_clip_reset(gui_window_t *win) { if(win) gui_canvas_clip_reset(&win->canvas); }
int gui_clip_push(gui_window_t *win, int x, int y, int w, int h) { return win ? gui_canvas_clip_push(&win->canvas,x,y,w,h) : -1; }
int gui_clip_pop(gui_window_t *win) { return win ? gui_canvas_clip_pop(&win->canvas) : -1; }
void gui_pixel(gui_window_t *win, int x, int y, uint32_t rgb) { if(win) gui_canvas_pixel(&win->canvas,x,y,rgb); }
void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb) { if(win) gui_canvas_fill(&win->canvas,x,y,w,h,rgb); }
int gui_text(gui_window_t *win, int x, int y, const char *str, uint32_t rgb, int scale) { return win ? gui_canvas_text(&win->canvas,x,y,str,rgb,scale) : x; }
