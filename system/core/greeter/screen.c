#include <gui_components.h>
#include <gui_icon_resource.h>
#include <gui_theme.h>
/*
 * The login screen (greeter.h): the accounts that can have a desktop, a line for
 * the password, the keyboard layout, restart and power off. Up and Down choose the
 * account while the password is typed. authd is asked without waiting for the
 * answer: it takes its time with a wrong password.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <unistd.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_layout.h>
#include <input.h>
#include <libsys.h>
#include "../shell/wallpaper.h"
#include "greeter.h"

#define MAX_USERS   32
#define ROWS        5           // accounts seen at once
#define ROW_H       32
#define CARD_W      340
#define PAD         20
#define FIELD_H     32
#define BUTTON_W    96
#define LAYOUT_W    40
#define GAP         10
#define LIST_Y      56
#define HINT_W      200

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_CARD (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_ROW (gui_theme_default()->colors[GUI_COLOR_SELECTION])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_ERROR     0xF09090

static auth_user_t users[MAX_USERS];
static int nusers, selected, offset;

static gui_window_t *win;
static gui_redraw_t redraw;
static gui_widgets_t widgets;
static gui_renderer_t renderer;
static image_t wallpaper;
static gui_image_t background;
static gui_card_t card;
static gui_panel_t hint_box;
static gui_label_t title, message, hint;
static gui_list_view_t list;
static gui_text_field_t field;
static gui_button_t layout_button, login_button, restart_button, power_button;
static gui_box_t power_actions;
static char password[AUTH_PASSWORD_MAX];
static char layouts[GUI_TITLE_LEN + 1], layout_name[16];
static int layout, nlayouts;

static mx_handle_t auth = MX_HANDLE_INVALID;
static int checking;            // authd has a password to look at

static int needs_password(void) {
    return nusers > 0 && !(users[selected].flags & AUTH_USER_NO_PASSWORD);
}

static void say(const char *text, uint32_t color) {
    message.text = text;
    message.color = color;
    gui_widget_invalidate(&message.widget);
}

/* ------------------------------------------------------------------------- */
/* Accounts                                                                  */
/* ------------------------------------------------------------------------- */

// The parts of the card for the chosen account, and its height for the number of them
static void arrange(void) {
    int rows = nusers < 1 ? 1 : nusers > ROWS ? ROWS : nusers;
    int y = LIST_Y + rows * ROW_H + GAP;
    int inner = CARD_W - 2 * PAD, h = y + FIELD_H + GAP + FIELD_H + PAD;
    gui_widget_place(&card.widget, (gui_place_t){ GUI_CENTER(-CARD_W / 2), GUI_CENTER(-h / 2),
                                                  GUI_CENTER(CARD_W / 2), GUI_CENTER(h - h / 2) });
    gui_widget_set_bounds(&list.widget, (gui_rect_t){PAD, LIST_Y, inner, rows * ROW_H});
    int asked = needs_password();
    gui_widget_set_bounds(&field.widget, (gui_rect_t){PAD, y, inner - LAYOUT_W - GAP, FIELD_H});
    gui_widget_set_bounds(&layout_button.widget, (gui_rect_t){PAD + inner - LAYOUT_W, y, LAYOUT_W, FIELD_H});
    gui_widget_set_hidden(&field.widget, !asked);
    gui_widget_set_hidden(&layout_button.widget, !asked || nlayouts < 2);
    // Without a password the message has the place of its line
    gui_widget_set_bounds(&message.widget, asked ?
        (gui_rect_t){PAD, y + FIELD_H + GAP + (FIELD_H - 16) / 2, inner - BUTTON_W - GAP, 16} :
        (gui_rect_t){PAD, y + (FIELD_H - 16) / 2, inner, 16});
    gui_widget_set_bounds(&login_button.widget,
                          (gui_rect_t){PAD + inner - BUTTON_W, y + FIELD_H + GAP, BUTTON_W, FIELD_H});
    gui_button_set_disabled(&login_button,nusers == 0 || checking);
    gui_widget_focus(&widgets, nusers == 0 ? NULL : asked ? &field.widget : &login_button.widget);
    offset = gui_list_reveal(offset, selected, nusers, rows);
    gui_list_view_update(&list, nusers, offset, selected);
    gui_redraw_all(&redraw);
}

static void choose(int n) {
    if(checking || n < 0 || n >= nusers)
        return;
    if(n != selected)
        gui_text_field_set_text(&field, "");
    selected = n;
    say(needs_password() ? "" : "This account has no password", C_MUTED);
    arrange();
}

// Those of the system (root) have no desktop: they use the consoles
static void read_users(uint32_t uid) {
    nusers = selected = 0;
    auth_user_t u;
    for(uint32_t i = 0; nusers < MAX_USERS && auth_list(auth, i, &u) == MX_OK; i++) {
        if(u.role == AUTH_ROLE_SYSTEM)
            continue;
        if(u.uid == uid)
            selected = nusers;
        users[nusers++] = u;
    }
    choose(selected);
    if(nusers == 0) {
        say("No users: add one on a console with useradd", C_MUTED);
        arrange();
    }
}

static void paint_user(gui_renderer_t *r, gui_rect_t row, int i, int is_selected) {
    (void) is_selected;
    char initial[2] = { users[i].name[0] >= 'a' ? users[i].name[0] - 'a' + 'A' : users[i].name[0], 0 };
    gui_render_fill(r, (gui_rect_t){row.x + 6, row.y + 6, 20, 20}, C_ACCENT);
    gui_render_text(r, row.x + 12, row.y + 10, 12, initial, 0xFFFFFF, 1);
    gui_render_text(r, row.x + 36, row.y + 10, row.w - 44, users[i].name, C_TEXT, 1);
}

/* ------------------------------------------------------------------------- */
/* Logging in                                                                */
/* ------------------------------------------------------------------------- */

static void log_in(void *unused) {
    (void) unused;
    if(checking || nusers == 0)
        return;
    mx_status_t st = auth_login_start(auth, users[selected].name, password);
    gui_text_field_set_text(&field, "");        // clears the buffer
    if(st != MX_OK) {
        say(strerror(-st), C_ERROR);
        return;
    }
    checking = 1;
    gui_button_set_disabled(&login_button,1);
    gui_widget_invalidate(&login_button.widget);
    say("Checking...", C_MUTED);
}

// authd answered: 1 with the user and the subject, 0 it asks again, -1 authd is gone
static int answered(auth_user_t *user, mx_handle_t *subject) {
    mx_status_t st = auth_login_finish(auth, user, subject);
    if(st == MX_ERR_TIMED_OUT || st == MX_ERR_SHOULD_WAIT)
        return 0;
    checking = 0;
    if(st == MX_OK)
        return 1;
    if(st == MX_ERR_PEER_CLOSED)
        return -1;
    arrange();
    say(st == MX_ERR_ACCESS_DENIED ? "Wrong password" : strerror(-st), C_ERROR);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The rest of the screen                                                    */
/* ------------------------------------------------------------------------- */

static void end_system(void *how) {
    reboot((int) (intptr_t) how);
}

static void next_layout(void *unused) {
    (void) unused;
    if(nlayouts > 1)
        gui_set_keyboard_layout((layout + 1) % nlayouts);
    gui_widget_focus(&widgets, &field.widget);
}

// "EN,UA": the name of the active one, on the button
static void layout_changed(const gui_event_t *ev) {
    memcpy(layouts, ev->text, GUI_TITLE_LEN);
    layout = (int) ev->code;
    nlayouts = ev->value;
    const char *p = layouts;
    for(int i = 0; i < layout && p; i++)
        if((p = strchr(p, ',')) != NULL)
            p++;
    snprintf(layout_name, sizeof(layout_name), "%.*s", p ? (int) strcspn(p, ",") : 0, p ? p : "");
    gui_widget_set_hidden(&layout_button.widget, !needs_password() || nlayouts < 2);
    gui_widget_invalidate(&layout_button.widget);
}

static void paint(gui_window_t *w, gui_renderer_t *r) {
    (void) w;
    gui_widgets_paint(&widgets, r);
}

static void make_widgets(void) {
    gui_widgets_init(&widgets, win, &redraw);
    gui_renderer_init_software(&renderer, &win->canvas);
    gui_widget_t *root = &widgets.root;
    gui_image_init(&background, (gui_rect_t){0}, wallpaper.rgba, wallpaper.width, wallpaper.height,
                   GUI_IMAGE_COVER, C_BG);
    gui_widget_attach(root, &background.widget);
    gui_widget_place(&background.widget, (gui_place_t){ GUI_START(0), GUI_START(0), GUI_END(0), GUI_END(0) });

    gui_card_init(&card,(gui_rect_t){0});
    gui_widget_attach(root, &card.widget);
    gui_label_init(&title, (gui_rect_t){PAD, 22, CARD_W - 2 * PAD, 16}, "Log in to MyOS", C_TEXT);
    gui_widget_attach(&card.widget, &title.widget);
    gui_list_view_init(&list, ROW_H, paint_user, choose);
    list.selection = C_ROW;
    list.stripe = C_CARD;
    list.scrollbar = 1;
    list.track = C_CARD;
    list.thumb = C_LINE;
    gui_widget_attach(&card.widget, &list.widget);
    gui_text_field_init(&field, (gui_rect_t){0}, password, sizeof(password), GUI_TEXT_FIELD_PASSWORD);
    field.placeholder = "Password";
    field.activate = log_in;
    gui_widget_attach(&card.widget, &field.widget);
    gui_button_init_variant(&layout_button,(gui_rect_t){0},layout_name,GUI_BUTTON_SECONDARY,next_layout,NULL);
    gui_widget_attach(&card.widget, &layout_button.widget);
    gui_label_init(&message, (gui_rect_t){0}, "", C_MUTED);
    gui_widget_attach(&card.widget, &message.widget);
    gui_button_init_variant(&login_button,(gui_rect_t){0},"Log in",GUI_BUTTON_PRIMARY,log_in,NULL);
    gui_widget_attach(&card.widget, &login_button.widget);

    // On a panel of its own: the picture behind it can have any color
    gui_panel_init(&hint_box, C_CARD, C_CARD, 0);
    gui_widget_attach(root, &hint_box.widget);
    gui_widget_place(&hint_box.widget, (gui_place_t){ GUI_START(PAD), GUI_END(-PAD - FIELD_H), GUI_START(PAD + HINT_W), GUI_END(-PAD) });
    gui_label_init(&hint, (gui_rect_t){8, (FIELD_H - 16) / 2, HINT_W - 16, 16}, "Text consoles: Ctrl+Alt+F1", C_MUTED);
    gui_widget_attach(&hint_box.widget, &hint.widget);
    gui_button_init_variant(&restart_button,(gui_rect_t){0},"Restart",GUI_BUTTON_SECONDARY,end_system,(void *)(intptr_t)RB_AUTOBOOT);
    gui_button_set_icon(&restart_button,"refresh");
    gui_button_init_variant(&power_button,(gui_rect_t){0},"Power off",GUI_BUTTON_SECONDARY,end_system,(void *)(intptr_t)RB_POWER_OFF);
    gui_button_set_icon(&power_button,"power");
    gui_box_init(&power_actions, (gui_rect_t){0}, GUI_HORIZONTAL, 0, GAP);
    gui_widget_attach(root, &power_actions.widget);
    gui_widget_place(&power_actions.widget, (gui_place_t){GUI_END(-PAD - GAP - 2 * BUTTON_W),
                           GUI_END(-PAD - FIELD_H), GUI_END(-PAD), GUI_END(-PAD)});
    gui_widget_attach(&power_actions.widget, &restart_button.widget);
    gui_widget_attach(&power_actions.widget, &power_button.widget);
}

static void event(gui_event_t *ev) {
    if(ev->type == GUI_LAYOUT) {
        layout_changed(ev);
        return;
    }
    if(ev->win != win->id)
        return;
    if(ev->type == GUI_RESIZE) {
        if(gui_resize(win, ev->w, ev->h) == 0)
            gui_widgets_layout(&widgets);
        return;
    }
    if(gui_widgets_event(&widgets, ev))
        return;
    if(ev->type == GUI_KEY && ev->value && (ev->code == KC_UP || ev->code == KC_DOWN)) {
        choose(selected + (ev->code == KC_UP ? -1 : 1));
    } else if(ev->type == GUI_WHEEL) {
        offset = gui_list_scroll((int64_t) offset - ev->value, nusers,
                                 gui_list_rows(list.widget.bounds.h, ROW_H));
        gui_list_view_update(&list, nusers, offset, selected);
        gui_widget_invalidate(&list.widget);
    }
}

/**
 * An event that tells of changes in the directory of the accounts: users can be
 * added and renamed on a console meanwhile. The subscription lives as long as *dir
 */
static mx_handle_t watch_accounts(mx_handle_t *dir) {
    mx_handle_t changed = MX_HANDLE_INVALID;
    *dir = MX_HANDLE_INVALID;
    int fd = open("/config/authd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if(fd < 0)
        return changed;
    if(mx_event_create(0, &changed) == MX_OK && mx_handle_from_fd(fd, MX_RIGHT_SAME_RIGHTS, dir) == MX_OK)
        mx_event_subscribe(changed, *dir, MX_SIGNAL_CHANGED, MX_SIGNAL_SIGNALED);
    close(fd);
    return changed;
}

static int run(uint32_t first, auth_user_t *user, mx_handle_t *subject) {
    int w, h;
    mx_handle_t dir;
    gui_screen_size(&w, &h);
    // Not a desktop surface: that one never has the keyboard
    win = gui_create("Log in", w, h, GUI_FLAG_NODECOR | GUI_FLAG_NORESIZE);
    if(win == NULL) {
        fprintf(stderr, "greeter: no window: %s\n", strerror(errno));
        return -1;
    }
    gui_set_fullscreen(win, 1);
    gui_watch_windows(1);           // for GUI_LAYOUT
    make_widgets();
    mx_handle_t changed = watch_accounts(&dir);     // before the first look
    read_users(first);
    int r = 0;
    while(r == 0) {
        gui_redraw_render(&redraw, win, &renderer, paint);
        mx_waitset_t ws;
        mx_wait_result_t res[3];
        uint32_t n = 0;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, gui_handle(), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        mx_waitset_add(&ws, auth, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        if(changed != MX_HANDLE_INVALID && !checking)
            mx_waitset_add(&ws, changed, MX_SIGNAL_SIGNALED, 1);
        mx_waitset_wait(&ws, gui_pending() ? 0 : MX_TIME_INFINITE, res, 3, &n);
        for(uint32_t i = 0; i < n; i++) {
            if(res[i].cookie == 1) {
                mx_object_signal(changed, MX_SIGNAL_SIGNALED, 0);
                read_users(nusers > 0 ? users[selected].uid : first);
            }
        }
        gui_event_t ev;
        int got;
        while(r == 0 && (got = gui_event(&ev, 0)) != 0) {
            if(got < 0)
                r = -1;
            else
                event(&ev);
        }
        if(r == 0 && checking)
            r = answered(user, subject);
        else if(r == 0 && mx_object_wait_one(auth, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK)
            r = -1;
    }
    while(widgets.root.children)
        gui_widget_detach(widgets.root.children);
    gui_renderer_destroy(&renderer);
    mx_handle_close(dir);
    mx_handle_close(changed);
    return r;
}

int screen_login(mx_handle_t gui, uint32_t first, auth_user_t *user, mx_handle_t *subject) {
    int r = -1;
    checking = 0;
    offset = 0;
    redraw = (gui_redraw_t){ .full = 1 };
    wallpaper_load(&wallpaper);         // while the compositor starts: it takes a moment
    if(gui_connect_over(gui) < 0) {
        fprintf(stderr, "greeter: no compositor: %s\n", strerror(errno));
        image_free(&wallpaper);
        return -1;
    }
    if(auth_connect(MX_HANDLE_INVALID, MX_SEC(15), &auth) == MX_OK) {
        r = run(first, user, subject);
        mx_handle_close(auth);
        auth = MX_HANDLE_INVALID;
    }
    image_free(&wallpaper);
    explicit_bzero(password, sizeof(password));
    gui_disconnect();
    return r < 0 ? -1 : 0;
}
