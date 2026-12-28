#include "desktop.h"
#include "wallpaper.h"
#include <app.h>
#include <dirent.h>
#include <fileops.h>
#include <gui_controls.h>
#include <gui_icons.h>
#include <gui_menu.h>
#include <gui_edit.h>
#include <gui_redraw.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <myos.h>
#include <image.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Cells of the icons, by item name: "column row name" per line. */
#define CELL_WIDTH 108
#define CELL_HEIGHT 76
#define MARGIN 8
#define STATUS_HEIGHT 24
#define SCAN_RETRY MX_SEC(1)    /* When the directory can't be read, or doesn't tell of changes. */

#define NAME_SIZE sizeof(((struct dirent *)0)->d_name)

typedef struct {
    char name[NAME_SIZE];
    char label[NAME_SIZE];  /* The name without ".desktop" for shortcuts. */
    unsigned char type;
} desktop_item_t;

typedef struct {
    char name[NAME_SIZE];
    int column, row;
} layout_entry_t;

typedef struct {
    desktop_item_t *items;
    size_t count, capacity;
} desktop_listing_t;

static image_t wallpaper;
static char directory[APP_TARGET_MAX], layout_file[APP_TARGET_MAX];
static desktop_listing_t listing;
/* The directory is read in a thread: a busy disk would stop the whole shell. scan
 * and scan_error belong to that thread, and to the shell while scan_ready is set. */
static desktop_listing_t scan;
static int scan_error, scan_ready, scan_reopen, scan_followed;
static mx_handle_t scan_event;      /* Wakes the thread. */
#define SCAN_CHANGED MX_SIGNAL_USER(0)  /* Something in the directory. */
#define SCAN_TAKEN   MX_SIGNAL_USER(1)  /* The shell is done with scan. */
static gui_redraw_t redraw = {.full = 1};
static gui_widgets_t widgets;
static gui_renderer_t renderer;
static gui_image_t background;
static gui_icon_grid_t grid;
static gui_widget_t status_bar;
static gui_icon_t *icons;           /* One per listing item. */
static layout_entry_t *layout;
static size_t layout_count, shown;
static char notice[128], status[128];
static int directory_error, need_layout, scanned;
static char context_name[NAME_SIZE];
static int work_height;
static fileop_t work;               /* Files that were dropped here. */
static int new_column = -1, new_row; /* The cell for the first of them, -1: any. */
static unsigned long work_ended;    /* The scan that shows them comes a little later. */
#define NEW_CELL_MS 2000

/*
 * The desktop belongs to the user: $HOME/Desktop and the places of its icons
 * next to it. Programs of the system (tests, "single") have HOME=/: /Desktop
 */
static void set_paths(void) {
    const char *home = getenv("HOME");
    if(!home || strcmp(home, "/") == 0 || strlen(home) >= sizeof(layout_file) - 32)
        home = "";
    snprintf(directory, sizeof(directory), "%s/Desktop", home);
    /* A directory that is gone (the /Desktop of before there were users): the user's own */
    char other[sizeof(directory)];
    if(shell_setting("desktop_dir", other, sizeof(other))) {
        if(other[0] != '/')
            fprintf(stderr, "shell: desktop_dir must be an absolute path\n");
        else if(access(other, R_OK) == 0)
            strcpy(directory, other);
    }
    snprintf(layout_file, sizeof(layout_file), home[0] ? "%s/.desktop-layout.cfg" : "/config/shell/desktop-layout.cfg", home);
}

const char *shell_desktop_directory(void) { return directory; }

static int is_shortcut(const char *name) {
    size_t len = strlen(name);
    return len > 8 && strcmp(name + len - 8, ".desktop") == 0;
}

/* ------------------------------------------------------------------------- */
/* Icon cells                                                                */
/* ------------------------------------------------------------------------- */

static void load_layout(void) {
    FILE *file = fopen(layout_file, "r");
    if(!file) {
        if(errno != ENOENT)
            fprintf(stderr, "shell: %s: %s\n", layout_file, strerror(errno));
        return;
    }
    char line[NAME_SIZE + 32];
    size_t capacity = 0;
    while(fgets(line, sizeof(line), file)) {
        char *newline = strchr(line, '\n'), *end, *name;
        if(newline)
            *newline = 0;
        long column = strtol(line, &end, 10);
        if(end == line || *end != ' ')
            continue;
        long row = strtol(end + 1, &name, 10);
        if(name == end + 1 || *name++ != ' ' || column < 0 || row < 0 ||
           column > 4096 || row > 4096 || !*name || strlen(name) >= NAME_SIZE)
            continue;
        if(layout_count == capacity) {
            size_t next = capacity ? capacity * 2 : 32;
            layout_entry_t *grown = realloc(layout, next * sizeof(*layout));
            if(!grown)
                break;
            layout = grown;
            capacity = next;
        }
        layout_entry_t *entry = &layout[layout_count++];
        strcpy(entry->name, name);
        entry->column = column;
        entry->row = row;
    }
    fclose(file);
}

/* Take the cells the grid gave the icons, so they stay put when items come
 * and go or the screen size changes. */
static void remember_layout(void) {
    if(!scanned)
        return;     /* Nothing listed yet: keep what the file said. */
    if(listing.count > layout_count) {
        layout_entry_t *grown = realloc(layout, listing.count * sizeof(*layout));
        if(!grown)
            return;
        layout = grown;
    }
    layout_count = listing.count;
    for(size_t i = 0; i < listing.count; i++) {
        strcpy(layout[i].name, listing.items[i].name);
        layout[i].column = icons[i].column;
        layout[i].row = icons[i].row;
    }
}

static void save_layout(void) {
    FILE *file = fopen(layout_file, "w");
    if(!file) {
        fprintf(stderr, "shell: %s: %s\n", layout_file, strerror(errno));
        return;
    }
    for(size_t i = 0; i < layout_count; i++)
        if(layout[i].column >= 0 && layout[i].row >= 0)
            fprintf(file, "%d %d %s\n", layout[i].column, layout[i].row, layout[i].name);
    if(fclose(file) != 0)
        fprintf(stderr, "shell: cannot write %s\n", layout_file);
}

static const layout_entry_t *find_layout(const char *name) {
    for(size_t i = 0; i < layout_count; i++)
        if(strcmp(layout[i].name, name) == 0)
            return &layout[i];
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Widgets                                                                   */
/* ------------------------------------------------------------------------- */

static void status_paint(gui_widget_t *widget, gui_renderer_t *r, gui_rect_t b, unsigned state) {
    (void)widget;
    (void)state;
    gui_render_fill(r, b, 0x1A2433);
    gui_render_text(r, b.x + 6, b.y + 6, b.w - 12, status, 0xF0F4FA, 1);
}

static void update_status(void) {
    status[0] = 0;
    if(notice[0])
        snprintf(status, sizeof(status), "%s", notice);
    else if(directory_error)
        strcpy(status, "Cannot read desktop directory");
    else if(shown < listing.count)
        snprintf(status, sizeof(status), "%lu items do not fit on the desktop",
                 (unsigned long)(listing.count - shown));
    if(!status[0]) {
        gui_widget_detach(&status_bar);
        return;
    }
    if(!status_bar.tree)
        gui_widget_attach(&widgets.root, &status_bar);
    gui_widget_invalidate(&status_bar);
}

static void layout_desktop(gui_window_t *desktop) {
    int width = desktop->canvas.width;
    int grid_height = work_height - STATUS_HEIGHT;
    gui_widget_set_bounds(&background.widget,
                          (gui_rect_t){0, 0, width, desktop->canvas.height});
    gui_widget_set_bounds(&grid.widget,
                          (gui_rect_t){0, 0, width, grid_height > 0 ? grid_height : 0});
    gui_widget_set_bounds(&status_bar, (gui_rect_t){MARGIN, work_height - STATUS_HEIGHT,
                                                    width - 2 * MARGIN, STATUS_HEIGHT});
    shown = gui_icon_grid_set(&grid, icons, listing.count);
    remember_layout();
    update_status();
    need_layout = 0;
}

static int append_item(desktop_listing_t *list, DIR *dir, const struct dirent *entry) {
    if(list->count == list->capacity) {
        if(list->capacity > SIZE_MAX / sizeof(*list->items) / 2)
            return -1;
        size_t capacity = list->capacity ? list->capacity * 2 : 32;
        desktop_item_t *items = realloc(list->items, capacity * sizeof(*items));
        if(!items)
            return -1;
        list->items = items;
        list->capacity = capacity;
    }
    desktop_item_t *item = &list->items[list->count++];
    memset(item, 0, sizeof(*item));
    strcpy(item->name, entry->d_name);
    strcpy(item->label, entry->d_name);
    item->type = entry->d_type;
    struct stat st;
    if(item->type == DT_LNK && fstatat(dirfd(dir), entry->d_name, &st, 0) == 0 && S_ISDIR(st.st_mode))
        item->type = DT_DIR;    /* A link counts as what it leads to. */
    if(item->type != DT_DIR && is_shortcut(item->name))
        item->label[strlen(item->label) - 8] = 0;
    return 0;
}

/* New icons for the scanned items, in the cells remembered for their names. */
static void show_scan(gui_window_t *desktop) {
    gui_icon_t *fresh = NULL;
    if(scan.count && !(fresh = calloc(scan.count, sizeof(*fresh))))
        return;     /* Keep the old icons until something changes. */
    desktop_listing_t old = listing;
    listing = scan;
    scan = old;
    int put = 0;
    for(size_t i = 0; i < listing.count; i++) {
        const desktop_item_t *item = &listing.items[i];
        int kind = item->type == DT_DIR ? GUI_ICON_FOLDER :
                   is_shortcut(item->name) ? GUI_ICON_SHORTCUT : GUI_ICON_FILE;
        gui_icon_init(&fresh[i], item->label, kind, (void *)(uintptr_t)i);
        const layout_entry_t *entry = find_layout(item->name);
        if(entry) {
            fresh[i].column = entry->column;
            fresh[i].row = entry->row;
        } else if(new_column >= 0 && (fileop_active(&work) || ticks() - work_ended < NEW_CELL_MS)) {
            fresh[i].column = new_column;
            fresh[i].row = new_row;
            new_column = -1;
            put = 1;
        }
    }
    gui_icon_t *previous = icons;
    icons = fresh;
    notice[0] = 0;
    layout_desktop(desktop);    /* Detaches the previous icons. */
    if(put)
        save_layout();
    free(previous);
}

/* The directory stays open: scan_event is subscribed to its changes. Opened again when
 * its path leads to another one. */
static DIR *open_directory(void) {
    static DIR *dir;
    static mx_handle_t watched;
    struct stat now, ours;
    if(dir && !scan_reopen && stat(directory, &now) == 0 && fstat(dirfd(dir), &ours) == 0 &&
       now.st_dev == ours.st_dev && now.st_ino == ours.st_ino) {
        rewinddir(dir);
        return dir;
    }
    if(dir)
        closedir(dir);
    mx_handle_close(watched);
    watched = MX_HANDLE_INVALID;
    scan_reopen = 0;
    dir = opendir(directory);
    if(dir && mx_handle_from_fd(dirfd(dir), MX_RIGHT_SAME_RIGHTS, &watched) == MX_OK)
        scan_followed = mx_event_subscribe(scan_event, watched, MX_SIGNAL_CHANGED, SCAN_CHANGED) == MX_OK;
    return dir;
}

static void read_directory(void) {
    mx_object_signal(scan_event, SCAN_CHANGED, 0);  /* What changes from now on is for the next time. */
    DIR *dir = open_directory();
    scan.count = 0;
    int error = !dir;
    if(dir) {
        struct dirent *entry;
        int exists = 0;
        errno = 0;
        while((entry = readdir(dir))) {
            if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
                exists = 1;
                continue;
            }
            if(append_item(&scan, dir, entry) < 0) {
                errno = ENOMEM;
                break;
            }
            errno = 0;      /* A link that leads nowhere is an item too. */
        }
        /* A deleted directory has no "." either; a new one can have its inode number. */
        error = scan_reopen = errno != 0 || !exists;
    }
    scan_error = error;
    __atomic_store_n(&scan_ready, 1, __ATOMIC_RELEASE);
}

static void *scan_thread(void *arg) {
    (void)arg;
    for(;;) {
        mx_object_wait_one(scan_event, SCAN_CHANGED,
                           scan_error || !scan_followed ? SCAN_RETRY : MX_TIME_INFINITE, NULL);
        read_directory();
        while(__atomic_load_n(&scan_ready, __ATOMIC_ACQUIRE)) {
            mx_object_wait_one(scan_event, SCAN_TAKEN, MX_TIME_INFINITE, NULL);
            mx_object_signal(scan_event, SCAN_TAKEN, 0);
        }
    }
    return NULL;
}

static void start_scan_thread(void) {
    pthread_t thread;
    int error = pthread_create(&thread, NULL, scan_thread, NULL);
    if(error)
        fprintf(stderr, "shell: the desktop is not updated: %s\n", strerror(error));
    else
        pthread_detach(thread);
}

static void take_scan(gui_window_t *desktop) {
    int error = scan_error;
    if(error != directory_error) {
        directory_error = error;
        update_status();
    }
    if(!error)
        scanned = 1;
    if(error || (scan.count == listing.count &&
       (!scan.count || memcmp(scan.items, listing.items, scan.count * sizeof(*scan.items)) == 0)))
        return;
    show_scan(desktop);
}

/* -1 and a notice when it is too long. */
static int item_path(size_t index, char *path, size_t size) {
    if(index < listing.count && fileop_join(directory, listing.items[index].name, path, size) == 0)
        return 0;
    strcpy(notice, "Path is too long");
    return -1;
}

static void open_item(size_t index, mx_status_t (*open_path)(const char *)) {
    char path[APP_TARGET_MAX];
    if(item_path(index, path, sizeof(path)) < 0)
        return;
    struct stat st;
    if(stat(path, &st) < 0) {
        strcpy(notice, "Item is no longer available");
        return;
    }
    /* Folders, shortcuts and files alike: appd decides what opens them. */
    mx_status_t status = open_path(path);
    if(status == MX_ERR_NOT_FOUND)
        strcpy(notice, "No application found for this item");
    else if(status != MX_OK)
        snprintf(notice, sizeof(notice), "Cannot open item: %s", strerror(-status));
}

static void icon_selected(gui_icon_t *icon, void *data) {
    (void)icon;
    (void)data;
    if(notice[0]) {
        notice[0] = 0;
        update_status();
    }
}

static void icon_activated(gui_icon_t *icon, void *open_path) {
    open_item((uintptr_t)icon->data, (mx_status_t (*)(const char *))open_path);
    if(notice[0])
        update_status();
}

static void icon_moved(gui_icon_t *icon, void *data) {
    (void)icon;
    (void)data;
    remember_layout();
    save_layout();
}

/* ------------------------------------------------------------------------- */
/* Drag and drop: icons out, files in                                        */
/* ------------------------------------------------------------------------- */

static int drag_out(gui_icon_t *icon, gui_buffer_t *picture, int x, int y, void *data) {
    char path[APP_TARGET_MAX];
    (void)data;
    if(item_path((uintptr_t)icon->data, path, sizeof(path)) < 0) {
        update_status();
        return -1;
    }
    return gui_widget_drag_files(&grid.widget, path, strlen(path) + 1, picture, x, y);
}

static unsigned drag_over(gui_icon_t *icon, const gui_event_t *event, void *data) {
    (void)data;
    if(fileop_active(&work) || (icon && listing.items[(uintptr_t)icon->data].type != DT_DIR))
        return 0;
    return gui_drag_take(event, GUI_KIND_FILES, GUI_DRAG_MOVE);
}

static void show_error(const char *name, int error) {
    snprintf(notice, sizeof(notice), "Cannot %s %.60s: %s", work.kind == FILEOP_MOVE ? "move" : "copy", name,
             error == ELOOP ? "a folder cannot go into itself" : strerror(error));
    update_status();
}

/* Names that are taken: both stay, there is nobody to ask. */
static void dropped(gui_icon_t *icon, int column, int row, const gui_event_t *event, void *data) {
    char folder[APP_TARGET_MAX];
    (void)data;
    char *paths = gui_drop_files();
    if(icon)
        fileop_join(directory, listing.items[(uintptr_t)icon->data].name, folder, sizeof(folder));
    else
        strcpy(folder, directory);
    if(paths && fileop_start(&work, event->code == GUI_DRAG_MOVE ? FILEOP_MOVE : FILEOP_COPY, paths, folder, 0) == 0) {
        /* Moved from here: nothing is left to do for the source. */
        gui_drop_finish(GUI_DRAG_COPY);
        new_column = icon ? -1 : column;
        new_row = row;
    } else {
        show_error("these files", paths ? errno : EINVAL);
    }
    free(paths);
}

static void check_work(void) {
    static int progress;
    if(!fileop_active(&work))
        return;
    if(fileop_end(&work)) {
        progress = 0;
        work_ended = ticks();
        notice[0] = 0;
        update_status();
        if(work.error)
            show_error(work.error_name, work.error);
        return;
    }
    uint64_t bytes = __atomic_load_n(&work.bytes, __ATOMIC_RELAXED);
    if(bytes && (int)(bytes >> 20) != progress) {
        progress = (int)(bytes >> 20);
        snprintf(notice, sizeof(notice), "%s: %d MiB done", work.kind == FILEOP_MOVE ? "Moving" : "Copying", progress);
        update_status();
    }
}

/* Desktop commands use names rather than pointers into a replaceable scan. */
enum {
    DESKTOP_OPEN = 1, DESKTOP_COPY_PATH, DESKTOP_OPEN_FOLDER,
    DESKTOP_NEW_FOLDER, DESKTOP_REFRESH, DESKTOP_ARRANGE, DESKTOP_SHOW_ICONS
};

static void request_scan(void) {
    if(scan_event != MX_HANDLE_INVALID) mx_object_signal(scan_event, 0, SCAN_CHANGED);
}

static int context_index(void) {
    if(!context_name[0]) return -1;
    for(size_t i = 0; i < listing.count; i++)
        if(!strcmp(listing.items[i].name, context_name)) return (int)i;
    return -1;
}

static int compare_icons(const void *a, const void *b) {
    const gui_icon_t *x = *(gui_icon_t *const *)a, *y = *(gui_icon_t *const *)b;
    const desktop_item_t *first = &listing.items[(uintptr_t)x->data];
    const desktop_item_t *second = &listing.items[(uintptr_t)y->data];
    if((first->type == DT_DIR) != (second->type == DT_DIR))
        return first->type == DT_DIR ? -1 : 1;
    int r = strcmp(first->label, second->label);
    return r ? r : strcmp(first->name, second->name);
}

static void arrange_icons(void) {
    if(!listing.count || grid.drag || grid.press.armed) return;
    int rows = gui_icon_grid_rows(&grid), columns = gui_icon_grid_columns(&grid);
    if(rows <= 0 || columns <= 0) return;
    if(listing.count > SIZE_MAX / sizeof(gui_icon_t *)) return;
    gui_icon_t **order = malloc(listing.count * sizeof(*order));
    if(!order) { strcpy(notice, "Cannot arrange icons: out of memory"); return; }
    for(size_t i = 0; i < listing.count; i++) order[i] = &icons[i];
    qsort(order, listing.count, sizeof(*order), compare_icons);
    size_t cells = (size_t)rows * columns;
    for(size_t i = 0; i < listing.count; i++) {
        order[i]->column = i < cells ? (int)(i / (size_t)rows) : -1;
        order[i]->row = i < cells ? (int)(i % (size_t)rows) : -1;
    }
    free(order);
    layout_desktop(widgets.window);
    save_layout();
}

/* Use mkdir's atomic EEXIST check: never replace an existing item. */
static void new_folder(void) {
    char name[32], path[APP_TARGET_MAX];
    for(unsigned i = 1; i <= 999; i++) {
        if(i == 1) strcpy(name, "New folder");
        else snprintf(name, sizeof(name), "New folder %u", i);
        if(fileop_join(directory, name, path, sizeof(path)) < 0) {
            strcpy(notice, "Path is too long");
            return;
        }
        if(mkdir(path, 0755) == 0) {
            request_scan();
            return;
        }
        if(errno != EEXIST) {
            snprintf(notice, sizeof(notice), "Cannot create folder: %s", strerror(errno));
            return;
        }
    }
    strcpy(notice, "Too many folders with this name");
}

static void desktop_command(int id, void *data) {
    (void)data;
    mx_status_t (*open_path)(const char *) = (mx_status_t (*)(const char *))grid.data;
    notice[0] = 0;
    switch(id) {
    case DESKTOP_OPEN:
    case DESKTOP_COPY_PATH: {
        int index = context_index();
        if(index < 0) { strcpy(notice, "Item is no longer available"); break; }
        if(id == DESKTOP_OPEN) open_item((size_t)index, open_path);
        else {
            char path[APP_TARGET_MAX];
            if(item_path((size_t)index, path, sizeof(path)) == 0) {
                if(gui_clipboard_set(path, strlen(path)) < 0) strcpy(notice, "Cannot copy path");
                else strcpy(notice, "Path copied to clipboard");
            }
        }
        break;
    }
    case DESKTOP_OPEN_FOLDER: {
        mx_status_t st = open_path(directory);
        if(st != MX_OK) snprintf(notice, sizeof(notice), "Cannot open desktop: %s", strerror(-st));
        break;
    }
    case DESKTOP_NEW_FOLDER: new_folder(); break;
    case DESKTOP_REFRESH: request_scan(); break;
    case DESKTOP_ARRANGE: arrange_icons(); break;
    case DESKTOP_SHOW_ICONS:
        if(!grid.drag && !grid.press.armed) {
            gui_widget_set_hidden(&grid.widget, !grid.widget.hidden);
            if(grid.widget.hidden) strcpy(notice, "Desktop icons hidden; right-click to show them");
        }
        break;
    }
    update_status();
}

static int desktop_context(gui_widget_t *w, int x, int y) {
    (void)w;
    context_name[0] = 0;
    if(!grid.widget.hidden) {
        for(size_t i = 0; i < listing.count; i++) {
            if(!icons[i].widget.tree) continue;
            gui_rect_t b = gui_widget_window_bounds(&icons[i].widget);
            if(x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
                snprintf(context_name, sizeof(context_name), "%s", listing.items[i].name);
                break;
            }
        }
    }
    gui_menu_item_t items[] = {
        {"&Open", NULL, DESKTOP_OPEN, 0},
        {"Copy &path", NULL, DESKTOP_COPY_PATH, 0},
        GUI_MENU_SEP,
        {"Open desktop &folder", NULL, DESKTOP_OPEN_FOLDER, 0},
        {"&New folder", NULL, DESKTOP_NEW_FOLDER, directory_error ? GUI_MENU_DISABLED : 0},
        {"&Refresh", NULL, DESKTOP_REFRESH, 0},
        {"&Arrange by name", NULL, DESKTOP_ARRANGE, !listing.count || grid.widget.hidden ? GUI_MENU_DISABLED : 0},
        {"Show desktop &icons", NULL, DESKTOP_SHOW_ICONS, grid.widget.hidden ? 0 : GUI_MENU_CHECKED}
    };
    int first = context_name[0] ? 0 : 3;
    return gui_menu_open(widgets.window, x, y, items + first,
                         (int)(sizeof(items) / sizeof(items[0])) - first, desktop_command, NULL) == 0;
}

static void paint_desktop(gui_window_t *desktop, gui_renderer_t *r) {
    (void)desktop;
    gui_widgets_paint(&widgets, r);
}

/* ------------------------------------------------------------------------- */
/* Interface                                                                 */
/* ------------------------------------------------------------------------- */

gui_window_t *shell_desktop_create(mx_status_t (*open_path)(const char *)) {
    int width, height;
    gui_screen_size(&width, &height);
    set_paths();
    wallpaper_load(&wallpaper);
    gui_window_t *desktop = gui_create_desktop(width, height);
    if(!desktop) {
        fprintf(stderr, "shell: cannot create desktop: %s\n", strerror(errno));
        shell_desktop_close();
        return NULL;
    }
    if(mkdir(directory, 0755) < 0 && errno != EEXIST)
        fprintf(stderr, "shell: cannot create %s: %s\n", directory, strerror(errno));
    load_layout();

    gui_widgets_init(&widgets, desktop, &redraw);
    gui_renderer_init_software(&renderer, &desktop->canvas);
    gui_image_init(&background, (gui_rect_t){0}, wallpaper.rgba, wallpaper.width,
                   wallpaper.height, GUI_IMAGE_COVER, 0);
    gui_icon_grid_init(&grid, CELL_WIDTH, CELL_HEIGHT, MARGIN);
    grid.select = icon_selected;
    grid.activate = icon_activated;
    grid.moved = icon_moved;
    grid.drag_out = drag_out;
    grid.drag_over = drag_over;
    grid.dropped = dropped;
    grid.data = (void *)open_path;
    widgets.root.context_menu = desktop_context;
    static const gui_widget_ops_t status_ops = {.paint = status_paint, .ignores_state = 1};
    gui_widget_init(&status_bar, &status_ops, (gui_rect_t){0});
    gui_widget_attach(&widgets.root, &background.widget);
    gui_widget_attach(&widgets.root, &grid.widget);

    work_height = height;
    layout_desktop(desktop);
    mx_event_create(0, &scan_event);
    read_directory();
    take_scan(desktop);
    scan_ready = 0;
    start_scan_thread();
    return desktop;
}

void shell_desktop_update(gui_window_t *desktop, int panel_height) {
    if(!desktop)
        return;
    int height = desktop->canvas.height - panel_height;
    if(work_height != height || need_layout) {
        work_height = height;
        layout_desktop(desktop);
    }
    if(__atomic_load_n(&scan_ready, __ATOMIC_ACQUIRE)) {
        take_scan(desktop);
        __atomic_store_n(&scan_ready, 0, __ATOMIC_RELEASE);
        mx_object_signal(scan_event, 0, SCAN_TAKEN);
    }
    check_work();
    gui_redraw_render(&redraw, desktop, &renderer, paint_desktop);
}

void shell_desktop_event(gui_window_t *desktop, const gui_event_t *event) {
    if(event->type == GUI_RESIZE) {
        if(gui_resize(desktop, event->w, event->h) == 0) {
            need_layout = 1;
            gui_redraw_all(&redraw);
        }
        return;
    }
    gui_widgets_event(&widgets, event);
}

void shell_desktop_close(void) {
    gui_menu_cancel(desktop_command, NULL);
    while(widgets.root.children)
        gui_widget_detach(widgets.root.children);
    gui_renderer_destroy(&renderer);
    image_free(&wallpaper);
    free(icons);
    free(layout);
    free(listing.items);    /* scan may be in use by its thread until the process ends */
}
