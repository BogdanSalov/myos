#include <gui_file_view.h>
#include <gui_status_bar.h>
#include <gui_components.h>
#include <gui_icon_resource.h>
#include <gui_controls.h>
#include <gui_layout.h>
/*
 * fileman: a small graphical file manager.
 *
 * Browse directories, select entries with the mouse or keyboard, and open
 * them with Enter or a double click: directories here, files through appd
 * (the application registered for the extension). Backspace goes to the parent.
 * The list follows the directory by itself (F5: where the kernel can't tell of
 * changes); the mouse wheel scrolls it.
 * On the left: the usual places and the mounted disks (the list follows disks
 * that come and go).
 *
 * New folders and files, cut, copy, paste, rename, delete and properties are in
 * the menu bar, on keys and in the menu of a right click (on an entry: for it,
 * elsewhere: for the folder). Files are cut and copied through the clipboard
 * (CLIPBOARD_FILES), so also from one window of Files to another. An entry can be
 * dragged into a folder, a place on the left, another window or program: it is
 * moved, with Ctrl copied. Long work is done by a thread (libfileops, archives.c);
 * Esc stops it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <locale.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <myos.h>
#include <gui.h>
#include <gui_text.h>
#include <gui_menu.h>
#include <gui_menubar.h>
#include <gui_edit.h>
#include <gui_files.h>
#include <gui_prompt.h>
#include <clipboard.h>
#include <input.h>
#include <app.h>
#include <libsys.h>
#include <signal.h>
#include "archives.h"

#define PATH_MAX_LEN 512
#define MAX_ENTRIES  256
#define NAME_LEN     256

#define TOP_H        (GUI_MENUBAR_HEIGHT + 38)
#define TOOLBAR_H    38
#define LIST_TOP     (TOP_H + TOOLBAR_H + 26)
#define FOOTER_H     26
#define ROW_H        28
#define PLACES_W     160
#define SIZE_COL_W   110

#define WORK_POLL_MS   100     /* Looks after the thread that copies. */
#define DRAG_SCROLL_MS 60      /* A row in this time while something is held at the edge of the list. */
#define DRAG_EDGE_H    10      /* The edge. */
#define RELOAD_PAUSE_MS 200    /* Between two looks at a folder where a lot happens. */

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_PANEL2 (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_HOVER (gui_theme_default()->colors[GUI_COLOR_SELECTION])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_FOLDER     0xE4B65B
#define C_FILE       0x8FA4BF

/* Signals of news */
#define NEWS_FOLDER  MX_SIGNAL_USER(0)  /* Something in the folder shown. */
#define NEWS_MOUNTS  MX_SIGNAL_USER(1)  /* A disk came or went. */
#define NEWS_CHILD   MX_SIGNAL_USER(2)  /* A program started here ended. */

typedef struct {
    char name[NAME_LEN];
    unsigned char type;
    long size;
} entry_t;

static gui_window_t *win;
static app_client_t app_client = { MX_HANDLE_INVALID, MX_HANDLE_INVALID };
static char current_path[PATH_MAX_LEN] = "/";
static entry_t entries[MAX_ENTRIES];
static int entry_count;
static int truncated;
static int selected = -1;
static unsigned char marked[MAX_ENTRIES];
static int mark_count, mark_anchor=-1;
static void mark_one(int row) {
    memset(marked,0,sizeof(marked));
    mark_count=0; selected=mark_anchor=row;
    if(row>=0 && row<entry_count) { marked[row]=1; mark_count=1; }
}
static int marked_row(void *data,int row) {
    (void)data; return row>=0 && row<entry_count && marked[row];
}
static int scroll_offset;
static char status[320] = "Ready";
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_command_bar_t toolbar;
static gui_actions_t actions;
static gui_panel_t top_panel, tools_panel, sidebar_panel;
static gui_status_bar_t status_bar;
static gui_label_t path_label;
static gui_file_view_t file_view;
static gui_list_view_t places_view;
static gui_files_place_t places[GUI_FILES_PLACES];
static int place_count;
static mx_handle_t news;                /* Event: what happened since the last look (NEWS_*). */
static mx_handle_t folder;              /* The folder shown, for its changes. */
static unsigned long folder_time;       /* When it was read. */
static fileop_t work, measure;
static int done, close_warning;
static int last_click_row = -1;
static unsigned long last_click_time;
static struct {
    char path[PATH_MAX_LEN];            /* What is dragged out of this window, "": nothing. */
    int over;                           /* DROP_*: where a drop would go now. */
    int row;
    int scroll;                         /* The list goes up (-1) or down (1) meanwhile. */
    unsigned long scrolled;
} drag;
enum { DROP_NOWHERE, DROP_FOLDER_SHOWN, DROP_ROW, DROP_PLACE };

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

/* Tells news about changes in dir from now on, instead of the folder shown before.
 * Where the kernel doesn't know of them (/proc, /dev) F5 is left. */
static void follow_folder(DIR *dir) {
    mx_handle_close(folder);
    folder = MX_HANDLE_INVALID;
    mx_object_signal(news, NEWS_FOLDER, 0);
    if(mx_handle_from_fd(dirfd(dir), MX_RIGHT_SAME_RIGHTS, &folder) == MX_OK)
        mx_event_subscribe(news, folder, MX_SIGNAL_CHANGED, NEWS_FOLDER);
    folder_time = ticks();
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
    follow_folder(dir);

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
    mark_one(entry_count ? 0 : -1);
    scroll_offset = 0;
    if(truncated)
        snprintf(status, sizeof(status), "Showing first %d entries", MAX_ENTRIES);
    else
        snprintf(status, sizeof(status), "%d item%s", entry_count, entry_count == 1 ? "" : "s");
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

static void file_entry(void *data,int index,gui_file_view_entry_t *out) {
    (void)data;
    const entry_t *e=&entries[index];
    *out=(gui_file_view_entry_t){.name=e->name,.size=(uint64_t)e->size,
        .kind=is_directory(e)?GUI_FILE_VIEW_DIRECTORY:e->type==DT_CHR?GUI_FILE_VIEW_DEVICE:GUI_FILE_VIEW_FILE};
}

/* Placed relative to the window: they follow a resize by themselves. */
static void place_widgets(void) {
    gui_widget_place(&top_panel.widget,(gui_place_t){GUI_START(0),GUI_START(0),GUI_END(0),GUI_START(TOP_H)});
    gui_widget_place(&tools_panel.widget,(gui_place_t){GUI_START(0),GUI_START(TOP_H),GUI_END(0),GUI_START(TOP_H+TOOLBAR_H)});
    gui_widget_place(&sidebar_panel.widget,(gui_place_t){GUI_START(0),GUI_START(TOP_H+TOOLBAR_H),GUI_START(PLACES_W),GUI_END(-FOOTER_H)});
    gui_widget_place(&file_view.header,(gui_place_t){GUI_START(PLACES_W),GUI_START(TOP_H+TOOLBAR_H),GUI_END(0),GUI_START(LIST_TOP)});
    gui_widget_place(&status_bar.widget,(gui_place_t){GUI_START(0),GUI_END(-FOOTER_H),GUI_END(0),GUI_END(0)});
    gui_widget_place(&toolbar.widget, (gui_place_t){
        GUI_START(8), GUI_START(TOP_H + 1), GUI_END(-8), GUI_START(TOP_H + TOOLBAR_H - 1)});
    gui_widget_place(&path_label.widget, (gui_place_t){
        GUI_START(12), GUI_START(GUI_MENUBAR_HEIGHT + 14), GUI_END(-12), GUI_START(GUI_MENUBAR_HEIGHT + 30)});
    gui_widget_place(&places_view.widget, (gui_place_t){
        GUI_START(0), GUI_START(TOP_H + TOOLBAR_H + 4), GUI_START(PLACES_W - 1), GUI_END(-FOOTER_H)});
    gui_widget_place(&file_view.list.widget, (gui_place_t){
        GUI_START(PLACES_W), GUI_START(LIST_TOP), GUI_END(0), GUI_END(-FOOTER_H)});
}

static void draw(gui_window_t *win, gui_renderer_t *renderer) {
    int w = win->canvas.width, h = win->canvas.height;
    gui_render_fill(renderer, (gui_rect_t){0, 0, w, h}, C_BG);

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
    if(selected < 0 || selected >= entry_count || mark_count!=1)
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

static void select_file(int index) {
    int old = selected, old_scroll = scroll_offset;
    unsigned long now = ticks();
    if(last_click_row == index && now - last_click_time <= 450) {
        mark_one(index);
        activate_selected();
        last_click_row = -1;
    } else {
        mark_one(index);
        last_click_row = index;
        last_click_time = now;
        if(is_directory(&entries[index]))
            snprintf(status, sizeof(status), "Directory — Enter or double-click to open");
        else {
            char size[32];
            gui_files_format_size((uint64_t)entries[index].size, size, sizeof(size));
            snprintf(status, sizeof(status), "%s — %s", entries[index].name, size);
        }
    }
    keep_selection_visible();
    selection_damage(old, old_scroll);
}

static void show_status(const char *text);
static void selection_status(void) {
    if(mark_count>1) snprintf(status,sizeof(status),"%d items selected",mark_count);
    else if(mark_count==1 && selected>=0) snprintf(status,sizeof(status),"%s",entries[selected].name);
    else snprintf(status,sizeof(status),"%d items",entry_count);
    gui_redraw_all(&redraw);
}
static void choose_modified(void *data,int index,unsigned mods) {
    (void)data;
    if(index<0 || index>=entry_count) {
        if(!(mods&(INPUT_MOD_CTRL|INPUT_MOD_SHIFT))) { mark_one(-1); last_click_row=-1; selection_status(); }
        return;
    }
    if(mods&INPUT_MOD_SHIFT) {
        int anchor=mark_anchor>=0?mark_anchor:index;
        if(!(mods&INPUT_MOD_CTRL)) { memset(marked,0,sizeof(marked)); mark_count=0; }
        int lo=anchor<index?anchor:index, hi=anchor>index?anchor:index;
        for(int i=lo;i<=hi;i++) if(!marked[i]) { marked[i]=1; mark_count++; }
        selected=index; mark_anchor=anchor;
    } else if(mods&INPUT_MOD_CTRL) {
        marked[index]=!marked[index]; mark_count+=marked[index]?1:-1; mark_anchor=index;
        if(marked[index]) selected=index;
        else if(selected==index) { selected=-1; for(int i=0;i<entry_count;i++) if(marked[i]) {selected=i; break;} }
    } else {
        select_file(index); gui_redraw_all(&redraw); return;
    }
    last_click_row=-1;
    keep_selection_visible(); selection_status();
}
/* A snapshot of the selected paths; one NUL per path plus a final sentinel.
 * size excludes the sentinel, as required by clipboard and drag protocols. */
static char *selection_paths(size_t *size) {
    *size=0;
    if(!mark_count) return NULL;
    char *paths=malloc((size_t)mark_count*PATH_MAX_LEN+1);
    if(!paths) { show_status("Not enough memory"); return NULL; }
    for(int i=0;i<entry_count;i++) if(marked[i]) {
        if(make_entry_path(paths+*size,PATH_MAX_LEN,entries[i].name)<0) {
            free(paths); show_status("Path is too long"); return NULL;
        }
        *size+=strlen(paths+*size)+1;
    }
    paths[*size]=0; return paths;
}

/* ------------------------------------------------------------------------- */
/* Files and folders: create, rename, delete, cut, copy, paste, properties    */
/* ------------------------------------------------------------------------- */

static int has_selection(void) {
    return selected >= 0 && selected < entry_count;
}

static void show_status(const char *text) {
    snprintf(status, sizeof(status), "%s", text);
    gui_redraw_all(&redraw);
}

/* Reads the folder again and selects name, or what was selected before. */
static void reload(const char *name) {
    char keep[NAME_LEN] = "";
    int offset = scroll_offset;
    if(name)
        snprintf(keep, sizeof(keep), "%s", name);
    else if(has_selection())
        strcpy(keep, entries[selected].name);
    if(load_directory(current_path) < 0)
        return;
    scroll_offset = gui_list_scroll(offset, entry_count, visible_rows());
    for(int i = 0; i < entry_count; i++)
        if(strcmp(entries[i].name, keep) == 0)
            mark_one(i);
    last_click_row = -1;
    keep_selection_visible();
}

static const char *error_text(int error, const char *name) {
    switch(error) {
        case EACCES:
        case EPERM: return "You may not change this folder";
        case EROFS: return "The disk is read only";
        case EBUSY: return "It is in use";
        case EEXIST: return "This name is already taken";
        case ENOSPC: return "The disk is full";
        case ENAMETOOLONG: return "The name or the path is too long";
        case ELOOP: return "A folder cannot go into itself";
        case ENOTSUP: return "Only files and folders can be copied";
        case ECANCELED: return "Stopped";
        case EINVAL:
            for(const char *s = name ? name : ""; *s; s++)
                if((unsigned char)*s > 126)
                    return "This disk takes only Latin letters in names";
            return "Names on this disk have no \" * : < > ? \\ | and no space or dot at the end";
    }
    return strerror(error);
}

/* What is wrong with a name typed by the user, or NULL. */
static const char *check_name(const char *name) {
    if(!*name)
        return "Type a name";
    if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strchr(name, '/'))
        return "This cannot be a name";
    return NULL;
}

static void ask(const gui_prompt_t *p, gui_prompt_done_t answer) {
    if(gui_prompt_open(win, p, answer, NULL) < 0) {
        snprintf(status, sizeof(status), "Cannot open a dialog: %s", strerror(errno));
        gui_redraw_all(&redraw);
    }
}

/* The path of the selected entry: -1 and a message when there is none. */
static int selected_path(char *out, size_t cap) {
    if(!has_selection() || mark_count!=1) {
        if(mark_count>1) show_status("Choose one item for this action");
        return -1;
    }
    if(make_entry_path(out, cap, entries[selected].name) < 0) {
        show_status("Path is too long");
        return -1;
    }
    return 0;
}

static const char *create_entry(const char *name, int folder) {
    char path[PATH_MAX_LEN];
    const char *wrong = check_name(name);
    if(wrong)
        return wrong;
    if(make_entry_path(path, sizeof(path), name) < 0)
        return error_text(ENAMETOOLONG, name);
    if(folder) {
        if(mkdir(path, 0777) < 0)
            return error_text(errno, name);
    } else {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if(fd < 0)
            return error_text(errno, name);
        close(fd);
    }
    reload(name);
    snprintf(status, sizeof(status), "Created %s", name);
    return NULL;
}

static const char *folder_named(int button, const char *name, void *data) {
    (void)data;
    return button == GUI_PROMPT_ACCEPT ? create_entry(name, 1) : NULL;
}

static const char *file_named(int button, const char *name, void *data) {
    (void)data;
    return button == GUI_PROMPT_ACCEPT ? create_entry(name, 0) : NULL;
}

static void new_entry(int folder) {
    char name[NAME_LEN];
    const char *first = folder ? "New folder" : "New file.txt";
    if(fileop_free_name(current_path, first, folder, name, sizeof(name)) < 0)
        snprintf(name, sizeof(name), "%s", first);
    ask(&(gui_prompt_t){.title = folder ? "New Folder" : "New File",
                        .message = folder ? "Name of the new folder:" : "Name of the new file:",
                        .text = name, .select = (int)fileop_stem(name, folder), .accept = "Create"},
        folder ? folder_named : file_named);
}

static char prompt_path[PATH_MAX_LEN];  /* What the open prompt is about. */

static const char *renamed(int button, const char *name, void *data) {
    (void)data;
    char to[PATH_MAX_LEN];
    if(button != GUI_PROMPT_ACCEPT)
        return NULL;
    const char *wrong = check_name(name);
    if(wrong)
        return wrong;
    if(make_entry_path(to, sizeof(to), name) < 0)
        return error_text(ENAMETOOLONG, name);
    if(fileop_rename(prompt_path, to) < 0)
        return error_text(errno, name);
    reload(name);
    snprintf(status, sizeof(status), "Renamed to %s", name);
    return NULL;
}

static void rename_selected(void) {
    if(selected_path(prompt_path, sizeof(prompt_path)) < 0)
        return;
    const entry_t *e = &entries[selected];
    ask(&(gui_prompt_t){.title = "Rename", .message = "New name:", .text = e->name,
                        .select = (int)fileop_stem(e->name, is_directory(e)), .accept = "Rename"},
        renamed);
}

static void start_failed(void) {
    if(errno == EBUSY)
        show_status("Wait until the work before has ended, or stop it with Esc");
    else
        show_status(error_text(errno, NULL));
}

/* paths: absolute, each with its 0, an empty one at the end. */
static void start_work(fileop_kind_t kind, const char *paths, const char *dest, int replace) {
    if(fileop_start(&work, kind, paths, dest, replace) < 0)
        start_failed();
}

static void archive_selected(archive_kind_t kind) {
    if(!has_selection() || (entries[selected].type != DT_REG &&
       !is_directory(&entries[selected]))) return;
    if((kind == ARCHIVE_EXTRACT || kind == ARCHIVE_GZIP || kind == ARCHIVE_ZSTD ||
        kind == ARCHIVE_XZ || kind == ARCHIVE_BZIP2) &&
       entries[selected].type != DT_REG) return;
    if(kind == ARCHIVE_EXTRACT && !archives_match(entries[selected].name)) return;
    char paths[PATH_MAX_LEN + 1] = "";
    if(selected_path(paths, PATH_MAX_LEN) < 0) return;
    paths[strlen(paths) + 1] = 0;
    if(archives_start(&work, kind, paths, current_path) < 0)
        start_failed();
}

/* Snapshot the source path before the destination prompt is opened. */
static const char *extract_destination(int button, const char *text, void *data) {
    (void)data;
    if(button != GUI_PROMPT_ACCEPT) return NULL;
    if(!text || text[0] != '/' || strlen(text) >= FILEOP_PATH)
        return "Enter an absolute folder path";
    struct stat st;
    if(stat(text, &st) < 0) return error_text(errno, text);
    if(!S_ISDIR(st.st_mode)) return "The destination must be a folder";
    char paths[PATH_MAX_LEN + 1] = "";
    strcpy(paths, prompt_path);
    paths[strlen(paths) + 1] = 0;
    if(archives_start(&work, ARCHIVE_EXTRACT, paths, text) < 0)
        return error_text(errno, text);
    return NULL;
}

static void extract_to(void) {
    if(!has_selection() || entries[selected].type != DT_REG ||
       !archives_match(entries[selected].name) || fileop_active(&work)) return;
    if(selected_path(prompt_path, sizeof(prompt_path)) < 0) return;
    ask(&(gui_prompt_t){.title = "Extract to", .message = "Destination folder (absolute path):",
                        .text = current_path, .accept = "Extract"}, extract_destination);
}

static char *delete_paths;
static const char *delete_answer(int button,const char *text,void *data) {
    (void)text; (void)data;
    if(button==GUI_PROMPT_ACCEPT && delete_paths) start_work(FILEOP_DELETE,delete_paths,NULL,0);
    free(delete_paths); delete_paths=NULL;
    return NULL;
}
static void delete_selected(void) {
    if(!mark_count || fileop_active(&work) || gui_prompt_is_open()) return;
    size_t size;
    free(delete_paths); delete_paths=selection_paths(&size);
    if(!delete_paths) return;
    char message[NAME_LEN+128];
    if(mark_count==1) snprintf(message,sizeof(message),"Delete \"%s\"%s?\nThis cannot be undone.",
        entries[selected].name,is_directory(&entries[selected])?" and everything in it":"");
    else snprintf(message,sizeof(message),"Delete %d selected items, including folder contents?\nThis cannot be undone.",mark_count);
    ask(&(gui_prompt_t){.title="Delete",.message=message,.accept="Delete",.danger=1},delete_answer);
    if(!gui_prompt_is_open()) { free(delete_paths); delete_paths=NULL; }
}
static void clip_selected(int cut) {
    size_t size;
    char *paths=selection_paths(&size);
    if(!paths) return;
    const char *word=cut?CLIPBOARD_FILES_CUT:CLIPBOARD_FILES_COPY;
    size_t head=strlen(word)+1;
    char *data=malloc(head+size);
    if(!data) { free(paths); show_status("Not enough memory"); return; }
    memcpy(data,word,head); memcpy(data+head,paths,size);
    if(clipboard_set(MX_HANDLE_INVALID,CLIPBOARD_FILES,data,head+size)!=MX_OK)
        show_status("The clipboard is unavailable");
    else {
        snprintf(status,sizeof(status),"%d item%s will be %s where you paste them",
            mark_count,mark_count==1?"":"s",cut?"moved":"copied");
        gui_redraw_all(&redraw);
    }
    free(data); free(paths);
}

static int can_paste(void) {
    size_t size;
    return clipboard_info(MX_HANDLE_INVALID, CLIPBOARD_FILES, &size) == MX_OK && size;
}

/* A paste or a drop that waits for an answer or for its end. clip: the whole contents
 * of the clipboard, first the word that tells cut from copy. */
static struct {
    char *clip;
    size_t size;
    int cut;
    char dest[PATH_MAX_LEN];
} pasting;

static void forget_paste(void) {
    free(pasting.clip);
    pasting.clip = NULL;
}

static void start_paste(int replace) {
    start_work(pasting.cut ? FILEOP_MOVE : FILEOP_COPY, pasting.clip + strlen(pasting.clip) + 1,
               pasting.dest, replace);
    if(!fileop_active(&work))
        forget_paste();
}

static const char *paste_answer(int button, const char *text, void *data) {
    (void)text;
    (void)data;
    if(button == GUI_PROMPT_CANCEL)
        forget_paste();
    else
        start_paste(button == GUI_PROMPT_OTHER);
    return NULL;
}

/* clip: size bytes and a 0 after them, the end of the list; from malloc, freed here.
 * title: of the question when names are taken. */
static void bring_into(const char *dest, char *clip, size_t size, const char *title) {
    forget_paste();
    pasting.clip = clip;
    pasting.size = size;
    pasting.cut = strcmp(clip, CLIPBOARD_FILES_CUT) == 0;
    snprintf(pasting.dest, sizeof(pasting.dest), "%s", dest);
    if(!size || clip[size - 1] || (!pasting.cut && strcmp(clip, CLIPBOARD_FILES_COPY) != 0)) {
        forget_paste();
        show_status("There are no files to paste");
        return;
    }

    /* Names that are there already, except the files themselves. */
    const char *taken = NULL;
    int count = 0, only_files = 1;
    for(const char *p = clip + strlen(clip) + 1; *p; p += strlen(p) + 1) {
        const char *name = strrchr(p, '/');
        char target[FILEOP_PATH];
        struct stat from, to;
        if(!name || fileop_join(dest, name + 1, target, sizeof(target)) < 0 ||
           lstat(p, &from) < 0 || lstat(target, &to) < 0 ||
           (from.st_dev == to.st_dev && from.st_ino == to.st_ino))
            continue;
        taken = name + 1;
        count++;
        if(S_ISDIR(from.st_mode) || S_ISDIR(to.st_mode))
            only_files = 0;
    }
    if(!count) {
        start_paste(0);
        return;
    }
    char message[NAME_LEN + 128];
    if(count == 1)
        snprintf(message, sizeof(message), "\"%s\" is already in this folder.", taken);
    else
        snprintf(message, sizeof(message), "%d of the names are already in this folder.", count);
    ask(&(gui_prompt_t){.title = title, .message = message, .accept = "Keep both",
                        .other = only_files ? "Replace" : NULL}, paste_answer);
    if(!gui_prompt_is_open())
        forget_paste();
}

static void paste_into(const char *dest) {
    char *clip;
    size_t size;
    if(fileop_active(&work))
        show_status("Wait until the work before has ended, or stop it with Esc");
    else if(clipboard_get(MX_HANDLE_INVALID, CLIPBOARD_FILES, &clip, &size) != MX_OK)
        show_status("There are no files to paste");
    else
        bring_into(dest, clip, size, "Paste");
}

/* ------------------------------------------------------------------------- */
/* Drag and drop                                                             */
/* ------------------------------------------------------------------------- */

static void drag_file(int index) {
    gui_buffer_t label = {.surface = MX_HANDLE_INVALID};
    /* Not after a double click: another folder may be shown already. */
    if(index != last_click_row || index >= entry_count ||
       make_entry_path(drag.path, sizeof(drag.path), entries[index].name) < 0)
        return;
    last_click_row = -1;
    gui_drag_label(&label, entries[index].name, strlen(entries[index].name));
    if(gui_widget_drag_files(&file_view.list.widget, drag.path, strlen(drag.path) + 1, &label,
                             GUI_DRAG_LABEL_X, GUI_DRAG_LABEL_Y) < 0)
        drag.path[0] = 0;
    gui_buffer_free(&label);
}

static void show_drop(int over, int row) {
    if(drag.over == over && drag.row == row)
        return;
    drag.over = over;
    drag.row = row;
    gui_redraw_all(&redraw);
}

/* Whether what this window drags lies in that folder already. */
static int dragged_from(const char *dir) {
    const char *slash = strrchr(drag.path, '/');
    size_t n = slash ? (size_t)(slash - drag.path) : 0;
    return slash && strlen(dir) == (n ? n : 1) && strncmp(dir, drag.path, n ? n : 1) == 0;
}

static void drop_files(const char *dest, unsigned action) {
    const char *word = action == GUI_DRAG_MOVE ? CLIPBOARD_FILES_CUT : CLIPBOARD_FILES_COPY;
    char *paths = gui_drop_files();
    size_t head = strlen(word) + 1, size = 0;
    if(!paths) {
        show_status("These are not files");
        return;
    }
    while(paths[size])
        size += strlen(paths + size) + 1;
    char *clip = malloc(head + size + 1);
    if(clip) {
        memcpy(clip, word, head);
        memcpy(clip + head, paths, size + 1);
        /* They are moved from here: nothing is left to do for the source. */
        gui_drop_finish(GUI_DRAG_COPY);
        bring_into(dest, clip, head + size, action == GUI_DRAG_MOVE ? "Move" : "Copy");
    }
    free(paths);
}

/* Whether a drop into dir makes sense, and the answer for the compositor then. */
static int take_into(const gui_event_t *ev, const char *dir) {
    if(fileop_active(&work) || strcmp(dir, drag.path) == 0 ||
       (dragged_from(dir) && (ev->code & GUI_DRAG_MOVE)))
        return 0;
    return gui_drag_take(ev, GUI_KIND_FILES, GUI_DRAG_MOVE) != 0;
}

static int drag_event(gui_list_view_t *list, const gui_event_t *ev) {
    char path[PATH_MAX_LEN];
    gui_rect_t r = gui_widget_window_bounds(&list->widget);
    int in_places = list == &places_view, row;
    switch(ev->type) {
    case GUI_DRAG_OVER:
        if(!in_places)
            drag.scroll = ev->y < r.y + DRAG_EDGE_H ? -1 : ev->y >= r.y + r.h - DRAG_EDGE_H ? 1 : 0;
        row = gui_list_view_row_at(list, ev->x, ev->y);
        if(in_places) {
            int taken = row >= 0 && take_into(ev, places[row].path);
            show_drop(taken ? DROP_PLACE : DROP_NOWHERE, row);
            return taken;
        }
        if(row >= 0 && is_directory(&entries[row]) &&
           make_entry_path(path, sizeof(path), entries[row].name) == 0 && take_into(ev, path)) {
            show_drop(DROP_ROW, row);
            return 1;
        }
        row = take_into(ev, current_path);
        show_drop(row ? DROP_FOLDER_SHOWN : DROP_NOWHERE, 0);
        return row;
    case GUI_DROP:
        if(drag.over == DROP_ROW)
            row = make_entry_path(path, sizeof(path), entries[drag.row].name);
        else
            row = snprintf(path, sizeof(path), "%s", drag.over == DROP_PLACE ? places[drag.row].path : current_path) < 0;
        if(drag.over != DROP_NOWHERE && row == 0)
            drop_files(path, ev->code);
        /* fall through */
    case GUI_DRAG_LEAVE:
        show_drop(DROP_NOWHERE, 0);
        drag.scroll = 0;
        return 1;
    case GUI_DRAG_END:
        drag.path[0] = 0;
        return 1;
    }
    return 0;
}

static int list_drag(gui_widget_t *widget, const gui_event_t *ev) {
    return drag_event((gui_list_view_t *)widget, ev);
}

/* Something is held at the edge of the list: the rest of the folder comes. A row
 * that would be the target is one again when the pointer moves. */
static void scroll_while_dragging(void) {
    if(!drag.scroll || ticks() - drag.scrolled < DRAG_SCROLL_MS)
        return;
    drag.scrolled = ticks();
    int offset = gui_list_scroll((int64_t)scroll_offset + drag.scroll, entry_count, visible_rows());
    if(offset == scroll_offset)
        return;
    if(drag.over == DROP_ROW)
        drag.row += offset - scroll_offset;
    scroll_offset = offset;
    if(drag.over == DROP_ROW && (drag.row < 0 || drag.row >= entry_count || !is_directory(&entries[drag.row])))
        drag.over = DROP_NOWHERE;
    gui_redraw_all(&redraw);
}

static void copy_path(void) {
    char path[PATH_MAX_LEN];
    if(selected_path(path, sizeof(path)) < 0)
        return;
    show_status(gui_clipboard_set(path, strlen(path)) == 0 ? "The path is in the clipboard"
                                                          : "The clipboard is unavailable");
}

static void edit_selected(void) {
    char path[PATH_MAX_LEN];
    if(selected_path(path, sizeof(path)) < 0)
        return;
    char *argv[] = {"textedit", path, NULL};
    if(spawnvp(argv[0], argv, SPAWN_BACKGROUND) < 0) {
        snprintf(status, sizeof(status), "Cannot start Text Editor: %s", strerror(errno));
        gui_redraw_all(&redraw);
    }
}

/* Properties: the size of a folder is counted while the prompt is open. */
static struct {
    int open, wanted;           /* wanted: count prompt_path once measure is free. */
    struct stat st;
} properties;

static void properties_text(char *out, size_t cap, const char *size) {
    char modified[32] = "?", folder[PATH_MAX_LEN];
    struct tm tm;
    const char *type = S_ISDIR(properties.st.st_mode) ? "Folder" : S_ISREG(properties.st.st_mode) ? "File" :
                       S_ISLNK(properties.st.st_mode) ? "Link" : "Device";
    const char *name = strrchr(prompt_path, '/') + 1;
    snprintf(folder, sizeof(folder), "%.*s", name - 1 == prompt_path ? 1 : (int)(name - 1 - prompt_path), prompt_path);
    if(properties.st.st_mtime && localtime_r(&properties.st.st_mtime, &tm))
        strftime(modified, sizeof(modified), "%Y-%m-%d %H:%M", &tm);
    snprintf(out, cap, "Name: %s\nType: %s\nFolder: %s\nSize: %s\nModified: %s",
             *name ? name : "/", type, folder, size, modified);
}

static void exact_size(uint64_t bytes, char *out, size_t cap) {
    char size[32];
    gui_files_format_size(bytes, size, sizeof(size));
    if(bytes < 1024)
        snprintf(out, cap, "%s", size);
    else
        snprintf(out, cap, "%s (%llu bytes)", size, (unsigned long long)bytes);
}

static const char *properties_closed(int button, const char *text, void *data) {
    (void)button;
    (void)text;
    (void)data;
    properties.open = properties.wanted = 0;
    fileop_cancel(&measure);
    return NULL;
}

static void show_properties(const char *path) {
    char text[1024], size[64] = "-";
    if(lstat(path, &properties.st) < 0) {
        show_status(error_text(errno, NULL));
        return;
    }
    if(path != prompt_path)
        snprintf(prompt_path, sizeof(prompt_path), "%s", path);
    int folder = S_ISDIR(properties.st.st_mode);
    if(folder)
        strcpy(size, "counting...");
    else if(S_ISREG(properties.st.st_mode))
        exact_size((uint64_t)properties.st.st_size, size, sizeof(size));
    properties_text(text, sizeof(text), size);
    ask(&(gui_prompt_t){.title = "Properties", .message = text}, properties_closed);
    properties.open = gui_prompt_is_open();
    properties.wanted = properties.open && folder;
}

static void selected_properties(void) {
    if(selected_path(prompt_path, sizeof(prompt_path)) == 0)
        show_properties(prompt_path);
}

static void check_measure(void) {
    if(fileop_end(&measure) && !measure.cancel && properties.open) {
        char total[64], size[160], text[1024];
        exact_size(measure.bytes, total, sizeof(total));
        /* The folder itself is counted too. */
        unsigned folders = measure.folders ? measure.folders - 1 : 0;
        snprintf(size, sizeof(size), "%s%s in %u file%s, %u folder%s", measure.error ? "at least " : "",
                 total, measure.files, measure.files == 1 ? "" : "s", folders, folders == 1 ? "" : "s");
        properties_text(text, sizeof(text), size);
        gui_prompt_set_message(text);
    }
    if(properties.wanted && !fileop_active(&measure)) {
        char paths[PATH_MAX_LEN + 1];
        strcpy(paths, prompt_path);
        paths[strlen(paths) + 1] = 0;
        properties.wanted = 0;
        fileop_start(&measure, FILEOP_MEASURE, paths, NULL, 0);
    }
}

/* The cut files are where they were pasted: pasting them again makes no sense. */
static void clear_pasted_clip(void) {
    char *clip;
    size_t size;
    if(clipboard_get(MX_HANDLE_INVALID, CLIPBOARD_FILES, &clip, &size) != MX_OK)
        return;
    if(size == pasting.size && memcmp(clip, pasting.clip, size) == 0)
        clipboard_set(MX_HANDLE_INVALID, CLIPBOARD_FILES, NULL, 0);
    free(clip);
}

static void check_work(void) {
    if(!fileop_active(&work))
        return;
    static const char *const doing[] = {
        "Copying", "Moving", "Deleting", "Measuring", "Compressing", "Archiving",
        "Compressing", "Compressing", "Compressing", "Compressing",
        "Compressing", "Compressing", "Compressing", "Compressing", "Compressing", "Extracting"
    };
    static const char *const did[] = {
        "Copied", "Moved", "Deleted", "Measured", "Created", "Created",
        "Created", "Created", "Created", "Created",
        "Created", "Created", "Created", "Created", "Created", "Extracted"
    };
    static const char *const failed[] = {
        "copy", "move", "delete", "measure", "compress", "archive",
        "compress", "compress", "compress", "compress",
        "compress", "compress", "compress", "compress", "compress", "extract"
    };
    int kind = work.kind;
    if(!fileop_end(&work)) {
        char size[32], text[96];
        uint64_t bytes = __atomic_load_n(&work.bytes, __ATOMIC_RELAXED);
        gui_files_format_size(bytes, size, sizeof(size));
        const char *how = close_warning ? "Close the window again to stop it." : "Esc stops it.";
        if(bytes)
            snprintf(text, sizeof(text), "%s: %s done. %s", doing[kind], size, how);
        else
            snprintf(text, sizeof(text), "%s... %s", doing[kind], how);
        if(strcmp(text, status) != 0)
            show_status(text);
        return;
    }
    close_warning = 0;
    /* Shown where the files went to, or where something went away. */
    reload(work.last[0] && strcmp(work.dest, current_path) == 0 ? work.last : NULL);
    if(!work.error)
        snprintf(status, sizeof(status), work.last[0] ? "%s %s" : "%s", did[kind], work.last);
    else if(work.error == ECANCELED)
        snprintf(status, sizeof(status), "Stopped");
    else
        snprintf(status, sizeof(status), "Cannot %s %s: %s", failed[kind], work.error_name,
                 work.detail[0] ? work.detail : work.error == EBADMSG ? "Invalid or damaged archive" :
                 (kind >= ARCHIVE_ZIP && work.error == ENOTSUP) ? "Unsupported archive entry or file type" :
                 error_text(work.error, work.error_name));
    if(kind == FILEOP_MOVE && !work.error && pasting.clip)
        clear_pasted_clip();
    if(kind == FILEOP_COPY || kind == FILEOP_MOVE)
        forget_paste();
    gui_redraw_all(&redraw);
}

/* ------------------------------------------------------------------------- */
/* Places                                                                    */
/* ------------------------------------------------------------------------- */

static void read_places(void) {
    place_count = gui_files_places(places, GUI_FILES_PLACES);
    gui_redraw_all(&redraw);
}

static void draw_place_row(gui_renderer_t *renderer, gui_rect_t row, int index, int chosen) {
    (void)chosen;
    if(drag.over == DROP_PLACE && drag.row == index)
        gui_render_outline(renderer, row, C_ACCENT);
    gui_files_paint_place(renderer, row, &places[index]);
}

static void open_place(int index) {
    last_click_row = -1;
    load_directory(places[index].path);
}

/* The place shown, or the disk the folder shown is on. */
static int current_place(void) {
    int best = -1;
    size_t longest = 0;
    for(int i = 0; i < place_count; i++) {
        size_t n = strlen(places[i].path);
        if(strcmp(places[i].path, current_path) == 0)
            return i;
        if(places[i].disk && n > longest && n > 1 && strncmp(current_path, places[i].path, n) == 0 &&
           current_path[n] == '/') {
            best = i;
            longest = n;
        }
    }
    return best;
}

/* Which news of these there is; it is forgotten then. */
static mx_signals_t take_news(mx_signals_t which) {
    mx_signals_t now = 0;
    mx_object_wait_one(news, which, 0, &now);
    if(now & which)
        mx_object_signal(news, now & which, 0);
    return now & which;
}

/* A disk came or went: the list on the left follows, and the folder shown is
 * left when its disk is gone. */
static void check_mounts(void) {
    if(!take_news(NEWS_MOUNTS))
        return;
    read_places();
    struct stat st;
    if(stat(current_path, &st) < 0) {
        const char *home = getenv("HOME");
        if(!home || !*home || load_directory(home) < 0)
            load_directory("/");
        show_status("The disk was removed");
    }
}

/* Whether the list may be read again now: not under an open menu or question about one
 * of its files or something held over it, nor while the thread that copies is at work (check_work does it then). */
static int may_reload(void) {
    return !fileop_active(&work) && drag.over == DROP_NOWHERE && !gui_menu_is_open() && !gui_prompt_is_open();
}

/* Another program made, renamed or deleted something in the folder shown. */
static void check_folder(void) {
    if(!may_reload() || ticks() - folder_time < RELOAD_PAUSE_MS || !take_news(NEWS_FOLDER))
        return;
    struct stat st;
    if(stat(current_path, &st) == 0) {
        reload(NULL);
    } else {
        go_parent();
        show_status("The folder was removed");
    }
}

static void child_ended(int sig) {
    (void)sig;
    mx_object_signal(news, 0, NEWS_CHILD);
}

/* gui_event that also returns (0) when there is news. timeout_ms < 0: no limit */
static int next_event(gui_event_t *ev, int timeout_ms) {
    if(!gui_pending()) {
        mx_wait_item_t item = {news, NEWS_MOUNTS | NEWS_CHILD, 0, 0};
        if(may_reload()) {
            unsigned long age = ticks() - folder_time;
            mx_signals_t now = 0;
            mx_object_wait_one(news, NEWS_FOLDER, 0, &now);
            if(age >= RELOAD_PAUSE_MS || !(now & NEWS_FOLDER))
                item.waitfor |= NEWS_FOLDER;
            else if(timeout_ms < 0 || timeout_ms > (int)(RELOAD_PAUSE_MS - age))
                timeout_ms = (int)(RELOAD_PAUSE_MS - age);
        }
        int gui_ready;
        if(gui_wait_sources(&item, 1, timeout_ms, &gui_ready) < 0) return -1;
        if(!gui_ready) return 0;
    }
    return gui_event(ev, 0);
}

/* ------------------------------------------------------------------------- */
/* Commands                                                                  */
/* ------------------------------------------------------------------------- */

enum {
    MENU_OPEN = 1, MENU_NEW_WINDOW, MENU_EDIT, MENU_NEW_FOLDER, MENU_NEW_FILE,
    MENU_CUT, MENU_COPY, MENU_PASTE, MENU_PASTE_INTO, MENU_COPY_PATH,
    MENU_RENAME, MENU_DELETE, MENU_PROPERTIES, MENU_FOLDER_PROPERTIES,
    MENU_UP, MENU_REFRESH, MENU_ROOT, MENU_QUIT,
    MENU_ZIP, MENU_TAR, MENU_TARGZ, MENU_TARZST, MENU_GZIP, MENU_ZSTD,
    MENU_TARXZ, MENU_TARBZ2, MENU_7Z, MENU_XZ, MENU_BZIP2, MENU_EXTRACT, MENU_EXTRACT_TO,
    MENU_COMPRESS
};

static const gui_menu_item_t file_menu[] = {
    {"New &folder...", "Ctrl+Shift+N", MENU_NEW_FOLDER, 0},
    {"&New file...", "Ctrl+N", MENU_NEW_FILE, 0},
    GUI_MENU_SEP,
    {"&Open", "Enter", MENU_OPEN, 0},
    {"Open in &text editor", NULL, MENU_EDIT, 0},
    GUI_MENU_SEP,
    {"&Rename...", "F2", MENU_RENAME, 0},
    {"&Delete...", "Del", MENU_DELETE, 0},
    GUI_MENU_SEP,
    {"&Properties", "Alt+Enter", MENU_PROPERTIES, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", MENU_QUIT, 0},
};
static const gui_menu_item_t edit_menu[] = {
    {"Cu&t", "Ctrl+X", MENU_CUT, 0},
    {"&Copy", "Ctrl+C", MENU_COPY, 0},
    {"&Paste", "Ctrl+V", MENU_PASTE, 0},
    GUI_MENU_SEP,
    {"Copy p&ath", NULL, MENU_COPY_PATH, 0},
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
    GUI_MENUBAR_MENU("&Edit", edit_menu),
    GUI_MENUBAR_MENU("&Go", go_menu),
    GUI_MENUBAR_MENU("&View", view_menu),
};

static gui_menu_item_t commands[sizeof(file_menu)/sizeof(file_menu[0])+
    sizeof(edit_menu)/sizeof(edit_menu[0])+sizeof(go_menu)/sizeof(go_menu[0])+
    sizeof(view_menu)/sizeof(view_menu[0])];
static const gui_command_item_t toolbar_items[]={
    {.id=MENU_UP,.label="Up",.icon_name="arrow-up"},
    {.id=MENU_REFRESH,.label="Refresh",.icon_name="refresh"},
    {.id=MENU_NEW_FOLDER,.label="New folder",.icon_name="folder"},
    {.id=MENU_NEW_FILE,.label="New file",.icon_name="file"}
};

/* Closing while files are copied stops that: it takes a second try. */
static void close_window(void) {
    if(fileop_active(&work) && !close_warning)
        close_warning = 1;
    else
        done = 1;
}

static int archive_menu_x, archive_menu_y;
static void open_compression_menu(void);

static void menu_activate(int id, void *data) {
    (void)data;
    char path[PATH_MAX_LEN];
    switch(id) {
    case MENU_OPEN: activate_selected(); break;
    case MENU_NEW_WINDOW:
        if(selected_path(path, sizeof(path)) == 0 && open_with_appd(path) != MX_OK)
            show_status("Application service is unavailable");
        break;
    case MENU_EDIT: edit_selected(); break;
    case MENU_NEW_FOLDER: new_entry(1); break;
    case MENU_NEW_FILE: new_entry(0); break;
    case MENU_CUT: clip_selected(1); break;
    case MENU_COPY: clip_selected(0); break;
    case MENU_PASTE: paste_into(current_path); break;
    case MENU_PASTE_INTO:
        if(selected_path(path, sizeof(path)) == 0)
            paste_into(path);
        break;
    case MENU_COPY_PATH: copy_path(); break;
    case MENU_RENAME: rename_selected(); break;
    case MENU_DELETE: delete_selected(); break;
    case MENU_COMPRESS: open_compression_menu(); break;
    case MENU_ZIP: archive_selected(ARCHIVE_ZIP); break;
    case MENU_TAR: archive_selected(ARCHIVE_TAR); break;
    case MENU_TARGZ: archive_selected(ARCHIVE_TARGZ); break;
    case MENU_TARZST: archive_selected(ARCHIVE_TARZST); break;
    case MENU_GZIP: archive_selected(ARCHIVE_GZIP); break;
    case MENU_ZSTD: archive_selected(ARCHIVE_ZSTD); break;
    case MENU_TARXZ: archive_selected(ARCHIVE_TARXZ); break;
    case MENU_TARBZ2: archive_selected(ARCHIVE_TARBZ2); break;
    case MENU_7Z: archive_selected(ARCHIVE_7Z); break;
    case MENU_XZ: archive_selected(ARCHIVE_XZ); break;
    case MENU_BZIP2: archive_selected(ARCHIVE_BZIP2); break;
    case MENU_EXTRACT: archive_selected(ARCHIVE_EXTRACT); break;
    case MENU_EXTRACT_TO: extract_to(); break;
    case MENU_PROPERTIES: selected_properties(); break;
    case MENU_FOLDER_PROPERTIES: show_properties(current_path); break;
    case MENU_UP: go_parent(); break;
    case MENU_ROOT: set_path("/"); break;
    case MENU_REFRESH: reload(NULL); break;
    case MENU_QUIT: close_window(); break;
    }
}

static unsigned menu_state(int id, void *data) {
    (void)data;
    int enabled = 1;
    switch(id) {
    case MENU_CUT:
    case MENU_COPY:
    case MENU_DELETE: enabled=mark_count>0; break;
    case MENU_OPEN:
    case MENU_COPY_PATH:
    case MENU_RENAME:
    case MENU_PROPERTIES: enabled=mark_count==1; break;
    case MENU_COMPRESS:
    case MENU_ZIP:
    case MENU_TAR:
    case MENU_TARGZ:
    case MENU_TARZST:
    case MENU_TARXZ:
    case MENU_TARBZ2:
    case MENU_7Z:
        enabled = !fileop_active(&work) && mark_count==1 &&
                  (entries[selected].type == DT_REG || is_directory(&entries[selected])); break;
    case MENU_GZIP:
    case MENU_ZSTD:
    case MENU_XZ:
    case MENU_BZIP2:
        enabled = !fileop_active(&work) && mark_count==1 && entries[selected].type == DT_REG; break;
    case MENU_EXTRACT:
    case MENU_EXTRACT_TO:
        enabled = !fileop_active(&work) && mark_count==1 && entries[selected].type == DT_REG &&
                  archives_match(entries[selected].name); break;
    case MENU_EDIT: enabled = mark_count==1 && entries[selected].type == DT_REG; break;
    case MENU_PASTE:
    case MENU_PASTE_INTO: enabled = can_paste(); break;
    case MENU_UP:
    case MENU_ROOT: enabled = strcmp(current_path, "/") != 0; break;
    }
    return enabled ? 0 : GUI_MENU_DISABLED;
}

/* A second popup is intentional: the compact context menu stays usable on
 * small framebuffers, while all supported compression formats remain visible. */
static void open_compression_menu(void) {
    if(menu_state(MENU_COMPRESS, NULL)) return;
    static const gui_menu_item_t formats[] = {
        {"ZIP (.zip)", NULL, MENU_ZIP, 0},
        {"7z (.7z)", NULL, MENU_7Z, 0},
        {"TAR (.tar)", NULL, MENU_TAR, 0},
        {"TAR + gzip (.tar.gz)", NULL, MENU_TARGZ, 0},
        {"TAR + Zstandard (.tar.zst)", NULL, MENU_TARZST, 0},
        {"TAR + XZ (.tar.xz)", NULL, MENU_TARXZ, 0},
        {"TAR + bzip2 (.tar.bz2)", NULL, MENU_TARBZ2, 0},
        GUI_MENU_SEP,
        {"gzip (.gz)", NULL, MENU_GZIP, 0},
        {"Zstandard (.zst)", NULL, MENU_ZSTD, 0},
        {"XZ (.xz)", NULL, MENU_XZ, 0},
        {"bzip2 (.bz2)", NULL, MENU_BZIP2, 0},
    };
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    int n = 0;
    for(unsigned i = 0; i < sizeof(formats)/sizeof(formats[0]); i++) {
        if(is_directory(&entries[selected]) && i >= 7) break;
        items[n] = formats[i];
        if(!(items[n].flags & GUI_MENU_SEPARATOR))
            items[n].flags |= menu_state(items[n].id, NULL);
        n++;
    }
    if(gui_menu_open(win, archive_menu_x, archive_menu_y, items, n, menu_activate, NULL) < 0)
        show_status("Cannot open archive format menu");
}

static int open_menu(int x, int y, int on_entry) {
    archive_menu_x = x;
    archive_menu_y = y;
    static const gui_menu_item_t folder_items[] = {
        {"&Open", "Enter", MENU_OPEN, 0},
        {"Open in new &window", NULL, MENU_NEW_WINDOW, 0},
        GUI_MENU_SEP,
        {"Compress...", NULL, MENU_COMPRESS, 0},
        GUI_MENU_SEP,
        {"Cu&t", "Ctrl+X", MENU_CUT, 0},
        {"&Copy", "Ctrl+C", MENU_COPY, 0},
        {"&Paste into folder", NULL, MENU_PASTE_INTO, 0},
        {"Copy p&ath", NULL, MENU_COPY_PATH, 0},
        GUI_MENU_SEP,
        {"&Rename...", "F2", MENU_RENAME, 0},
        {"&Delete...", "Del", MENU_DELETE, 0},
        GUI_MENU_SEP,
        {"Propert&ies", "Alt+Enter", MENU_PROPERTIES, 0},
    };
    static const gui_menu_item_t file_items[] = {
        {"&Open", "Enter", MENU_OPEN, 0},
        {"Open in text &editor", NULL, MENU_EDIT, 0},
        GUI_MENU_SEP,
        {"E&xtract here", NULL, MENU_EXTRACT, 0},
        {"Extract to...", NULL, MENU_EXTRACT_TO, 0},
        {"Compress...", NULL, MENU_COMPRESS, 0},
        GUI_MENU_SEP,
        {"Cu&t", "Ctrl+X", MENU_CUT, 0},
        {"&Copy", "Ctrl+C", MENU_COPY, 0},
        {"Copy p&ath", NULL, MENU_COPY_PATH, 0},
        GUI_MENU_SEP,
        {"&Rename...", "F2", MENU_RENAME, 0},
        {"&Delete...", "Del", MENU_DELETE, 0},
        GUI_MENU_SEP,
        {"Propert&ies", "Alt+Enter", MENU_PROPERTIES, 0},
    };
    static const gui_menu_item_t empty_items[] = {
        {"New &folder...", "Ctrl+Shift+N", MENU_NEW_FOLDER, 0},
        {"&New file...", "Ctrl+N", MENU_NEW_FILE, 0},
        GUI_MENU_SEP,
        {"&Paste", "Ctrl+V", MENU_PASTE, 0},
        GUI_MENU_SEP,
        {"&Up", "Backspace", MENU_UP, 0},
        {"&Refresh", "F5", MENU_REFRESH, 0},
        GUI_MENU_SEP,
        {"Propert&ies", NULL, MENU_FOLDER_PROPERTIES, 0},
    };
    const gui_menu_item_t *from = empty_items;
    int n = sizeof(empty_items) / sizeof(empty_items[0]);
    if(on_entry && is_directory(&entries[selected])) {
        from = folder_items;
        n = sizeof(folder_items) / sizeof(folder_items[0]);
    } else if(on_entry) {
        from = file_items;
        n = sizeof(file_items) / sizeof(file_items[0]);
    }
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    int count = 0;
    for(int i = 0; i < n; i++) {
        if(from[i].id == MENU_EXTRACT && (!has_selection() ||
           !archives_match(entries[selected].name))) continue;
        items[count] = from[i];
        if(!(items[count].flags & GUI_MENU_SEPARATOR))
            items[count].flags |= menu_state(items[count].id, NULL);
        count++;
    }
    return gui_menu_open(win, x, y, items, count, menu_activate, NULL) == 0;
}

/* A right click on an entry selects it first. */
static int files_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    int index = gui_list_view_row_at(&file_view.list, x, y);
    if(index>=0 && !marked[index]) { mark_one(index); last_click_row=-1; selection_status(); }
    return open_menu(x, y, index >= 0);
}

static int window_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    return open_menu(x, y, 0);
}

/* Menu key or Shift+F10: the menu of the selected entry, below it. */
static int menu_key(const gui_event_t *ev) {
    if(ev->type != GUI_KEY || ev->value != 1 || !has_selection() || widgets.focus ||
       (ev->code != KC_COMPOSE && !(ev->code == KC_F10 && (ev->mods & INPUT_MOD_SHIFT))))
        return 0;
    keep_selection_visible();
    gui_rect_t r = gui_widget_window_bounds(&file_view.list.widget);
    return open_menu(r.x + 42, r.y + (selected - scroll_offset + 1) * ROW_H, 1);
}

/* Toolbar actions retain the file list keyboard behavior. */
static void toolbar_action(int id, void *data) {
    gui_widget_focus(&widgets, NULL);
    menu_activate(id, data);
}

static void key_event(gui_event_t *ev) {
    if(ev->value == 0)
        return;
    if(gui_edit_key(ev)==GUI_EDIT_SELECT_ALL) {
        memset(marked,1,(size_t)entry_count); mark_count=entry_count;
        selected=entry_count?entry_count-1:-1; mark_anchor=entry_count?0:-1;
        last_click_row=-1; selection_status(); return;
    }
    if(ev->code == KC_DELETE) {
        delete_selected();
        return;
    }
    switch(gui_edit_key(ev)) {      /* Ctrl+Insert, Shift+Insert; Ctrl+C is the menu bar's. */
        case GUI_EDIT_COPY: clip_selected(0); return;
        case GUI_EDIT_PASTE: paste_into(current_path); return;
    }
    if(ev->ch == 27) {
        if(fileop_active(&work))
            fileop_cancel(&work);
        return;
    }
    int rows = visible_rows();
    int old = selected, old_scroll = scroll_offset;
    if(ev->code==KC_HOME || ev->code==KC_END) {
        choose_modified(NULL,ev->code==KC_HOME?0:entry_count-1,ev->mods&INPUT_MOD_SHIFT); return;
    }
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
        reload(NULL);
    }
    if(selected!=old) {
        int next=selected; selected=old;
        if(ev->mods&INPUT_MOD_SHIFT) choose_modified(NULL,next,INPUT_MOD_SHIFT);
        else { mark_one(next); selection_status(); }
    }
    keep_selection_visible();
    selection_damage(old, old_scroll);
}

int main(int argc, char **argv) {
    /* libarchive converts the names in archives to the encoding of the locale. */
    setlocale(LC_CTYPE, "C.UTF-8");
    mx_event_create(0, &news);
    struct sigaction ended = {.sa_handler = child_ended, .sa_flags = SA_RESTART};
    sigaction(SIGCHLD, &ended, NULL);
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
    gui_panel_init(&top_panel,C_PANEL,C_LINE,GUI_PANEL_BOTTOM);
    gui_panel_init(&tools_panel,C_BG,C_LINE,GUI_PANEL_BOTTOM);
    gui_panel_init(&sidebar_panel,C_BG,C_LINE,GUI_PANEL_RIGHT);
    gui_status_bar_init(&status_bar,(gui_rect_t){0},status,NULL,0);
    gui_widget_attach(&widgets.root,&top_panel.widget);
    gui_widget_attach(&widgets.root,&tools_panel.widget);
    gui_widget_attach(&widgets.root,&sidebar_panel.widget);
    gui_widget_attach(&widgets.root,&status_bar.widget);
    if(gui_actions_from_menus(&actions,commands,sizeof(commands)/sizeof(commands[0]),
        menus,sizeof(menus)/sizeof(menus[0]),toolbar_action,menu_state,NULL)<0) {
        gui_destroy(win); gui_disconnect(); return 1;
    }
    gui_toolbar_init(&toolbar,(gui_rect_t){0},&actions,toolbar_items,
        sizeof(toolbar_items)/sizeof(toolbar_items[0]),0);
    gui_widget_attach(&widgets.root,&toolbar.widget);
    gui_actions_menubar_init(&actions,&menubar,menus,sizeof(menus)/sizeof(menus[0]));
    gui_menubar_attach(&widgets, &menubar);

    gui_label_init(&path_label, (gui_rect_t){0}, current_path, C_TEXT);
    gui_file_view_init(&file_view,ROW_H,SIZE_COL_W,file_entry,select_file,NULL);
    file_view.show_directory_size=1;
    gui_widget_attach(&widgets.root,&file_view.header);
    file_view.list.inset = 6;
    file_view.list.selection = C_HOVER;
    file_view.list.stripe = C_BG;
    file_view.list.scrollbar = 1;
    file_view.list.track = C_PANEL2;
    file_view.list.thumb = C_ACCENT;
    gui_list_view_init(&places_view, ROW_H, draw_place_row, open_place);
    places_view.inset = 4;
    places_view.selection = C_HOVER;
    places_view.stripe = C_BG;
    places_view.scrollbar = 1;
    places_view.track = C_PANEL2;
    places_view.thumb = C_ACCENT;
    gui_widget_attach(&widgets.root, &places_view.widget);
    gui_files_watch_mounts(news, NEWS_MOUNTS);
    read_places();
    gui_widget_attach(&widgets.root, &path_label.widget);
    gui_widget_attach(&widgets.root, &file_view.list.widget);
    file_view.list.widget.context_menu = files_menu;
    file_view.list.drag_row = drag_file;
    file_view.list.is_selected=marked_row;
    file_view.list.select_modified=choose_modified;
    file_view.list.widget.drag = places_view.widget.drag = list_drag;
    widgets.root.context_menu = window_menu;
    place_widgets();

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    while(!done) {
        scroll_while_dragging();
        check_work();
        check_measure();
        check_mounts();
        check_folder();
        if(take_news(NEWS_CHILD))
            while(waitpid(-1, NULL, WNOHANG) > 0)
                ;   /* The text editors started here. */
        gui_file_view_update(&file_view,entry_count,scroll_offset,selected);
        gui_file_view_set_drop(&file_view,drag.over==DROP_ROW?drag.row:-1,drag.over==DROP_FOLDER_SHOWN);
        gui_list_view_update(&places_view, place_count, places_view.offset, current_place());
        gui_redraw_render(&redraw, win, &renderer, draw);
        gui_event_t ev;
        int busy = fileop_active(&work) || fileop_active(&measure);
        int r = next_event(&ev, gui_redraw_pending(&redraw) && !win->frame_pending ? 16 :
                                drag.scroll ? DRAG_SCROLL_MS :
                                busy ? WORK_POLL_MS : -1);
        if(r < 0)
            break;
        if(r == 0)
            continue;
        if(gui_prompt_event(&ev))
            continue;
        if(ev.win == win->id) {
            /* Text selected in a label is copied rather than the file. */
            if(ev.type == GUI_KEY && widgets.selection && gui_edit_key(&ev) == GUI_EDIT_COPY &&
               gui_widgets_event(&widgets, &ev))
                continue;
            if(menu_key(&ev))
                continue;
        }
        if(ev.win != win->id || gui_widgets_event(&widgets, &ev))
            continue;
        switch(ev.type) {
            case GUI_CLOSE:
                close_window();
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
                if(ev.x < PLACES_W) {
                    places_view.offset -= ev.value * 3;     /* Kept in range by the update. */
                    gui_redraw_all(&redraw);
                    break;
                }
                scroll_offset = gui_list_scroll((int64_t)scroll_offset - (int64_t)ev.value * 3,
                                                entry_count, visible_rows());
                gui_redraw_all(&redraw);
                break;
        }
    }

    /* What was half copied is removed before the end. */
    fileop_cancel(&work);
    fileop_cancel(&measure);
    while(fileop_active(&work) || fileop_active(&measure)) {
        fileop_end(&work);
        fileop_end(&measure);
        msleep(10);
    }
    forget_paste();
    gui_prompt_close();
    free(delete_paths); delete_paths=NULL;
    gui_menu_close();
    gui_widget_detach(&menubar.widget);
    gui_widget_detach(&toolbar.widget);
    gui_widget_detach(&places_view.widget);
    gui_widget_detach(&file_view.list.widget);
    gui_widget_detach(&path_label.widget);
    gui_widget_detach(&status_bar.widget);
    gui_widget_detach(&file_view.header);
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    if(app_client.channel != MX_HANDLE_INVALID)
        app_disconnect(&app_client);
    return 0;
}
