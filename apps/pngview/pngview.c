#include <gui_theme.h>
/*
 * pngview: a small image viewer (libgui widgets).
 *
 * pngview [file.png]. appd starts it with the path when a .png is opened in
 * Files, on the desktop or with `open`; from the Start menu it starts empty.
 * Menu bar: File (Open..., Quit), View (Fit to window, Actual size). Open...
 * (Ctrl+O, O) shows the file dialog of libgui (gui_file_dialog.h).
 * F: fit the image to the window; 1: native pixel size; Esc, Q or Ctrl+Q:
 * close. Right click: the same actions in a context menu.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <gd_rgba.h>
#include <gui.h>
#include <gui_app.h>
#include <gui_controls.h>
#include <gui_drag.h>
#include <gui_menu.h>
#include <gui_menubar.h>
#include <gui_file_dialog.h>
#include <gui_redraw.h>
#include <gui_text.h>
#include <gui_pixels.h>
#include <input.h>

#define TOOLBAR_H   GUI_MENUBAR_HEIGHT
#define STATUS_H    26
#define PATH_LEN    512
#define MAX_FILE    (128UL * 1024UL * 1024UL)

#define C_BG        0x202020
#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])

static gui_window_t *win;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_panel_t top_panel, bottom_panel;
static gui_label_t status_label;
static char status[192] = "Open a image with File > Open... (Ctrl+O)";
static gd_rgba_t image;
static char image_path[PATH_LEN];
static int fit_mode = 1;
static int done;

static void set_status(const char *msg) {
    snprintf(status, sizeof(status), "%s", msg);
    gui_widget_invalidate(&status_label.widget);
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void image_status(void) {
    char msg[sizeof(status)];
    snprintf(msg, sizeof(msg), "%s  %u x %u  %s", image_path, image.width, image.height,
             fit_mode ? "Fit" : "100%");
    set_status(msg);
}

static int read_image(const char *path, gd_rgba_t *out, char *err, size_t errlen) {
    FILE *f = fopen((char *)path, "rb");
    if(!f) {
        snprintf(err, errlen, "Cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    long length = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if(length <= 0 || (unsigned long)length > MAX_FILE) {
        fclose(f);
        snprintf(err, errlen, "%s: not a file or too large", path);
        return -1;
    }
    rewind(f);
    uint8_t *data = malloc((size_t)length);
    if(!data) {
        fclose(f);
        snprintf(err, errlen, "Out of memory");
        return -1;
    }
    size_t got = fread(data, 1, (size_t)length, f);
    fclose(f);
    if(got != (size_t)length) {
        free(data);
        snprintf(err, errlen, "Cannot read %s", path);
        return -1;
    }
    int rc = gd_rgba_decode(data, got, out);
    free(data);
    if(rc != 0) {
        snprintf(err, errlen, "%s: %s", path, "unsupported, corrupt or oversized image");
        return -1;
    }
    return 0;
}

/* Replace the shown image; a failure keeps the old one. */
static int load(const char *path) {
    char full[PATH_LEN], err[sizeof(status)];
    if(path[0] != '/') {
        char cwd[PATH_LEN];
        if(!getcwd(cwd, sizeof(cwd)) ||
           snprintf(full, sizeof(full), "%s/%s", strcmp(cwd, "/") ? cwd : "", path) >= (int)sizeof(full)) {
            set_status("Path is too long");
            return -1;
        }
    } else {
        snprintf(full, sizeof(full), "%s", path);
    }
    gd_rgba_t next = {0};
    if(read_image(full, &next, err, sizeof(err)) < 0) {
        set_status(err);
        return -1;
    }
    gd_rgba_free(&image);
    image = next;
    snprintf(image_path, sizeof(image_path), "%s", full);

    char title[GUI_TITLE_LEN];
    snprintf(title, sizeof(title), "%s - Image Viewer", base_name(image_path));
    gui_set_title(win, title);
    image_status();
    gui_redraw_all(&redraw);
    return 0;
}

static const gui_file_filter_t filters[] = {
    {"Images", "*.png;*.jpg;*.jpeg;*.webp;*.gif;*.bmp"},
    {"All files", "*"},
};

static void open_chosen(const char *path, void *data) {
    (void)data;
    if(path)
        load(path);
}

static void open_dropped(const char *path) {
    load(path);
}

static int window_drag(gui_widget_t *widget, const gui_event_t *ev) {
    (void)widget;
    return gui_drag_open(ev, open_dropped);
}

static void open_action(void) {
    gui_file_dialog_t d = {.mode = GUI_FILE_OPEN, .path = image_path, .filters = filters,
                           .filter_count = sizeof(filters) / sizeof(filters[0])};
    if(gui_file_dialog_open_auto(win, &d, open_chosen, NULL) < 0) {
        char msg[sizeof(status)];
        snprintf(msg, sizeof(msg), "Cannot show the file dialog: %s", strerror(errno));
        set_status(msg);
    }
}

static void set_fit(int fit) {
    fit_mode = fit;
    if(image.rgba) {
        image_status();
        gui_redraw_all(&redraw);
    }
}

/* Placed relative to the window: they follow a resize by themselves. */
static void place_widgets(void) {
    gui_widget_place(&status_label.widget, (gui_place_t){
        GUI_START(10), GUI_END(-STATUS_H + 6), GUI_END(-10), GUI_END(-STATUS_H + 22)});
}

/* The image area is drawn straight on the canvas: no renderer command
 * covers it, so the order against the recorded commands does not matter. */
static void paint_view(gui_canvas_t *canvas, gui_rect_t view, gui_rect_t damage) {
    gui_rect_t clip = gui_render_intersect(view, damage);
    if(clip.w <= 0 || clip.h <= 0 || gui_canvas_clip_push(canvas, clip.x, clip.y, clip.w, clip.h) < 0)
        return;
    if(!image.rgba) {
        gui_canvas_fill(canvas, view.x, view.y, view.w, view.h, C_BG);
        gui_canvas_text(canvas, view.x + 16, view.y + 16,
                        "No image. Open one with File > Open... (Ctrl+O) or drop it here.", C_MUTED, 1);
        gui_canvas_clip_pop(canvas);
        return;
    }
    for(int y = view.y; y < view.y + view.h; y += 16)
        for(int x = view.x; x < view.x + view.w; x += 16) {
            uint32_t c = (((x / 16) + (y / 16)) & 1) ? 0x454545 : 0x383838;
            gui_canvas_fill(canvas, x, y, 16, 16, c);
        }

    uint32_t scale = 65536;
    if(fit_mode) {
        uint32_t sx = (uint32_t)(((uint64_t)view.w << 16) / image.width);
        uint32_t sy = (uint32_t)(((uint64_t)view.h << 16) / image.height);
        scale = sx < sy ? sx : sy;
        if(scale > 65536)
            scale = 65536;      /* do not enlarge small images */
        if(scale == 0)
            scale = 1;
    }
    int draw_w = (int)(((uint64_t)image.width * scale) >> 16);
    int draw_h = (int)(((uint64_t)image.height * scale) >> 16);
    if(draw_w < 1) draw_w = 1;
    if(draw_h < 1) draw_h = 1;
    gui_rgba_scale(canvas, NULL, NULL,
                   (gui_rect_t){view.x + (view.w - draw_w) / 2, view.y + (view.h - draw_h) / 2,
                                draw_w, draw_h},
                   image.rgba, image.width, (gui_rect_t){0, 0, image.width, image.height});
    gui_canvas_clip_pop(canvas);
}

static void draw(gui_window_t *w, gui_renderer_t *renderer) {
    int width = w->canvas.width, height = w->canvas.height;
    gui_rect_t view = {0, TOOLBAR_H, width, height - TOOLBAR_H - STATUS_H};
    if(view.h < 1)
        view.h = 1;
    paint_view(&w->canvas, view, renderer->damage);

    gui_widgets_paint(&widgets, renderer);
}

enum { MENU_OPEN = 1, MENU_FIT, MENU_ACTUAL, MENU_CLOSE };

static const gui_menu_item_t file_menu[] = {
    {"&Open...", "Ctrl+O", MENU_OPEN, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", MENU_CLOSE, 0},
};
static const gui_menu_item_t view_menu[] = {
    {"&Fit to window", "F", MENU_FIT, 0},
    {"&Actual size", "1", MENU_ACTUAL, 0},
};
static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&View", view_menu),
};

static void menu_activate(int id, void *data) {
    (void)data;
    switch(id) {
    case MENU_OPEN: open_action(); break;
    case MENU_FIT: set_fit(1); break;
    case MENU_ACTUAL: set_fit(0); break;
    case MENU_CLOSE: done = 1; break;
    }
}

static unsigned menu_state(int id, void *data) {
    (void)data;
    if(id != MENU_FIT && id != MENU_ACTUAL)
        return 0;
    return (image.rgba ? 0 : GUI_MENU_DISABLED) |
           ((id == MENU_FIT) == (fit_mode != 0) ? GUI_MENU_CHECKED : 0);
}

/* The menu bar's items in one context menu. */
static int window_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    gui_menu_item_t items[8];
    int n = 0;
    for(int m = 1; m >= 0; m--) {
        for(int i = 0; i < menus[m].count; i++) {
            items[n] = menus[m].items[i];
            items[n++].flags |= menu_state(menus[m].items[i].id, NULL);
        }
        if(m) items[n++] = (gui_menu_item_t)GUI_MENU_SEP;
    }
    return gui_menu_open(win, x, y, items, n, menu_activate, NULL) == 0;
}

static void key_event(const gui_event_t *ev) {
    if(ev->value == 0 || (ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)))
        return;
    // By key, not character: the same keys in every layout
    if(ev->code == KC_ESC || ev->code == KC_Q) {
        done = 1;
    } else if(ev->code == KC_O) {
        open_action();
    } else if(ev->code == KC_F) {
        set_fit(1);
    } else if(ev->code == KC_1 || ev->code == KC_KP1) {
        set_fit(0);
    }
}

static void app_event(const gui_event_t *ev, void *data) {
    (void)data;
    switch(ev->type) {
    case GUI_CLOSE:
        done = 1;
        break;
    case GUI_KEY:
        key_event(ev);
        break;
    }
}

int main(int argc, char **argv) {
    if(gui_connect() < 0) {
        printf("pngview: cannot connect to GUI compositor\n");
        return 1;
    }
    win = gui_create("Image Viewer", 800, 600, 0);
    if(!win) {
        printf("pngview: cannot create window: %s\n", strerror(errno));
        gui_disconnect();
        return 1;
    }
    gui_widgets_init(&widgets, win, &redraw);
    gui_panel_init(&top_panel,C_PANEL,C_LINE,GUI_PANEL_BOTTOM);
    gui_panel_init(&bottom_panel,C_PANEL,C_LINE,GUI_PANEL_TOP);
    gui_widget_attach(&widgets.root,&top_panel.widget);
    gui_widget_attach(&widgets.root,&bottom_panel.widget);
    gui_widget_place(&top_panel.widget,(gui_place_t){GUI_START(0),GUI_START(0),GUI_END(0),GUI_START(TOOLBAR_H)});
    gui_widget_place(&bottom_panel.widget,(gui_place_t){GUI_START(0),GUI_END(-STATUS_H),GUI_END(0),GUI_END(0)});
    gui_menubar_init(&menubar, menus, sizeof(menus) / sizeof(menus[0]), menu_activate, NULL);
    menubar.state = menu_state;
    if(gui_menubar_attach(&widgets, &menubar) < 0) {
        gui_destroy(win);
        gui_disconnect();
        return 1;
    }
    gui_label_init(&status_label, (gui_rect_t){0}, status, C_MUTED);
    gui_widget_attach(&widgets.root, &status_label.widget);
    widgets.root.context_menu = window_menu;
    widgets.root.drag = window_drag;
    place_widgets();

    if(argc > 1)
        load(argv[1]);

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    gui_app_t app;
    gui_app_init(&app);
    gui_app_window_t window = {0};
    int result = gui_app_add_window(&app, &window, &widgets, &renderer, draw,
                                    app_event, NULL, GUI_APP_AUTO_RESIZE);
    while(result == 0 && !done)
        if(gui_app_step(&app, NULL, 0, -1) < 0) result = -1;
    gui_app_remove_window(&window);

    gui_file_dialog_close();
    gui_menu_close();
    gui_widget_detach(&menubar.widget);
    gui_widget_detach(&status_label.widget);
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    gd_rgba_free(&image);
    return result < 0 ? 1 : 0;
}
