#include "desktop.h"
#include <app.h>
#include <dirent.h>
#include <gui_redraw.h>
#include <gui_text.h>
#include <input.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <gui_draw.h>
#include <gui_pixels.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHELL_CONFIG "/config/shell.cfg"
#define DEFAULT_WALLPAPER "/assets/wallpaper.png"
#define WALLPAPER_LIMIT (32u * 1024u * 1024u)

#define DEFAULT_DIRECTORY "/Desktop"
#define CELL_WIDTH 108
#define CELL_HEIGHT 76
#define MARGIN 8
#define STATUS_HEIGHT 24
#define SCAN_INTERVAL_MS 1000
#define DOUBLE_CLICK_MS 400

typedef struct {
    char name[sizeof(((struct dirent *)0)->d_name)];
    unsigned char type;
} desktop_item_t;

typedef struct {
    desktop_item_t *items;
    size_t count, capacity;
} desktop_listing_t;

static PngImage wallpaper;
static char directory[APP_TARGET_MAX] = DEFAULT_DIRECTORY;
static desktop_listing_t listing, scan;
static gui_redraw_t redraw = {.full = 1};
static size_t page, selected = SIZE_MAX, last_clicked = SIZE_MAX;
static unsigned long last_scan, last_click;
static char notice[128];
static int directory_error;
static int work_height;

static char *trim(char *value) {
    while(*value && strchr(" \t\r\n", *value))
        value++;
    char *end = value + strlen(value);
    while(end > value && strchr(" \t\r\n", end[-1]))
        *--end = 0;
    return value;
}

static void load_settings(char *path, size_t capacity) {
    strcpy(path, DEFAULT_WALLPAPER);
    FILE *file = fopen(SHELL_CONFIG, "r");
    if(!file) {
        if(errno != ENOENT)
            fprintf(stderr, "shell: %s: %s\n", SHELL_CONFIG, strerror(errno));
        return;
    }

    char line[512];
    while(fgets(line, sizeof(line), file)) {
        if(!strchr(line, '\n') && strlen(line) == sizeof(line) - 1) {
            int ch;
            while((ch = fgetc(file)) != '\n' && ch != EOF)
                ;
            continue;
        }
        char *key = trim(line);
        if(!*key || *key == '#')
            continue;
        char *value = strchr(key, '=');
        if(!value)
            continue;
        *value++ = 0;
        key = trim(key);
        value = trim(value);
        if(strcmp(key, "wallpaper") == 0) {
            if((value[0] == '/' || strcmp(value, "none") == 0) && strlen(value) < capacity)
                strcpy(path, value);
            else
                fprintf(stderr, "shell: %s: wallpaper must be an absolute path or none\n", SHELL_CONFIG);
        } else if(strcmp(key, "desktop_dir") == 0) {
            if(value[0] == '/' && strlen(value) < sizeof(directory))
                strcpy(directory, value);
            else
                fprintf(stderr, "shell: %s: desktop_dir must be an absolute path\n", SHELL_CONFIG);
        }
    }
    if(ferror(file))
        fprintf(stderr, "shell: cannot read %s\n", SHELL_CONFIG);
    fclose(file);
}

static void load_wallpaper(void) {
    char path[512];
    load_settings(path, sizeof(path));
    if(strcmp(path, "none") == 0)
        return;

    FILE *file = fopen(path, "rb");
    if(!file) {
        fprintf(stderr, "shell: %s: %s\n", path, strerror(errno));
        return;
    }
    long size = fsize(file);
    if(size <= 0 || size > WALLPAPER_LIMIT) {
        fprintf(stderr, "shell: %s: invalid wallpaper file size\n", path);
        fclose(file);
        return;
    }
    uint8_t *data = malloc((size_t)size);
    if(!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
        fprintf(stderr, "shell: cannot load wallpaper %s\n", path);
    } else {
        int result = png_decode(data, (size_t)size, &wallpaper);
        if(result != PNG_OK) {
            fprintf(stderr, "shell: %s: %s\n", path, png_strerror(result));
            png_free(&wallpaper);
        }
    }
    free(data);
    fclose(file);
}

static void paint_wallpaper(gui_window_t *desktop) {
    gui_canvas_t *canvas = &desktop->canvas;
    int width = canvas->width, height = canvas->height;
    gui_canvas_fill(canvas, 0, 0, width, height, 0);
    if(wallpaper.rgba) {
        uint64_t src_width = wallpaper.width, src_height = wallpaper.height;
        gui_rect_t crop = {0, 0, src_width, src_height};
        if(src_width * height > src_height * width) {
            crop.w = src_height * width / height;
            if(crop.w < 1) crop.w = 1;
            crop.x = (src_width - crop.w) / 2;
        } else {
            crop.h = src_width * height / width;
            if(crop.h < 1) crop.h = 1;
            crop.y = (src_height - crop.h) / 2;
        }
        gui_rgba_scale(canvas, NULL, NULL, (gui_rect_t){0, 0, width, height},
                       wallpaper.rgba, wallpaper.width, crop);
    }
}

static int columns(const gui_window_t *desktop) {
    int count = (desktop->canvas.width - 2 * MARGIN) / CELL_WIDTH;
    return count > 0 ? count : 1;
}

static int rows(void) {
    int count = (work_height - 2 * MARGIN - STATUS_HEIGHT) / CELL_HEIGHT;
    return count > 0 ? count : 1;
}

static size_t page_size(const gui_window_t *desktop) {
    return (size_t)columns(desktop) * rows();
}

static int is_shortcut(const char *name) {
    size_t len = strlen(name);
    return len > 8 && strcmp(name + len - 8, ".desktop") == 0;
}

static gui_rect_t item_rect(size_t slot) {
    return (gui_rect_t){MARGIN + (int)(slot / rows()) * CELL_WIDTH,
                        MARGIN + (int)(slot % rows()) * CELL_HEIGHT,
                        CELL_WIDTH, CELL_HEIGHT};
}

static void paint_item(gui_canvas_t *canvas, const desktop_item_t *item,
                       gui_rect_t cell, int active) {
    int x = cell.x + (CELL_WIDTH - 32) / 2, y = cell.y + 9;
    int folder = item->type == DT_DIR;
    int shortcut = !folder && is_shortcut(item->name);
    if(active)
        gui_canvas_fill(canvas, cell.x, cell.y, cell.w - 4, cell.h - 4, 0x315788);
    if(folder) {
        gui_canvas_fill(canvas, x, y, 14, 9, 0xEAC275);
        gui_canvas_fill(canvas, x, y + 6, 32, 24, 0xDFA94F);
    } else {
        gui_canvas_fill(canvas, x + 4, y, 24, 32, shortcut ? 0x73A9F4 : 0xD4DFEF);
        if(shortcut) {
            gui_canvas_fill(canvas, x, y + 20, 14, 12, 0x20395C);
            gui_canvas_text(canvas, x + 2, y + 20, ">", 0xFFFFFF, 1);
        } else {
            gui_canvas_fill(canvas, x + 9, y + 10, 14, 2, 0x7086A7);
            gui_canvas_fill(canvas, x + 9, y + 16, 14, 2, 0x7086A7);
        }
    }
    char label[sizeof(item->name)];
    strcpy(label, item->name);
    if(shortcut)
        label[strlen(label) - 8] = 0;
    gui_canvas_fill(canvas, cell.x + 2, cell.y + 47, cell.w - 8, 17,
                    active ? 0x26466F : 0x1A2433);
    gui_canvas_text_ellipsized(canvas, cell.x + 6, cell.y + 49, cell.w - 16,
                               label, 0xF0F4FA, 1);
}

static void paint_desktop(gui_window_t *desktop) {
    paint_wallpaper(desktop);
    gui_canvas_t *canvas = &desktop->canvas;
    size_t visible = page_size(desktop);
    size_t first = page * visible;
    gui_rect_t clip = canvas->clip_stack[canvas->clip_depth - 1];
    for(size_t slot = 0; slot < visible && first + slot < listing.count; slot++) {
        gui_rect_t cell = item_rect(slot);
        if(gui_render_intersect(cell, clip).w > 0)
            paint_item(canvas, &listing.items[first + slot], cell, first + slot == selected);
    }

    if(notice[0] || directory_error || listing.count > visible) {
        char counter[64];
        const char *text = notice;
        if(!*text && directory_error)
            text = "Cannot read desktop directory";
        if(!*text) {
            snprintf(counter, sizeof(counter), "Page %lu / %lu",
                     (unsigned long)(page + 1), (unsigned long)((listing.count - 1) / visible + 1));
            text = counter;
        }
        int y = work_height - STATUS_HEIGHT;
        gui_canvas_fill(canvas, MARGIN, y, canvas->width - 2 * MARGIN, STATUS_HEIGHT, 0x1A2433);
        gui_canvas_text_ellipsized(canvas, MARGIN + 6, y + 6,
                                   canvas->width - 2 * MARGIN - 12, text, 0xF0F4FA, 1);
    }
}

static int append_item(desktop_listing_t *list, const struct dirent *entry) {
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
    item->type = entry->d_type;
    return 0;
}

static void clamp_page(const gui_window_t *desktop) {
    size_t last = listing.count ? (listing.count - 1) / page_size(desktop) : 0;
    if(page > last)
        page = last;
}

static void scan_directory(gui_window_t *desktop) {
    DIR *dir = opendir(directory);
    scan.count = 0;
    int error = !dir;
    if(dir) {
        struct dirent *entry;
        errno = 0;
        while((entry = readdir(dir))) {
            if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                continue;
            if(append_item(&scan, entry) < 0) {
                errno = ENOMEM;
                break;
            }
        }
        error = errno != 0;
        closedir(dir);
    }
    if(error != directory_error) {
        directory_error = error;
        gui_redraw_all(&redraw);
    }
    if(error || (scan.count == listing.count &&
       (!scan.count || memcmp(scan.items, listing.items, scan.count * sizeof(*scan.items)) == 0)))
        return;
    desktop_listing_t old = listing;
    listing = scan;
    scan = old;
    selected = last_clicked = SIZE_MAX;
    notice[0] = 0;
    clamp_page(desktop);
    gui_redraw_all(&redraw);
}

gui_window_t *shell_desktop_create(void) {
    int width, height;
    gui_screen_size(&width, &height);
    load_wallpaper();
    gui_window_t *desktop = gui_create_desktop(width, height);
    if(!desktop) {
        fprintf(stderr, "shell: cannot create desktop: %s\n", strerror(errno));
        shell_desktop_close();
        return NULL;
    }
    if(mkdir(directory, 0755) < 0 && errno != EEXIST)
        fprintf(stderr, "shell: cannot create %s: %s\n", directory, strerror(errno));
    work_height = height;
    scan_directory(desktop);
    last_scan = ticks();
    return desktop;
}

void shell_desktop_update(gui_window_t *desktop, int panel_height) {
    if(!desktop)
        return;
    int height = desktop->canvas.height - panel_height;
    if(work_height != height) {
        work_height = height;
        clamp_page(desktop);
        gui_redraw_all(&redraw);
    }
    unsigned long now = ticks();
    if(now - last_scan >= SCAN_INTERVAL_MS) {
        last_scan = now;
        scan_directory(desktop);
    }
    gui_redraw_run(&redraw, desktop, paint_desktop);
}

static void open_item(size_t index, mx_status_t (*open_path)(const char *)) {
    const desktop_item_t *item = &listing.items[index];
    char path[APP_TARGET_MAX];
    size_t length = strlen(directory);
    int result = snprintf(path, sizeof(path), "%s%s%s", directory,
                          directory[length - 1] == '/' ? "" : "/", item->name);
    if(result < 0 || (size_t)result >= sizeof(path)) {
        strcpy(notice, "Path is too long");
        return;
    }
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

static void damage_notice(gui_window_t *desktop) {
    gui_redraw_add(&redraw, desktop,
                   (gui_rect_t){0, work_height - STATUS_HEIGHT, desktop->canvas.width, STATUS_HEIGHT});
}

static void damage_item(gui_window_t *desktop, size_t index) {
    size_t visible = page_size(desktop), first = page * visible;
    if(index >= first && index - first < visible)
        gui_redraw_add(&redraw, desktop, item_rect(index - first));
}

void shell_desktop_event(gui_window_t *desktop, const gui_event_t *event,
                         int panel_height, mx_status_t (*open_path)(const char *)) {
    if(event->type == GUI_RESIZE) {
        if(gui_resize(desktop, event->w, event->h) == 0)
            gui_redraw_all(&redraw);
        return;
    }
    if(event->type == GUI_WHEEL && event->value) {
        size_t old_page = page;
        if(event->value > 0) {
            if(page) page--;
        } else {
            page++;
            clamp_page(desktop);
        }
        if(page != old_page) {
            selected = last_clicked = SIZE_MAX;
            notice[0] = 0;
            gui_redraw_all(&redraw);
        }
        return;
    }
    if(event->type != GUI_BUTTON || event->code != BTN_LEFT || event->value != 1)
        return;
    int x = event->x - MARGIN, y = event->y - MARGIN;
    size_t index = SIZE_MAX;
    if(x >= 0 && y >= 0 && event->y < desktop->canvas.height - panel_height &&
       x / CELL_WIDTH < columns(desktop) && y / CELL_HEIGHT < rows()) {
        index = page * page_size(desktop) + x / CELL_WIDTH * rows() + y / CELL_HEIGHT;
        if(index >= listing.count) index = SIZE_MAX;
    }
    damage_item(desktop, selected);
    selected = index;
    damage_item(desktop, selected);
    if(notice[0]) {
        notice[0] = 0;
        damage_notice(desktop);
    }
    unsigned long now = ticks();
    if(index != SIZE_MAX && index == last_clicked && now - last_click <= DOUBLE_CLICK_MS) {
        open_item(index, open_path);
        last_clicked = SIZE_MAX;
        if(notice[0])
            damage_notice(desktop);
    } else {
        last_clicked = index;
        last_click = now;
    }
}

void shell_desktop_close(void) {
    png_free(&wallpaper);
    free(listing.items);
    free(scan.items);
}
