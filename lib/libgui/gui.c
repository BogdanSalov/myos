/* Client side of the compositor protocol (lib/libgui/include/gui.h) */
#include <types.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <sys/mman.h>
#include <gui.h>
#include <handle.h>
#include <libsys.h>
#include <gui_draw.h>
#include <gui_regions.h>
#include <gui_text.h>
static int sock = H_INVALID;
static gui_window_t *windows = NULL;
static gui_msg_t *queue;
static size_t q_head, q_count, q_capacity;
static int screen_w = 0, screen_h = 0;
static void handle(gui_msg_t *m);
static int reserve_event(void);
static void enqueue(gui_msg_t *m);

int gui_connect(void) {
    if(sock != H_INVALID) return 0;
    int32_t startup[H_SPAWN_MAX_HANDLES];
    int n = h_startup_handles(startup, H_SPAWN_MAX_HANDLES);
    if(n < 0) return -1;

    /* The compositor's own shell gets a private, privileged startup channel. */
    if(n > 1 && startup[1] != H_INVALID) {
        sock = startup[1];
        return 0;
    }

    /* Every other process connects through init's service registry. */
    mx_handle_t root = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&root);
    if(st != MX_OK) { errno = ENOTCONN; return -1; }
    st = mx_svc_connect(root, GUI_SERVICE_NAME, &sock);
    if(st != MX_OK) { errno = st == MX_ERR_NOT_FOUND ? ENOENT : EIO; return -1; }
    return 0;
}
static void free_window(gui_window_t *w) {
    if(w->canvas.pixels) munmap(w->canvas.pixels, (size_t)w->canvas.width * w->canvas.height * 4);
    if(w->surface > 0) h_close(w->surface);
    if(w->vmo > 0) h_close(w->vmo);
    free(w);
}
void gui_disconnect(void) {
    while(windows) { gui_window_t *n = windows->next; free_window(windows); windows = n; }
    if(sock != H_INVALID) h_close(sock);
    sock = H_INVALID;
    free(queue); queue = NULL; q_head = q_count = q_capacity = 0;
}
static int send_msg(gui_msg_t *m, int handle) {
    if(sock == H_INVALID) { errno = ENOTCONN; return -1; }
    return h_channel_write(sock, m, sizeof(*m), handle >= 0 ? &handle : 0, handle >= 0 ? 1 : 0);
}
static int read_msg(gui_msg_t *m, int timeout_ms) {
    if(sock == H_INVALID) return -1;
    uint32_t observed = 0;
    int64_t timeout = timeout_ms < 0 ? H_TIMEOUT_INFINITE : (int64_t) timeout_ms * 1000000LL;
    if(h_wait_one(sock, H_SIGNAL_READABLE | H_SIGNAL_PEER_CLOSED, timeout, &observed) < 0)
        return errno == ETIMEDOUT || errno == EINTR ? 0 : -1;
    if(!(observed & H_SIGNAL_READABLE)) return -1;
    uint32_t bytes = 0, handles = 0;
    int32_t received[H_CHANNEL_MAX_HANDLES];
    int r = h_channel_read(sock, m, sizeof(*m), received, H_CHANNEL_MAX_HANDLES, &bytes, &handles);
    for(uint32_t i = 0; i < handles; i++) h_close(received[i]);
    if(r < 0) return -1;
    if(bytes != sizeof(*m) || handles != 0) { errno = EINVAL; return -1; }
    return 1;
}
gui_window_t *gui_window(uint32_t id) {
    for(gui_window_t *w = windows; w; w = w->next) if(w->id == id) return w;
    return NULL;
}
static void handle(gui_msg_t *m) {
    gui_window_t *w = gui_window(m->win);
    if(w && m->type == GUI_FRAME) w->frame_pending = 0;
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
static int new_buffer(int w, int h, uint32_t **pixels, int *vmo_out, int *surface_out) {
    size_t size = (size_t)w * h * 4;
    int vmo = h_vmo_create(size, 0);
    if(vmo < 0) return -1;
    *pixels = h_vmo_map(vmo, NULL, size, PROT_READ | PROT_WRITE, 0, 0);
    if(*pixels == MAP_FAILED) {
        int e = errno; h_close(vmo); errno = e; return -1;
    }
    int surface = h_surface_create(vmo, (uint32_t)w, (uint32_t)h,
                                   (uint32_t)w * 4, H_SURFACE_FORMAT_XRGB8888);
    if(surface < 0) {
        int e = errno; munmap(*pixels, size); h_close(vmo); errno = e; return -1;
    }
    *vmo_out = vmo;
    *surface_out = surface;
    return 0;
}
static gui_window_t *create_surface(gui_msg_t *m, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return NULL; }
    if(sock == H_INVALID && gui_connect() < 0) return NULL;
    gui_window_t *win = calloc(1, sizeof(gui_window_t));
    if(win == NULL) { errno = ENOMEM; return NULL; }
    win->vmo = H_INVALID;
    win->surface = H_INVALID;
    if(new_buffer(w, h, &win->canvas.pixels, &win->vmo, &win->surface) < 0) { free_window(win); return NULL; }
    if(gui_canvas_init(&win->canvas, win->canvas.pixels, w, h, w) < 0) {
        int e = errno;
        munmap(win->canvas.pixels, (size_t)w * h * 4);
        h_close(win->surface); h_close(win->vmo); free(win);
        errno = e; return NULL;
    }
    m->type = GUI_CREATE; m->w = w; m->h = h;
    int transfer = h_duplicate(win->surface, H_RIGHTS_SURFACE);
    if(transfer < 0 || send_msg(m, transfer) < 0) { int e = errno; if(transfer >= 0) h_close(transfer); free_window(win); errno = e; return NULL; }
    while(1) {
        if(reserve_event() < 0) {
            int e = errno; free_window(win); gui_disconnect(); errno = e; return NULL;
        }
        int r = read_msg(m, -1);
        if(r < 0) { free_window(win); errno = ECONNRESET; return NULL; }
        if(r == 0) continue;
        if(m->type == GUI_CREATED && m->win != 0 && gui_window(m->win) == NULL) {
            win->id = m->win; win->x = m->x; win->y = m->y;
            if(m->code && m->value > 0) { screen_w = (int)m->code; screen_h = m->value; }
            break;
        }
        if(m->type == GUI_ERROR && (m->value == 0 || m->value == GUI_CREATE)) {
            free_window(win); errno = m->code ? (int)m->code : EINVAL; return NULL;
        }
        handle(m); enqueue(m);
    }
    win->next = windows; windows = win; return win;
}
gui_window_t *gui_create(const char *title, int w, int h, int flags) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.code = flags; m.value = GUI_ROLE_WINDOW;
    strncpy(m.text, title ? title : "", GUI_TITLE_LEN - 1);
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_desktop(int w, int h) {
    gui_msg_t m = {.value = GUI_ROLE_DESKTOP};
    return create_surface(&m, w, h);
}
gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.value = GUI_ROLE_PANEL; m.x = anchor; m.y = exclusive;
    strncpy(m.text, title ? title : "", GUI_TITLE_LEN - 1);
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
    strncpy(m.text, title ? title : "", GUI_TITLE_LEN - 1);
    return create_surface(&m, w, h);
}
void gui_screen_size(int *w, int *h) { *w = screen_w; *h = screen_h; }
void gui_destroy(gui_window_t *win) {
    if(win == NULL) return;
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DESTROY; m.win = win->id; send_msg(&m, -1);
    for(gui_window_t **pp = &windows; *pp; pp = &(*pp)->next)
        if(*pp == win) { *pp = win->next; break; }
    free_window(win);
}
int gui_damage_regions(gui_window_t *win, const gui_rect_t *regions, int count) {
    if(!regions || count < 1 || count > GUI_DAMAGE_MAX) { errno = EINVAL; return -1; }
    gui_msg_t m = {.type = GUI_DAMAGE, .win = win->id, .code = count};
    gui_rect_t bounds = regions[0];
    for(int i = 0; i < count; i++) {
        gui_rect_t r = regions[i];
        if(r.x < 0 || r.y < 0 || r.w <= 0 || r.h <= 0 ||
           r.x > GUI_MAX_W - r.w || r.y > GUI_MAX_H - r.h) {
            errno = EINVAL;
            return -1;
        }
        bounds = gui_region_bounds(bounds, r);
        m.regions[i] = (gui_damage_rect_t){r.x, r.y, r.w, r.h};
    }
    m.x = bounds.x; m.y = bounds.y; m.w = bounds.w; m.h = bounds.h;
    if(send_msg(&m, -1) < 0) return -1;
    win->frame_pending = 1;
    return 0;
}

int gui_damage(gui_window_t *win, int x, int y, int w, int h) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DAMAGE; m.win = win->id;
    if(w <= 0 || h <= 0) { x = y = 0; w = win->canvas.width; h = win->canvas.height; }
    m.x = x; m.y = y; m.w = w; m.h = h;
    if(send_msg(&m, -1) < 0) return -1;
    win->frame_pending = 1;
    return 0;
}
int gui_resize(gui_window_t *win, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    uint32_t *px;
    int vmo = H_INVALID, surface = H_INVALID;
    if(new_buffer(w, h, &px, &vmo, &surface) < 0) return -1;

    uint32_t *old_pixels = win->canvas.pixels;
    size_t old_size = (size_t)win->canvas.width * win->canvas.height * 4;
    for(int y = 0; y < h; y++) if(y < win->canvas.height) {
        int k = w < win->canvas.width ? w : win->canvas.width;
        memcpy(px + y * w, win->canvas.pixels + y * win->canvas.stride, k * 4);
    }

    gui_canvas_t new_canvas;
    if(gui_canvas_init(&new_canvas, px, w, h, w) < 0) {
        int e = errno;
        munmap(px, (size_t)w * h * 4); h_close(surface); h_close(vmo);
        errno = e; return -1;
    }

    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_BUFFER; m.win = win->id; m.w = w; m.h = h;
    int transfer = h_duplicate(surface, H_RIGHTS_SURFACE);
    if(transfer < 0 || send_msg(&m, transfer) < 0) {
        int e = errno;
        if(transfer >= 0) h_close(transfer);
        munmap(px, (size_t)w * h * 4); h_close(surface); h_close(vmo);
        errno = e; return -1;
    }
    munmap(old_pixels, old_size);
    h_close(win->surface);
    h_close(win->vmo);
    win->vmo = vmo;
    win->surface = surface;
    win->canvas = new_canvas;
    win->frame_pending = 1;
    return 0;
}
int gui_move(gui_window_t *win, int x, int y) {
    if(win == NULL) { errno = EINVAL; return -1; }
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_MOVE; m.win = win->id; m.x = x; m.y = y;
    if(send_msg(&m, -1) < 0) return -1;
    win->x = x; win->y = y;
    return 0;
}
int gui_set_title(gui_window_t *win, const char *title) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_TITLE; m.win = win->id;
    strncpy(m.text, title, GUI_TITLE_LEN - 1); return send_msg(&m, -1);
}
static int send_simple(uint32_t type, uint32_t win, uint32_t code, int value) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = type; m.win = win; m.code = code; m.value = value;
    return send_msg(&m, -1);
}
int gui_set_fullscreen(gui_window_t *win, int on) { return send_simple(GUI_FULLSCREEN, win->id, 0, on ? 1 : 0); }
int gui_set_maximized(gui_window_t *win, int on) { return send_simple(GUI_MAXIMIZE, win->id, 0, on ? 1 : 0); }
int gui_minimize(gui_window_t *win) { return send_simple(GUI_MANAGE, 0, win->id, GUI_MANAGE_MINIMIZE); }
int gui_watch_windows(int on) { return send_simple(GUI_WATCH, 0, 0, on ? 1 : 0); }
int gui_manage(uint32_t id, int action) { return send_simple(GUI_MANAGE, 0, id, action); }
int gui_set_keyboard_layout(int group) { return send_simple(GUI_KEYBOARD, 0, (uint32_t)group, 0); }
int gui_pending(void) { return q_count; }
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
