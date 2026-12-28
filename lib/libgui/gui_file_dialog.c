/* File dialogs: Open, Save As, Select Folder (lib/libgui/include/gui_file_dialog.h) */
#include <gui_file_dialog.h>
#include <gui_files.h>
#include <gui_controls.h>
#include <gui_menu.h>
#include <gui_redraw.h>
#include <gui_renderer.h>
#include <gui_text.h>
#include <gui_widget.h>
#include "gui_components_internal.h"
#include <input.h>
#include <keymap.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <myos.h>

#define PATH_LEN     512
#define MAX_ENTRIES  4096
#define MAX_FILTERS  16
#define HISTORY_MAX  16

#define DIALOG_W     640
#define DIALOG_H     440
#define PAD          10
#define BAR_H        28
#define PLACES_W     140
#define LIST_X       (PAD + PLACES_W + 8)
#define LIST_TOP     (PAD + BAR_H + 10)
#define HEADER_H     22
#define BOTTOM_H     98
#define LABEL_W      82
#define BUTTON_W     92
#define ROW_H        24
#define SIZE_W       90
#define DOUBLE_MS    400

#define C_BG         0x171C25
#define C_PANEL      0x222B39
#define C_LIST       0x141A24
#define C_BUTTON     0x2D394B
#define C_ACCENT     0x5794E8
#define C_SELECT     0x35507A
#define C_SELECT_DIM 0x2D3A4E
#define C_TEXT       0xE8EDF5
#define C_MUTED      0x9AA9BC
#define C_LINE       0x3A4658
#define C_WARN       0xF0B45A
#define C_FOLDER     0xE4B65B
#define C_FILE       0x8FA4BF

typedef struct {
    char *name;
    unsigned long size;
    int dir;
} entry_t;

typedef struct {
    const char *name, *patterns; /* Inside dlg.strings. */
    char label[96];              /* "Text files (*.txt;*.md)" */
} filter_t;

enum { FINISH_NONE, FINISH_ACCEPT, FINISH_CANCEL };

static struct {
    gui_window_t *win, *parent;
    int automatic;
    mx_handle_t mount_watch, folder_watch;
    gui_redraw_t redraw;
    gui_renderer_t renderer;
    gui_widgets_t widgets;
    int mode;
    gui_file_dialog_done_t done;
    void *data;

    gui_button_t back_button, forward_button, up_button, accept_button, cancel_button, type_button;
    gui_text_field_t location, name_field;
    char location_buf[GUI_TEXT_FIELD_MAX + 1], name_buf[GUI_TEXT_FIELD_MAX + 1];
    gui_label_t name_label, type_label, folder_label, message_label;
    char accept_text[32], folder_text[PATH_LEN], message[256];
    gui_list_view_t places;
    gui_files_place_t place[GUI_FILES_PLACES];
    int place_count;
    gui_widget_t files;

    char folder[PATH_LEN];
    char history[HISTORY_MAX][PATH_LEN];
    int history_count, history_index, history_replaying;
    entry_t *entries;
    int count, selected, offset, truncated;
    int last_click;
    unsigned long last_click_time;

    char *strings;
    filter_t filters[MAX_FILTERS];
    int filter_count, filter;

    char confirm[PATH_LEN];      /* Save: the existing file a second Save replaces. */
    int quiet;                   /* Setting a field from code: not an edit. */
    int finish;
    char result[PATH_LEN];
} dlg;

static char last_folder[PATH_LEN];

/* ------------------------------------------------------------------------- */
/* Paths and names                                                           */
/* ------------------------------------------------------------------------- */

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}

static int compare_names(const char *a, const char *b) {
    for(const char *x = a, *y = b; ; x++, y++) {
        char p = lower(*x), q = lower(*y);
        if(p != q) return (unsigned char)p < (unsigned char)q ? -1 : 1;
        if(!p) break;
    }
    return strcmp(a, b);
}

/* '*' and '?' in pattern, letters in any case (FAT names). */
static int glob(const char *pattern, const char *name) {
    for(; *pattern; pattern++, name++) {
        if(*pattern == '*') {
            while(pattern[1] == '*') pattern++;
            if(!pattern[1]) return 1;
            for(const char *s = name; *s; s++)
                if(glob(pattern + 1, s)) return 1;
            return 0;
        }
        if(!*name || (*pattern != '?' && lower(*pattern) != lower(*name))) return 0;
    }
    return !*name;
}

/* name matches one of the ';' separated patterns. */
static int matches(const char *patterns, const char *name) {
    char one[64];
    while(*patterns) {
        size_t n = 0;
        while(patterns[n] && patterns[n] != ';') n++;
        if(n && n < sizeof(one)) {
            memcpy(one, patterns, n);
            one[n] = 0;
            /* Leading and trailing spaces are not part of a pattern. */
            char *p = one;
            while(*p == ' ') p++;
            size_t len = strlen(p);
            while(len && p[len - 1] == ' ') p[--len] = 0;
            if(*p && glob(p, name)) return 1;
        }
        patterns += n;
        if(*patterns) patterns++;
    }
    return 0;
}

/* in (absolute) without "." / ".." parts, repeated or trailing '/'. */
static int normalize(const char *in, char *out, size_t size) {
    size_t n = 0;
    if(size < 2) return -1;
    out[n++] = '/';
    while(*in) {
        while(*in == '/') in++;
        const char *part = in;
        while(*in && *in != '/') in++;
        size_t len = (size_t)(in - part);
        if(!len || (len == 1 && part[0] == '.')) continue;
        if(len == 2 && part[0] == '.' && part[1] == '.') {
            while(n > 1 && out[n - 1] != '/') n--;
            if(n > 1) n--;
            continue;
        }
        if(n > 1) {
            if(n + 1 >= size) return -1;
            out[n++] = '/';
        }
        if(n + len >= size) return -1;
        memcpy(out + n, part, len);
        n += len;
    }
    out[n] = 0;
    return 0;
}

/* name in dir (name may be absolute), normalized. */
static int join(const char *dir, const char *name, char *out, size_t size) {
    char raw[PATH_LEN * 2];
    int n = name[0] == '/' ? snprintf(raw, sizeof(raw), "%s", name)
                           : snprintf(raw, sizeof(raw), "%s/%s", dir, name);
    if(n < 0 || (size_t)n >= sizeof(raw)) return -1;
    return normalize(raw, out, size);
}

static void parent_of(const char *path, char *out, size_t size) {
    char raw[PATH_LEN];
    snprintf(raw, sizeof(raw), "%s/..", path);
    if(normalize(raw, out, size) < 0) snprintf(out, size, "/");
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* ------------------------------------------------------------------------- */
/* The folder's entries                                                      */
/* ------------------------------------------------------------------------- */

static int entry_before(const entry_t *a, const entry_t *b) {
    if(a->dir != b->dir) return a->dir;
    return compare_names(a->name, b->name) < 0;
}

static void sort(entry_t *e, entry_t *tmp, int n) {
    if(n < 2) return;
    int half = n / 2;
    sort(e, tmp, half);
    sort(e + half, tmp, n - half);
    int i = 0, j = half, k = 0;
    while(i < half && j < n)
        tmp[k++] = entry_before(&e[j], &e[i]) ? e[j++] : e[i++];
    while(i < half) tmp[k++] = e[i++];
    while(j < n) tmp[k++] = e[j++];
    memcpy(e, tmp, (int)(n * sizeof(*e)));
}

static void free_entries(entry_t *e, int n) {
    for(int i = 0; i < n; i++) free(e[i].name);
    free(e);
}

static int wanted(const char *name, int dir) {
    if(dir) return 1;
    if(dlg.mode == GUI_FILE_FOLDER) return 0;
    if(!dlg.filter_count) return 1;
    return matches(dlg.filters[dlg.filter].patterns, name);
}

/* Reads path into a new list: -errno on failure (the old list stays). */
/* Subscribe before enumerating so a concurrent directory change is not
 * lost. Keep the previous subscription until the new listing succeeds. */
static mx_handle_t follow_folder(DIR *dir) {
    mx_handle_t folder = MX_HANDLE_INVALID;
    if(dlg.mount_watch != MX_HANDLE_INVALID &&
       mx_handle_from_fd(dirfd(dir), MX_RIGHT_WAIT, &folder) == MX_OK &&
       mx_event_subscribe(dlg.mount_watch, folder, MX_SIGNAL_CHANGED, MX_SIGNAL_USER0) != MX_OK) {
        mx_handle_close(folder);
        folder = MX_HANDLE_INVALID;
    }
    return folder;
}

static int read_folder(const char *path, entry_t **out, int *count, int *truncated,
                       mx_handle_t *watch) {
    *watch = MX_HANDLE_INVALID;
    DIR *dir = opendir(path);
    if(!dir) return errno ? -errno : -ENOENT;
    mx_handle_t folder = follow_folder(dir);
    int error = 0;
    entry_t *e = NULL;
    int n = 0, cap = 0;
    *truncated = 0;
    struct dirent *de;
    for(;;) {
        errno = 0;
        de = readdir(dir);
        if(!de) { error = errno; break; }
        if(!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char full[PATH_LEN];
        struct stat st;
        int have = join(path, de->d_name, full, sizeof(full)) == 0 && stat(full, &st) == 0;
        int d = de->d_type == DT_DIR || ((de->d_type == DT_UNKNOWN || de->d_type == DT_LNK) && have && S_ISDIR(st.st_mode));
        if(!wanted(de->d_name, d)) continue;
        if(n == MAX_ENTRIES) {
            *truncated = 1;
            continue;
        }
        if(n == cap) {
            int next = cap ? cap * 2 : 64;
            entry_t *bigger = realloc(e, (size_t)next * sizeof(*e));
            if(!bigger) { error = ENOMEM; break; }
            e = bigger;
            cap = next;
        }
        size_t len = strlen(de->d_name);
        char *name = malloc(len + 1);
        if(!name) { error = ENOMEM; break; }
        memcpy(name, de->d_name, (int)len + 1);
        e[n++] = (entry_t){name, d || !have ? 0 : (unsigned long)st.st_size, d};
    }
    closedir(dir);
    if(!error && n > 1) {
        entry_t *tmp = malloc((size_t)n * sizeof(*tmp));
        if(!tmp) error = ENOMEM;
        else {
            sort(e, tmp, n);
            free(tmp);
        }
    }
    if(error) {
        mx_handle_close(folder);
        free_entries(e, n);
        return -error;
    }
    *watch = folder;
    *out = e;
    *count = n;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* State shown by the widgets                                                */
/* ------------------------------------------------------------------------- */

static void set_message(const char *text) {
    snprintf(dlg.message, sizeof(dlg.message), "%s", text ? text : "");
    gui_widget_invalidate(&dlg.message_label.widget);
}

static void set_field(gui_text_field_t *field, const char *text) {
    dlg.quiet = 1;
    gui_text_field_set_text(field, text);
    dlg.quiet = 0;
    gui_widget_invalidate(&field->widget);
}

static int visible_rows(void) {
    return gui_list_rows(dlg.files.bounds.h, ROW_H);
}

static void reveal_selected(void) {
    dlg.offset = gui_list_reveal(dlg.offset, dlg.selected, dlg.count, visible_rows());
    dlg.offset = gui_list_scroll(dlg.offset, dlg.count, visible_rows());
}

/* The path the accept button takes in Select Folder. */
static void update_folder_text(void) {
    if(dlg.mode != GUI_FILE_FOLDER) return;
    if(dlg.selected >= 0 && dlg.selected < dlg.count)
        join(dlg.folder, dlg.entries[dlg.selected].name, dlg.folder_text, sizeof(dlg.folder_text));
    else
        snprintf(dlg.folder_text, sizeof(dlg.folder_text), "%s", dlg.folder);
    gui_widget_invalidate(&dlg.folder_label.widget);
}

static void select_entry(int index) {
    if(index >= dlg.count) index = dlg.count - 1;
    if(index < 0) index = dlg.count ? 0 : -1;
    dlg.selected = index;
    reveal_selected();
    dlg.confirm[0] = 0;
    if(index >= 0 && !dlg.entries[index].dir && dlg.mode != GUI_FILE_FOLDER)
        set_field(&dlg.name_field, dlg.entries[index].name);
    update_folder_text();
    gui_widget_invalidate(&dlg.files);
}

static int find_entry(const char *name) {
    for(int i = 0; i < dlg.count; i++)
        if(!strcmp(dlg.entries[i].name, name)) return i;
    return -1;
}

mx_handle_t gui_file_dialog_watch_handle(void) {
    return dlg.mount_watch;
}

void gui_file_dialog_stop_watch(void) {
    mx_handle_close(dlg.folder_watch);
    mx_handle_close(dlg.mount_watch);
    dlg.folder_watch = dlg.mount_watch = MX_HANDLE_INVALID;
}

static void start_mount_watch(void) {
    if(mx_event_create(0, &dlg.mount_watch) == MX_OK)
        gui_files_watch_mounts(dlg.mount_watch, MX_SIGNAL_SIGNALED);
    /* A missing mount subscription must not disable directory notifications. */
}

static void update_places(void) {
    int current = -1;
    for(int i = 0; i < dlg.place_count; i++)
        if(!strcmp(dlg.place[i].path, dlg.folder)) current = i;
    gui_list_view_update(&dlg.places, dlg.place_count, dlg.places.offset, current);
    gui_widget_invalidate(&dlg.places.widget);
}

static void refresh_watched_folder(void);

/* Clear only the observed bits before querying. Changes during the query
 * remain signaled for the next iteration. */
int gui_file_dialog_service_watch(void) {
    if(!dlg.win || dlg.mount_watch == MX_HANDLE_INVALID) return 0;
    mx_signals_t observed = 0;
    mx_status_t st = mx_object_wait_one(dlg.mount_watch, GUI_FILE_WATCH_SIGNALS, 0, &observed);
    if(st == MX_ERR_TIMED_OUT || st == MX_ERR_INTERRUPTED) return 0;
    mx_signals_t pending = observed & GUI_FILE_WATCH_SIGNALS;
    if(st != MX_OK || mx_object_signal(dlg.mount_watch, pending, 0) != MX_OK) {
        gui_file_dialog_stop_watch();
        return 0;
    }
    if(pending & MX_SIGNAL_SIGNALED) {
        dlg.place_count = gui_files_places(dlg.place, GUI_FILES_PLACES);
        update_places();
    }
    if(pending && dlg.folder[0]) refresh_watched_folder();
    return pending != 0;
}

static void history_buttons(void) {
    dlg.back_button.disabled = dlg.history_index <= 0;
    dlg.forward_button.disabled = dlg.history_index + 1 >= dlg.history_count;
    gui_widget_invalidate(&dlg.back_button.widget);
    gui_widget_invalidate(&dlg.forward_button.widget);
}

static void history_record(const char *path) {
    if(dlg.history_replaying ||
       (dlg.history_count && !strcmp(dlg.history[dlg.history_index], path))) return;
    dlg.history_count = dlg.history_index + 1;
    if(dlg.history_count >= HISTORY_MAX) {
        memmove(dlg.history, dlg.history + 1, sizeof(dlg.history[0]) * (HISTORY_MAX - 1));
        dlg.history_count = HISTORY_MAX - 1;
    }
    dlg.history_index = dlg.history_count++;
    snprintf(dlg.history[dlg.history_index], PATH_LEN, "%s", path);
    history_buttons();
}

/* Show folder path (absolute, normalized): 0, or -1 with a message. */
static int navigate(const char *path) {
    entry_t *entries = NULL;
    int count = 0, truncated = 0;
    mx_handle_t watch;
    int r = read_folder(path, &entries, &count, &truncated, &watch);
    if(r < 0) {
        char msg[sizeof(dlg.message)];
        snprintf(msg, sizeof(msg), "Cannot open %s: %s", path, strerror(-r));
        set_message(msg);
        return -1;
    }
    mx_handle_close(dlg.folder_watch);
    dlg.folder_watch = watch;
    free_entries(dlg.entries, dlg.count);
    dlg.entries = entries;
    dlg.count = count;
    dlg.truncated = truncated;
    dlg.selected = -1;
    dlg.offset = 0;
    dlg.last_click = -1;
    dlg.confirm[0] = 0;
    if(dlg.folder != path) snprintf(dlg.folder, sizeof(dlg.folder), "%s", path);
    set_field(&dlg.location, dlg.folder);
    if(truncated) {
        char msg[sizeof(dlg.message)];
        snprintf(msg, sizeof(msg), "Only the first %d entries are shown.", MAX_ENTRIES);
        set_message(msg);
    } else {
        set_message(NULL);
    }
    update_folder_text();
    update_places();
    history_record(dlg.folder);
    gui_widget_invalidate(&dlg.files);
    return 0;
}

/* A notification must not overwrite the path or filename the user is typing.
 * Preserve selection by name and scroll position, but cancel overwrite
 * confirmation since the directory contents may have changed. */
static void refresh_watched_folder(void) {
    entry_t *entries = NULL;
    int count = 0, truncated = 0;
    mx_handle_t watch;
    int result = read_folder(dlg.folder, &entries, &count, &truncated, &watch);
    if(result < 0) {
        char msg[sizeof(dlg.message)];
        snprintf(msg, sizeof(msg), "Cannot refresh folder: %s", strerror(-result));
        set_message(msg);
        dlg.confirm[0] = 0;
        return;
    }
    char *selected = dlg.selected >= 0 && dlg.selected < dlg.count ?
                     dlg.entries[dlg.selected].name : NULL;
    int next = -1;
    if(selected)
        for(int i = 0; i < count; i++)
            if(!strcmp(entries[i].name, selected)) { next = i; break; }
    mx_handle_close(dlg.folder_watch);
    dlg.folder_watch = watch;
    free_entries(dlg.entries, dlg.count);
    dlg.entries = entries;
    dlg.count = count;
    dlg.truncated = truncated;
    dlg.selected = next;
    dlg.offset = gui_list_scroll(dlg.offset, count, visible_rows());
    dlg.last_click = -1;
    dlg.confirm[0] = 0;
    if(truncated) {
        char msg[sizeof(dlg.message)];
        snprintf(msg, sizeof(msg), "Only the first %d entries are shown.", MAX_ENTRIES);
        set_message(msg);
    } else set_message(NULL);
    update_folder_text();
    gui_widget_invalidate(&dlg.files);
}

static void reload(void) {
    char keep[256] = "";
    if(dlg.selected >= 0 && dlg.selected < dlg.count)
        snprintf(keep, sizeof(keep), "%s", dlg.entries[dlg.selected].name);
    if(navigate(dlg.folder) == 0 && keep[0]) {
        int i = find_entry(keep);
        if(i >= 0) {
            dlg.selected = i;
            reveal_selected();
            update_folder_text();
        }
    }
}

static void go_up(void) {
    if(!strcmp(dlg.folder, "/")) return;
    char parent[PATH_LEN], child[256];
    snprintf(child, sizeof(child), "%s", base_name(dlg.folder));
    parent_of(dlg.folder, parent, sizeof(parent));
    if(navigate(parent) == 0) {
        /* The folder we came from stays selected. */
        int i = find_entry(child);
        if(i >= 0) {
            dlg.selected = i;
            reveal_selected();
            update_folder_text();
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Choosing                                                                  */
/* ------------------------------------------------------------------------- */

static void finish(const char *path) {
    snprintf(dlg.result, sizeof(dlg.result), "%s", path);
    dlg.finish = FINISH_ACCEPT;
}

/* ".txt" of a filter whose first pattern is "*.txt", else "". */
static void filter_extension(char *out, size_t size) {
    out[0] = 0;
    if(!dlg.filter_count) return;
    const char *p = dlg.filters[dlg.filter].patterns;
    while(*p == ' ') p++;
    if(p[0] != '*' || p[1] != '.') return;
    size_t n = 0;
    for(const char *s = p + 1; *s && *s != ';' && *s != ' '; s++) {
        if(*s == '*' || *s == '?' || n + 1 >= size) {
            out[0] = 0;
            return;
        }
        out[n++] = *s;
    }
    out[n] = 0;
    if(n < 2) out[0] = 0;
}

static void accept(void) {
    if(dlg.mode == GUI_FILE_FOLDER) {
        update_folder_text();
        if(!is_dir(dlg.folder_text)) { set_message("The folder no longer exists."); return; }
        finish(dlg.folder_text);
        return;
    }
    char text[GUI_TEXT_FIELD_MAX + 1], *t = text;
    snprintf(text, sizeof(text), "%s", dlg.name_buf);
    while(*t == ' ') t++;
    size_t len = strlen(t);
    while(len && t[len - 1] == ' ') t[--len] = 0;
    if(!*t) {
        if(dlg.selected >= 0 && dlg.selected < dlg.count && dlg.entries[dlg.selected].dir) {
            char path[PATH_LEN];
            if(join(dlg.folder, dlg.entries[dlg.selected].name, path, sizeof(path)) == 0)
                navigate(path);
            return;
        }
        set_message(dlg.mode == GUI_FILE_SAVE ? "Type a name for the file." : "Choose a file.");
        gui_widget_focus(&dlg.widgets, dlg.mode == GUI_FILE_SAVE ? &dlg.name_field.widget : &dlg.files);
        return;
    }
    char full[PATH_LEN], msg[sizeof(dlg.message)];
    if(join(dlg.folder, t, full, sizeof(full)) < 0) {
        set_message("The path is too long.");
        return;
    }
    if(is_dir(full)) {
        if(navigate(full) == 0) set_field(&dlg.name_field, "");
        return;
    }
    if(dlg.mode == GUI_FILE_OPEN) {
        if(!exists(full)) {
            snprintf(msg, sizeof(msg), "There is no file %s.", full);
            set_message(msg);
            return;
        }
        finish(full);
        return;
    }
    /* Save As */
    char parent[PATH_LEN];
    parent_of(full, parent, sizeof(parent));
    if(!is_dir(parent)) {
        snprintf(msg, sizeof(msg), "There is no folder %s.", parent);
        set_message(msg);
        return;
    }
    char ext[32];
    filter_extension(ext, sizeof(ext));
    if(ext[0] && !strchr(base_name(full), '.')) {
        size_t n = strlen(full);
        if(n + strlen(ext) >= sizeof(full)) {
            set_message("The path is too long.");
            return;
        }
        strcat(full, ext);
        if(is_dir(full)) {
            snprintf(msg, sizeof(msg), "%s is a folder.", full);
            set_message(msg);
            return;
        }
    }
    if(exists(full) && strcmp(dlg.confirm, full)) {
        snprintf(dlg.confirm, sizeof(dlg.confirm), "%s", full);
        snprintf(msg, sizeof(msg), "%s already exists. Press Save again to replace it.",
                 base_name(full));
        set_message(msg);
        return;
    }
    finish(full);
}

/* An entry chosen with a double click or Enter. */
static void activate_entry(int index) {
    if(index < 0 || index >= dlg.count) {
        accept();
        return;
    }
    char path[PATH_LEN];
    if(join(dlg.folder, dlg.entries[index].name, path, sizeof(path)) < 0) {
        set_message("The path is too long.");
        return;
    }
    if(dlg.entries[index].dir && dlg.mode != GUI_FILE_FOLDER) {
        navigate(path);
        return;
    }
    if(dlg.entries[index].dir) {
        /* Select Folder: a double click goes in; Enter on it as well. */
        navigate(path);
        return;
    }
    set_field(&dlg.name_field, dlg.entries[index].name);
    accept();
}

/* ------------------------------------------------------------------------- */
/* The list of entries                                                       */
/* ------------------------------------------------------------------------- */

static void files_paint(gui_widget_t *widget, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)widget;
    gui_render_fill(r, b, C_LIST);
    gui_render_outline(r, b, C_LINE);
    int rows = gui_list_rows(b.h, ROW_H);
    if(!dlg.count) {
        gui_render_text(r, b.x + 12, b.y + 8, b.w - 24,
                        dlg.mode == GUI_FILE_FOLDER ? "No folders here" :
                        dlg.filter_count ? "No matching files" : "Empty folder", C_MUTED, 1);
        return;
    }
    gui_rect_t saved = r->clip;
    int first = (saved.y - b.y) / ROW_H, end = (saved.y - b.y + saved.h + ROW_H - 1) / ROW_H;
    if(first < 0) first = 0;
    if(end > rows) end = rows;
    int bar = rows < dlg.count ? 8 : 0;
    for(int row = first; row < end && dlg.offset + row < dlg.count; row++) {
        int i = dlg.offset + row;
        entry_t *e = &dlg.entries[i];
        gui_rect_t rect = {b.x + 1, b.y + row * ROW_H, b.w - 2 - bar, ROW_H};
        r->clip = gui_render_intersect(saved, rect);
        if(i == dlg.selected)
            gui_render_fill(r, rect, state & GUI_WIDGET_FOCUSED ? C_SELECT : C_SELECT_DIM);
        int y = rect.y + (ROW_H - 12) / 2;
        if(e->dir) {
            gui_render_fill(r, (gui_rect_t){rect.x + 10, rect.y + 5, 7, 3}, C_FOLDER);
            gui_render_fill(r, (gui_rect_t){rect.x + 10, rect.y + 7, 15, 11}, C_FOLDER);
        } else {
            gui_render_fill(r, (gui_rect_t){rect.x + 12, rect.y + 4, 11, 15}, C_FILE);
            gui_render_fill(r, (gui_rect_t){rect.x + 14, rect.y + 9, 7, 1}, C_LIST);
            gui_render_fill(r, (gui_rect_t){rect.x + 14, rect.y + 12, 7, 1}, C_LIST);
        }
        int name_w = rect.w - 36 - (e->dir ? 8 : SIZE_W + 8);
        gui_render_text(r, rect.x + 34, y, name_w, e->name, C_TEXT, 1);
        if(!e->dir) {
            char size[32];
            gui_files_format_size(e->size, size, sizeof(size));
            int w = gui_text_width(size, 1);
            gui_render_text(r, rect.x + rect.w - 8 - w, y, w, size, C_MUTED, 1);
        }
    }
    r->clip = saved;
    if(bar) {
        int track = rows * ROW_H - 4;
        int thumb = (int)((int64_t)track * rows / dlg.count);
        if(thumb < 12) thumb = track < 12 ? track : 12;
        int pos = (int)((int64_t)(track - thumb) * dlg.offset / (dlg.count - rows));
        gui_render_fill(r, (gui_rect_t){b.x + b.w - 6, b.y + 2, 2, track}, C_BUTTON);
        gui_render_fill(r, (gui_rect_t){b.x + b.w - 7, b.y + 2 + pos, 4, thumb}, C_ACCENT);
    }
}

static int row_at(int x, int y) {
    gui_rect_t b = gui_widget_window_bounds(&dlg.files);
    if(x < b.x || x >= b.x + b.w || y < b.y) return -1;
    int row = (y - b.y) / ROW_H;
    if(row >= visible_rows()) return -1;
    return dlg.offset + row < dlg.count ? dlg.offset + row : -1;
}

/* The first entry after the selected one starting with c (ASCII: any case). */
static void jump_to(uint32_t c) {
    char u[4];
    int n = keymap_utf8(c, u);
    if(n == 0 || !dlg.count) return;
    for(int k = 1; k <= dlg.count; k++) {
        int i = (dlg.selected + k + dlg.count) % dlg.count;
        const char *name = dlg.entries[i].name;
        if(n == 1 ? lower(name[0]) == lower(u[0]) : strncmp(name, u, (size_t)n) == 0) {
            select_entry(i);
            return;
        }
    }
}

/* List keys, also from the name field (arrows): 1 when used. */
static int files_key(const gui_event_t *ev) {
    if(!ev->value) return 0;
    int page = visible_rows() > 1 ? visible_rows() - 1 : 1;
    int sel = dlg.selected;
    switch(ev->code) {
    case KC_UP: select_entry(sel < 0 ? 0 : sel - 1); return 1;
    case KC_DOWN: select_entry(sel + 1); return 1;
    case KC_PAGEUP: select_entry(sel - page); return 1;
    case KC_PAGEDOWN: select_entry(sel < 0 ? page : sel + page); return 1;
    case KC_HOME: select_entry(0); return 1;
    case KC_END: select_entry(dlg.count - 1); return 1;
    }
    return 0;
}

static int files_event(gui_widget_t *widget, const gui_event_t *ev) {
    (void)widget;
    if(ev->type == GUI_BUTTON) {
        if(ev->code != BTN_LEFT || !ev->value) return 1;
        int i = row_at(ev->x, ev->y);
        unsigned long now = ticks();
        if(i >= 0 && i == dlg.last_click && now - dlg.last_click_time <= DOUBLE_MS) {
            dlg.last_click = -1;
            activate_entry(i);
        } else if(i >= 0) {
            dlg.last_click = i;
            dlg.last_click_time = now;
            select_entry(i);
        }
        return 1;
    }
    if(ev->type == GUI_WHEEL) {
        dlg.offset = gui_list_scroll((int64_t)dlg.offset - (int64_t)ev->value * 3,
                                     dlg.count, visible_rows());
        gui_widget_invalidate(&dlg.files);
        return 1;
    }
    if(ev->type != GUI_KEY || !ev->value) return 0;
    if(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) return 0;
    if(files_key(ev)) return 1;
    switch(ev->code) {
    case KC_ENTER:
    case KC_KPENTER:
        if(ev->value == 1) activate_entry(dlg.selected);
        return 1;
    case KC_BACKSPACE:
        go_up();
        return 1;
    }
    if(ev->ch != ' ' && keymap_is_text(ev->ch)) {
        jump_to(ev->ch);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Places                                                                    */
/* ------------------------------------------------------------------------- */

static void place_paint(gui_renderer_t *r, gui_rect_t rect, int index, int selected) {
    (void)selected;
    gui_files_paint_place(r, rect, &dlg.place[index]);
}

static void place_select(int index) {
    if(index >= 0 && index < dlg.place_count) navigate(dlg.place[index].path);
}

/* ------------------------------------------------------------------------- */
/* Buttons, fields and keys                                                  */
/* ------------------------------------------------------------------------- */

static void history_move(int delta) {
    int next = dlg.history_index + delta;
    if(next < 0 || next >= dlg.history_count) return;
    dlg.history_replaying = 1;
    if(navigate(dlg.history[next]) == 0) dlg.history_index = next;
    dlg.history_replaying = 0;
    history_buttons();
}

static void back_action(void *data) { (void)data; history_move(-1); }
static void forward_action(void *data) { (void)data; history_move(1); }

static void up_action(void *data) {
    (void)data;
    go_up();
}

static void accept_action(void *data) {
    (void)data;
    accept();
}

static void cancel_action(void *data) {
    (void)data;
    dlg.finish = FINISH_CANCEL;
}

static void name_changed(void *data) {
    (void)data;
    if(dlg.quiet) return;
    dlg.confirm[0] = 0;
    if(dlg.message[0] && !dlg.truncated) set_message(NULL);
}

/* Enter in the folder field: a folder is shown, a file (Open) chosen. */
static void location_enter(void *data) {
    (void)data;
    char path[PATH_LEN], msg[sizeof(dlg.message)];
    if(join(dlg.folder, dlg.location_buf, path, sizeof(path)) < 0) {
        set_message("The path is too long.");
        return;
    }
    if(is_dir(path)) {
        if(navigate(path) == 0) gui_widget_focus(&dlg.widgets, &dlg.files);
    } else if(dlg.mode == GUI_FILE_OPEN && exists(path)) {
        finish(path);
    } else {
        snprintf(msg, sizeof(msg), "There is no folder %s.", path);
        set_message(msg);
    }
}

static void type_chosen(int id, void *data) {
    (void)data;
    if(id < 0 || id >= dlg.filter_count || id == dlg.filter) return;
    dlg.filter = id;
    dlg.type_button.label = dlg.filters[id].label;
    gui_widget_invalidate(&dlg.type_button.widget);
    reload();
}

/* The types in a menu under the button ('&' doubled: no key marks). */
static void type_action(void *data) {
    (void)data;
    gui_menu_item_t items[MAX_FILTERS];
    static char labels[MAX_FILTERS][2 * sizeof(dlg.filters[0].label)];
    for(int i = 0; i < dlg.filter_count; i++) {
        size_t n = 0;
        for(const char *s = dlg.filters[i].label; *s && n + 2 < sizeof(labels[i]); s++) {
            if(*s == '&') labels[i][n++] = '&';
            labels[i][n++] = *s;
        }
        labels[i][n] = 0;
        items[i] = (gui_menu_item_t){labels[i], NULL, i, i == dlg.filter ? GUI_MENU_CHECKED : 0};
    }
    gui_rect_t b = gui_widget_window_bounds(&dlg.type_button.widget);
    gui_menu_open(dlg.win, b.x, b.y + b.h, items, dlg.filter_count, type_chosen, NULL);
}

static void dialog_key(const gui_event_t *ev) {
    if(!ev->value) return;
    int alt = ev->mods & INPUT_MOD_ALT, ctrl = ev->mods & INPUT_MOD_CTRL;
    if(ev->code == KC_ESC && ev->value == 1) {
        dlg.finish = FINISH_CANCEL;
    } else if((ev->code == KC_ENTER || ev->code == KC_KPENTER) && ev->value == 1) {
        accept();
    } else if(alt && !ctrl && ev->value == 1 && ev->code == KC_LEFT) {
        history_move(-1);
    } else if(alt && !ctrl && ev->value == 1 && ev->code == KC_RIGHT) {
        history_move(1);
    } else if(alt && ev->code == KC_UP) {
        go_up();
    } else if(ev->code == KC_F5 && ev->value == 1) {
        reload();
    } else if(!alt && !ctrl && (ev->code == KC_UP || ev->code == KC_DOWN ||
                                ev->code == KC_PAGEUP || ev->code == KC_PAGEDOWN)) {
        files_key(ev);
    } else if(!alt && !ctrl && ev->code == KC_BACKSPACE && !dlg.widgets.focus) {
        go_up();
    }
}

/* ------------------------------------------------------------------------- */
/* The window                                                                */
/* ------------------------------------------------------------------------- */

static void paint(gui_window_t *win, gui_renderer_t *r) {
    int w = win->canvas.width, h = win->canvas.height;
    gui_render_fill(r, (gui_rect_t){0, 0, w, h}, C_BG);
    gui_render_fill(r, (gui_rect_t){0, 0, w, LIST_TOP - 4}, C_PANEL);
    gui_render_fill(r, (gui_rect_t){0, LIST_TOP - 5, w, 1}, C_LINE);
    gui_render_fill(r, (gui_rect_t){0, h - BOTTOM_H + 4, w, BOTTOM_H - 4}, C_PANEL);
    gui_render_fill(r, (gui_rect_t){0, h - BOTTOM_H + 4, w, 1}, C_LINE);
    /* Column titles above the list. */
    int x = LIST_X, y = LIST_TOP, width = w - LIST_X - PAD;
    gui_render_fill(r, (gui_rect_t){x, y, width, HEADER_H}, C_PANEL);
    gui_render_text(r, x + 34, y + 5, width - SIZE_W - 50, "Name", C_MUTED, 1);
    if(dlg.mode != GUI_FILE_FOLDER)
        gui_render_text(r, x + width - SIZE_W, y + 5, SIZE_W - 10, "Size", C_MUTED, 1);
    gui_widgets_paint(&dlg.widgets, r);
}

static void repaint(void) {
    if(dlg.win) gui_redraw_render(&dlg.redraw, dlg.win, &dlg.renderer, paint);
}

static void attach(gui_widget_t *w, gui_place_t place) {
    gui_widget_attach(&dlg.widgets.root, w);
    gui_widget_place(w, place);
}

static void build(void) {
    int folder = dlg.mode == GUI_FILE_FOLDER;
    gui_widgets_init(&dlg.widgets, dlg.win, &dlg.redraw);

    gui_button_init(&dlg.back_button, (gui_rect_t){0}, "<", C_BUTTON, C_TEXT, C_ACCENT, back_action, NULL);
    gui_button_init(&dlg.forward_button, (gui_rect_t){0}, ">", C_BUTTON, C_TEXT, C_ACCENT, forward_action, NULL);
    gui_button_init(&dlg.up_button, (gui_rect_t){0}, "Up", C_BUTTON, C_TEXT, C_ACCENT, up_action, NULL);
    attach(&dlg.back_button.widget, (gui_place_t){GUI_START(PAD), GUI_START(PAD),
                                                 GUI_START(PAD + 28), GUI_START(PAD + BAR_H)});
    attach(&dlg.forward_button.widget, (gui_place_t){GUI_START(PAD + 32), GUI_START(PAD),
                                                    GUI_START(PAD + 60), GUI_START(PAD + BAR_H)});
    attach(&dlg.up_button.widget, (gui_place_t){GUI_START(PAD + 64), GUI_START(PAD),
                                                GUI_START(PAD + 108), GUI_START(PAD + BAR_H)});
    history_buttons();
    gui_text_field_init(&dlg.location, (gui_rect_t){0}, dlg.location_buf, sizeof(dlg.location_buf), 0);
    dlg.location.activate = location_enter;
    dlg.location.placeholder = "Folder";
    attach(&dlg.location.widget, (gui_place_t){GUI_START(PAD + 116), GUI_START(PAD),
                                               GUI_END(-PAD), GUI_START(PAD + BAR_H)});

    gui_list_view_init(&dlg.places, ROW_H, place_paint, place_select);
    dlg.places.selection = C_SELECT_DIM;
    dlg.places.stripe = C_BG;
    dlg.places.inset = 2;
    dlg.places.scrollbar = 1;
    dlg.places.track = C_BUTTON;
    dlg.places.thumb = C_ACCENT;
    attach(&dlg.places.widget, (gui_place_t){GUI_START(PAD), GUI_START(LIST_TOP),
                                             GUI_START(PAD + PLACES_W), GUI_END(-BOTTOM_H)});

    static const gui_widget_ops_t files_ops = {.paint = files_paint, .event = files_event,
                                               .focusable = 1};
    gui_widget_init(&dlg.files, &files_ops, (gui_rect_t){0});
    attach(&dlg.files, (gui_place_t){GUI_START(LIST_X), GUI_START(LIST_TOP + HEADER_H),
                                     GUI_END(-PAD), GUI_END(-BOTTOM_H)});

    gui_label_init(&dlg.message_label, (gui_rect_t){0}, dlg.message, C_WARN);
    attach(&dlg.message_label.widget, (gui_place_t){GUI_START(PAD), GUI_END(-BOTTOM_H + 10),
                                                    GUI_END(-PAD), GUI_END(-BOTTOM_H + 26)});

    int row1 = -BOTTOM_H + 30, row2 = -BOTTOM_H + 64;
    gui_label_init(&dlg.name_label, (gui_rect_t){0}, folder ? "Folder:" : "File name:", C_MUTED);
    attach(&dlg.name_label.widget, (gui_place_t){GUI_START(PAD), GUI_END(row1 + 8),
                                                 GUI_START(PAD + LABEL_W), GUI_END(row1 + 24)});
    if(folder) {
        gui_label_init(&dlg.folder_label, (gui_rect_t){0}, dlg.folder_text, C_TEXT);
        attach(&dlg.folder_label.widget, (gui_place_t){GUI_START(PAD + LABEL_W + 4), GUI_END(row1 + 8),
                                                       GUI_END(-PAD - BUTTON_W - 10), GUI_END(row1 + 24)});
    } else {
        gui_text_field_init(&dlg.name_field, (gui_rect_t){0}, dlg.name_buf, sizeof(dlg.name_buf), 0);
        dlg.name_field.activate = accept_action;
        dlg.name_field.changed = name_changed;
        dlg.name_field.placeholder = dlg.mode == GUI_FILE_SAVE ? "Name of the file" : "Name or path";
        attach(&dlg.name_field.widget, (gui_place_t){GUI_START(PAD + LABEL_W + 4), GUI_END(row1),
                                                     GUI_END(-PAD - BUTTON_W - 10), GUI_END(row1 + BAR_H)});
    }
    if(dlg.filter_count && !folder) {
        gui_label_init(&dlg.type_label, (gui_rect_t){0}, "Type:", C_MUTED);
        attach(&dlg.type_label.widget, (gui_place_t){GUI_START(PAD), GUI_END(row2 + 8),
                                                     GUI_START(PAD + LABEL_W), GUI_END(row2 + 24)});
        gui_button_init(&dlg.type_button, (gui_rect_t){0}, dlg.filters[dlg.filter].label,
                        C_BUTTON, C_TEXT, C_ACCENT, type_action, NULL);
        attach(&dlg.type_button.widget, (gui_place_t){GUI_START(PAD + LABEL_W + 4), GUI_END(row2),
                                                      GUI_END(-PAD - BUTTON_W - 10), GUI_END(row2 + BAR_H)});
    }
    gui_button_init(&dlg.accept_button, (gui_rect_t){0}, dlg.accept_text, C_ACCENT, 0xFFFFFF,
                    0x7AAEF0, accept_action, NULL);
    attach(&dlg.accept_button.widget, (gui_place_t){GUI_END(-PAD - BUTTON_W), GUI_END(row1),
                                                    GUI_END(-PAD), GUI_END(row1 + BAR_H)});
    gui_button_init(&dlg.cancel_button, (gui_rect_t){0}, "Cancel", C_BUTTON, C_TEXT, C_ACCENT,
                    cancel_action, NULL);
    attach(&dlg.cancel_button.widget, (gui_place_t){GUI_END(-PAD - BUTTON_W), GUI_END(row2),
                                                    GUI_END(-PAD), GUI_END(row2 + BAR_H)});
}

/* Filters copied: the program's table may go away. */
static int copy_filters(const gui_file_dialog_t *d) {
    int n = d->filters && d->filter_count > 0 ? d->filter_count : 0;
    if(n > MAX_FILTERS) n = MAX_FILTERS;
    size_t size = 1;
    for(int i = 0; i < n; i++) {
        size += strlen(d->filters[i].name ? d->filters[i].name : "") + 1;
        size += strlen(d->filters[i].patterns ? d->filters[i].patterns : "*") + 1;
    }
    char *p = dlg.strings = malloc(size);
    if(!p) return -1;
    for(int i = 0; i < n; i++) {
        const char *s[2] = {d->filters[i].name ? d->filters[i].name : "",
                            d->filters[i].patterns ? d->filters[i].patterns : "*"};
        filter_t *f = &dlg.filters[i];
        for(int k = 0; k < 2; k++) {
            size_t len = strlen(s[k]);
            memcpy(p, s[k], (int)len + 1);
            if(k) f->patterns = p;
            else f->name = p;
            p += len + 1;
        }
        if(f->name[0])
            snprintf(f->label, sizeof(f->label), "%s (%s)", f->name, f->patterns);
        else
            snprintf(f->label, sizeof(f->label), "%s", f->patterns);
    }
    dlg.filter_count = n;
    dlg.filter = d->filter >= 0 && d->filter < n ? d->filter : 0;
    return 0;
}

/* Where to start, and the name of a given file. */
static void start_place(const gui_file_dialog_t *d, char *folder, char *name) {
    char cwd[PATH_LEN], full[PATH_LEN];
    name[0] = 0;
    if(!getcwd(cwd, sizeof(cwd))) snprintf(cwd, sizeof(cwd), "/");
    const char *start = d->path && d->path[0] ? d->path : last_folder[0] ? last_folder : cwd;
    if(join(cwd, start, full, sizeof(full)) < 0) snprintf(full, sizeof(full), "%s", cwd);
    if(is_dir(full)) {
        snprintf(folder, PATH_LEN, "%s", full);
        if(d->name) snprintf(name, GUI_TEXT_FIELD_MAX + 1, "%s", d->name);
        return;
    }
    parent_of(full, folder, PATH_LEN);
    snprintf(name, GUI_TEXT_FIELD_MAX + 1, "%s", base_name(full));
    if(!is_dir(folder)) {
        snprintf(folder, PATH_LEN, "%s", last_folder[0] && is_dir(last_folder) ? last_folder : cwd);
        if(!d->name) name[0] = 0;
    }
}

int gui_file_dialog_open(gui_window_t *parent, const gui_file_dialog_t *d,
                         gui_file_dialog_done_t done, void *data) {
    if(!parent || !d || d->mode < GUI_FILE_OPEN || d->mode > GUI_FILE_FOLDER) {
        errno = EINVAL;
        return -1;
    }
    if(dlg.win) {
        errno = EBUSY;
        return -1;
    }
    memset(&dlg, 0, sizeof(dlg));
    dlg.mode = d->mode;
    dlg.parent = parent;
    dlg.history_index = -1;
    dlg.done = done;
    dlg.data = data;
    dlg.selected = dlg.last_click = -1;
    if(copy_filters(d) < 0) {
        errno = ENOMEM;
        return -1;
    }
    static const char *const titles[] = {"Open", "Save As", "Select Folder"};
    static const char *const accepts[] = {"Open", "Save", "Select"};
    snprintf(dlg.accept_text, sizeof(dlg.accept_text), "%s", d->accept ? d->accept : accepts[d->mode]);

    int w = DIALOG_W, h = DIALOG_H, sw, sh;
    gui_screen_size(&sw, &sh);
    if(sw > 0 && w > sw - 40) w = sw - 40 > 320 ? sw - 40 : 320;
    if(sh > 0 && h > sh - 80) h = sh - 80 > 260 ? sh - 80 : 260;
    dlg.win = gui_create_dialog(parent, d->title ? d->title : titles[d->mode], w, h, 0);
    if(!dlg.win) {
        int e = errno;
        free(dlg.strings);
        memset(&dlg, 0, sizeof(dlg));
        errno = e;
        return -1;
    }
    gui_renderer_init_software(&dlg.renderer, &dlg.win->canvas);
    build();
    start_mount_watch();
    dlg.place_count = gui_files_places(dlg.place, GUI_FILES_PLACES);

    char folder[PATH_LEN], name[GUI_TEXT_FIELD_MAX + 1];
    start_place(d, folder, name);
    if(navigate(folder) < 0 && navigate("/") < 0)
        snprintf(dlg.folder, sizeof(dlg.folder), "/");
    if(dlg.mode != GUI_FILE_FOLDER) {
        int i = name[0] ? find_entry(name) : -1;
        if(i >= 0) select_entry(i);
        set_field(&dlg.name_field, name);
    }
    gui_widget_focus(&dlg.widgets, dlg.mode == GUI_FILE_SAVE ? &dlg.name_field.widget : &dlg.files);
    gui_redraw_all(&dlg.redraw);
    repaint();
    return 0;
}

int gui_file_dialog_open_auto(gui_window_t *parent, const gui_file_dialog_t *d,
                              gui_file_dialog_done_t done, void *data) {
    int result = gui_file_dialog_open(parent, d, done, data);
    if(result == 0) dlg.automatic = 1;
    return result;
}

int gui_open_file(gui_window_t *parent, const char *path, const gui_file_filter_t *filters,
                  int count, gui_file_dialog_done_t done, void *data) {
    gui_file_dialog_t d = {.mode = GUI_FILE_OPEN, .path = path, .filters = filters, .filter_count = count};
    return gui_file_dialog_open_auto(parent, &d, done, data);
}

int gui_save_file(gui_window_t *parent, const char *path, const char *name,
                  const gui_file_filter_t *filters, int count, gui_file_dialog_done_t done, void *data) {
    gui_file_dialog_t d = {.mode = GUI_FILE_SAVE, .path = path, .name = name,
                          .filters = filters, .filter_count = count};
    return gui_file_dialog_open_auto(parent, &d, done, data);
}

int gui_select_folder(gui_window_t *parent, const char *path, gui_file_dialog_done_t done, void *data) {
    gui_file_dialog_t d = {.mode = GUI_FILE_FOLDER, .path = path};
    return gui_file_dialog_open_auto(parent, &d, done, data);
}

int gui_file_dialog_auto_event(const gui_event_t *ev) {
    return dlg.automatic && gui_file_dialog_event(ev);
}

void gui_file_dialog_parent_destroyed(gui_window_t *parent) {
    if(dlg.win && dlg.parent == parent) gui_file_dialog_close();
}

int gui_file_dialog_is_open(void) {
    return dlg.win != NULL;
}

void gui_file_dialog_close(void) {
    if(!dlg.win) return;
    gui_file_dialog_stop_watch();
    /* While the dialog is up only its own menu can be open. */
    if(gui_menu_is_open()) gui_menu_close();
    while(dlg.widgets.root.children) gui_widget_detach(dlg.widgets.root.children);
    gui_renderer_destroy(&dlg.renderer);
    gui_destroy(dlg.win);
    free_entries(dlg.entries, dlg.count);
    free(dlg.strings);
    memset(&dlg, 0, sizeof(dlg));
}

/* After each event: close and report, or draw what changed. */
static void settle(void) {
    if(!dlg.finish) {
        repaint();
        return;
    }
    char path[PATH_LEN];
    int accepted = dlg.finish == FINISH_ACCEPT;
    gui_file_dialog_done_t done = dlg.done;
    void *data = dlg.data;
    snprintf(path, sizeof(path), "%s", dlg.result);
    snprintf(last_folder, sizeof(last_folder), "%s", dlg.folder);
    gui_file_dialog_close();
    if(done) done(accepted ? path : NULL, data);
}

int gui_file_dialog_event(const gui_event_t *ev) {
    if(!dlg.win) return 0;
    /* The type menu is a popup of the dialog. */
    if(gui_menu_event(ev)) {
        settle();
        return 1;
    }
    if(ev->type == GUI_NONE) {
        /* An item of that menu ran inside gui_event. */
        settle();
        return 0;
    }
    if(ev->win != dlg.win->id) return 0;
    switch(ev->type) {
    case GUI_CLOSE:
        dlg.finish = FINISH_CANCEL;
        break;
    case GUI_RESIZE:
        if(gui_resize(dlg.win, ev->w, ev->h) == 0) {
            gui_widgets_layout(&dlg.widgets);
            reveal_selected();
        }
        break;
    default:
        /* Window navigation shortcuts are independent of the focused field. */
        if(ev->type == GUI_KEY && (ev->mods & INPUT_MOD_ALT) &&
           !(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_META)) &&
           (ev->code == KC_LEFT || ev->code == KC_RIGHT || ev->code == KC_UP))
            dialog_key(ev);
        else if(!gui_widgets_event(&dlg.widgets, ev) && ev->type == GUI_KEY) dialog_key(ev);
        break;
    }
    settle();
    return 1;
}
