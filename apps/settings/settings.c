#include <gui_icon_resource.h>
#include <gui_theme.h>
/*
 * settings: the user's own account (name, password) and whose desktop comes
 * first at the start. authd keeps all of it and decides what is allowed (auth.h);
 * what this user can't do is only drawn muted here.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <auth.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_app.h>
#include <input.h>

#define WIN_W       460
#define WIN_H       456
#define PAD         16
#define ROW_H       28          // of the list
#define ROWS        4
#define LINE_H      36          // from one line of the form to the next
#define FIELD_X     150
#define FIELD_H     28
#define BUTTON_W    100
#define FIELD_W     (WIN_W - FIELD_X - BUTTON_W - 2 * PAD - 8)
#define LIST_Y      282
#define STATUS_H    28

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_BUTTON (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_GOOD      0x63D6A0
#define C_BAD       0xF09090

static mx_handle_t auth;
static auth_user_t me, desktop;
static auth_user_t users[32];
static int nusers, offset;

static gui_window_t *win;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_renderer_t renderer;
static gui_label_t account_title, desktop_title, account, note, status;
static gui_label_t current_label, name_label, new_label, again_label;
static gui_text_field_t current_field, name_field, new_field, again_field;
static gui_button_t rename_button, password_button;
static gui_list_view_t list;
static gui_switch_t automatic;
static int done;
static gui_panel_t status_bar;
static char current[AUTH_PASSWORD_MAX], name[AUTH_NAME_MAX], new_password[AUTH_PASSWORD_MAX], again[AUTH_PASSWORD_MAX];
static char account_text[AUTH_PATH_MAX + 2 * AUTH_NAME_MAX + 32], status_text[160];

static void say(int good, const char *text) {
    snprintf(status_text, sizeof(status_text), "%s", text);
    status.color = good ? C_GOOD : C_BAD;
    gui_widget_invalidate(&status_bar.widget);
}

static const char *reason(mx_status_t st) {
    return st == MX_ERR_ACCESS_DENIED ? (me.flags & AUTH_USER_NO_PASSWORD ? "Not allowed" : "The current password is wrong") :
           st == MX_ERR_INVALID_ARGS ? "A name has lower case letters a-z, digits, _ and -" :
           st == MX_ERR_ALREADY_EXISTS ? "There is such a name already" : strerror(-st);
}

static int may_choose(void) {
    return me.role != AUTH_ROLE_USER;
}

/* Asks authd again and shows what it says */
static void refresh(void) {
    auth_lookup(auth, NULL, getuid(), &me);
    if(auth_desktop(auth, &desktop) != MX_OK)
        memset(&desktop, 0, sizeof(desktop));
    auth_user_t u;
    nusers = 0;
    int selected = -1;
    for(uint32_t i = 0; nusers < 32 && auth_list(auth, i, &u) == MX_OK; i++) {
        if(u.role == AUTH_ROLE_SYSTEM)
            continue;           // no desktop for those
        if(u.uid == desktop.uid)
            selected = nusers;
        users[nusers++] = u;
    }
    offset = gui_list_reveal(offset, selected, nusers, ROWS);
    gui_list_view_update(&list, nusers, offset, selected);
    if(me.new_name[0])
        snprintf(account_text, sizeof(account_text), "%s (%s), will be %s after Log out", me.name,
                 auth_role_name(me.role), me.new_name);
    else
        snprintf(account_text, sizeof(account_text), "%s (%s), files in %s", me.name, auth_role_name(me.role), me.home);
    int has_password = !(me.flags & AUTH_USER_NO_PASSWORD);
    gui_widget_set_hidden(&current_label.widget, !has_password);
    gui_widget_set_hidden(&current_field.widget, !has_password);
    rename_button.disabled = me.role != AUTH_ROLE_ADMIN;
    password_button.label = has_password ? "Change" : "Set";
    // The question can be turned off only by the owner of the account, or by root
    int own = desktop.uid == me.uid;
    int open = desktop.flags & AUTH_USER_NO_PASSWORD;
    gui_widget_set_hidden(&automatic.widget, open || !may_choose() || !(own || me.role == AUTH_ROLE_SYSTEM));
    gui_switch_set(&automatic, (desktop.flags & AUTH_USER_AUTOMATIC) != 0);
    note.text = !may_choose() ? "Only an admin or root can change this" :
                open ? "No password: this desktop opens at once" :
                own || me.role == AUTH_ROLE_SYSTEM ? "" : "The login screen asks for the password, if there is one";
    gui_redraw_all(&redraw);
}

static void clear_passwords(void) {
    gui_text_field_set_text(&current_field, "");
    gui_text_field_set_text(&new_field, "");
    gui_text_field_set_text(&again_field, "");
}

static void rename_account(void *unused) {
    (void) unused;
    if(rename_button.disabled)
        return;
    mx_status_t st = auth_rename_user(auth, me.name, name, current, NULL);
    clear_passwords();
    refresh();
    if(st != MX_OK)
        say(0, reason(st));
    else
        say(1, me.new_name[0] ? "The new name comes when you log out" : "The name stays as it is");
}

static void change_password(void *unused) {
    (void) unused;
    if(strcmp(new_password, again) != 0) {
        say(0, "The two new passwords are different");
        return;
    }
    if(!new_password[0] && (me.flags & AUTH_USER_NO_PASSWORD)) {
        say(0, "Type the new password twice");
        return;
    }
    int removed = !new_password[0];
    mx_status_t st = auth_set_password(auth, me.name, current, new_password);
    clear_passwords();
    refresh();
    say(st == MX_OK, st != MX_OK ? reason(st) : removed ? "The password is removed" : "The password is changed");
}

static void set_desktop(const auth_user_t *u, int without_password) {
    int typed = current[0] != 0;
    mx_status_t st = auth_set_desktop(auth, u->name, without_password, current);
    clear_passwords();
    refresh();
    if(st != MX_OK) {
        say(0, st == MX_ERR_ACCESS_DENIED && !typed ? "Type the current password first, then turn this on" : reason(st));
        return;
    }
    char text[96];
    snprintf(text, sizeof(text), "The computer starts with the desktop of %s", u->name);
    say(1, text);
}

static void choose_desktop(int i) {
    if(may_choose() && i >= 0 && i < nusers && users[i].uid != desktop.uid) {
        auth_user_t u = users[i];       // refresh reads them again
        set_desktop(&u, 0);
    }
}

static void toggle_automatic(gui_switch_t *control) {
    auth_user_t u = desktop;
    set_desktop(&u, control->checked);
}

static void paint_user(gui_renderer_t *r, gui_rect_t row, int i, int selected) {
    gui_icon_draw_named(r,selected?"check":"circle",(gui_rect_t){row.x+6,row.y+5,18,18},
                        selected?C_ACCENT:may_choose()?C_TEXT:C_MUTED);
    gui_render_text(r, row.x + 30, row.y + 8, row.w - 38, users[i].name, may_choose() ? C_TEXT : C_MUTED, 1);
}

static void paint(gui_window_t *w, gui_renderer_t *r) {
    gui_render_fill(r, (gui_rect_t){0, 0, w->canvas.width, w->canvas.height}, C_BG);
    gui_widgets_paint(&widgets, r);
}

static void add_label(gui_label_t *l, int x, int y, int w, const char *text, uint32_t color) {
    gui_label_init(l, (gui_rect_t){x, y, w, 16}, text, color);
    gui_widget_attach(&widgets.root, &l->widget);
}

// A line of the form: what it is, and the field
static void add_field(gui_label_t *l, const char *text, gui_text_field_t *f, int y, char *buffer, size_t size,
                      unsigned flags, void (*activate)(void *)) {
    add_label(l, PAD, y + (FIELD_H - 16) / 2, FIELD_X - PAD - 8, text, C_TEXT);
    gui_text_field_init(f, (gui_rect_t){FIELD_X, y, FIELD_W, FIELD_H}, buffer, size, flags);
    f->activate = activate;
    gui_widget_attach(&widgets.root, &f->widget);
}

static void add_button(gui_button_t *b, int y, const char *label, void (*activate)(void *)) {
    gui_button_init_variant(b,(gui_rect_t){WIN_W-PAD-BUTTON_W,y,BUTTON_W,FIELD_H},label,
                            GUI_BUTTON_SECONDARY,activate,NULL);
    gui_widget_attach(&widgets.root, &b->widget);
}

static void make_widgets(void) {
    gui_widgets_init(&widgets, win, &redraw);
    gui_renderer_init_software(&renderer, &win->canvas);
    int y = PAD;
    add_label(&account_title, PAD, y, WIN_W - 2 * PAD, "YOUR ACCOUNT", C_MUTED);
    add_label(&account, PAD, y + 24, WIN_W - 2 * PAD, account_text, C_TEXT);
    y += 52;
    add_field(&name_label, "Name", &name_field, y, name, sizeof(name), GUI_TEXT_FIELD_ASCII, rename_account);
    add_button(&rename_button, y, "Rename", rename_account);
    y += LINE_H;
    add_field(&new_label, "New password", &new_field, y, new_password, sizeof(new_password),
              GUI_TEXT_FIELD_PASSWORD, change_password);
    y += LINE_H;
    add_field(&again_label, "Repeat it", &again_field, y, again, sizeof(again), GUI_TEXT_FIELD_PASSWORD, change_password);
    add_button(&password_button, y, "Change", change_password);
    y += LINE_H;
    add_field(&current_label, "Current password", &current_field, y, current, sizeof(current), GUI_TEXT_FIELD_PASSWORD, NULL);
    current_field.placeholder = "For any change";

    add_label(&desktop_title, PAD, LIST_Y - 26, WIN_W - 2 * PAD, "DESKTOP AT THE START", C_MUTED);
    gui_list_view_init(&list, ROW_H, paint_user, choose_desktop);
    list.selection = C_PANEL;
    list.stripe = C_BG;
    list.scrollbar = 1;
    list.track = C_BG;
    list.thumb = C_LINE;
    gui_widget_attach(&widgets.root, &list.widget);
    gui_widget_set_bounds(&list.widget, (gui_rect_t){PAD, LIST_Y, WIN_W - 2 * PAD, ROWS * ROW_H});
    y = LIST_Y + ROWS * ROW_H + 8;
    gui_switch_init(&automatic, (gui_rect_t){PAD, y, WIN_W - 2 * PAD, 20},
                    "Open it without asking for the password", 0, toggle_automatic, NULL);
    automatic.off = C_LINE;
    automatic.on = C_ACCENT;
    automatic.foreground = C_TEXT;
    automatic.focus = C_MUTED;
    gui_widget_attach(&widgets.root, &automatic.widget);
    add_label(&note, PAD, y + 2, WIN_W - 2 * PAD, "", C_MUTED);

    gui_panel_init(&status_bar, C_PANEL, C_LINE, GUI_PANEL_TOP);
    gui_widget_attach(&widgets.root, &status_bar.widget);
    gui_widget_set_bounds(&status_bar.widget, (gui_rect_t){0, WIN_H - STATUS_H, WIN_W, STATUS_H});
    gui_label_init(&status, (gui_rect_t){PAD, 6, WIN_W - 2 * PAD, 16}, status_text, C_MUTED);
    gui_widget_attach(&status_bar.widget, &status.widget);
}

static void app_event(const gui_event_t *ev, void *data) {
    (void)data;
    if(ev->type == GUI_CLOSE) done = 1;
    else if(ev->type == GUI_FOCUS && ev->value) refresh();
    else if(ev->type == GUI_WHEEL) {
        offset = gui_list_scroll((int64_t)offset - ev->value, nusers, ROWS);
        gui_list_view_update(&list, nusers, offset, list.selected);
        gui_widget_invalidate(&list.widget);
    }
}

int main(void) {
    mx_status_t st = auth_connect(MX_HANDLE_INVALID, MX_SEC(2), &auth);
    if(st != MX_OK) {
        fprintf(stderr, "settings: authd: %s\n", strerror(-st));
        return 1;
    }
    win = gui_create("Settings", WIN_W, WIN_H, GUI_FLAG_NORESIZE);
    if(!win) {
        fprintf(stderr, "settings: no window: %s\n", strerror(errno));
        return 1;
    }
    make_widgets();
    refresh();
    gui_text_field_set_text(&name_field, me.new_name[0] ? me.new_name : me.name);
    gui_widget_focus(&widgets, &name_field.widget);
    gui_app_t app;
    gui_app_window_t entry = {0};
    gui_app_init(&app);
    int result = gui_app_add_window(&app, &entry, &widgets, &renderer, paint,
                                    app_event, NULL, 0);
    while(result == 0 && !done)
        if(gui_app_step(&app, NULL, 0, -1) < 0) result = -1;
    gui_app_remove_window(&entry);
    clear_passwords();
    while(widgets.root.children) gui_widget_detach(widgets.root.children);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    mx_handle_close(auth);
    return result < 0 ? 1 : 0;
}
