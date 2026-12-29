#include <gui_icon_resource.h>
#include <gui_theme.h>
#include "desktop.h"
#include "start_state.h"
#include <gui_menu.h>
#include "panel_applets.h"
#include "screenshot.h"
#include <gui_controls.h>
#include <gui_layout.h>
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
 * programs of the .desktop files in /apps/<name> (Type=Application,
 * X-MyOS-Windowed=true, Exec=/apps/...), a search line (typing goes to the
 * open menu), log out, power off and restart. A press outside the menu closes it.
 * Print Screen (GUI_HOTKEY) starts /apps/screenshot (screenshot.c), the media
 * keys go to the music player that runs (music_remote.h), if there is one.
 * Buttons, the search line, the program list and the labels are libgui
 * widgets (gui_controls.h); only the backgrounds are drawn here.
 *
 * The compositor starts it (compositor -s shell, the default) with a
 * privileged connection; started any other way it can't make the panel.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <music_remote.h>
#include <myos.h>
#include <gui.h>
#include <input.h>
#include <keymap.h>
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
#define LIST_Y      128                  // first row of the menu's list
#define POWER_H     52                  // the power row at the bottom of the menu
#define START_W     76
#define TASK_X0     (START_W + 12)
#define TASK_MAX_W  180

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_PANEL2 (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_RED       0xE06C75
#define C_URGENT    0x8A5A1E    // a window that wants attention

typedef struct {
    uint32_t id;
    int state;                          // GUI_STATE_* | GUI_WIN_*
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
static gui_widgets_t panel_widgets, menu_widgets;
static gui_renderer_t panel_renderer, menu_renderer;
static gui_button_t start_button, task_buttons[MAX_TASKS];
static gui_text_field_t search_field;
static gui_label_t apps_label, empty_label, confirm_label;
static gui_list_view_t apps_view;
static gui_segmented_t app_scope;
static gui_button_t home_button, desktop_button, refresh_button;
static start_state_t start_state;
static int scope;
static char menu_error[160], context_id[APP_ID_MAX];
enum { SCOPE_ALL, SCOPE_FAVORITES, SCOPE_RECENT };
static gui_button_t logout_button, power_button, restart_button, yes_button, no_button;
static gui_box_t power_actions, confirm_actions;

static char search[256];                // a path (starts with '/') opens via appd
static int search_len;
static int selected;                    // row of the visible list (keyboard)
static int scroll_offset;
static int confirm_action;              // 0 none, 1 power off, 2 restart, 3 log out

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

static int app_index(const char *id) {
    for(uint32_t i = 0; i < app_count; i++)
        if(!strcmp(apps[i].id, id)) return (int)i;
    return -1;
}

static int visible_count(void) {
    if(filter_dirty) {
        filtered_count = 0;
        if(search[0] != '/') {
            if(scope == SCOPE_RECENT) {
                for(unsigned i = 0; i < start_state.recent_count; i++) {
                    int index = app_index(start_state.recent[i]);
                    if(index >= 0 && start_search_matches(&apps[index], search))
                        filtered[filtered_count++] = index;
                }
            } else {
                for(uint32_t i = 0; i < app_count; i++)
                    if((scope != SCOPE_FAVORITES || start_state_favorite(&start_state, apps[i].id)) &&
                       start_search_matches(&apps[i], search)) filtered[filtered_count++] = i;
            }
        }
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

static mx_status_t launch(uint32_t index) {
    if(index >= app_count)
        return MX_ERR_NOT_FOUND;
    if(!connect_app_service()) {
        printf("shell: appd is unavailable\n");
        return app_load_status != MX_OK ? app_load_status : MX_ERR_PEER_CLOSED;
    }

    mx_status_t st = app_launch(&app_service, apps[index].id, 0);
    if(st != MX_OK)
        printf("shell: %s: %s\n", apps[index].id, strerror(-st));
    else {
        start_state_launched(&start_state, apps[index].id);
        filter_dirty = 1;
    }
    return st;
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
/* Fonts profile (GUI_FONT_PROFILE=1)                                        */
/* ------------------------------------------------------------------------- */

static int profile_fonts;

static void report_font_profile(const char *phase) {
    if(!profile_fonts) return;
    gui_font_profile_t profile;
    gui_font_profile_read(&profile);
    fprintf(stderr,
        "shell: font-profile phase=%s draws=%llu glyphs=%llu raster_ns=%llu raster_max_ns=%llu blend_ns=%llu blend_max_ns=%llu glyph_pixels=%llu\n",
        phase,
        (unsigned long long)profile.draws,
        (unsigned long long)profile.glyphs,
        (unsigned long long)profile.rasterize_ns,
        (unsigned long long)profile.rasterize_max_ns,
        (unsigned long long)profile.blend_ns,
        (unsigned long long)profile.blend_max_ns,
        (unsigned long long)profile.glyph_pixels);
    gui_font_profile_reset();
}

/* ------------------------------------------------------------------------- */
/* The menu                                                                  */
/* ------------------------------------------------------------------------- */

static void close_menu(void);
static void panel_layout(void);
static void app_context_action(int id, void *data);
static void task_context_action(int id, void *data);

/* Show a widget at r, or hide it (detached widgets get no input). */
static void place(gui_widget_t *parent, gui_widget_t *widget, int visible, gui_rect_t r) {
    if(!visible) {
        gui_widget_detach(widget);
        return;
    }
    if(!widget->tree)
        gui_widget_attach(parent, widget);
    gui_widget_set_bounds(widget, r);
}

static void paint_app_row(gui_renderer_t *r, gui_rect_t row, int n, int is_selected) {
    (void) is_selected;
    int index = visible_app(n);
    if(index < 0)
        return;
    gui_icon_draw_named(r,"device-desktop",(gui_rect_t){row.x+7,row.y+6,18,18},C_ACCENT);
    gui_render_text(r, row.x + 34, row.y + 9, row.w - 60, apps[index].name,
                    SHELL_PANEL_TEXT, 1);
    if(start_state_favorite(&start_state, apps[index].id))
        gui_render_text(r, row.x + row.w - 22, row.y + 9, 16, "*", C_ACCENT, 1);
}

static void select_app(int n) {
    int index = visible_app(n);
    if(index < 0)
        return;
    mx_status_t st = launch((uint32_t)index);
    if(st == MX_OK) close_menu();
    else {
        snprintf(menu_error, sizeof(menu_error), "Cannot launch: %s", strerror(-st));
        gui_redraw_all(&menu_dirty);
    }
}

/* Enter in the search line: the selected program, else a typed path. */
static void menu_activate(void *unused) {
    (void) unused;
    if(visible_app(selected) >= 0) {
        select_app(selected);
    } else if(search[0] == '/') {
        mx_status_t st = open_desktop_path(search);
        if(st == MX_OK) close_menu();
        else {
            snprintf(menu_error, sizeof(menu_error), "Cannot open: %s", strerror(-st));
            gui_redraw_all(&menu_dirty);
        }
    }
}

static void search_changed(void *unused) {
    (void) unused;
    search_len = (int) search_field.length;
    menu_error[0] = 0;
    filter_dirty = 1;
    selected = scroll_offset = 0;
    gui_widget_invalidate(&apps_view.widget);
}

static void scope_changed(gui_segmented_t *control) {
    scope = control->selected;
    filter_dirty = 1;
    selected = scroll_offset = 0;
    menu_error[0] = 0;
    gui_redraw_all(&menu_dirty);
    gui_widget_focus(&menu_widgets, &search_field.widget);
}

static void quick_path(void *data) {
    const char *path = data ? shell_desktop_directory() : getenv("HOME");
    if(!path || path[0] != '/') path = "/";
    mx_status_t st = open_desktop_path(path);
    if(st == MX_OK) close_menu();
    else {
        snprintf(menu_error, sizeof(menu_error), "Cannot open location: %s", strerror(-st));
        gui_redraw_all(&menu_dirty);
    }
}

static void refresh_catalog(void *unused) {
    (void)unused;
    mx_status_t st = connect_app_service() ? app_refresh(&app_service) : app_load_status;
    load_apps();
    keep_selected_visible();
    if(st != MX_OK || app_load_status != MX_OK)
        snprintf(menu_error, sizeof(menu_error), "Cannot refresh applications: %s",
                 strerror(-(st != MX_OK ? st : app_load_status)));
    else menu_error[0] = 0;
    gui_redraw_all(&menu_dirty);
}

enum { APP_CONTEXT_OPEN = 1, APP_CONTEXT_FAVORITE };
static void app_context_action(int id, void *data) {
    (void)data;
    int index = app_index(context_id);
    if(!menu || index < 0) return;
    if(id == APP_CONTEXT_OPEN) {
        mx_status_t st = launch((uint32_t)index);
        if(st == MX_OK) { close_menu(); return; }
        snprintf(menu_error, sizeof(menu_error), "Cannot launch: %s", strerror(-st));
    } else if(id == APP_CONTEXT_FAVORITE) {
        start_state_t previous = start_state;
        if(start_state_toggle(&start_state, context_id) < 0 ||
           start_state_save(&start_state, getenv("HOME")) < 0) {
            int e = errno;
            start_state = previous;
            snprintf(menu_error, sizeof(menu_error), "Cannot change favorites: %s", strerror(e));
        } else menu_error[0] = 0;
        filter_dirty = 1;
        keep_selected_visible();
        gui_widget_focus(&menu_widgets, &search_field.widget);
    }
    gui_redraw_all(&menu_dirty);
}

static int app_context(gui_widget_t *w, int x, int y) {
    int row = gui_list_view_row_at((gui_list_view_t *)w, x, y);
    int index = visible_app(row);
    if(index < 0) return 0;
    selected = row;
    snprintf(context_id, sizeof(context_id), "%s", apps[index].id);
    gui_menu_item_t items[] = {
        {"&Open", NULL, APP_CONTEXT_OPEN, 0},
        {start_state_favorite(&start_state, context_id) ? "&Remove from favorites" : "&Add to favorites",
         NULL, APP_CONTEXT_FAVORITE, 0}
    };
    gui_widget_invalidate(w);
    return gui_menu_open(menu, x, y, items, 2, app_context_action, NULL) == 0;
}

/* The power row: the buttons, or the question with Yes / No. */
static void layout_power(void) {
    int w = MENU_W, py = MENU_H - POWER_H;
    gui_widget_t *root = &menu_widgets.root;
    place(root, &logout_button.widget, !confirm_action, (gui_rect_t){12, py + 11, 100, 30});
    gui_widget_set_hidden(&power_actions.widget, !!confirm_action);
    confirm_label.text = confirm_action == 1 ? "Power off?" : confirm_action == 2 ? "Restart?" : "Log out?";
    place(root, &confirm_label.widget, confirm_action, (gui_rect_t){16, py + 20, 140, 16});
    gui_widget_set_hidden(&confirm_actions.widget, !confirm_action);
    gui_redraw_add(&menu_dirty, menu, (gui_rect_t){0, py, w, POWER_H});
}

static void ask_power(void *action) {
    confirm_action = (int) (intptr_t) action;
    layout_power();
}

static void answer_power(void *yes) {
    if(yes) {
        if(confirm_action == 1) reboot(RB_POWER_OFF);
        else if(confirm_action == 2) reboot(RB_AUTOBOOT);
        else gui_quit();    // the login screen follows (core/greeter)
    }
    confirm_action = 0;
    layout_power();
}

/* Give the list the current data (it hit-tests against it too). */
static void menu_sync(void) {
    if(!menu)
        return;
    int total = visible_count();
    gui_list_view_update(&apps_view, total, scroll_offset, selected);
    scroll_offset = apps_view.offset;
    apps_label.text = menu_error[0] ? menu_error :
                      scope == SCOPE_FAVORITES ? "FAVORITES" :
                      scope == SCOPE_RECENT ? "RECENTLY LAUNCHED" : "APPLICATIONS";
    empty_label.text = total ? "" :
                       search[0] == '/' ? "Enter: open this path" :
                       app_load_status != MX_OK ? "appd unavailable" :
                       search_len ? "Nothing found" :
                       scope == SCOPE_FAVORITES ? "Right-click an application to add a favorite" :
                       scope == SCOPE_RECENT ? "No applications launched in this session" : "No applications";
}

static void paint_menu(gui_window_t *w, gui_renderer_t *r) {
    int width = w->canvas.width, height = w->canvas.height;
    menu_sync();
    gui_render_fill(r, (gui_rect_t){0, 0, width, height}, SHELL_PANEL_LINE);
    gui_render_fill(r, (gui_rect_t){1, 1, width - 2, height - 1}, C_BG);
    gui_render_fill(r, (gui_rect_t){1, 1, width - 2, 48}, SHELL_PANEL_BG);
    gui_render_fill(r, (gui_rect_t){12, 10, 28, 28}, C_ACCENT);
    gui_render_text(r, 22, 20, 12, "M", 0xFFFFFF, 1);
    gui_render_fill(r, (gui_rect_t){1, height - POWER_H, width - 2, POWER_H - 1}, SHELL_PANEL_BG);
    gui_widgets_paint(&menu_widgets, r);
}

static void init_menu_button(gui_button_t *b, const char *label, uint32_t bg,
                             void (*activate)(void *), intptr_t data) {
    gui_button_init_variant(b,(gui_rect_t){0},label,bg==C_RED?GUI_BUTTON_DANGER:GUI_BUTTON_SECONDARY,
                            activate,(void *)data);
}

static void close_menu(void) {
    if(!menu)
        return;
    gui_menu_cancel(app_context_action, NULL);
    report_font_profile("close");
    while(menu_widgets.root.children)
        gui_widget_detach(menu_widgets.root.children);
    gui_renderer_destroy(&menu_renderer);
    gui_destroy(menu);
    menu = NULL;
    panel_layout();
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
    confirm_action = 0;
    scope = SCOPE_ALL;
    menu_error[0] = 0;
    filter_dirty = 1;
    // Above the panel, at its left end (the compositor keeps it on the screen)
    menu = gui_create_popup(panel, 0, -MENU_H, MENU_W, MENU_H);
    if(!menu) {
        printf("shell: no menu: %s\n", strerror(errno));
        return;
    }
    gui_widgets_init(&menu_widgets, menu, &menu_dirty);
    gui_renderer_init_software(&menu_renderer, &menu->canvas);
    gui_widget_t *root = &menu_widgets.root;

    gui_text_field_init(&search_field, (gui_rect_t){52, 10, MENU_W - 64, 28},
                        search, sizeof(search), 0);
    search_field.background = C_BG;
    search_field.border = SHELL_PANEL_LINE;
    search_field.focus_border = C_ACCENT;
    search_field.placeholder = "Type to search";
    search_field.changed = search_changed;
    search_field.activate = menu_activate;
    gui_widget_attach(root, &search_field.widget);

    static const char *const scopes[] = {"All", "Favorites", "Recent"};
    gui_segmented_init(&app_scope, (gui_rect_t){12, 51, MENU_W - 24, 26}, scopes,
                        3, scope, scope_changed, NULL);
    gui_widget_attach(root, &app_scope.widget);
    gui_button_init(&home_button, (gui_rect_t){12, 81, 124, 25}, "Home",
                    C_PANEL2, SHELL_PANEL_TEXT, C_ACCENT, quick_path, NULL);
    gui_button_set_icon(&home_button,"home");
    gui_button_init(&desktop_button, (gui_rect_t){148, 81, 124, 25}, "Desktop",
                    C_PANEL2, SHELL_PANEL_TEXT, C_ACCENT, quick_path, (void *)1);
    gui_button_set_icon(&desktop_button,"device-desktop");
    gui_button_init(&refresh_button, (gui_rect_t){284, 81, 124, 25}, "Refresh",
                    C_PANEL2, SHELL_PANEL_TEXT, C_ACCENT, refresh_catalog, NULL);
    gui_button_set_icon(&refresh_button,"refresh");
    gui_widget_attach(root, &home_button.widget);
    gui_widget_attach(root, &desktop_button.widget);
    gui_widget_attach(root, &refresh_button.widget);
    gui_label_init(&apps_label, (gui_rect_t){16, LIST_Y - 18, MENU_W - 32, 16}, "APPLICATIONS",
                   SHELL_PANEL_MUTED);
    gui_widget_attach(root, &apps_label.widget);

    gui_list_view_init(&apps_view, ROW_H, paint_app_row, select_app);
    apps_view.widget.context_menu = app_context;
    apps_view.selection = C_PANEL2;
    apps_view.stripe = C_BG;
    apps_view.scrollbar = 1;
    apps_view.track = C_BG;
    apps_view.thumb = SHELL_PANEL_LINE;
    gui_widget_attach(root, &apps_view.widget);
    gui_widget_set_bounds(&apps_view.widget,
        (gui_rect_t){8, LIST_Y, MENU_W - 16, list_rows() * ROW_H});

    gui_label_init(&empty_label, (gui_rect_t){16, LIST_Y + 10, MENU_W - 32, 16}, "",
                   SHELL_PANEL_MUTED);
    gui_widget_attach(root, &empty_label.widget);

    gui_label_init(&confirm_label, (gui_rect_t){0}, "", SHELL_PANEL_TEXT);
    init_menu_button(&logout_button, "Log out", C_PANEL2, ask_power, 3);
    init_menu_button(&power_button, "Power off", C_PANEL2, ask_power, 1);
    init_menu_button(&restart_button, "Restart", C_PANEL2, ask_power, 2);
    init_menu_button(&yes_button, "Yes", C_RED, answer_power, 1);
    init_menu_button(&no_button, "No", SHELL_PANEL_LINE, answer_power, 0);
    gui_widget_attach(root, &logout_button.widget);
    /* Retain the previous bounds; hide each group as a unit. */
    gui_box_init(&power_actions, (gui_rect_t){MENU_W - 220, MENU_H - POWER_H + 11, 208, 30},
                 GUI_HORIZONTAL, 0, 8);
    gui_widget_attach(root, &power_actions.widget);
    gui_widget_attach(&power_actions.widget, &power_button.widget);
    gui_widget_attach(&power_actions.widget, &restart_button.widget);
    gui_box_init(&confirm_actions, (gui_rect_t){MENU_W - 172, MENU_H - POWER_H + 11, 160, 30},
                 GUI_HORIZONTAL, 0, 8);
    gui_widget_attach(root, &confirm_actions.widget);
    gui_widget_attach(&confirm_actions.widget, &yes_button.widget);
    gui_widget_attach(&confirm_actions.widget, &no_button.widget);
    layout_power();

    gui_widget_focus(&menu_widgets, &search_field.widget);
    menu_sync();
    gui_redraw_all(&menu_dirty);
    panel_layout();
}

static void keep_selected_visible(void) {
    int rows = list_rows(), total = visible_count();
    if(selected >= total) selected = total - 1;
    if(selected < 0) selected = 0;
    scroll_offset = gui_list_reveal(scroll_offset, selected, total, rows);
}

static void menu_select(int n) {
    if(n == selected)
        return;
    selected = n;
    keep_selected_visible();
    gui_widget_invalidate(&apps_view.widget);
}

static void menu_event(gui_event_t *ev) {
    if(ev->type == GUI_POPUP_DONE) {
        close_menu();
        return;
    }
    int used = gui_widgets_event(&menu_widgets, ev);
    if(!menu)
        return;     // a callback closed it
    /* Typing always goes to the search line. */
    if(!used && ev->type == GUI_KEY && ev->value && keymap_is_text(ev->ch) &&
       !(ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)) &&
       menu_widgets.focus != &search_field.widget) {
        gui_widget_focus(&menu_widgets, &search_field.widget);
        used = gui_widgets_event(&menu_widgets, ev);
    }
    if(!menu_widgets.focus)
        gui_widget_focus(&menu_widgets, &search_field.widget);
    if(used)
        return;
    switch(ev->type) {
        case GUI_KEY:
            if(!ev->value)
                break;
            if(ev->code == KC_ESC) {
                if(confirm_action)
                    answer_power(NULL);
                else
                    close_menu();
            } else if(ev->code == KC_UP || ev->code == KC_DOWN) {
                menu_select(selected + (ev->code == KC_UP ? -1 : 1));
            }
            break;
        case GUI_WHEEL:
            scroll_offset = gui_list_scroll((int64_t) scroll_offset - ev->value,
                                            visible_count(), list_rows());
            gui_widget_invalidate(&apps_view.widget);
            break;
        case GUI_MOTION: {
            /* The pointer selects the row under it, like the arrow keys. */
            gui_rect_t r = apps_view.widget.bounds;
            if(ev->x >= r.x && ev->x < r.x + r.w && ev->y >= r.y && ev->y < r.y + r.h) {
                int n = scroll_offset + (ev->y - r.y) / ROW_H;
                if(n < visible_count())
                    menu_select(n);
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* The panel                                                                 */
/* ------------------------------------------------------------------------- */

// Width of one task button, and where they start
static int task_w(void) {
    int room = shell_applets_left() - TASK_X0 - 4;
    if(task_count == 0 || room <= 0)
        return 0;
    int bw = room / task_count;
    return bw <= 4 ? 0 : bw > TASK_MAX_W ? TASK_MAX_W : bw;
}

static int task_focused(const task_t *t) {
    return (t->state & GUI_WIN_FOCUSED) && !(t->state & GUI_STATE_MINIMIZED);
}

/* Widgets for the current menu state and window list. */
static void panel_layout(void) {
    int h = panel->canvas.height;
    start_button.background = menu ? C_ACCENT : C_PANEL2;
    start_button.highlight = menu ? SHELL_PANEL_HOVER : C_ACCENT;
    gui_widget_set_bounds(&start_button.widget, (gui_rect_t){4, 4, START_W, h - 8});
    int bw = task_w();
    for(int i = 0; i < MAX_TASKS; i++) {
        task_t *t = &tasks[i];
        gui_button_t *b = &task_buttons[i];
        place(&panel_widgets.root, &b->widget, i < task_count && bw > 0,
              (gui_rect_t){TASK_X0 + i * bw, 4, bw - 4, h - 8});
        if(i >= task_count)
            continue;
        b->label = t->title[0] ? t->title : "(untitled)";
        b->background = task_focused(t) ? SHELL_PANEL_HOVER :
                        (t->state & GUI_WIN_URGENT) ? C_URGENT : SHELL_PANEL_BG;
        b->foreground = (t->state & GUI_STATE_MINIMIZED) ? SHELL_PANEL_MUTED : SHELL_PANEL_TEXT;
    }
    gui_redraw_all(&panel_dirty);
}

static void paint_panel(gui_renderer_t *r, int width, int height) {
    gui_render_fill(r, (gui_rect_t){0, 0, width, height}, SHELL_PANEL_BG);
    gui_render_fill(r, (gui_rect_t){0, 0, width, 1}, SHELL_PANEL_LINE);
    gui_widgets_paint(&panel_widgets, r);
    // The active window's button gets a stripe along its bottom
    for(int i = 0; i < task_count; i++)
        if(task_buttons[i].widget.tree && task_focused(&tasks[i])) {
            gui_rect_t b = task_buttons[i].widget.bounds;
            gui_render_fill(r, (gui_rect_t){b.x, height - 6, b.w, 2}, C_ACCENT);
        }
}

static void draw_panel(gui_window_t *w) {
    gui_rect_t clip = w->canvas.clip_stack[w->canvas.clip_depth - 1];
    if(gui_renderer_begin(&panel_renderer, clip) == 0) {
        paint_panel(&panel_renderer, w->canvas.width, w->canvas.height);
        gui_renderer_end(&panel_renderer);
    }
    shell_applets_draw(&w->canvas);
}

static void toggle_menu(void *unused) {
    (void) unused;
    if(menu)
        close_menu();
    else
        open_menu();
}

// Click: activate the window, or minimize it when it is the active one
static void task_click(void *data) {
    task_t *t = &tasks[(intptr_t) data];
    gui_manage(t->id, task_focused(t) ? GUI_MANAGE_MINIMIZE : GUI_MANAGE_ACTIVATE);
}

// Something is dragged and rests on a button: its window comes up, to be dropped into
#define DRAG_REST_MS 600
static uint32_t rested_on;              // id of the window, 0: none
static unsigned long rested_since;

static void drag_rest(uint32_t id) {
    if(id != rested_on)
        rested_since = ticks();
    rested_on = id;
}

static void drag_rest_update(void) {
    if(!rested_on || ticks() - rested_since < DRAG_REST_MS)
        return;
    gui_manage(rested_on, GUI_MANAGE_ACTIVATE);
    rested_since = ticks() + 3600 * 1000;       // once
}

static int task_at(int x) {
    int bw = task_w();
    if(bw <= 0 || x < TASK_X0)
        return -1;
    int i = (x - TASK_X0) / bw;
    return i < task_count && x - TASK_X0 - i * bw < bw - 4 ? i : -1;
}

static void panel_init(void) {
    gui_widgets_init(&panel_widgets, panel, &panel_dirty);
    gui_renderer_init_software(&panel_renderer, &panel->canvas);
    gui_button_init(&start_button, (gui_rect_t){0}, "START", C_PANEL2, SHELL_PANEL_TEXT,
                    C_ACCENT, toggle_menu, NULL);
    gui_widget_attach(&panel_widgets.root, &start_button.widget);
    for(int i = 0; i < MAX_TASKS; i++)
        gui_button_init(&task_buttons[i], (gui_rect_t){0}, "", SHELL_PANEL_BG,
                        SHELL_PANEL_TEXT, C_ACCENT, task_click, (void *) (intptr_t) i);
    shell_applets_layout(panel, TASK_X0);
    panel_layout();
}

enum { TASK_ACTIVATE = 1, TASK_MINIMIZE, TASK_CLOSE, TASK_SHOW_DESKTOP };
static uint32_t context_task;
static void task_context_action(int id, void *data) {
    (void)data;
    if(id == TASK_SHOW_DESKTOP) {
        for(int i = 0; i < task_count; i++)
            if(!(tasks[i].state & GUI_STATE_MINIMIZED)) gui_manage(tasks[i].id, GUI_MANAGE_MINIMIZE);
        return;
    }
    for(int i = 0; i < task_count; i++) {
        if(tasks[i].id != context_task) continue;
        int action = id == TASK_ACTIVATE ? GUI_MANAGE_ACTIVATE :
                     id == TASK_MINIMIZE ? GUI_MANAGE_MINIMIZE : GUI_MANAGE_CLOSE;
        gui_manage(context_task, action);
        break;
    }
}

static int task_context(int index, int x) {
    context_task = index >= 0 ? tasks[index].id : 0;
    gui_menu_item_t items[] = {
        {"&Activate", NULL, TASK_ACTIVATE, 0},
        {"&Minimize", NULL, TASK_MINIMIZE, index >= 0 && (tasks[index].state & GUI_STATE_MINIMIZED) ? GUI_MENU_DISABLED : 0},
        {"&Close", NULL, TASK_CLOSE, 0},
        GUI_MENU_SEP,
        {"Show &desktop", NULL, TASK_SHOW_DESKTOP, 0}
    };
    return gui_menu_open(panel, x, index >= 0 ? -120 : -40, index >= 0 ? items : items + 4,
                         index >= 0 ? 5 : 1, task_context_action, NULL) == 0;
}

static void panel_event(gui_event_t *ev) {
    if(ev->type == GUI_RESIZE) {
        if(gui_resize(panel, ev->w, ev->h) == 0) {
            shell_applets_close(panel, &panel_dirty);
            shell_applets_layout(panel, TASK_X0);
            panel_layout();
        }
        return;
    }
    if(ev->type == GUI_BUTTON && ev->value == 1) {
        if(ev->code == BTN_LEFT && ev->x >= shell_applets_left()) {
            close_menu();
            if(shell_applets_click(panel, &panel_dirty, ev->x, ev->y))
                return;
        }
        shell_applets_close(panel, &panel_dirty);
        int i = task_at(ev->x);
        if(i >= 0)
            close_menu();
        if(ev->code == BTN_RIGHT && ev->x < shell_applets_left()) {
            close_menu();
            if(task_context(i, ev->x)) return;
        }
        if(i >= 0 && ev->code == BTN_MIDDLE) {
            gui_manage(tasks[i].id, GUI_MANAGE_CLOSE);
            return;
        }
    } else if(ev->type == GUI_MOTION) {
        shell_applets_motion(panel, &panel_dirty, ev->x, ev->y);
    } else if(ev->type == GUI_ENTER && ev->value == 0) {
        shell_applets_motion(panel, &panel_dirty, -1, -1);
    }
    if(ev->type == GUI_DRAG_OVER) {
        int i = task_at(ev->x);
        drag_rest(i >= 0 ? tasks[i].id : 0);
    } else if(ev->type == GUI_DRAG_LEAVE) {
        drag_rest(0);
    }
    gui_widgets_event(&panel_widgets, ev);
    // The panel never has the keyboard: no button keeps a focus frame
    if(panel_widgets.focus)
        gui_widget_focus(&panel_widgets, NULL);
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
    panel_layout();
}

static void media_key(const gui_event_t *ev) {
    uint32_t order = ev->code == KC_PLAYPAUSE ? MUSIC_PLAY_PAUSE : ev->code == KC_STOPCD ? MUSIC_STOP :
                     ev->code == KC_NEXTSONG ? MUSIC_NEXT : ev->code == KC_PREVIOUSSONG ? MUSIC_PREVIOUS : 0;
    if(order && ev->value == 1)
        music_remote(order, NULL);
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

    gui_window_t *desktop = shell_desktop_create(open_desktop_path);
    const char *profile = getenv("GUI_FONT_PROFILE");
    profile_fonts = profile && !strcmp(profile, "1");
    gui_font_profile_enable(profile_fonts);
    fprintf(stderr, "shell\n");
    if(start_state_load(&start_state, getenv("HOME")) < 0)
        fprintf(stderr, "shell: favorites: %s\n", strerror(errno));
    load_apps();
    gui_watch_windows(1);
    panel_init();
    while(1) {
        handle_app_events();
        shell_desktop_update(desktop, panel->canvas.height);
        drag_rest_update();
        shell_applets_update(panel, &panel_dirty);
        gui_redraw_run(&panel_dirty, panel, draw_panel);
        menu_sync();
        if(gui_redraw_render(&menu_dirty, menu, &menu_renderer, paint_menu) > 0) {
            /* Emit a per-redraw sample: waiting until menu close loses the
             * only useful profile when the menu appears to freeze. */
            report_font_profile("menu-redraw");
        }
        shell_screenshot_update();
        // Programs it started that ended
        int status;
        pid_t pid;
        while((pid = waitpid(-1, &status, WNOHANG)) > 0)
            shell_screenshot_ended(pid, status);
        shell_applets_wait(100);
        gui_event_t ev;
        int r = gui_event(&ev, 0);
        if(r < 0)
            break;          // the compositor is gone
        if(r == 0)
            continue;
        if(ev.type == GUI_WINDOW || ev.type == GUI_WINDOW_GONE) {
            task_event(&ev);
            shell_screenshot_window(&ev);
            continue;
        }
        if(ev.type == GUI_LAYOUT) {
            shell_keyboard_layout_event(&ev);
            continue;
        }
        if(ev.type == GUI_HOTKEY) {
            shell_volume_key_event(&ev);
            shell_screenshot_key(&ev);
            media_key(&ev);
            continue;
        }
        if(shell_screenshot_event(&ev, open_desktop_path))
            continue;
        if(desktop && ev.win == desktop->id) {
            shell_desktop_event(desktop, &ev);
            continue;
        }
        if(shell_applets_event(panel, &panel_dirty, &ev))
            continue;
        if(ev.win == panel->id)
            panel_event(&ev);
        else if(menu && ev.win == menu->id)
            menu_event(&ev);
    }
    close_menu();
    gui_menu_close();
    shell_applets_close(panel, &panel_dirty);
    shell_desktop_close();
    gui_disconnect();
    return 0;
}
