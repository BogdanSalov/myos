/*
 * fileman: a small graphical file manager.
 *
 * Browse directories, select entries with the mouse or keyboard, and open
 * directories with Enter or a double click. Backspace goes to the parent.
 * F5 refreshes the current directory; the mouse wheel scrolls the list.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <gui.h>
#include <gui_text.h>
#include <input.h>
#include <app.h>

#define PATH_MAX_LEN 512
#define MAX_ENTRIES  256
#define NAME_LEN     256

#define TOP_H        38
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
static int dirty = 1;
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

static int load_directory(void) {
    DIR *dir = opendir(current_path);
    if(!dir) {
        snprintf(status, sizeof(status), "Cannot open directory: %s", strerror(errno));
        return -1;
    }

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

        if(e->type == DT_UNKNOWN) {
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
    dirty = 1;
    return 0;
}

static int set_path(const char *path) {
    struct stat st;
    if(strlen(path) >= sizeof(current_path)) {
        snprintf(status, sizeof(status), "Path is too long");
        return -1;
    }
    if(stat(path, &st) < 0 || !S_ISDIR(st.st_mode)) {
        snprintf(status, sizeof(status), "Not a directory: %s", path);
        return -1;
    }
    strcpy(current_path, path);
    if(current_path[0] != '/') {
        char cwd[PATH_MAX_LEN], absolute[PATH_MAX_LEN];
        if(!getcwd(cwd, sizeof(cwd)))
            return -1;
        int n = snprintf(absolute, sizeof(absolute), "%s/%s", cwd, current_path);
        if(n < 0 || (size_t)n >= sizeof(absolute))
            return -1;
        strcpy(current_path, absolute);
    }
    return load_directory();
}

static void go_parent(void) {
    if(strcmp(current_path, "/") == 0)
        return;
    size_t n = strlen(current_path);
    while(n > 1 && current_path[n - 1] == '/')
        current_path[--n] = 0;
    while(n > 1 && current_path[n - 1] != '/')
        current_path[--n] = 0;
    if(n > 1)
        current_path[n - 1] = 0;
    if(!current_path[0])
        strcpy(current_path, "/");
    load_directory();
}

static int visible_rows(void) {
    int h = win->canvas.height - LIST_TOP - FOOTER_H;
    return h > 0 ? h / ROW_H : 1;
}

static void keep_selection_visible(void) {
    int rows = visible_rows();
    if(selected < 0)
        return;
    if(selected < scroll_offset)
        scroll_offset = selected;
    if(selected >= scroll_offset + rows)
        scroll_offset = selected - rows + 1;
    int max = entry_count - rows;
    if(max < 0) max = 0;
    if(scroll_offset > max) scroll_offset = max;
}

static void draw(void) {
    gui_canvas_t *c = &win->canvas;
    int w = c->width, h = c->height;
    gui_canvas_fill(&win->canvas, 0, 0, w, h, C_BG);

    gui_canvas_fill(&win->canvas, 0, 0, w, TOP_H, C_PANEL);
    gui_canvas_fill(&win->canvas, 0, TOP_H - 1, w, 1, C_LINE);
    gui_canvas_text_clipped(c, 12, 14, w - 24, current_path, C_TEXT, 1);

    int by = TOP_H + 5;
    gui_canvas_fill(&win->canvas, 8, by, 76, 28, C_PANEL2);
    gui_canvas_text(c, 22, by + 10, "< UP", C_TEXT, 1);
    gui_canvas_fill(&win->canvas, 92, by, 92, 28, C_PANEL2);
    gui_canvas_text(c, 104, by + 10, "REFRESH", C_TEXT, 1);
    gui_canvas_fill(&win->canvas, 0, TOP_H + TOOLBAR_H - 1, w, 1, C_LINE);

    int name_w = w - 150;
    gui_canvas_fill(&win->canvas, 0, TOP_H + TOOLBAR_H, w, 26, C_PANEL);
    gui_canvas_text(c, 14, TOP_H + TOOLBAR_H + 9, "NAME", C_MUTED, 1);
    gui_canvas_text(c, name_w + 16, TOP_H + TOOLBAR_H + 9, "SIZE", C_MUTED, 1);

    int rows = visible_rows();
    int list_clip_h = h - FOOTER_H - LIST_TOP;
    int list_clipped = list_clip_h > 0 &&
        gui_canvas_clip_push(c, 0, LIST_TOP, w, list_clip_h) == 0;
    for(int r = 0; r < rows; r++) {
        int index = scroll_offset + r;
        if(index >= entry_count)
            break;
        int y = LIST_TOP + r * ROW_H;
        entry_t *e = &entries[index];
        if(index == selected)
            gui_canvas_fill(&win->canvas, 6, y, w - 12, ROW_H, C_HOVER);
        else if(r & 1)
            gui_canvas_fill(&win->canvas, 6, y, w - 12, ROW_H, 0x1B222D);

        uint32_t icon = is_directory(e) ? C_FOLDER : C_FILE;
        gui_canvas_fill(&win->canvas, 16, y + 8, 16, 12, icon);
        if(is_directory(e))
            gui_canvas_fill(&win->canvas, 18, y + 5, 8, 4, icon);
        gui_canvas_text_clipped(c, 42, y + 10, name_w - 54, e->name, C_TEXT, 1);

        char size[32];
        if(is_directory(e))
            strcpy(size, "<DIR>");
        else if(e->type == DT_CHR)
            strcpy(size, "<DEVICE>");
        else
            snprintf(size, sizeof(size), "%ld B", e->size);
        gui_canvas_text_clipped(c, name_w + 16, y + 10, 120, size, C_MUTED, 1);
    }

    if(list_clipped)
        gui_canvas_clip_pop(c);

    if(entry_count > rows) {
        int track_h = rows * ROW_H;
        int thumb_h = track_h * rows / entry_count;
        if(thumb_h < 12) thumb_h = 12;
        int max_scroll = entry_count - rows;
        int thumb_y = LIST_TOP + (track_h - thumb_h) * scroll_offset / max_scroll;
        gui_canvas_fill(&win->canvas, w - 5, LIST_TOP, 2, track_h, C_PANEL2);
        gui_canvas_fill(&win->canvas, w - 6, thumb_y, 4, thumb_h, C_ACCENT);
    }

    gui_canvas_fill(&win->canvas, 0, h - FOOTER_H, w, FOOTER_H, C_PANEL);
    gui_canvas_fill(&win->canvas, 0, h - FOOTER_H, w, 1, C_LINE);
    gui_canvas_text_clipped(c, 10, h - FOOTER_H + 9, w - 20, status, C_MUTED, 1);
    gui_damage(win, 0, 0, 0, 0);
}

static void activate_selected(void) {
    if(selected < 0 || selected >= entry_count)
        return;
    char path[PATH_MAX_LEN];
    if(make_entry_path(path, sizeof(path), entries[selected].name) < 0) {
        snprintf(status, sizeof(status), "Path is too long");
        dirty = 1;
        return;
    }
    if(!is_directory(&entries[selected])) {
        if(app_client.channel == MX_HANDLE_INVALID) {
            snprintf(status, sizeof(status), "Application service is unavailable");
        } else {
            mx_status_t st = app_open(&app_client, path);
            if(st == MX_OK)
                snprintf(status, sizeof(status), "Opening with associated application");
            else if(st == MX_ERR_NOT_FOUND)
                snprintf(status, sizeof(status), "No application associated with this file type");
            else
                snprintf(status, sizeof(status), "Cannot open file: %s", strerror(-st));
        }
        dirty = 1;
        return;
    }
    if(set_path(path) < 0)
        dirty = 1;
}

static void mouse_click(int x, int y) {
    if(y >= TOP_H + 5 && y < TOP_H + 33) {
        if(x >= 8 && x < 84)
            go_parent();
        else if(x >= 92 && x < 184)
            load_directory();
        dirty = 1;
        return;
    }
    if(y < LIST_TOP || y >= win->canvas.height - FOOTER_H)
        return;
    int row = (y - LIST_TOP) / ROW_H;
    int index = scroll_offset + row;
    if(index < 0 || index >= entry_count)
        return;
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
    dirty = 1;
}

static void key_event(gui_event_t *ev) {
    if(ev->value == 0)
        return;
    int rows = visible_rows();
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
    } else if(ev->code == KC_F5 || ev->ch == 'r' || ev->ch == 'R') {
        load_directory();
    } else if(ev->ch == 27 || ev->ch == 'q' || ev->ch == 'Q') {
        /* Escape is intentionally not a global quit shortcut in a file manager. */
    }
    keep_selection_visible();
    dirty = 1;
}

int main(int argc, char **argv) {
    const char *start = argc > 1 ? argv[1] : "/";
    if(set_path(start) < 0) {
        printf("fileman: %s\n", status);
        return 1;
    }
    if(app_connect(0, &app_client) != MX_OK)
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

    int done = 0;
    while(!done) {
        if(dirty && !win->frame_pending) {
            draw();
            dirty = 0;
        }
        gui_event_t ev;
        int r = gui_event(&ev, dirty ? 16 : -1);
        if(r < 0)
            break;
        if(r == 0)
            continue;
        if(ev.win != win->id)
            continue;
        switch(ev.type) {
            case GUI_CLOSE:
                done = 1;
                break;
            case GUI_RESIZE:
                if(gui_resize(win, ev.w, ev.h) == 0)
                    dirty = 1;
                break;
            case GUI_KEY:
                key_event(&ev);
                break;
            case GUI_BUTTON:
                if(ev.code == BTN_LEFT && ev.value == 1)
                    mouse_click(ev.x, ev.y);
                break;
            case GUI_WHEEL:
                scroll_offset -= ev.value * 3;
                if(scroll_offset < 0) scroll_offset = 0;
                if(scroll_offset > entry_count - visible_rows())
                    scroll_offset = entry_count - visible_rows();
                if(scroll_offset < 0) scroll_offset = 0;
                dirty = 1;
                break;
        }
    }

    gui_destroy(win);
    gui_disconnect();
    if(app_client.channel != MX_HANDLE_INVALID)
        app_disconnect(&app_client);
    return 0;
}
