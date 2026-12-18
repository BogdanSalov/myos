#include "desktop.h"
#include "panel_applets.h"
#include <gui_redraw.h>
#include <gui_text.h>
/*
 * shell: the desktop shell of the compositor (lib/libgui/include/gui.h)
 *
 * A panel along the bottom of the screen (GUI_ROLE_PANEL: no frame, above the
 * windows, its height kept free of maximized windows) with the START button,
 * a button for every window (GUI_WATCH: the compositor's window list; click:
 * activate, or minimize the active one; middle click: close) and a row of applets.
 * START opens the start menu, a popup of the panel (GUI_ROLE_POPUP): the
 * programs of the .desktop files in /config/applications (Type=Application,
 * X-MyOS-Windowed=true, Exec=/apps/...), a search line (typing goes to the
 * open menu), power off and restart. A press outside the menu closes it.
 *
 * The compositor starts it (compositor -s shell, the default) with a
 * privileged connection; started any other way it can't make the panel.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gui.h>
#include <input.h>
#include <app.h>
#include <libsys.h>
#include <gui_font.h>

#define PANEL_H     32
#define MENU_W      420
#define MENU_H      440
#define MAX_APPS    APP_MAX_APPS
#define MAX_TASKS   32
#define NAME_LEN    64
#define EXEC_LEN    128
#define ARGS_LEN    192
#define ROW_H       30
#define LIST_Y      64                  // first row of the menu's list
#define POWER_H     52                  // the power row at the bottom of the menu
#define START_W     76
#define TASK_X0     (START_W + 12)
#define TASK_MAX_W  180

#define C_BG        0x151923
#define C_PANEL2    0x293448
#define C_ACCENT    0x4D8DFF
#define C_RED       0xE06C75

typedef struct {
    uint32_t id;
    int state;                          // GUI_STATE_* | GUI_WIN_FOCUSED
    char title[GUI_TITLE_LEN];
} task_t;

static app_entry_t apps[MAX_APPS];
static uint32_t app_count;
static mx_status_t app_load_status;
static app_client_t app_service = { MX_HANDLE_INVALID, MX_HANDLE_INVALID };
static int app_service_connected;
static task_t tasks[MAX_TASKS];
static int task_count;

static gui_window_t *panel, *menu;
static gui_redraw_t panel_dirty = { .full = 1 }, menu_dirty = { .full = 1 };
static int panel_hover = -1;            // task button under the pointer, -2: START

static char search[256];                // a path (starts with '/') opens via appd
static int search_len;
static int selected;                    // row of the visible list (keyboard)
static int scroll_offset;
static int menu_hover = -1;             // row under the pointer
static int confirm_action;              // 0 none, 1 power off, 2 restart

/* ------------------------------------------------------------------------- */
/* Applications (.desktop files)                                             */
/* ------------------------------------------------------------------------- */

static int connect_app_service(void) {
    if(app_service_connected)
        return 1;

    mx_handle_t root = mx_startup_handle(0);
    mx_status_t st;
    if(root == MX_HANDLE_INVALID) {
        app_load_status = MX_ERR_BAD_HANDLE;
        fprintf(stderr, "shell: no startup registry handle for appd\n");
        return 0;
    }
    st = app_connect(root, &app_service);
    if(st != MX_OK) {
        app_load_status = st;
        fprintf(stderr, "shell: failed to connect to appd: %s\n", strerror(-st));
        return 0;
    }

    app_service_connected = 1;
    printf("shell: successfully connected to appd\n");
    st = app_subscribe(&app_service);
    if(st != MX_OK)
        fprintf(stderr, "shell: appd event subscription failed: %s\n", strerror(-st));
    return 1;
}

static int filtered[MAX_APPS], filtered_count;
static int filter_dirty = 1;
static void keep_selected_visible(void);

static void load_apps(void) {
    filter_dirty = 1;
    app_entry_t found[APP_MAX_APPS];
    uint32_t count = 0;
    app_count = 0;
    app_load_status = MX_OK;

    if(!connect_app_service())
        return;

    mx_status_t st = app_list(&app_service, found, APP_MAX_APPS, &count);

    if(st != MX_OK) {
        app_disconnect(&app_service);
        app_service_connected = 0;
        if(!connect_app_service())
            return;
        st = app_list(&app_service, found, APP_MAX_APPS, &count);
        if(st != MX_OK) {
            app_load_status = st;
            fprintf(stderr, "shell: appd list request failed: %s\n", strerror(-st));
            return;
        }
    }

    for(uint32_t i = 0; i < count && app_count < MAX_APPS; i++) {
        uint32_t flags = found[i].flags;
        if(!(flags & APP_FLAG_WINDOWED) ||
            (flags & (APP_FLAG_TERMINAL | APP_FLAG_HIDDEN | APP_FLAG_NO_DISPLAY)))
            continue;

        apps[app_count++] = found[i];
    }
    /* appd already supplies entries sorted by name. */
}

static void handle_app_events(void) {
    if(!app_service_connected || app_service.event_channel == MX_HANDLE_INVALID)
        return;

    int changed = 0;
    for(;;) {
        app_event_t event;
        mx_status_t st = app_event_read(&app_service, &event);
        if(st == MX_ERR_SHOULD_WAIT)
            break;
        if(st == MX_ERR_PEER_CLOSED) {
            mx_handle_close(app_service.event_channel);
            app_service.event_channel = MX_HANDLE_INVALID;
            fprintf(stderr, "shell: appd event channel closed; resubscribing\n");
            changed = 1;
            st = app_subscribe(&app_service);
            if(st != MX_OK)
                fprintf(stderr, "shell: appd resubscription failed: %s\n", strerror(-st));
            break;
        }
        if(st != MX_OK) {
            fprintf(stderr, "shell: invalid appd event: %s\n", strerror(-st));
            break;
        }
        if(event.type == APP_EVENT_CATALOG_CHANGED) changed = 1;
    }
    if(changed) {
        load_apps();
        keep_selected_visible();
        if(menu) gui_redraw_all(&menu_dirty);
    }
}

static int lower(int c) {
    return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

// The search text anywhere in the name, case ignored
static int matches(const char *name) {
    for(const char *s = name; ; s++) {
        int k = 0;
        while(k < search_len && s[k] && lower(s[k]) == lower(search[k]))
            k++;
        if(k == search_len)
            return 1;
        if(!*s)
            return 0;
    }
}

static int visible_count(void) {
    if(filter_dirty) {
        filtered_count = 0;
        for(uint32_t i = 0; i < app_count; i++)
            if(!search_len || matches(apps[i].name)) filtered[filtered_count++] = i;
        filter_dirty = 0;
    }
    return filtered_count;
}

static int visible_app(int n) {
    return n >= 0 && n < visible_count() ? filtered[n] : -1;
}

static int list_rows(void) {
    return gui_list_rows(MENU_H - LIST_Y - POWER_H - 8, ROW_H);
}

static void launch(uint32_t index) {
    if(index >= app_count)
        return;
    if(!connect_app_service()) {
        printf("shell: appd is unavailable\n");
        return;
    }

    mx_status_t st = app_launch(&app_service, apps[index].id, 0);
    if(st != MX_OK)
        printf("shell: %s: %s\n", apps[index].id, strerror(-st));
}

/* Open a path through appd (desktop items, a path typed in the menu). appd
 * may have been restarted: reconnect once. */
static mx_status_t open_desktop_path(const char *path) {
    mx_status_t status = MX_ERR_PEER_CLOSED;
    for(int attempt = 0; attempt < 2; attempt++) {
        if(!connect_app_service())
            return app_load_status;
        status = app_open(&app_service, path);
        if(status != MX_ERR_PEER_CLOSED && status != MX_ERR_BAD_HANDLE)
            break;
        app_disconnect(&app_service);
        app_service_connected = 0;
    }
    return status;
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

static void text(gui_window_t *w, int x, int y, const char *s, uint32_t c, int width) {
    gui_canvas_text_ellipsized(&w->canvas, x, y, width, s, c, 1);
}

// Width of one task button, and where they start
static int task_w(void) {
    int room = shell_applets_left() - TASK_X0 - 4;
    if(task_count == 0 || room <= 0)
        return 0;
    int bw = room / task_count;
    return bw <= 4 ? 0 : bw > TASK_MAX_W ? TASK_MAX_W : bw;
}

static void draw_panel(gui_window_t *w) {
    gui_fill(w, 0, 0, w->canvas.width, w->canvas.height, SHELL_PANEL_BG);
    gui_fill(w, 0, 0, w->canvas.width, 1, SHELL_PANEL_LINE);
    gui_rect_t clip = w->canvas.clip_stack[w->canvas.clip_depth - 1];
    if(clip.x < 4 + START_W) {
        uint32_t bg = menu ? C_ACCENT : panel_hover == -2 ? SHELL_PANEL_HOVER : C_PANEL2;
        gui_fill(w, 4, 4, START_W, w->canvas.height - 8, bg);
        gui_fill(w, 12, 11, 10, 10, menu ? 0xFFFFFF : C_ACCENT);
        text(w, 28, 12, "START", SHELL_PANEL_TEXT, 52);
    }
    int bw = task_w();
    for(int i = 0; bw > 0 && i < task_count; i++) {
        int x = TASK_X0 + i * bw;
        if(x >= clip.x + clip.w)
            break;
        if(x + bw <= clip.x)
            continue;
        task_t *t = &tasks[i];
        int focused = (t->state & GUI_WIN_FOCUSED) && !(t->state & GUI_STATE_MINIMIZED);
        uint32_t bg = focused ? SHELL_PANEL_HOVER : panel_hover == i ? C_PANEL2 : SHELL_PANEL_BG;
        gui_fill(w, x, 4, bw - 4, w->canvas.height - 8, bg);
        if(focused)
            gui_fill(w, x, w->canvas.height - 6, bw - 4, 2, C_ACCENT);
        text(w, x + 8, 12, t->title[0] ? t->title : "(untitled)",
             (t->state & GUI_STATE_MINIMIZED) ? SHELL_PANEL_MUTED : SHELL_PANEL_TEXT, bw - 16);
    }
    shell_applets_draw(&w->canvas);
}

static void draw_menu(gui_window_t *w) {
    gui_fill(w, 0, 0, w->canvas.width, w->canvas.height, C_BG);
    gui_fill(w, 0, 0, w->canvas.width, 1, SHELL_PANEL_LINE);
    gui_fill(w, 0, 0, 1, w->canvas.height, SHELL_PANEL_LINE);
    gui_fill(w, w->canvas.width - 1, 0, 1, w->canvas.height, SHELL_PANEL_LINE);
    // Header: the search line
    gui_fill(w, 1, 1, w->canvas.width - 2, 48, SHELL_PANEL_BG);
    gui_fill(w, 12, 10, 28, 28, C_ACCENT);
    text(w, 22, 20, "M", 0xFFFFFF, 12);
    gui_fill(w, 52, 10, w->canvas.width - 64, 28, C_BG);
    if(search_len) {
        int cx = gui_canvas_text_ellipsized(&w->canvas, 62, 20,
                       w->canvas.width - 84, search, SHELL_PANEL_TEXT, 1);
        gui_fill(w, cx, 18, 2, 12, C_ACCENT);
    } else {
        text(w, 62, 20, "Type to search", SHELL_PANEL_MUTED, 244);
    }
    // The applications
    text(w, 16, LIST_Y - 10, "APPLICATIONS", SHELL_PANEL_MUTED, 164);
    int rows = list_rows(), total = visible_count();
    int first, end;
    gui_list_clip_rows(&w->canvas, LIST_Y, ROW_H, rows, &first, &end);
    for(int r = first; r < end; r++) {
        int index = visible_app(scroll_offset + r);
        if(index < 0)
            break;
        int y = LIST_Y + r * ROW_H;
        if(scroll_offset + r == selected)
            gui_fill(w, 8, y, w->canvas.width - 16, ROW_H - 4, C_PANEL2);
        else if(r == menu_hover)
            gui_fill(w, 8, y, w->canvas.width - 16, ROW_H - 4, SHELL_PANEL_BG);
        static const uint32_t colors[] = { 0x5686D8, 0x4AAB88, 0xB47BCB, 0xC18A50 };
        gui_fill(w, 16, y + 5, 16, 16, colors[index % 4]);
        text(w, 42, y + 9, apps[index].name, SHELL_PANEL_TEXT, w->canvas.width - 60);
    }
    if(total == 0) {
        const char *empty = search[0] == '/' ? "Enter: open this path" :
                            app_load_status != MX_OK ? "appd unavailable" :
                            app_count ? "Nothing found" : "No applications";
        text(w, 16, LIST_Y + 10, empty, SHELL_PANEL_MUTED, 244);
    }
    if(total > rows) {      // a scroll bar
        int track = rows * ROW_H, bar = track * rows / total;
        gui_fill(w, w->canvas.width - 6, LIST_Y + track * scroll_offset / total, 3, bar, SHELL_PANEL_LINE);
    }
    // Power
    int py = w->canvas.height - POWER_H;
    gui_fill(w, 1, py, w->canvas.width - 2, POWER_H - 1, SHELL_PANEL_BG);
    if(confirm_action) {
        text(w, 16, py + 22, confirm_action == 1 ? "Power off?" : "Restart?", SHELL_PANEL_TEXT, 100);
        gui_fill(w, w->canvas.width - 172, py + 11, 76, 30, C_RED);
        text(w, w->canvas.width - 146, py + 22, "YES", SHELL_PANEL_TEXT, 28);
        gui_fill(w, w->canvas.width - 88, py + 11, 76, 30, SHELL_PANEL_LINE);
        text(w, w->canvas.width - 58, py + 22, "NO", SHELL_PANEL_TEXT, 20);
    } else {
        gui_fill(w, w->canvas.width - 220, py + 11, 100, 30, C_PANEL2);
        text(w, w->canvas.width - 210, py + 22, "POWER OFF", SHELL_PANEL_TEXT, 76);
        gui_fill(w, w->canvas.width - 112, py + 11, 100, 30, C_PANEL2);
        text(w, w->canvas.width - 94, py + 22, "RESTART", SHELL_PANEL_TEXT, 60);
    }
}

/* ------------------------------------------------------------------------- */
/* The menu                                                                  */
/* ------------------------------------------------------------------------- */

static int profile_fonts;

static void report_font_profile(const char *phase) {
    if(!profile_fonts) return;
    gui_font_profile_t profile;
    gui_font_profile_read(&profile);
    fprintf(stderr,
        "shell: font-profile phase=%s draws=%llu glyphs=%llu prepare_ns=%llu raster_ns=%llu raster_max_ns=%llu blend_ns=%llu blend_max_ns=%llu glyph_pixels=%llu workspace_growths=%llu workspace_bytes=%llu\n",
        phase,
        (unsigned long long)profile.draws,
        (unsigned long long)profile.glyphs,
        (unsigned long long)profile.prepare_ns,
        (unsigned long long)profile.rasterize_ns,
        (unsigned long long)profile.rasterize_max_ns,
        (unsigned long long)profile.blend_ns,
        (unsigned long long)profile.blend_max_ns,
        (unsigned long long)profile.glyph_pixels,
        (unsigned long long)profile.workspace_growths,
        (unsigned long long)profile.workspace_bytes);
    gui_font_profile_reset();
}

static void close_menu(void) {
    if(!menu)
        return;
    report_font_profile("close");
    gui_destroy(menu);
    menu = NULL;
    gui_redraw_all(&panel_dirty);
}

static void open_menu(void) {
    if(menu)
        return;
    if(!app_service_connected || app_load_status != MX_OK ||
       app_service.event_channel == MX_HANDLE_INVALID)
        load_apps();
    if(search_len) filter_dirty = 1;
    search_len = 0;
    search[0] = 0;
    selected = scroll_offset = 0;
    menu_hover = -1;
    confirm_action = 0;
    // Above the panel, at its left end (the compositor keeps it on the screen)
    menu = gui_create_popup(panel, 0, -MENU_H, MENU_W, MENU_H);
    if(!menu)
        printf("shell: no menu: %s\n", strerror(errno));
    gui_redraw_all(&menu_dirty);
    gui_redraw_all(&panel_dirty);
}

static void keep_selected_visible(void) {
    int rows = list_rows(), total = visible_count();
    if(selected >= total) selected = total - 1;
    if(selected < 0) selected = 0;
    scroll_offset = gui_list_reveal(scroll_offset, selected, total, rows);
}

static void menu_scroll(int d) {
    scroll_offset = gui_list_scroll((int64_t)scroll_offset + d, visible_count(), list_rows());
    gui_redraw_all(&menu_dirty);
}

static void menu_click(int x, int y) {
    int py = menu->canvas.height - POWER_H;
    if(y >= py + 11 && y < py + 41) {
        if(confirm_action) {
            if(x >= menu->canvas.width - 172 && x < menu->canvas.width - 96) {
                if(confirm_action == 1) poweroff();
                else reboot();
            }
            confirm_action = 0;
        } else if(x >= menu->canvas.width - 220 && x < menu->canvas.width - 120) {
            confirm_action = 1;
        } else if(x >= menu->canvas.width - 112 && x < menu->canvas.width - 12) {
            confirm_action = 2;
        }
        gui_redraw_all(&menu_dirty);
        return;
    }
    if(y >= LIST_Y && y < LIST_Y + list_rows() * ROW_H && x >= 8 && x < menu->canvas.width - 8) {
        int index = visible_app(scroll_offset + (y - LIST_Y) / ROW_H);
        if(index >= 0) {
            launch(index);
            close_menu();
        }
    }
}

static void menu_key(gui_event_t *ev) {
    if(ev->value == 0)
        return;
    if(ev->ch == 27) {
        if(confirm_action) {
            confirm_action = 0;
            gui_redraw_all(&menu_dirty);
        } else {
            close_menu();
        }
    } else if(ev->ch == '\b' || ev->ch == 127) {
        if(search_len)
            search[--search_len] = 0;
        filter_dirty = 1;
        selected = scroll_offset = 0;
        gui_redraw_all(&menu_dirty);
    } else if(ev->ch == '\n' || ev->ch == '\r') {
        int index = visible_app(selected);
        if(index >= 0) {
            launch(index);
            close_menu();
        } else if(search[0] == '/') {
            mx_status_t st = open_desktop_path(search);
            if(st != MX_OK)
                printf("shell: open %s: %s\n", search, strerror(-st));
            close_menu();
        }
    } else if(ev->ch == KEY_UP || ev->ch == KEY_DOWN) {
        selected += ev->ch == KEY_UP ? -1 : 1;
        keep_selected_visible();
        gui_redraw_all(&menu_dirty);
    } else if(ev->ch >= 32 && ev->ch < 127 && search_len < (int) sizeof(search) - 1) {
        search[search_len++] = (char) ev->ch;
        search[search_len] = 0;
        filter_dirty = 1;
        selected = scroll_offset = 0;
        gui_redraw_all(&menu_dirty);
    }
}

/* ------------------------------------------------------------------------- */
/* The panel                                                                 */
/* ------------------------------------------------------------------------- */

static int task_at(int x) {
    int bw = task_w();
    if(bw <= 0 || x < TASK_X0)
        return -1;
    int i = (x - TASK_X0) / bw;
    return i < task_count && x - TASK_X0 - i * bw < bw - 4 ? i : -1;
}

static void panel_click(int x, int y, int button) {
    if(button == BTN_LEFT && x >= shell_applets_left()) {
        close_menu();
        if(shell_applets_click(panel, &panel_dirty, x, y))
            return;
    }
    shell_applets_close(panel, &panel_dirty);
    if(x >= 4 && x < 4 + START_W) {
        if(button != BTN_LEFT)
            return;
        if(menu)
            close_menu();
        else
            open_menu();
        return;
    }
    int i = task_at(x);
    if(i < 0)
        return;
    close_menu();
    task_t *t = &tasks[i];
    if(button == BTN_MIDDLE)
        gui_manage(t->id, GUI_MANAGE_CLOSE);
    else if(button == BTN_LEFT)
        gui_manage(t->id, (t->state & GUI_WIN_FOCUSED) && !(t->state & GUI_STATE_MINIMIZED) ?
                   GUI_MANAGE_MINIMIZE : GUI_MANAGE_ACTIVATE);
}

static void panel_damage_button(int button) {
    int bw = task_w();
    if(button == -2)
        gui_redraw_add(&panel_dirty, panel, (gui_rect_t){4, 4, START_W, panel->canvas.height - 8});
    else if(button >= 0 && bw > 0)
        gui_redraw_add(&panel_dirty, panel, (gui_rect_t){TASK_X0 + button * bw, 4,
                       bw, panel->canvas.height - 8});
}

static void panel_motion(int x, int y) {
    shell_applets_motion(panel, &panel_dirty, x, y);
    int h = x >= 4 && x < 4 + START_W ? -2 : task_at(x);
    if(h != panel_hover) {
        panel_damage_button(panel_hover);
        panel_damage_button(h);
        panel_hover = h;
    }
}

static void menu_set_hover(int row) {
    if(row == menu_hover) return;
    int visible = list_rows();
    gui_list_damage_row(&menu_dirty, menu, menu_hover, 0, visible, LIST_Y, ROW_H);
    gui_list_damage_row(&menu_dirty, menu, row, 0, visible, LIST_Y, ROW_H);
    menu_hover = row;
}

// GUI_WINDOW / GUI_WINDOW_GONE: the window list (kept in the order they came)
static void task_event(gui_event_t *ev) {
    int i = 0;
    while(i < task_count && tasks[i].id != ev->code)
        i++;
    if(ev->type == GUI_WINDOW_GONE) {
        if(i < task_count) {
            memmove(&tasks[i], &tasks[i + 1], (task_count - i - 1) * sizeof(task_t));
            task_count--;
        }
    } else {
        if(i == task_count) {
            if(task_count == MAX_TASKS)
                return;
            task_count++;
        }
        tasks[i].id = ev->code;
        tasks[i].state = ev->value;
        memcpy(tasks[i].title, ev->text, GUI_TITLE_LEN);
        tasks[i].title[GUI_TITLE_LEN - 1] = 0;
    }
    panel_hover = -1;
    gui_redraw_all(&panel_dirty);
}

int main(void) {
    if(gui_connect() < 0) {
        printf("shell: no compositor (%s)\n", strerror(errno));
        return 1;
    }
    // Along the bottom edge, as wide as the screen (the compositor sends the size)
    panel = gui_create_panel("shell", 640, PANEL_H, GUI_EDGE_BOTTOM | GUI_EDGE_LEFT | GUI_EDGE_RIGHT, PANEL_H);
    if(!panel) {
        if(errno == EPERM)
            printf("shell: only the compositor can start the desktop shell (compositor -s shell)\n");
        else
            printf("shell: no panel (%s)\n", strerror(errno));
        gui_disconnect();
        return 1;
    }

    gui_window_t *desktop = shell_desktop_create();
    const char *profile = getenv("GUI_FONT_PROFILE");
    profile_fonts = profile && !strcmp(profile, "1");
    gui_font_profile_enable(profile_fonts);
    fprintf(stderr, "shell\n");
    load_apps();
    gui_watch_windows(1);
    shell_applets_layout(panel, TASK_X0);
    while(1) {
        handle_app_events();
        shell_desktop_update(desktop, panel->canvas.height);
        shell_applets_update(panel, &panel_dirty);
        gui_redraw_run(&panel_dirty, panel, draw_panel);
        if(gui_redraw_run(&menu_dirty, menu, draw_menu) > 0) {
            /* Emit a per-redraw sample: waiting until menu close loses the
             * only useful profile when the menu appears to freeze. */
            report_font_profile("menu-redraw");
        }
        // Programs started from the menu that ended
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0)
            break;          // the compositor is gone
        if(r == 0)
            continue;
        if(ev.type == GUI_WINDOW || ev.type == GUI_WINDOW_GONE) {
            task_event(&ev);
            continue;
        }
        if(desktop && ev.win == desktop->id) {
            shell_desktop_event(desktop, &ev, panel->canvas.height, open_desktop_path);
            continue;
        }
        if(shell_applets_event(panel, &panel_dirty, &ev))
            continue;
        int on_panel = ev.win == panel->id, on_menu = menu && ev.win == menu->id;
        switch(ev.type) {
            case GUI_RESIZE:
                if(on_panel && gui_resize(panel, ev.w, ev.h) == 0) {
                    shell_applets_close(panel, &panel_dirty);
                    shell_applets_layout(panel, TASK_X0);
                    panel_hover = -1;
                    gui_redraw_all(&panel_dirty);
                }
                break;
            case GUI_POPUP_DONE:
                if(on_menu)
                    close_menu();
                break;
            case GUI_BUTTON:
                if(ev.value != 1)
                    break;
                if(on_panel)
                    panel_click(ev.x, ev.y, ev.code);
                else if(on_menu && ev.code == BTN_LEFT)
                    menu_click(ev.x, ev.y);
                break;
            case GUI_MOTION:
                if(on_panel) {
                    panel_motion(ev.x, ev.y);
                } else if(on_menu) {
                    int row = ev.y >= LIST_Y && ev.y < LIST_Y + list_rows() * ROW_H ? (ev.y - LIST_Y) / ROW_H : -1;
                    menu_set_hover(row);
                }
                break;
            case GUI_ENTER:
                if(on_panel && ev.value == 0)
                    panel_motion(-1, -1);
                if(on_menu && ev.value == 0)
                    menu_set_hover(-1);
                break;
            case GUI_WHEEL:
                if(on_menu)
                    menu_scroll(ev.value > 0 ? -1 : 1);
                break;
            case GUI_KEY:
                if(on_menu)
                    menu_key(&ev);
                break;
        }
    }
    shell_applets_close(panel, &panel_dirty);
    shell_desktop_close();
    gui_disconnect();
    return 0;
}
