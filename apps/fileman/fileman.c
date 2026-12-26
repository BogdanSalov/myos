#include <gui_controls.h>
/*
 * fileman: a small graphical file manager.
 *
 * Browse directories, select entries with the mouse or keyboard, and open
 * them with Enter or a double click: directories here, files through appd
 * (the application registered for the extension). Backspace goes to the parent.
 * F5 refreshes the current directory; the mouse wheel scrolls the list.
 * Menu bar: File (Open, Quit), Go (Up, Root), View (Refresh).
 * Right click: Open on an entry, Up and Refresh anywhere.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <myos.h>
#include <gui.h>
#include <gui_text.h>
#include <gui_menu.h>
#include <gui_menubar.h>
#include <input.h>
#include <app.h>

#define PATH_MAX_LEN 512
#define MAX_ENTRIES  256
#define NAME_LEN     256

#define TOP_H        (GUI_MENUBAR_HEIGHT + 38)
#define TOOLBAR_H    38
#define LIST_TOP     (TOP_H + TOOLBAR_H + 26)
#define FOOTER_H     26
#define ROW_H        28

#define C_BG         0x171C25
#define C_PANEL      0x222B39
#define C_PANEL2     0x2D394B
#define C_HOVER      0x35465D
#define C_ACCENT     0x5794E8
#define C_TEXT       0xE8EDF5
#define C_MUTED      0x9AA9BC
#define C_LINE       0x3A4658
#define C_FOLDER     0xE4B65B
#define C_FILE       0x8FA4BF

typedef struct {
    char name[NAME_LEN];
    unsigned char type;
    long size;
} entry_t;

static gui_window_t *win;
static app_client_t app_client = { MX_HANDLE_INVALID };
static char current_path[PATH_MAX_LEN] = "/";
static entry_t entries[MAX_ENTRIES];
static int entry_count;
static int truncated;
static int selected = -1;
static int scroll_offset;
static char status[128] = "Ready";
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_button_t parent_button, refresh_button;
static gui_label_t path_label, status_label;
static gui_list_view_t files;
static int last_click_row = -1;
static unsigned long last_click_time;

static int is_directory(const entry_t *e) {
    return e->type == DT_DIR;
}

static int entry_before(const entry_t *a, const entry_t *b) {
    if(is_directory(a) != is_directory(b))
        return is_directory(a);
    return strcmp(a->name, b->name) < 0;
}

static void sort_entries(void) {
    for(int i = 1; i < entry_count; i++) {
        entry_t item = entries[i];
        int j = i;
        while(j > 0 && entry_before(&item, &entries[j - 1])) {
            entries[j] = entries[j - 1];
            j--;
        }
        entries[j] = item;
    }
}

static int make_entry_path(char *out, size_t cap, const char *name) {
    int n;
    if(strcmp(current_path, "/") == 0)
        n = snprintf(out, cap, "/%s", name);
    else
        n = snprintf(out, cap, "%s/%s", current_path, name);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

/* Shows the directory path (absolute). One that can't be opened (closed to
 * this user, removed) changes nothing: the entries on the screen always belong
 * to current_path, which is what they are opened by. */
static int load_directory(const char *path) {
    DIR *dir = opendir(path);
    if(!dir) {
        snprintf(status, sizeof(status), "Cannot open %s: %s", path, strerror(errno));
        gui_redraw_all(&redraw);
        return -1;
    }
    if(path != current_path)
        strcpy(current_path, path);

    entry_count = 0;
    truncated = 0;
    struct dirent *de;
    while((de = readdir(dir)) != NULL) {
        if(strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if(entry_count == MAX_ENTRIES) {
            truncated = 1;
            continue;
        }

        entry_t *e = &entries[entry_count];
        memset(e, 0, sizeof(*e));
        strncpy(e->name, de->d_name, sizeof(e->name) - 1);
        e->type = de->d_type;
        e->size = 0;

        if(e->type == DT_UNKNOWN || e->type == DT_LNK) {    // a link counts as what it leads to
            char full[PATH_MAX_LEN];
            struct stat st;
            if(make_entry_path(full, sizeof(full), e->name) == 0 && stat(full, &st) == 0) {
                if(S_ISDIR(st.st_mode))
                    e->type = DT_DIR;
                else if(S_ISREG(st.st_mode))
                    e->type = DT_REG;
                else if(S_ISCHR(st.st_mode))
                    e->type = DT_CHR;
                else if(S_ISBLK(st.st_mode))
                    e->type = DT_BLK;
                e->size = (long) st.st_size;
            }
        } else if(e->type != DT_DIR) {
            char full[PATH_MAX_LEN];
            struct stat st;
            if(make_entry_path(full, sizeof(full), e->name) == 0 && stat(full, &st) == 0)
                e->size = (long) st.st_size;
        }
        entry_count++;
    }
    closedir(dir);

    sort_entries();
    selected = entry_count ? 0 : -1;
    scroll_offset = 0;
    if(truncated)
        snprintf(status, sizeof(status), "Showing first %d entries", MAX_ENTRIES);
    else
        snprintf(status, sizeof(status), "%d items", entry_count);
    gui_redraw_all(&redraw);
    return 0;
}

static int set_path(const char *path) {
    char cwd[PATH_MAX_LEN] = "", absolute[PATH_MAX_LEN];
    if(path[0] != '/' && !getcwd(cwd, sizeof(cwd))) {
        snprintf(status, sizeof(status), "Cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    int n = snprintf(absolute, sizeof(absolute), "%s%s%s", cwd, cwd[0] ? "/" : "", path);
    if(n < 0 || (size_t)n >= sizeof(absolute)) {
        snprintf(status, sizeof(status), "Path is too long");
        return -1;
    }
    return load_directory(absolute);
}

/* The nearest parent that opens: some may be closed to this user, or gone with
 * the disk they were on. */
static void go_parent(void) {
    char path[PATH_MAX_LEN];
    strcpy(path, current_path);
    while(strcmp(path, "/") != 0) {
        size_t n = strlen(path);
        while(n > 1 && path[n - 1] == '/')
            n--;
        while(n > 1 && path[n - 1] != '/')
            n--;
        while(n > 1 && path[n - 1] == '/')
            n--;
        path[n] = 0;
        if(load_directory(path) == 0)
            return;
    }
}

static int visible_rows(void) {
    return gui_list_rows(win->canvas.height - LIST_TOP - FOOTER_H, ROW_H);
}

static void keep_selection_visible(void) {
    scroll_offset = gui_list_reveal(scroll_offset, selected, entry_count, visible_rows());
}

static void selection_damage(int old, int old_scroll) {
    if(scroll_offset != old_scroll) {
        gui_redraw_all(&redraw);
        return;
    }
    gui_list_damage_row(&redraw, win, old, scroll_offset, visible_rows(), LIST_TOP, ROW_H);
    gui_list_damage_row(&redraw, win, selected, scroll_offset, visible_rows(), LIST_TOP, ROW_H);
    gui_redraw_add(&redraw, win, (gui_rect_t){0, win->canvas.height - FOOTER_H,
                                             win->canvas.width, FOOTER_H});
}

static void draw_file_row(gui_renderer_t *renderer, gui_rect_t row, int index, int chosen) {
    (void)chosen;
    int y = row.y, name_w = row.w - 150;
    entry_t *e = &entries[index];
    uint32_t icon = is_directory(e) ? C_FOLDER : C_FILE;
    gui_render_fill(renderer, (gui_rect_t){16, y + 8, 16, 12}, icon);
    if(is_directory(e))
        gui_render_fill(renderer, (gui_rect_t){18, y + 5, 8, 4}, icon);
    gui_render_text(renderer, 42, y + 10, name_w - 54, e->name, C_TEXT, 1);

    char size[32];
    if(is_directory(e))
        strcpy(size, "<DIR>");
    else if(e->type == DT_CHR)
        strcpy(size, "<DEVICE>");
    else
        snprintf(size, sizeof(size), "%ld B", e->size);
    gui_render_text_clipped(renderer, name_w + 16, y + 10, 120, size, C_MUTED, 1);
}

/* Placed relative to the window: they follow a resize by themselves. */
static void place_widgets(void) {
    gui_widget_place(&menubar.widget, (gui_place_t){
        GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(GUI_MENUBAR_HEIGHT)});
    gui_widget_place(&path_label.widget, (gui_place_t){
        GUI_START(12), GUI_START(GUI_MENUBAR_HEIGHT + 14), GUI_END(-12), GUI_START(GUI_MENUBAR_HEIGHT + 26)});
    gui_widget_place(&status_label.widget, (gui_place_t){
        GUI_START(10), GUI_END(-FOOTER_H + 9), GUI_END(-10), GUI_END(-FOOTER_H + 21)});
    gui_widget_place(&files.widget, (gui_place_t){
        GUI_START(0), GUI_START(LIST_TOP), GUI_END(0), GUI_END(-FOOTER_H)});
}

static void draw(gui_window_t *win, gui_renderer_t *renderer) {
    int w = win->canvas.width, h = win->canvas.height;
    gui_render_fill(renderer, (gui_rect_t){0, 0, w, h}, C_BG);

    gui_render_fill(renderer, (gui_rect_t){0, 0, w, TOP_H}, C_PANEL);
    gui_render_fill(renderer, (gui_rect_t){0, TOP_H - 1, w, 1}, C_LINE);

    gui_render_fill(renderer, (gui_rect_t){0, TOP_H + TOOLBAR_H - 1, w, 1}, C_LINE);

    int name_w = w - 150;
    gui_render_fill(renderer, (gui_rect_t){0, TOP_H + TOOLBAR_H, w, 26}, C_PANEL);
    gui_render_text_clipped(renderer, 14, TOP_H + TOOLBAR_H + 9, name_w - 14, "NAME", C_MUTED, 1);
    gui_render_text_clipped(renderer, name_w + 16, TOP_H + TOOLBAR_H + 9, 134, "SIZE", C_MUTED, 1);

    gui_render_fill(renderer, (gui_rect_t){0, h - FOOTER_H, w, FOOTER_H}, C_PANEL);
    gui_render_fill(renderer, (gui_rect_t){0, h - FOOTER_H, w, 1}, C_LINE);
    gui_widgets_paint(&widgets, renderer);
}

/* appd may start after Files or be restarted: connect when needed, and
 * once more if the old connection is gone. */
static mx_status_t open_with_appd(const char *path) {
    for(int attempt = 0; attempt < 2; attempt++) {
        if(app_client.channel == MX_HANDLE_INVALID) {
            mx_status_t st = app_connect(MX_HANDLE_INVALID, &app_client);
            if(st != MX_OK) {
                app_client.channel = MX_HANDLE_INVALID;
                return st == MX_ERR_NOT_FOUND ? MX_ERR_PEER_CLOSED : st;
            }
        }
        mx_status_t st = app_open(&app_client, path);
        if(st != MX_ERR_PEER_CLOSED && st != MX_ERR_BAD_HANDLE)
            return st;
        app_disconnect(&app_client);
    }
    return MX_ERR_PEER_CLOSED;
}

static void activate_selected(void) {
    if(selected < 0 || selected >= entry_count)
        return;
    char path[PATH_MAX_LEN];
    if(make_entry_path(path, sizeof(path), entries[selected].name) < 0) {
        snprintf(status, sizeof(status), "Path is too long");
        gui_redraw_all(&redraw);
        return;
    }
    if(!is_directory(&entries[selected])) {
        mx_status_t st = open_with_appd(path);
        if(st == MX_OK)
            snprintf(status, sizeof(status), "Opening %s", entries[selected].name);
        else if(st == MX_ERR_NOT_FOUND)
            snprintf(status, sizeof(status), "No application associated with this file type");
        else if(st == MX_ERR_PEER_CLOSED || st == MX_ERR_BAD_HANDLE)
            snprintf(status, sizeof(status), "Application service is unavailable");
        else
            snprintf(status, sizeof(status), "Cannot open file: %s", strerror(-st));
        gui_redraw_all(&redraw);
        return;
    }
    if(set_path(path) < 0)
        gui_redraw_all(&redraw);
}

static void parent_action(void *data) {
    (void)data;
    go_parent();
}

static void refresh_action(void *data) {
    (void)data;
    load_directory(current_path);
}

static void select_file(int index) {
    int old = selected, old_scroll = scroll_offset;
    unsigned long now = ticks();
    if(last_click_row == index && now - last_click_time <= 450) {
        selected = index;
        activate_selected();
        last_click_row = -1;
    } else {
        selected = index;
        last_click_row = index;
        last_click_time = now;
        if(is_directory(&entries[index]))
            snprintf(status, sizeof(status), "Directory — Enter or double-click to open");
        else
            snprintf(status, sizeof(status), "%s — %ld bytes", entries[index].name, entries[index].size);
    }
    keep_selection_visible();
    selection_damage(old, old_scroll);
}

enum { MENU_OPEN = 1, MENU_UP, MENU_REFRESH, MENU_ROOT, MENU_QUIT };

static const gui_menu_item_t file_menu[] = {
    {"&Open", "Enter", MENU_OPEN, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", MENU_QUIT, 0},
};
static const gui_menu_item_t go_menu[] = {
    {"&Up", "Alt+Up", MENU_UP, 0},
    {"&Root", "Alt+Home", MENU_ROOT, 0},
};
static const gui_menu_item_t view_menu[] = {
    {"&Refresh", "F5", MENU_REFRESH, 0},
};
static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&Go", go_menu),
    GUI_MENUBAR_MENU("&View", view_menu),
};
static int done;

static void menu_activate(int id, void *data) {
    (void)data;
    switch(id) {
    case MENU_OPEN: activate_selected(); break;
    case MENU_UP: go_parent(); break;
    case MENU_ROOT: set_path("/"); break;
    case MENU_REFRESH: load_directory(current_path); break;
    case MENU_QUIT: done = 1; break;
    }
}

static unsigned menu_state(int id, void *data) {
    (void)data;
    switch(id) {
    case MENU_OPEN: return selected >= 0 && selected < entry_count ? 0 : GUI_MENU_DISABLED;
    case MENU_UP:
    case MENU_ROOT: return strcmp(current_path, "/") ? 0 : GUI_MENU_DISABLED;
    }
    return 0;
}

static int open_menu(int x, int y, int on_entry) {
    gui_menu_item_t items[4];
    int n = 0;
    if(on_entry) {
        items[n++] = (gui_menu_item_t){"Open", "Enter", MENU_OPEN, 0};
        items[n++] = (gui_menu_item_t){.flags = GUI_MENU_SEPARATOR};
    }
    items[n++] = (gui_menu_item_t){"Up", "Backspace", MENU_UP,
                                   strcmp(current_path, "/") ? 0 : GUI_MENU_DISABLED};
    items[n++] = (gui_menu_item_t){"Refresh", "F5", MENU_REFRESH, 0};
    return gui_menu_open(win, x, y, items, n, menu_activate, NULL) == 0;
}

/* A right click on an entry selects it first. */
static int files_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    int index = gui_list_view_row_at(&files, x, y);
    if(index >= 0 && index != selected) {
        int old = selected;
        selected = index;
        last_click_row = -1;
        selection_damage(old, scroll_offset);
    }
    return open_menu(x, y, index >= 0);
}

static int window_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    return open_menu(x, y, 0);
}

static void key_event(gui_event_t *ev) {
    if(ev->value == 0)
        return;
    int rows = visible_rows();
    int old = selected, old_scroll = scroll_offset;
    if(ev->ch == KEY_UP) {
        if(selected > 0) selected--;
    } else if(ev->ch == KEY_DOWN) {
        if(selected + 1 < entry_count) selected++;
    } else if(ev->ch == KEY_PGUP) {
        selected -= rows;
        if(selected < 0) selected = 0;
    } else if(ev->ch == KEY_PGDN) {
        selected += rows;
        if(selected >= entry_count) selected = entry_count - 1;
    } else if(ev->ch == '\n' || ev->ch == '\r') {
        activate_selected();
    } else if(ev->ch == '\b' || ev->ch == 127) {
        go_parent();
    } else if(ev->code == KC_F5 || ev->code == KC_R) {     /* by key: any layout */
        load_directory(current_path);
    } else if(ev->ch == 27 || ev->code == KC_Q) {
        /* Escape is intentionally not a global quit shortcut in a file manager. */
    }
    keep_selection_visible();
    selection_damage(old, old_scroll);
}

int main(int argc, char **argv) {
    const char *home = getenv("HOME");
    const char *start = argc > 1 ? argv[1] : home && *home ? home : "/";
    if(set_path(start) < 0) {
        printf("fileman: %s\n", status);
        return 1;
    }
    if(app_connect(MX_HANDLE_INVALID, &app_client) != MX_OK)
        app_client.channel = MX_HANDLE_INVALID;
    if(gui_connect() < 0) {
        printf("fileman: cannot connect to GUI compositor\n");
        if(app_client.channel != MX_HANDLE_INVALID)
            app_disconnect(&app_client);
        return 1;
    }
    win = gui_create("Files", 820, 600, 0);
    if(!win) {
        printf("fileman: cannot create window: %s\n", strerror(errno));
        gui_disconnect();
        if(app_client.channel != MX_HANDLE_INVALID)
            app_disconnect(&app_client);
        return 1;
    }

    gui_widgets_init(&widgets, win, &redraw);
    gui_button_init(&parent_button, (gui_rect_t){8, TOP_H + 5, 76, 28}, "< UP",
                    C_PANEL2, C_TEXT, C_ACCENT, parent_action, NULL);
    gui_button_init(&refresh_button, (gui_rect_t){92, TOP_H + 5, 92, 28}, "REFRESH",
                    C_PANEL2, C_TEXT, C_ACCENT, refresh_action, NULL);
    gui_widget_attach(&widgets.root, &parent_button.widget);
    gui_widget_attach(&widgets.root, &refresh_button.widget);
    gui_menubar_init(&menubar, menus, sizeof(menus) / sizeof(menus[0]), menu_activate, NULL);
    menubar.state = menu_state;
    gui_widget_attach(&widgets.root, &menubar.widget);

    gui_label_init(&path_label, (gui_rect_t){0}, current_path, C_TEXT);
    gui_label_init(&status_label, (gui_rect_t){0}, status, C_MUTED);
    gui_list_view_init(&files, ROW_H, draw_file_row, select_file);
    files.inset = 6;
    files.selection = C_HOVER;
    files.stripe = 0x1B222D;
    files.scrollbar = 1;
    files.track = C_PANEL2;
    files.thumb = C_ACCENT;
    gui_widget_attach(&widgets.root, &path_label.widget);
    gui_widget_attach(&widgets.root, &status_label.widget);
    gui_widget_attach(&widgets.root, &files.widget);
    files.widget.context_menu = files_menu;
    widgets.root.context_menu = window_menu;
    place_widgets();

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    while(!done) {
        gui_list_view_update(&files, entry_count, scroll_offset, selected);
        gui_redraw_render(&redraw, win, &renderer, draw);
        gui_event_t ev;
        int r = gui_event(&ev, gui_redraw_pending(&redraw) && !win->frame_pending ? 16 : -1);
        if(r < 0)
            break;
        if(r == 0)
            continue;
        if(gui_menubar_event(&menubar, &ev) || ev.win != win->id || gui_widgets_event(&widgets, &ev))
            continue;
        switch(ev.type) {
            case GUI_CLOSE:
                done = 1;
                break;
            case GUI_RESIZE:
                if(gui_resize(win, ev.w, ev.h) == 0) {
                    gui_widgets_layout(&widgets);
                    keep_selection_visible();
                }
                break;
            case GUI_KEY:
                key_event(&ev);
                break;
            case GUI_WHEEL:
                scroll_offset = gui_list_scroll((int64_t)scroll_offset - (int64_t)ev.value * 3,
                                                entry_count, visible_rows());
                gui_redraw_all(&redraw);
                break;
        }
    }

    gui_menu_close();
    gui_widget_detach(&menubar.widget);
    gui_widget_detach(&parent_button.widget);
    gui_widget_detach(&refresh_button.widget);
    gui_widget_detach(&files.widget);
    gui_widget_detach(&path_label.widget);
    gui_widget_detach(&status_label.widget);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    if(app_client.channel != MX_HANDLE_INVALID)
        app_disconnect(&app_client);
    return 0;
}
