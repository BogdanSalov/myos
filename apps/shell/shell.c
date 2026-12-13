/*
 * shell: the desktop shell of the compositor (include/lib/gui.h)
 *
 * A panel along the bottom of the screen (GUI_ROLE_PANEL: no frame, above the
 * windows, its height kept free of maximized windows) with the START button,
 * a button for every window (GUI_WATCH: the compositor's window list; click:
 * activate, or minimize the active one; middle click: close) and the clock.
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
#include <dirent.h>
#include <gui.h>
#include <input.h>

#define PANEL_H     32
#define MENU_W      420
#define MENU_H      440
#define MAX_APPS    48
#define MAX_TASKS   32
#define NAME_LEN    64
#define EXEC_LEN    128
#define ARGS_LEN    192
#define DESKTOP_DIR "/config/applications"
#define ROW_H       30
#define LIST_Y      64                  // first row of the menu's list
#define POWER_H     52                  // the power row at the bottom of the menu
#define START_W     76
#define TRAY_W      96
#define TASK_MAX_W  180

#define C_BG        0x151923
#define C_PANEL     0x202838
#define C_PANEL2    0x293448
#define C_HOVER     0x34425A
#define C_ACCENT    0x4D8DFF
#define C_TEXT      0xEDF2FA
#define C_MUTED     0x9BAAC0
#define C_LINE      0x354258
#define C_RED       0xE06C75

typedef struct {
    char name[NAME_LEN];
    char exec[EXEC_LEN];
    char args[ARGS_LEN];
} app_entry_t;

typedef struct {
    uint32_t id;
    int state;                          // GUI_STATE_* | GUI_WIN_FOCUSED
    char title[GUI_TITLE_LEN];
} task_t;

static app_entry_t apps[MAX_APPS];
static int app_count;
static task_t tasks[MAX_TASKS];
static int task_count;

static gui_window_t *panel, *menu;
static int panel_dirty = 1, menu_dirty = 1;
static int panel_hover = -1;            // task button under the pointer, -2: START

static char search[48];
static int search_len;
static int selected;                    // row of the visible list (keyboard)
static int scroll_offset;
static int menu_hover = -1;             // row under the pointer
static int confirm_action;              // 0 none, 1 power off, 2 restart

/* ------------------------------------------------------------------------- */
/* Applications (.desktop files)                                             */
/* ------------------------------------------------------------------------- */

static char *trim(char *s) {
    while(*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while(n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

static int parse_exec(const char *value, char *path, size_t path_size, char *args, size_t args_size) {
    const char *p = value;
    size_t n = 0;
    int quoted = 0;

    while(*p == ' ' || *p == '\t') p++;
    if(*p == '"') { quoted = 1; p++; }
    while(*p && (quoted ? *p != '"' : *p != ' ' && *p != '\t')) {
        if(*p == '%' || n + 1 >= path_size) return -1;
        if(*p == '\\' && p[1]) p++;
        path[n++] = *p++;
    }
    if(quoted) {
        if(*p != '"') return -1;
        p++;
    }
    path[n] = 0;
    while(*p == ' ' || *p == '\t') p++;
    if((size_t) strlen((char *) p) >= args_size || strchr((char *) p, '%')) return -1;
    strcpy(args, (char *) p);
    return n ? 0 : -1;
}

static int load_desktop_entry(const char *filename, app_entry_t *app) {
    char path[192], line[256], exec_value[EXEC_LEN + ARGS_LEN];
    int in_entry = 0, type_ok = 0, terminal = 0, hidden = 0, windowed = 0;
    int have_name = 0, have_exec = 0;

    snprintf(path, sizeof(path), "%s/%s", DESKTOP_DIR, filename);
    FILE *f = fopen(path, "r");
    if(!f) return 0;

    app->name[0] = app->exec[0] = app->args[0] = 0;
    exec_value[0] = 0;
    while(fgets(line, sizeof(line), f)) {
        char *v = trim(line);
        if(*v == '#' || !*v) continue;
        if(*v == '[') {
            in_entry = strcmp(v, "[Desktop Entry]") == 0;
            continue;
        }
        if(!in_entry) continue;
        char *eq = strchr(v, '=');
        if(!eq) continue;
        *eq++ = 0;
        char *key = trim(v);
        v = trim(eq);
        if(strcmp(key, "Type") == 0) type_ok = strcmp(v, "Application") == 0;
        else if(strcmp(key, "Name") == 0) {
            strncpy(app->name, v, sizeof(app->name) - 1);
            app->name[sizeof(app->name) - 1] = 0;
            have_name = app->name[0] != 0;
        } else if(strcmp(key, "Exec") == 0) {
            strncpy(exec_value, v, sizeof(exec_value) - 1);
            exec_value[sizeof(exec_value) - 1] = 0;
            have_exec = 1;
        } else if(strcmp(key, "Terminal") == 0) terminal = strcmp(v, "true") == 0;
        else if(strcmp(key, "X-MyOS-Windowed") == 0) windowed = strcmp(v, "true") == 0;
        else if(strcmp(key, "NoDisplay") == 0 || strcmp(key, "Hidden") == 0) {
            if(strcmp(v, "true") == 0) hidden = 1;
        }
    }
    fclose(f);

    // Only programs that open a window of their own (no terminal programs yet)
    if(!type_ok || !have_name || !have_exec || terminal || hidden || !windowed) return 0;
    if(parse_exec(exec_value, app->exec, sizeof(app->exec), app->args, sizeof(app->args)) < 0)
        return 0;
    // MyOS application entries must name an installed executable explicitly
    if(strncmp(app->exec, "/apps/", 6) != 0 || access(app->exec, X_OK) != 0)
        return 0;
    return 1;
}

static void load_apps(void) {
    DIR *d = opendir(DESKTOP_DIR);
    app_count = 0;
    if(!d) return;
    struct dirent *e;
    while((e = readdir(d)) != NULL && app_count < MAX_APPS) {
        size_t n = strlen(e->d_name);
        if(n < 9 || strcmp(e->d_name + n - 8, ".desktop") != 0) continue;
        if(load_desktop_entry(e->d_name, &apps[app_count])) app_count++;
    }
    closedir(d);
    for(int i = 0; i < app_count; i++)
        for(int j = i + 1; j < app_count; j++)
            if(strcmp(apps[i].name, apps[j].name) > 0) {
                app_entry_t tmp = apps[i];
                apps[i] = apps[j];
                apps[j] = tmp;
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
    int n = 0;
    for(int i = 0; i < app_count; i++)
        if(matches(apps[i].name)) n++;
    return n;
}

// The application in row n of the filtered list, -1 if none
static int visible_app(int n) {
    for(int i = 0; i < app_count; i++)
        if(matches(apps[i].name) && n-- == 0)
            return i;
    return -1;
}

static int list_rows(void) {
    return (MENU_H - LIST_Y - POWER_H - 8) / ROW_H;
}

static void launch(int index) {
    if(index < 0 || index >= app_count)
        return;
    if(spawn(apps[index].exec, apps[index].args, SPAWN_BACKGROUND) < 0)
        printf("shell: %s: %s\n", apps[index].exec, strerror(errno));
}

/* ------------------------------------------------------------------------- */
/* Drawing                                                                   */
/* ------------------------------------------------------------------------- */

// Text in the 8x8 font, at most max characters ("..." when it is cut)
static void text(gui_window_t *w, int x, int y, const char *s, uint32_t c, int max) {
    char buf[GUI_TITLE_LEN + NAME_LEN];
    int n = strlen((char *) s);
    if(max < 1)
        return;
    if(n > max && max > 3) {
        if(max > (int) sizeof(buf) - 4) max = sizeof(buf) - 4;
        memcpy(buf, s, max - 3);
        strcpy(buf + max - 3, "...");
        s = buf;
    } else if(n > max) {
        return;
    }
    gui_text(w, x, y, s, c, 1);
}

// Width of one task button, and where they start
static int task_w(void) {
    int room = panel->w - START_W - 16 - TRAY_W - 8;
    if(task_count == 0 || room <= 0)
        return 0;
    int bw = room / task_count;
    return bw > TASK_MAX_W ? TASK_MAX_W : bw;
}
#define TASK_X0     (START_W + 12)

static void draw_panel(void) {
    gui_window_t *w = panel;
    gui_fill(w, 0, 0, w->w, w->h, C_PANEL);
    gui_fill(w, 0, 0, w->w, 1, C_LINE);
    // START
    gui_fill(w, 4, 4, START_W, w->h - 8, menu ? C_ACCENT : panel_hover == -2 ? C_HOVER : C_PANEL2);
    gui_fill(w, 12, 11, 10, 10, menu ? 0xFFFFFF : C_ACCENT);
    text(w, 28, 12, "START", C_TEXT, 6);
    // The windows
    int bw = task_w();
    for(int i = 0; i < task_count; i++) {
        task_t *t = &tasks[i];
        int x = TASK_X0 + i * bw;
        int focused = (t->state & GUI_WIN_FOCUSED) && !(t->state & GUI_STATE_MINIMIZED);
        uint32_t bg = focused ? C_HOVER : panel_hover == i ? C_PANEL2 : C_PANEL;
        gui_fill(w, x, 4, bw - 4, w->h - 8, bg);
        if(focused)
            gui_fill(w, x, w->h - 6, bw - 4, 2, C_ACCENT);
        text(w, x + 8, 12, t->title[0] ? t->title : "(untitled)",
             (t->state & GUI_STATE_MINIMIZED) ? C_MUTED : C_TEXT, (bw - 16) / 8);
    }
    // The clock
    int tx = w->w - TRAY_W;
    gui_fill(w, tx - 8, 6, 1, w->h - 12, C_LINE);
    time_info_t ti;
    char clock[16] = "--:--", date[16] = "----------";
    if(gettime(&ti) == 0) {
        snprintf(clock, sizeof(clock), "%02d:%02d", ti.hour, ti.minute);
        snprintf(date, sizeof(date), "%04d-%02d-%02d", ti.year, ti.month, ti.day);
    }
    text(w, tx + (TRAY_W - 8 * (int) strlen(clock)) / 2 - 4, 6, clock, C_TEXT, 10);
    text(w, tx + (TRAY_W - 8 * (int) strlen(date)) / 2 - 4, 18, date, C_MUTED, 10);
    gui_damage(w, 0, 0, 0, 0);
}

static void draw_menu(void) {
    gui_window_t *w = menu;
    gui_fill(w, 0, 0, w->w, w->h, C_BG);
    gui_fill(w, 0, 0, w->w, 1, C_LINE);
    gui_fill(w, 0, 0, 1, w->h, C_LINE);
    gui_fill(w, w->w - 1, 0, 1, w->h, C_LINE);
    // Header: the search line
    gui_fill(w, 1, 1, w->w - 2, 48, C_PANEL);
    gui_fill(w, 12, 10, 28, 28, C_ACCENT);
    text(w, 22, 20, "M", 0xFFFFFF, 1);
    gui_fill(w, 52, 10, w->w - 64, 28, C_BG);
    if(search_len) {
        text(w, 62, 20, search, C_TEXT, (w->w - 84) / 8);
        int cx = 62 + 8 * (search_len < (w->w - 84) / 8 ? search_len : (w->w - 84) / 8);
        gui_fill(w, cx, 18, 2, 12, C_ACCENT);
    } else {
        text(w, 62, 20, "Type to search", C_MUTED, 30);
    }
    // The applications
    text(w, 16, LIST_Y - 10, "APPLICATIONS", C_MUTED, 20);
    int rows = list_rows(), total = visible_count();
    for(int r = 0; r < rows; r++) {
        int index = visible_app(scroll_offset + r);
        if(index < 0)
            break;
        int y = LIST_Y + r * ROW_H;
        if(scroll_offset + r == selected)
            gui_fill(w, 8, y, w->w - 16, ROW_H - 4, C_PANEL2);
        else if(r == menu_hover)
            gui_fill(w, 8, y, w->w - 16, ROW_H - 4, C_PANEL);
        static const uint32_t colors[] = { 0x5686D8, 0x4AAB88, 0xB47BCB, 0xC18A50 };
        gui_fill(w, 16, y + 5, 16, 16, colors[index % 4]);
        text(w, 42, y + 9, apps[index].name, C_TEXT, (w->w - 60) / 8);
    }
    if(total == 0)
        text(w, 16, LIST_Y + 10, app_count ? "Nothing found" : "No applications", C_MUTED, 30);
    if(total > rows) {      // a scroll bar
        int track = rows * ROW_H, bar = track * rows / total;
        gui_fill(w, w->w - 6, LIST_Y + track * scroll_offset / total, 3, bar, C_LINE);
    }
    // Power
    int py = w->h - POWER_H;
    gui_fill(w, 1, py, w->w - 2, POWER_H - 1, C_PANEL);
    if(confirm_action) {
        text(w, 16, py + 22, confirm_action == 1 ? "Power off?" : "Restart?", C_TEXT, 12);
        gui_fill(w, w->w - 172, py + 11, 76, 30, C_RED);
        text(w, w->w - 146, py + 22, "YES", C_TEXT, 3);
        gui_fill(w, w->w - 88, py + 11, 76, 30, C_LINE);
        text(w, w->w - 58, py + 22, "NO", C_TEXT, 2);
    } else {
        gui_fill(w, w->w - 220, py + 11, 100, 30, C_PANEL2);
        text(w, w->w - 210, py + 22, "POWER OFF", C_TEXT, 9);
        gui_fill(w, w->w - 112, py + 11, 100, 30, C_PANEL2);
        text(w, w->w - 94, py + 22, "RESTART", C_TEXT, 7);
    }
    gui_damage(w, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* The menu                                                                  */
/* ------------------------------------------------------------------------- */

static void close_menu(void) {
    if(!menu)
        return;
    gui_destroy(menu);
    menu = NULL;
    panel_dirty = 1;
}

static void open_menu(void) {
    if(menu)
        return;
    load_apps();        // .desktop files may have changed
    search_len = 0;
    search[0] = 0;
    selected = scroll_offset = 0;
    menu_hover = -1;
    confirm_action = 0;
    // Above the panel, at its left end (the compositor keeps it on the screen)
    menu = gui_create_popup(panel, 0, -MENU_H, MENU_W, MENU_H);
    if(!menu)
        printf("shell: no menu: %s\n", strerror(errno));
    menu_dirty = panel_dirty = 1;
}

static void keep_selected_visible(void) {
    int rows = list_rows(), total = visible_count();
    if(selected >= total) selected = total - 1;
    if(selected < 0) selected = 0;
    if(selected < scroll_offset) scroll_offset = selected;
    if(selected >= scroll_offset + rows) scroll_offset = selected - rows + 1;
}

static void menu_scroll(int d) {
    int max = visible_count() - list_rows();
    scroll_offset += d;
    if(scroll_offset > max) scroll_offset = max;
    if(scroll_offset < 0) scroll_offset = 0;
    menu_dirty = 1;
}

static void menu_click(int x, int y) {
    int py = menu->h - POWER_H;
    if(y >= py + 11 && y < py + 41) {
        if(confirm_action) {
            if(x >= menu->w - 172 && x < menu->w - 96) {
                if(confirm_action == 1) poweroff();
                else reboot();
            }
            confirm_action = 0;
        } else if(x >= menu->w - 220 && x < menu->w - 120) {
            confirm_action = 1;
        } else if(x >= menu->w - 112 && x < menu->w - 12) {
            confirm_action = 2;
        }
        menu_dirty = 1;
        return;
    }
    if(y >= LIST_Y && y < LIST_Y + list_rows() * ROW_H && x >= 8 && x < menu->w - 8) {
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
            menu_dirty = 1;
        } else {
            close_menu();
        }
    } else if(ev->ch == '\b' || ev->ch == 127) {
        if(search_len)
            search[--search_len] = 0;
        selected = scroll_offset = 0;
        menu_dirty = 1;
    } else if(ev->ch == '\n' || ev->ch == '\r') {
        int index = visible_app(selected);
        if(index >= 0) {
            launch(index);
            close_menu();
        }
    } else if(ev->ch == KEY_UP || ev->ch == KEY_DOWN) {
        selected += ev->ch == KEY_UP ? -1 : 1;
        keep_selected_visible();
        menu_dirty = 1;
    } else if(ev->ch >= 32 && ev->ch < 127 && search_len < (int) sizeof(search) - 1) {
        search[search_len++] = (char) ev->ch;
        search[search_len] = 0;
        selected = scroll_offset = 0;
        menu_dirty = 1;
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

static void panel_click(int x, int button) {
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

static void panel_motion(int x) {
    int h = x >= 4 && x < 4 + START_W ? -2 : task_at(x);
    if(h != panel_hover) {
        panel_hover = h;
        panel_dirty = 1;
    }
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
    panel_dirty = 1;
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
    load_apps();
    gui_watch_windows(1);
    int minute = -1;
    while(1) {
        time_info_t ti;
        if(gettime(&ti) == 0 && ti.minute != minute) {
            minute = ti.minute;
            panel_dirty = 1;
        }
        if(panel_dirty && !panel->frame_pending) {
            draw_panel();
            panel_dirty = 0;
        }
        if(menu && menu_dirty && !menu->frame_pending) {
            draw_menu();
            menu_dirty = 0;
        }
        // Programs started from the menu that ended
        int status;
        while(waitpid(-1, &status, WNOHANG) > 0)
            ;
        gui_event_t ev;
        int r = gui_event(&ev, 1000);
        if(r < 0)
            break;          // the compositor is gone
        if(r == 0)
            continue;
        if(ev.type == GUI_WINDOW || ev.type == GUI_WINDOW_GONE) {
            task_event(&ev);
            continue;
        }
        int on_panel = ev.win == panel->id, on_menu = menu && ev.win == menu->id;
        switch(ev.type) {
            case GUI_RESIZE:
                if(on_panel && gui_resize(panel, ev.w, ev.h) == 0)
                    panel_dirty = 1;
                break;
            case GUI_POPUP_DONE:
                if(on_menu)
                    close_menu();
                break;
            case GUI_BUTTON:
                if(ev.value != 1)
                    break;
                if(on_panel)
                    panel_click(ev.x, ev.code);
                else if(on_menu && ev.code == BTN_LEFT)
                    menu_click(ev.x, ev.y);
                break;
            case GUI_MOTION:
                if(on_panel) {
                    panel_motion(ev.x);
                } else if(on_menu) {
                    int row = ev.y >= LIST_Y && ev.y < LIST_Y + list_rows() * ROW_H ? (ev.y - LIST_Y) / ROW_H : -1;
                    if(row != menu_hover) {
                        menu_hover = row;
                        menu_dirty = 1;
                    }
                }
                break;
            case GUI_ENTER:
                if(on_panel && ev.value == 0)
                    panel_motion(-1);
                if(on_menu && ev.value == 0 && menu_hover >= 0) {
                    menu_hover = -1;
                    menu_dirty = 1;
                }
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
    gui_disconnect();
    return 0;
}
