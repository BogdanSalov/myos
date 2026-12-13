/*
 * Client side of the compositor protocol (include/lib/gui.h)
 */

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
#include <lib/font8x8.h>

#define QUEUE 64

static int sock = -1;
static gui_window_t *windows = NULL;
static gui_msg_t queue[QUEUE];          // events read while waiting for an answer
static int q_head = 0, q_count = 0;
static int screen_w = 0, screen_h = 0;  // from GUI_CREATED

int gui_fd(void) {
    return sock;
}

int gui_connect(void) {
    if(sock >= 0)
        return 0;
    // The shell of the compositor (compositor -s): a connection made for it.
    // Taken once: the programs it starts connect like everybody else
    char *inherited = getenv("GUI_FD");
    if(inherited) {
        int fd = atoi(inherited);
        unsetenv("GUI_FD");
        if(fd > 2 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0) {
            sock = fd;
            return 0;
        }
    }
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, GUI_SOCKET);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if(s < 0)
        return -1;
    if(connect(s, (struct sockaddr *) &a, sizeof(a)) < 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    sock = s;
    return 0;
}

static void free_window(gui_window_t *w) {
    if(w->pixels)
        munmap(w->pixels, (size_t) w->w * w->h * 4);
    if(w->fd >= 0)
        close(w->fd);
    free(w);
}

void gui_disconnect(void) {
    while(windows) {
        gui_window_t *n = windows->next;
        free_window(windows);
        windows = n;
    }
    if(sock >= 0)
        close(sock);
    sock = -1;
    q_head = q_count = 0;
}

static int send_msg(gui_msg_t *m, int fd) {
    if(sock < 0) {
        errno = ENOTCONN;
        return -1;
    }
    long r = fd >= 0 ? send_fds(sock, m, sizeof(*m), &fd, 1) : send(sock, m, sizeof(*m), MSG_NOSIGNAL);
    if(r < (long) sizeof(*m)) {
        if(r >= 0)      // a part went: the rest must follow (the stream stays in step)
            return send(sock, (char *) m + r, sizeof(*m) - r, MSG_NOSIGNAL) == (long) (sizeof(*m) - r) ? 0 : -1;
        return -1;
    }
    return 0;
}

// One message from the socket: 1, 0 nothing before the timeout, -1 gone
static int read_msg(gui_msg_t *m, int timeout_ms) {
    if(sock < 0)
        return -1;
    struct pollfd p = { sock, POLLIN, 0 };
    int r = poll(&p, 1, timeout_ms);
    if(r < 0)
        return errno == EINTR ? 0 : -1;
    if(r == 0)
        return 0;
    long got = 0;
    while(got < (long) sizeof(*m)) {
        long n = read(sock, (char *) m + got, sizeof(*m) - got);
        if(n < 0 && errno == EINTR)
            continue;
        if(n <= 0)
            return -1;
        got += n;
    }
    return 1;
}

gui_window_t *gui_window(uint32_t id) {
    for(gui_window_t *w = windows; w; w = w->next)
        if(w->id == id)
            return w;
    return NULL;
}

static void handle(gui_msg_t *m) {
    gui_window_t *w = gui_window(m->win);
    if(w && m->type == GUI_FRAME)
        w->frame_pending = 0;
}

static void enqueue(gui_msg_t *m) {
    if(q_count == QUEUE) {      // full: the oldest goes
        q_head = (q_head + 1) % QUEUE;
        q_count--;
    }
    queue[(q_head + q_count) % QUEUE] = *m;
    q_count++;
}

/**
 * A memfd of w x h pixels, mapped: the descriptor, -1 on failure
 */
static int new_buffer(int w, int h, uint32_t **pixels) {
    int fd = memfd_create("gui-window", MFD_CLOEXEC);
    if(fd < 0)
        return -1;
    size_t size = (size_t) w * h * 4;
    if(ftruncate(fd, (long) size) < 0) {
        close(fd);
        return -1;
    }
    *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if(*pixels == MAP_FAILED) {
        close(fd);
        return -1;
    }
    return fd;
}

/**
 * Sends GUI_CREATE m (type, role fields and the title filled by the caller) with a
 * new w x h buffer and waits for GUI_CREATED
 */
static gui_window_t *create_surface(gui_msg_t *m, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) {
        errno = EINVAL;
        return NULL;
    }
    if(sock < 0 && gui_connect() < 0)
        return NULL;
    gui_window_t *win = calloc(1, sizeof(gui_window_t));
    if(win == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    win->fd = new_buffer(w, h, &win->pixels);
    if(win->fd < 0) {
        free(win);
        return NULL;
    }
    win->w = w;
    win->h = h;
    m->type = GUI_CREATE;
    m->w = w;
    m->h = h;
    if(send_msg(m, win->fd) < 0) {
        free_window(win);
        return NULL;
    }
    // The answer; other events meanwhile wait in the queue
    while(1) {
        int r = read_msg(m, -1);
        if(r < 0) {
            free_window(win);
            errno = ECONNRESET;
            return NULL;
        }
        if(r == 0)
            continue;
        if(m->type == GUI_CREATED && m->win != 0 && gui_window(m->win) == NULL) {
            win->id = m->win;
            win->x = m->x;
            win->y = m->y;
            if(m->code && m->value > 0) {
                screen_w = (int) m->code;
                screen_h = m->value;
            }
            break;
        }
        if(m->type == GUI_ERROR && (m->value == 0 || m->value == GUI_CREATE)) {
            free_window(win);
            errno = m->code ? (int) m->code : EINVAL;
            return NULL;
        }
        handle(m);
        enqueue(m);
    }
    win->next = windows;
    windows = win;
    return win;
}

gui_window_t *gui_create(const char *title, int w, int h, int flags) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.code = flags;
    m.value = GUI_ROLE_WINDOW;
    strncpy(m.text, title ? title : "", GUI_TITLE_LEN - 1);
    return create_surface(&m, w, h);
}

gui_window_t *gui_create_panel(const char *title, int w, int h, int anchor, int exclusive) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.value = GUI_ROLE_PANEL;
    m.x = anchor;
    m.y = exclusive;
    strncpy(m.text, title ? title : "", GUI_TITLE_LEN - 1);
    return create_surface(&m, w, h);
}

gui_window_t *gui_create_popup(gui_window_t *parent, int x, int y, int w, int h) {
    if(parent == NULL) {
        errno = EINVAL;
        return NULL;
    }
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.value = GUI_ROLE_POPUP;
    m.ch = parent->id;
    m.x = x;
    m.y = y;
    gui_window_t *win = create_surface(&m, w, h);
    return win;
}

void gui_screen_size(int *w, int *h) {
    *w = screen_w;
    *h = screen_h;
}

void gui_destroy(gui_window_t *win) {
    if(win == NULL)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_DESTROY;
    m.win = win->id;
    send_msg(&m, -1);
    for(gui_window_t **pp = &windows; *pp; pp = &(*pp)->next) {
        if(*pp == win) {
            *pp = win->next;
            break;
        }
    }
    free_window(win);
}

int gui_damage(gui_window_t *win, int x, int y, int w, int h) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_DAMAGE;
    m.win = win->id;
    if(w <= 0 || h <= 0) {
        x = y = 0;
        w = win->w;
        h = win->h;
    }
    m.x = x;
    m.y = y;
    m.w = w;
    m.h = h;
    win->frame_pending = 1;
    return send_msg(&m, -1);
}

int gui_resize(gui_window_t *win, int w, int h) {
    if(w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H) {
        errno = EINVAL;
        return -1;
    }
    uint32_t *px;
    int fd = new_buffer(w, h, &px);
    if(fd < 0)
        return -1;
    // Keep what fits of the old picture
    for(int y = 0; y < h; y++) {
        if(y < win->h) {
            int k = w < win->w ? w : win->w;
            memcpy(px + y * w, win->pixels + y * win->w, k * 4);
        }
    }
    munmap(win->pixels, (size_t) win->w * win->h * 4);
    close(win->fd);
    win->pixels = px;
    win->fd = fd;
    win->w = w;
    win->h = h;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_BUFFER;
    m.win = win->id;
    m.w = w;
    m.h = h;
    win->frame_pending = 1;
    return send_msg(&m, fd);
}

int gui_set_title(gui_window_t *win, const char *title) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_TITLE;
    m.win = win->id;
    strncpy(m.text, title, GUI_TITLE_LEN - 1);
    return send_msg(&m, -1);
}

static int send_simple(uint32_t type, uint32_t win, uint32_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.win = win;
    m.code = code;
    m.value = value;
    return send_msg(&m, -1);
}

int gui_set_fullscreen(gui_window_t *win, int on) {
    return send_simple(GUI_FULLSCREEN, win->id, 0, on ? 1 : 0);
}

int gui_set_maximized(gui_window_t *win, int on) {
    return send_simple(GUI_MAXIMIZE, win->id, 0, on ? 1 : 0);
}

int gui_minimize(gui_window_t *win) {
    return send_simple(GUI_MANAGE, 0, win->id, GUI_MANAGE_MINIMIZE);
}

int gui_watch_windows(int on) {
    return send_simple(GUI_WATCH, 0, 0, on ? 1 : 0);
}

int gui_manage(uint32_t id, int action) {
    return send_simple(GUI_MANAGE, 0, id, action);
}

int gui_pending(void) {
    return q_count;
}

int gui_event(gui_event_t *ev, int timeout_ms) {
    if(q_count) {
        *ev = queue[q_head];
        q_head = (q_head + 1) % QUEUE;
        q_count--;
        return 1;
    }
    int r = read_msg(ev, timeout_ms);
    if(r == 1)
        handle(ev);
    return r;
}

void gui_fill(gui_window_t *win, int x, int y, int w, int h, uint32_t rgb) {
    if(x < 0) { w += x; x = 0; }
    if(y < 0) { h += y; y = 0; }
    if(x + w > win->w) w = win->w - x;
    if(y + h > win->h) h = win->h - y;
    for(int j = 0; j < h; j++) {
        uint32_t *row = win->pixels + (y + j) * win->w + x;
        for(int i = 0; i < w; i++)
            row[i] = rgb;
    }
}

int gui_text(gui_window_t *win, int x, int y, const char *s, uint32_t rgb, int scale) {
    if(scale < 1)
        scale = 1;
    for(; *s; s++, x += 8 * scale) {
        const unsigned char *g = font8x8[(unsigned char) *s & 0x7F];
        for(int r = 0; r < 8; r++)
            for(int c = 0; c < 8; c++)
                if(g[r] & (0x80 >> c))
                    gui_fill(win, x + c * scale, y + r * scale, scale, scale, rgb);
    }
    return x;
}
