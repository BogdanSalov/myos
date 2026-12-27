/*
 * textedit: a small graphical text editor (libgui widgets).
 *
 * textedit [file]. Menu bar: File (New, Open..., Save, Save As..., Quit),
 * Edit (the text's edit commands), View (line numbers). Open... and Save
 * As... use the file dialogs of libgui (gui_file_dialog.h); Save of a text
 * that has no file yet is Save As. Ctrl+N new text, Ctrl+O open, Ctrl+S
 * save, Ctrl+Shift+S save as, Ctrl+Q quit. Right click: the edit menu plus
 * file actions on the text, the file actions elsewhere. Closing, opening or
 * starting a new text with unsaved changes asks for the same action again
 * first. A file dropped into the window is opened, text goes into the text.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_drag.h>
#include <gui_text_area.h>
#include <gui_menu.h>
#include <gui_menubar.h>
#include <gui_file_dialog.h>
#include <input.h>

#define MENU_H      GUI_MENUBAR_HEIGHT
#define TOOLBAR_H   MENU_H
#define STATUS_H    26
#define POS_W       150
#define MAX_FILE    (8 * 1024 * 1024)
#define PATH_LEN    512

#define C_BG        0x171C25
#define C_PANEL     0x222B39
#define C_TEXT      0xE8EDF5
#define C_MUTED     0x9AA9BC
#define C_LINE      0x3A4658

enum { ACT_NONE, ACT_CLOSE, ACT_OPEN, ACT_NEW, ACT_DROP };
/* Menu ids after the text area's edit commands. */
enum { MENU_NEW = 100, MENU_OPEN, MENU_SAVE, MENU_SAVE_AS, MENU_QUIT, MENU_LINE_NUMBERS };

static const gui_menu_item_t file_menu[] = {
    {"&New", "Ctrl+N", MENU_NEW, 0},
    {"&Open...", "Ctrl+O", MENU_OPEN, 0},
    {"&Save", "Ctrl+S", MENU_SAVE, 0},
    {"Save &As...", "Ctrl+Shift+S", MENU_SAVE_AS, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", MENU_QUIT, 0},
};
static const gui_menu_item_t view_menu[] = {
    {"&Line numbers", NULL, MENU_LINE_NUMBERS, 0},
};
static const gui_file_filter_t filters[] = {
    {"Text files", "*.txt;*.md;*.c;*.h;*.asm;*.mk;*.sh;*.cfg;*.conf;*.ini;*.desktop;*.log"},
    {"All files", "*"},
};

static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&Edit", gui_edit_menu),
    GUI_MENUBAR_MENU("&View", view_menu),
};

static gui_window_t *win;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_text_area_t text;
static gui_label_t status_label, pos_label;
static char status[160] = "Ready";
static char pos_text[48];
static char file_path[PATH_LEN];  /* The file the text came from or was saved to. */
static int pending;               /* Action waiting for confirmation (unsaved changes). */
static int title_modified;        /* The modified mark shown in the title. */
static int done;

static void set_status(const char *msg) {
    snprintf(status, sizeof(status), "%s", msg);
    gui_widget_invalidate(&status_label.widget);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void update_title(void) {
    char title[GUI_TITLE_LEN];
    const char *name = file_path[0] ? base_name(file_path) : "Untitled";
    snprintf(title, sizeof(title), "%s%s - Text Editor", text.modified ? "*" : "", name);
    /* Never leave half of a UTF-8 character at the end. */
    size_t n = strlen(title);
    if(n == sizeof(title) - 1) {
        while(n > 0 && ((unsigned char)title[n - 1] & 0xc0) == 0x80) n--;
        if(n > 0 && (unsigned char)title[n - 1] >= 0xc0) n--;
        title[n] = 0;
    }
    gui_set_title(win, title);
    title_modified = text.modified;
}

static void update_position(void) {
    int line, col;
    size_t len;
    gui_text_area_position(&text, &line, &col);
    gui_text_area_text(&text, &len);
    snprintf(pos_text, sizeof(pos_text), "Ln %d, Col %d  %lu B", line, col, (unsigned long)len);
    gui_widget_invalidate(&pos_label.widget);
}

static void text_moved(gui_text_area_t *e, void *data) {
    (void)e; (void)data;
    update_position();
}

static void text_changed(gui_text_area_t *e, void *data) {
    (void)data;
    pending = ACT_NONE;
    if(e->modified != title_modified) update_title();
}

/* An action that drops the text: with unsaved changes it needs a repeat. */
static int may_discard(int action) {
    if(!text.modified || pending == action) {
        pending = ACT_NONE;
        return 1;
    }
    pending = action;
    set_status("Unsaved changes. Repeat to discard them, or press Ctrl+S to save.");
    return 0;
}

static int read_file(const char *path, char **out, size_t *len) {
    int fd = open(path, O_RDONLY);
    if(fd < 0) return -errno;
    struct stat st;
    if(fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd);
        return -EISDIR;
    }
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    if(!buf) {
        close(fd);
        return -ENOMEM;
    }
    for(;;) {
        if(n == cap) {
            if(cap >= MAX_FILE) {
                free(buf);
                close(fd);
                return -EFBIG;
            }
            char *bigger = realloc(buf, cap * 2);
            if(!bigger) {
                free(buf);
                close(fd);
                return -ENOMEM;
            }
            buf = bigger;
            cap *= 2;
        }
        ssize_t r = read(fd, buf + n, cap - n);
        if(r < 0) {
            int err = errno;
            free(buf);
            close(fd);
            return -err;
        }
        if(r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    *out = buf;
    *len = n;
    return 0;
}

static int write_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(fd < 0) return -errno;
    while(len) {
        ssize_t w = write(fd, (void *)data, len);
        if(w <= 0) {
            int err = w < 0 ? errno : EIO;
            close(fd);
            return -err;
        }
        data += w;
        len -= (size_t)w;
    }
    if(close(fd) < 0) return -errno;
    return 0;
}

/* Load path into the editor. missing_ok: a missing file starts empty. */
static int load(const char *path, int missing_ok) {
    char *data = NULL;
    size_t len = 0;
    int r = read_file(path, &data, &len);
    if(r == -ENOENT && missing_ok) {
        data = NULL;
        len = 0;
    } else if(r < 0) {
        char msg[sizeof(status)];
        snprintf(msg, sizeof(msg), "Cannot open %s: %s", path, strerror(-r));
        set_status(msg);
        return -1;
    }
    if(gui_text_area_set_text(&text, data ? data : "", len) < 0) {
        free(data);
        set_status("Out of memory");
        return -1;
    }
    free(data);
    snprintf(file_path, sizeof(file_path), "%s", path);
    char msg[sizeof(status)];
    if(r == -ENOENT) snprintf(msg, sizeof(msg), "New file %s", path);
    else snprintf(msg, sizeof(msg), "Opened %s", path);
    set_status(msg);
    update_title();
    update_position();
    gui_widget_focus(&widgets, &text.widget);
    return 0;
}

static void save_to(const char *path) {
    size_t len;
    const char *data = gui_text_area_text(&text, &len);
    int r = write_file(path, data, len);
    char msg[sizeof(status)];
    if(r < 0) {
        snprintf(msg, sizeof(msg), "Cannot save %s: %s", path, strerror(-r));
        set_status(msg);
        return;
    }
    snprintf(file_path, sizeof(file_path), "%s", path);
    text.modified = 0;
    pending = ACT_NONE;
    snprintf(msg, sizeof(msg), "Saved %lu bytes to %s", (unsigned long)len, path);
    set_status(msg);
    update_title();
}

/* The file dialogs: the chosen path, or NULL when cancelled. */
static void open_chosen(const char *path, void *data) {
    (void)data;
    if(path) load(path, 0);
    gui_widget_focus(&widgets, &text.widget);
}

static void save_chosen(const char *path, void *data) {
    (void)data;
    if(path) save_to(path);
    gui_widget_focus(&widgets, &text.widget);
}

static void show_dialog(int mode) {
    gui_file_dialog_t d = {.mode = mode, .path = file_path, .filters = filters,
                           .filter_count = sizeof(filters) / sizeof(filters[0])};
    if(mode == GUI_FILE_SAVE && !file_path[0]) d.name = "Untitled.txt";
    if(gui_file_dialog_open(win, &d, mode == GUI_FILE_OPEN ? open_chosen : save_chosen, NULL) < 0) {
        char msg[sizeof(status)];
        snprintf(msg, sizeof(msg), "Cannot show the file dialog: %s", strerror(errno));
        set_status(msg);
    }
}

static void save(void) {
    if(file_path[0]) {
        char path[PATH_LEN];
        snprintf(path, sizeof(path), "%s", file_path);
        save_to(path);
    } else {
        show_dialog(GUI_FILE_SAVE);
    }
}

static void open_action(void) {
    if(may_discard(ACT_OPEN)) show_dialog(GUI_FILE_OPEN);
}

static void open_dropped(const char *path) {
    if(may_discard(ACT_DROP)) load(path, 0);
}

static int text_drag(gui_widget_t *widget, const gui_event_t *ev) {
    return gui_drag_open(ev, open_dropped) || gui_text_area_drag(widget, ev);
}

static void new_action(void) {
    if(!may_discard(ACT_NEW)) return;
    gui_text_area_set_text(&text, "", 0);
    file_path[0] = 0;
    set_status("New text");
    update_title();
    update_position();
    gui_widget_focus(&widgets, &text.widget);
}

/* Placed relative to the window: they follow a resize by themselves. */
static void place_widgets(void) {
    gui_widget_place(&menubar.widget, (gui_place_t){
        GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(MENU_H)});
    gui_widget_place(&text.widget, (gui_place_t){
        GUI_START(0), GUI_START(TOOLBAR_H), GUI_END(0), GUI_END(-STATUS_H)});
    gui_widget_place(&status_label.widget, (gui_place_t){
        GUI_START(10), GUI_END(-STATUS_H + 6), GUI_END(-POS_W - 10), GUI_END(-STATUS_H + 22)});
    gui_widget_place(&pos_label.widget, (gui_place_t){
        GUI_END(-POS_W), GUI_END(-STATUS_H + 6), GUI_END(-10), GUI_END(-STATUS_H + 22)});
}

static void draw(gui_window_t *w, gui_renderer_t *renderer) {
    int width = w->canvas.width, height = w->canvas.height;
    gui_render_fill(renderer, (gui_rect_t){0, 0, width, height}, C_BG);
    gui_render_fill(renderer, (gui_rect_t){0, 0, width, TOOLBAR_H}, C_PANEL);
    gui_render_fill(renderer, (gui_rect_t){0, TOOLBAR_H - 1, width, 1}, C_LINE);
    gui_render_fill(renderer, (gui_rect_t){0, height - STATUS_H, width, STATUS_H}, C_PANEL);
    gui_render_fill(renderer, (gui_rect_t){0, height - STATUS_H, width, 1}, C_LINE);
    gui_widgets_paint(&widgets, renderer);
}

static void key_event(const gui_event_t *ev) {
    if(ev->value == 1 && ev->ch == 27) gui_widget_focus(&widgets, &text.widget);
}

/* Every menu (bar, context, shortcut) ends here. */
static void menu_activate(int id, void *data) {
    (void)data;
    switch(id) {
    case MENU_NEW: new_action(); break;
    case MENU_OPEN: open_action(); break;
    case MENU_SAVE: save(); break;
    case MENU_SAVE_AS: show_dialog(GUI_FILE_SAVE); break;
    case MENU_QUIT:
        if(may_discard(ACT_CLOSE)) done = 1;
        break;
    case MENU_LINE_NUMBERS:
        text.flags ^= GUI_TEXT_AREA_LINE_NUMBERS;
        gui_widget_invalidate(&text.widget);
        break;
    default:
        gui_text_area_command(&text, id);
        gui_widget_focus(&widgets, &text.widget);
        break;
    }
}

static unsigned menu_state(int id, void *data) {
    (void)data;
    switch(id) {
    case MENU_LINE_NUMBERS:
        return text.flags & GUI_TEXT_AREA_LINE_NUMBERS ? GUI_MENU_CHECKED : 0;
    }
    return gui_text_area_item_state(&text, id);
}

#define FILE_ITEMS 4    /* New, Open..., Save, Save As... */

static int file_items(gui_menu_item_t *items) {
    for(int i = 0; i < FILE_ITEMS; i++) {
        items[i] = file_menu[i];
        items[i].flags |= menu_state(items[i].id, NULL);
    }
    return FILE_ITEMS;
}

/* On the text: its edit commands, then the file actions. */
static int text_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    gui_menu_item_t items[18];
    int n = gui_text_area_menu_items(&text, items, 12);
    items[n++] = (gui_menu_item_t){.flags = GUI_MENU_SEPARATOR};
    n += file_items(items + n);
    return gui_menu_open(win, x, y, items, n, menu_activate, NULL) == 0;
}

static int window_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    gui_menu_item_t items[FILE_ITEMS];
    return gui_menu_open(win, x, y, items, file_items(items), menu_activate, NULL) == 0;
}

int main(int argc, char **argv) {
    if(gui_connect() < 0) {
        printf("textedit: cannot connect to GUI compositor\n");
        return 1;
    }
    win = gui_create("Text Editor", 760, 540, 0);
    if(!win) {
        printf("textedit: cannot create window: %s\n", strerror(errno));
        gui_disconnect();
        return 1;
    }
    gui_widgets_init(&widgets, win, &redraw);
    if(gui_text_area_init(&text, (gui_rect_t){0}, GUI_TEXT_AREA_LINE_NUMBERS) < 0) {
        printf("textedit: out of memory\n");
        gui_destroy(win);
        gui_disconnect();
        return 1;
    }
    gui_menubar_init(&menubar, menus, sizeof(menus) / sizeof(menus[0]), menu_activate, NULL);
    menubar.state = menu_state;
    gui_widget_attach(&widgets.root, &menubar.widget);
    text.changed = text_changed;
    text.moved = text_moved;
    text.widget.context_menu = text_menu;
    text.widget.drag = text_drag;
    widgets.root.context_menu = window_menu;
    gui_label_init(&status_label, (gui_rect_t){0}, status, C_MUTED);
    gui_label_init(&pos_label, (gui_rect_t){0}, pos_text, C_MUTED);
    gui_widget_attach(&widgets.root, &text.widget);
    gui_widget_attach(&widgets.root, &status_label.widget);
    gui_widget_attach(&widgets.root, &pos_label.widget);
    place_widgets();

    if(argc > 1) load(argv[1], 1);
    else {
        update_title();
        update_position();
        gui_widget_focus(&widgets, &text.widget);
    }

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    while(!done) {
        gui_redraw_render(&redraw, win, &renderer, draw);
        gui_event_t ev;
        int r = gui_event(&ev, gui_redraw_pending(&redraw) && !win->frame_pending ? 16 : -1);
        if(r < 0) break;
        if(r == 0 || gui_file_dialog_event(&ev) || gui_menubar_event(&menubar, &ev) ||
           ev.win != win->id)
            continue;
        if(gui_widgets_event(&widgets, &ev)) continue;
        switch(ev.type) {
        case GUI_CLOSE:
            if(may_discard(ACT_CLOSE)) done = 1;
            break;
        case GUI_RESIZE:
            if(gui_resize(win, ev.w, ev.h) == 0) {
                gui_widgets_layout(&widgets);
            }
            break;
        case GUI_KEY:
            key_event(&ev);
            break;
        }
    }

    gui_file_dialog_close();
    gui_menu_close();
    gui_widget_detach(&menubar.widget);
    gui_widget_detach(&text.widget);
    gui_widget_detach(&status_label.widget);
    gui_widget_detach(&pos_label.widget);
    gui_text_area_destroy(&text);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    return 0;
}
