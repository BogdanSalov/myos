/* Client side of the compositor protocol (include/lib/gui.h) */
#include <types.h>
#include <lib/string.h>
#include <lib/stdlib.h>
#include <lib/errno.h>
#include <lib/unistd.h>
#include <lib/fcntl.h>
#include <lib/poll.h>
#include <lib/sys/mman.h>
#include <lib/sys/socket.h>
#include <lib/gui.h>
#include <lib/handle.h>
#include <lib/gui_draw.h>
#include <lib/gui_text.h>
#define QUEUE 64
static int sock = -1;
static gui_window_t *windows = NULL;
static gui_msg_t queue[QUEUE];
static int q_head = 0, q_count = 0;
static int screen_w = 0, screen_h = 0;
int gui_fd(void) { return sock; }
int gui_connect(void) {
    if(sock >= 0) return 0;
    char *inherited = getenv("GUI_FD");
    if(inherited) {
        int fd = atoi(inherited);
        unsetenv("GUI_FD");
        if(fd > 2 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0) { sock = fd; return 0; }
    }
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, GUI_SOCKET);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if(s < 0) return -1;
    if(connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        int e = errno; close(s); errno = e; return -1;
    }
    sock = s;
    return 0;
}
static void free_window(gui_window_t *w) {
    if(w->canvas.pixels) munmap(w->canvas.pixels, (size_t)w->canvas.width * w->canvas.height * 4);
    if(w->fd >= 0) close(w->fd);
    if(w->surface > 0) h_close(w->surface);
    if(w->vmo > 0) h_close(w->vmo);
    free(w);
}
void gui_disconnect(void) {
    while(windows) { gui_window_t *n = windows->next; free_window(windows); windows = n; }
    if(sock >= 0) close(sock);
    sock = -1; q_head = q_count = 0;
}
static int send_msg(gui_msg_t *m, int fd) {
    if(sock < 0) { errno = ENOTCONN; return -1; }
    long r = fd >= 0 ? send_fds(sock, m, sizeof(*m), &fd, 1) : send(sock, m, sizeof(*m), MSG_NOSIGNAL);
    if(r < (long)sizeof(*m)) {
        if(r >= 0) return send(sock, (char *)m + r, sizeof(*m) - r, MSG_NOSIGNAL) == (long)(sizeof(*m) - r) ? 0 : -1;
        return -1;
    }
    return 0;
}
static int read_msg(gui_msg_t *m, int timeout_ms) {
    if(sock < 0) return -1;
    struct pollfd p = { sock, POLLIN, 0 };
    int r = poll(&p, 1, timeout_ms);
    if(r < 0) return errno == EINTR ? 0 : -1;
    if(r == 0) return 0;
    long got = 0;
    while(got < (long)sizeof(*m)) {
        long n = read(sock, (char *)m + got, sizeof(*m) - got);
        if(n < 0 && errno == EINTR) continue;
        if(n <= 0) return -1;
        got += n;
    }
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
static void enqueue(gui_msg_t *m) {
    if(q_count == QUEUE) { q_head = (q_head + 1) % QUEUE; q_count--; }
    queue[(q_head + q_count) % QUEUE] = *m; q_count++;
}
static int new_buffer(int w, int h, uint32_t **pixels, int *vmo_out, int *surface_out) {
    size_t size = (size_t)w * h * 4;
    int vmo = h_vmo_create(size, 0);
    if(vmo < 0) return -1;
    *pixels = h_vmo_map(vmo, NULL, size, PROT_READ | PROT_WRITE, 0, 0);
    if(*pixels == MAP_FAILED) {
        int e = errno; h_close(vmo); errno = e; return -1;
    }
    int fd = fd_from_h(vmo, O_CLOEXEC);
    if(fd < 0) {
        int e = errno; munmap(*pixels, size); h_close(vmo); errno = e; return -1;
    }
    int surface = h_surface_create(vmo, (uint32_t)w, (uint32_t)h,
                                   (uint32_t)w * 4, H_SURFACE_FORMAT_XRGB8888);
    if(surface < 0) {
        int e = errno; close(fd); munmap(*pixels, size); h_close(vmo); errno = e; return -1;
    }
    *vmo_out = vmo;
    *surface_out = surface;
    return fd;
}
static gui_window_t *create_surface(gui_msg_t *m, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return NULL; }
    if(sock < 0 && gui_connect() < 0) return NULL;
    gui_window_t *win = calloc(1, sizeof(gui_window_t));
    if(win == NULL) { errno = ENOMEM; return NULL; }
    win->fd = -1;
    win->vmo = H_INVALID;
    win->surface = H_INVALID;
    win->fd = new_buffer(w, h, &win->canvas.pixels, &win->vmo, &win->surface);
    if(win->fd < 0) { free_window(win); return NULL; }
    if(gui_canvas_init(&win->canvas, win->canvas.pixels, w, h, w) < 0) {
        int e = errno;
        munmap(win->canvas.pixels, (size_t)w * h * 4);
        close(win->fd); h_close(win->surface); h_close(win->vmo); free(win);
        errno = e; return NULL;
    }
    m->type = GUI_CREATE; m->w = w; m->h = h;
    if(send_msg(m, win->fd) < 0) { free_window(win); return NULL; }
    while(1) {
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
void gui_screen_size(int *w, int *h) { *w = screen_w; *h = screen_h; }
void gui_destroy(gui_window_t *win) {
    if(win == NULL) return;
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DESTROY; m.win = win->id; send_msg(&m, -1);
    for(gui_window_t **pp = &windows; *pp; pp = &(*pp)->next)
        if(*pp == win) { *pp = win->next; break; }
    free_window(win);
}
int gui_damage(gui_window_t *win, int x, int y, int w, int h) {
    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_DAMAGE; m.win = win->id;
    if(w <= 0 || h <= 0) { x = y = 0; w = win->canvas.width; h = win->canvas.height; }
    m.x = x; m.y = y; m.w = w; m.h = h;
    win->frame_pending = 1; return send_msg(&m, -1);
}
int gui_resize(gui_window_t *win, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) { errno = EINVAL; return -1; }
    uint32_t *px;
    int vmo = H_INVALID, surface = H_INVALID;
    int fd = new_buffer(w, h, &px, &vmo, &surface);
    if(fd < 0) return -1;

    uint32_t *old_pixels = win->canvas.pixels;
    size_t old_size = (size_t)win->canvas.width * win->canvas.height * 4;
    for(int y = 0; y < h; y++) if(y < win->canvas.height) {
        int k = w < win->canvas.width ? w : win->canvas.width;
        memcpy(px + y * w, win->canvas.pixels + y * win->canvas.stride, k * 4);
    }

    gui_canvas_t new_canvas;
    if(gui_canvas_init(&new_canvas, px, w, h, w) < 0) {
        int e = errno;
        munmap(px, (size_t)w * h * 4); close(fd); h_close(surface); h_close(vmo);
        errno = e; return -1;
    }

    munmap(old_pixels, old_size);
    close(win->fd);
    h_close(win->surface);
    h_close(win->vmo);
    win->fd = fd;
    win->vmo = vmo;
    win->surface = surface;
    win->canvas = new_canvas;

    gui_msg_t m; memset(&m, 0, sizeof(m));
    m.type = GUI_BUFFER; m.win = win->id; m.w = w; m.h = h;
    win->frame_pending = 1; return send_msg(&m, fd);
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
int gui_pending(void) { return q_count; }
int gui_event(gui_event_t *ev, int timeout_ms) {
    if(q_count) { *ev = queue[q_head]; q_head = (q_head + 1) % QUEUE; q_count--; return 1; }
    int r = read_msg(ev, timeout_ms);
    if(r == 1) handle(ev);
    return r;
}


/* Legacy window drawing API: all state lives in win->canvas. */
void gui_clip_reset(gui_window_t *win) { if(win) gui_canvas_clip_reset(&win->canvas); }
int gui_clip_push(gui_window_t *win, int x, int y, int w, int h) { return win ? gui_canvas_clip_push(&win->canvas,x,y,w,h) : -1; }
int gui_clip_pop(gui_window_t *win) { return win ? gui_canvas_clip_pop(&win->canvas) : -1; }
void gui_pixel(gui_window_t *win, int x, int y, uint32_t rgb) { if(win) gui_canvas_pixel(&win->canvas,x,y,rgb); }
void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb) { if(win) gui_canvas_fill(&win->canvas,x,y,w,h,rgb); }
int gui_text(gui_window_t *win, int x, int y, const char *str, uint32_t rgb, int scale) { return win ? gui_canvas_text(&win->canvas,x,y,str,rgb,scale) : x; }
