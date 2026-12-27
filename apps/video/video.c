/*
 * video: the video player (libgui widgets, FFmpeg's libraries).
 *
 * video [file]. Every start has its own window.
 *
 * This file is the window and what the user can do. player.c plays (with
 * player_video.c, player_audio.c and subtitles.c), picture.c makes frames ready for the
 * screen, view.c draws, folder.c knows the files beside the one that is played.
 *
 * The volume and the places where long films were left are in $HOME/.video.cfg.
 */

#include "folder.h"
#include "player.h"
#include "view.h"

#include <errno.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_drag.h>
#include <gui_file_dialog.h>
#include <gui_menubar.h>
#include <gui_symbols.h>
#include <input.h>
#include <libavutil/log.h>
#include <libsys.h>
#include <myos.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <audio_stream.h>

#define BAR_H       46
#define FRAME_H     (GUI_MENUBAR_HEIGHT + BAR_H)    /* of the window without the picture */
#define NARROW      620         /* below this there is no room for the volume */
#define SKIP_MS     5000
#define LONG_SKIP_MS 60000
#define HIDE_MS     2500        /* the controls over the full screen */
#define NOTICE_MS   1500
#define DOUBLE_MS   300
#define PLACES      30          /* films whose place is remembered */
#define PLACE_LENGTH_MS 300000  /* only of films this long */
#define PLACE_EDGE_MS 30000     /* and not of their first and last moments */

enum {
    CMD_OPEN = 1, CMD_OPEN_SUBTITLES, CMD_NEXT, CMD_PREVIOUS, CMD_QUIT,
    CMD_PLAY, CMD_FORWARD, CMD_BACK, CMD_LONG_FORWARD, CMD_LONG_BACK, CMD_RESTART,
    CMD_LOUDER, CMD_QUIETER, CMD_MUTE, CMD_FULLSCREEN, CMD_FIT,
    CMD_NO_SUBTITLES,
    CMD_SUBTITLES,                              /* + the track */
    CMD_AUDIO = CMD_SUBTITLES + TRACKS_MAX,     /* + the track */
};

static gui_window_t *win;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static screen_t screen;
static bar_t bar;
static gui_slider_t position, loudness;
static gui_label_t time_label;
static gui_tool_button_t play_button, subtitle_button, mute_button, full_button;
static char time_text[48];

static mx_handle_t wake;
static volatile sig_atomic_t done;

static player_t *player;
static player_status_t status;
static char *path;              /* of the file that is played, NULL: none */
static int greeted;             /* the window got the size of the picture */
static int silent;              /* there is no device for the sound */
static unsigned picture_serial;
static subtitle_view_t subtitles;
static mx_duration_t next_picture = MX_TIME_INFINITE;

static int volume = 80, muted;
static int fullscreen, maximized, minimized, controls = 1;
static unsigned long moved;             /* when the pointer did */
static unsigned long notice_until, click_at;

/* --- Places in films ------------------------------------------------------ */

typedef struct {
    char *path;
    int64_t ms;
} place_t;

static place_t places[PLACES];          /* the newest first */

static int find_place(const char *of) {
    for(int i = 0; i < PLACES; i++)
        if(places[i].path && !strcmp(places[i].path, of))
            return i;
    return -1;
}

static void set_place(const char *of, int64_t ms) {
    int i = find_place(of);
    if(i < 0)
        i = PLACES - 1;
    char *copy = ms > 0 ? strdup(of) : NULL;
    free(places[i].path);
    if(copy) {
        memmove(places + 1, places, sizeof(places[0]) * (size_t)i);
        places[0] = (place_t){ copy, ms };
    } else {
        memmove(places + i, places + i + 1, sizeof(places[0]) * (size_t)(PLACES - 1 - i));
        places[PLACES - 1] = (place_t){0};
    }
}

static FILE *open_settings(const char *mode) {
    char name[512];
    const char *home = getenv("HOME");
    if(!home || home[0] != '/' || snprintf(name, sizeof(name), "%s/.video.cfg", home) >= (int)sizeof(name))
        return NULL;
    return fopen(name, mode);
}

static void load_settings(void) {
    char line[1200];
    FILE *f = open_settings("r");
    int count = 0;
    while(f && fgets(line, sizeof(line), f)) {
        char *value = strchr(line, '='), *end;
        if(!value)
            continue;
        *value++ = 0;
        value[strcspn(value, "\n")] = 0;
        long long n = strtoll(value, &end, 10);
        if(!strcmp(line, "volume"))
            volume = n < 0 ? 0 : n > 100 ? 100 : (int)n;
        else if(!strcmp(line, "muted"))
            muted = n != 0;
        else if(!strcmp(line, "place") && *end == ' ' && count < PLACES)
            places[count++] = (place_t){ strdup(end + 1), n };
    }
    if(f)
        fclose(f);
}

static void save_settings(void) {
    FILE *f = open_settings("w");
    if(!f)
        return;
    fprintf(f, "volume=%d\nmuted=%d\n", volume, muted);
    for(int i = 0; i < PLACES; i++)
        if(places[i].path)
            fprintf(f, "place=%lld %s\n", (long long)places[i].ms, places[i].path);
    fclose(f);
}

/* --- Playing -------------------------------------------------------------- */

static void format_time(char *out, size_t size, int64_t ms) {
    int s = (int)(ms / 1000);
    if(s >= 3600)
        snprintf(out, size, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, size, "%d:%02d", s / 60, s % 60);
}

static void show_notice(const char *text) {
    snprintf(screen.notice, sizeof(screen.notice), "%s", text);
    notice_until = ticks() + NOTICE_MS;
    gui_widget_invalidate(&screen.widget);
}

static void show_message(int bad, const char *text) {
    if(!strcmp(screen.message, text) && screen.message_bad == bad)
        return;
    snprintf(screen.message, sizeof(screen.message), "%s", text);
    screen.message_bad = bad;
    gui_widget_invalidate(&screen.widget);
}

static unsigned stream_volume(void) {
    /* Squared: equal steps of the slider sound about equal */
    return muted ? 0 : (unsigned)(volume * volume) * AUDIO_STREAM_VOLUME_MAX / 10000;
}

static void close_file(void) {
    if(!player)
        return;
    int64_t at = status.position_ms, length = status.length_ms;
    if(status.opened && length >= PLACE_LENGTH_MS)
        set_place(path, !status.ended && at > PLACE_EDGE_MS && at < length - PLACE_EDGE_MS ? at : 0);
    screen.picture = NULL;
    player_close(player);
    player = NULL;
    subtitle_view_free(&subtitles);
    free(path);
    path = NULL;
    memset(&status, 0, sizeof(status));
    picture_serial = 0;
    next_picture = MX_TIME_INFINITE;
}

static void set_area(void) {
    gui_rect_t r = gui_widget_window_bounds(&screen.widget);
    if(player)
        player_set_area(player, r.w, r.h);
}

static const char *file_name(const char *of) {
    const char *slash = strrchr(of, '/');
    return slash ? slash + 1 : of;
}

/* Takes file */
static void open_file(char *file) {
    char title[GUI_TITLE_LEN];
    close_file();
    path = file;
    int place = find_place(path);
    player = player_open(path, place >= 0 ? places[place].ms : 0, 0, stream_volume(), wake);
    if(!player)
        show_message(1, strerror(errno));
    greeted = 0;
    if(place >= 0) {
        char text[64], at[16];
        format_time(at, sizeof(at), places[place].ms);
        snprintf(text, sizeof(text), "Goes on from %s", at);
        show_notice(text);
    }
    set_area();
    snprintf(title, sizeof(title), "%.*s - Video Player", GUI_TITLE_LEN - 18, file_name(path));
    gui_set_title(win, title);
    gui_widget_invalidate(&screen.widget);
}

static void open_dialog(void);

static void play_pause(void) {
    if(player && !status.failed)
        player_pause(player, !status.paused);
    else if(!player)
        open_dialog();
}

static void seek_to(int64_t ms, int exact) {
    if(!player || !status.length_ms)
        return;
    ms = ms < 0 ? 0 : ms > status.length_ms ? status.length_ms : ms;
    player_seek(player, ms, exact);
    status.position_ms = ms;
}

static void skip(int64_t ms) {
    if(!player || !status.length_ms)
        return;
    seek_to(status.position_ms + ms, 1);
    if(!controls) {
        char at[16], length[16], text[40];
        format_time(at, sizeof(at), status.position_ms);
        format_time(length, sizeof(length), status.length_ms);
        snprintf(text, sizeof(text), "%s / %s", at, length);
        show_notice(text);
    }
}

static void step_file(int direction) {
    char *next = path ? folder_step(path, direction) : NULL;
    if(next)
        open_file(next);
    else
        show_notice(direction > 0 ? "No more videos in this folder" : "This is the first video in the folder");
}

static void apply_volume(void) {
    char text[32];
    if(player)
        player_set_volume(player, stream_volume());
    gui_slider_set(&loudness, volume);
    gui_tool_button_set(&mute_button, muted || !volume ? GUI_SYMBOL_MUTE : GUI_SYMBOL_VOLUME, 0);
    snprintf(text, sizeof(text), muted ? "Sound off" : "Volume %d%%", volume);
    show_notice(text);
}

static void set_volume(int to) {
    volume = to < 0 ? 0 : to > 100 ? 100 : to;
    muted = 0;
    apply_volume();
}

static void toggle_mute(void) {
    muted = !muted;
    apply_volume();
}

static void select_track(int kind, int index) {
    char text[TRACK_NAME + 16];
    if(!player || index >= status.tracks[kind])
        return;
    player_select(player, kind, index);
    snprintf(text, sizeof(text), "%s: %s", kind == TRACK_AUDIO ? "Sound" : "Subtitles",
             index < 0 ? "off" : status.track[kind][index].name);
    show_notice(text);
}

static void next_track(int kind) {
    int n = status.tracks[kind], next = status.selected[kind] + 1;
    if(!n)
        show_notice(kind == TRACK_AUDIO ? "There is no sound in this file" : "There are no subtitles");
    else
        select_track(kind, next < n ? next : kind == TRACK_AUDIO ? 0 : -1);
}

/* --- Files ---------------------------------------------------------------- */

static void video_chosen(const char *file, void *data) {
    (void)data;
    char *copy = file ? strdup(file) : NULL;
    if(copy)
        open_file(copy);
}

static void subtitles_chosen(const char *file, void *data) {
    (void)data;
    if(file && player && player_add_subtitles(player, file) < 0)
        show_notice("There are no subtitles in this file");
}

static void open_dropped(const char *file) {
    if(path && folder_is_subtitles(file))
        subtitles_chosen(file, NULL);
    else
        video_chosen(file, NULL);
}

static int window_drag(gui_widget_t *widget, const gui_event_t *ev) {
    (void)widget;
    return gui_drag_open(ev, open_dropped);
}

static void open_dialog(void) {
    static const gui_file_filter_t filters[] = { { "Videos", folder_videos }, { "All files", "*" } };
    gui_file_dialog_t d = { .mode = GUI_FILE_OPEN, .title = "Open Video", .path = path,
                            .filters = filters, .filter_count = 2 };
    if(gui_file_dialog_open(win, &d, video_chosen, NULL) < 0)
        show_notice(strerror(errno));
}

static void open_subtitles(void) {
    static const gui_file_filter_t filters[] = { { "Subtitles", folder_subtitles }, { "All files", "*" } };
    gui_file_dialog_t d = { .mode = GUI_FILE_OPEN, .title = "Open Subtitles", .path = path,
                            .filters = filters, .filter_count = 2 };
    if(gui_file_dialog_open(win, &d, subtitles_chosen, NULL) < 0)
        show_notice(strerror(errno));
}

/* --- The window's shape --------------------------------------------------- */

static void place(gui_widget_t *w, gui_edge_t left, gui_edge_t top, gui_edge_t right, gui_edge_t bottom) {
    gui_widget_place(w, (gui_place_t){ left, top, right, bottom });
}

/* The places of everything, after a change of the size or to the full screen */
static void lay_out(void) {
    int wide = win->canvas.width >= NARROW, volume_w = wide ? 118 : 0;
    gui_widgets_layout(&widgets);
    gui_widget_set_hidden(&menubar.widget, fullscreen);
    gui_widget_set_hidden(&bar.widget, !controls);
    gui_widget_set_hidden(&loudness.widget, !wide);
    bar.over = fullscreen;
    screen.covered = fullscreen && controls ? BAR_H : 0;
    place(&screen.widget, GUI_START(0), GUI_START(fullscreen ? 0 : GUI_MENUBAR_HEIGHT), GUI_END(0),
          GUI_END(fullscreen ? 0 : -BAR_H));
    place(&position.widget, GUI_START(176), GUI_CENTER(-10), GUI_END(-128 - volume_w), GUI_CENTER(10));
    place(&subtitle_button.widget, GUI_END(-116 - volume_w), GUI_CENTER(-16), GUI_END(-84 - volume_w), GUI_CENTER(16));
    place(&mute_button.widget, GUI_END(-80 - volume_w), GUI_CENTER(-16), GUI_END(-48 - volume_w), GUI_CENTER(16));
    gui_redraw_all(&redraw);
    set_area();
}

static void show_controls(int on) {
    if(on == controls)
        return;
    controls = on;
    gui_show_pointer(win, on);
    lay_out();
}

static void set_fullscreen(int on) {
    gui_set_fullscreen(win, on);        /* GUI_STATE says when it is */
}

static void toggle_fullscreen(void) {
    set_fullscreen(!fullscreen);
}

/* The window as large as the picture, or as the screen allows */
static void fit_window(void) {
    int screen_w, screen_h, w = status.width, h = status.height;
    if(fullscreen || maximized || w <= 0 || h <= 0)
        return;
    gui_screen_size(&screen_w, &screen_h);
    int most_w = screen_w * 85 / 100, most_h = screen_h * 80 / 100 - FRAME_H;
    if(w > most_w || h > most_h)
        picture_fit(w, h, most_w, most_h, &w, &h);
    else if(w < 480 && h < 360)
        picture_fit(w, h, 480, 360, &w, &h);
    w = w < 400 ? 400 : w;
    if(gui_resize(win, w, h + FRAME_H) == 0)
        lay_out();
}

/* --- Menus ---------------------------------------------------------------- */

static const gui_menu_item_t file_menu[] = {
    {"&Open...", "Ctrl+O", CMD_OPEN, 0},
    {"Open &Subtitles...", NULL, CMD_OPEN_SUBTITLES, 0},
    GUI_MENU_SEP,
    {"&Next in the Folder", "PgDn", CMD_NEXT, 0},
    {"&Previous in the Folder", "PgUp", CMD_PREVIOUS, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", CMD_QUIT, 0},
};
static const gui_menu_item_t playback_menu[] = {
    {"&Play / Pause", "Space", CMD_PLAY, 0},
    {"5 Seconds &Forward", "Right", CMD_FORWARD, 0},
    {"5 Seconds &Back", "Left", CMD_BACK, 0},
    {"1 &Minute Forward", "Ctrl+Right", CMD_LONG_FORWARD, 0},
    {"1 Minute Ba&ck", "Ctrl+Left", CMD_LONG_BACK, 0},
    {"From the B&eginning", "Home", CMD_RESTART, 0},
};
static const gui_menu_item_t view_menu[] = {
    {"&Full Screen", "F11", CMD_FULLSCREEN, 0},
    {"Window as Large as the &Picture", NULL, CMD_FIT, 0},
};
/* These two get their tracks when a file is open */
static gui_menu_item_t audio_menu[GUI_MENU_MAX_ITEMS], subtitle_menu[GUI_MENU_MAX_ITEMS];
static gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&Playback", playback_menu),
    {"&Audio", audio_menu, 0},
    {"&Subtitles", subtitle_menu, 0},
    GUI_MENUBAR_MENU("&View", view_menu),
};
#define MENU_COUNT ((int)(sizeof(menus) / sizeof(menus[0])))

static void add_item(gui_menubar_menu_t *menu, const char *label, const char *shortcut, int id, unsigned flags) {
    if(menu->count < GUI_MENU_MAX_ITEMS)
        ((gui_menu_item_t *)menu->items)[menu->count++] = (gui_menu_item_t){ label, shortcut, id, flags };
}

static void fill_menus(void) {
    gui_menubar_menu_t *audio = &menus[2], *text = &menus[3];
    audio->count = text->count = 0;
    for(int i = 0; i < status.tracks[TRACK_AUDIO]; i++)
        add_item(audio, status.track[TRACK_AUDIO][i].name, NULL, CMD_AUDIO + i, 0);
    if(audio->count)
        add_item(audio, NULL, NULL, 0, GUI_MENU_SEPARATOR);
    add_item(audio, "&Louder", "Up", CMD_LOUDER, 0);
    add_item(audio, "&Quieter", "Down", CMD_QUIETER, 0);
    add_item(audio, "&Mute", "M", CMD_MUTE, 0);
    add_item(text, "&Off", NULL, CMD_NO_SUBTITLES, 0);
    for(int i = 0; i < status.tracks[TRACK_SUBTITLES]; i++)
        add_item(text, status.track[TRACK_SUBTITLES][i].name, NULL, CMD_SUBTITLES + i, 0);
    add_item(text, NULL, NULL, 0, GUI_MENU_SEPARATOR);
    add_item(text, "Open a &File...", NULL, CMD_OPEN_SUBTITLES, 0);
}

static void command(int id, void *data) {
    (void)data;
    switch(id) {
    case CMD_OPEN: open_dialog(); break;
    case CMD_OPEN_SUBTITLES: open_subtitles(); break;
    case CMD_NEXT: step_file(1); break;
    case CMD_PREVIOUS: step_file(-1); break;
    case CMD_QUIT: done = 1; break;
    case CMD_PLAY: play_pause(); break;
    case CMD_FORWARD: skip(SKIP_MS); break;
    case CMD_BACK: skip(-SKIP_MS); break;
    case CMD_LONG_FORWARD: skip(LONG_SKIP_MS); break;
    case CMD_LONG_BACK: skip(-LONG_SKIP_MS); break;
    case CMD_RESTART: seek_to(0, 1); break;
    case CMD_LOUDER: set_volume(volume + 5); break;
    case CMD_QUIETER: set_volume(volume - 5); break;
    case CMD_MUTE: toggle_mute(); break;
    case CMD_FULLSCREEN: toggle_fullscreen(); break;
    case CMD_FIT: fit_window(); break;
    case CMD_NO_SUBTITLES: select_track(TRACK_SUBTITLES, -1); break;
    default:
        if(id >= CMD_AUDIO)
            select_track(TRACK_AUDIO, id - CMD_AUDIO);
        else
            select_track(TRACK_SUBTITLES, id - CMD_SUBTITLES);
    }
}

static unsigned command_state(int id, void *data) {
    (void)data;
    int on = 0, off = 0, playing = player && status.opened && !status.failed;
    if(id >= CMD_AUDIO)
        on = id - CMD_AUDIO == status.selected[TRACK_AUDIO];
    else if(id >= CMD_NO_SUBTITLES)
        on = id - CMD_SUBTITLES == (playing ? status.selected[TRACK_SUBTITLES] : -1);
    else if(id == CMD_MUTE)
        on = muted;
    else if(id == CMD_FULLSCREEN)
        on = fullscreen;
    else if(id == CMD_NEXT || id == CMD_PREVIOUS)
        off = !path;
    else if(id == CMD_OPEN_SUBTITLES)
        off = !playing;
    else if(id >= CMD_FORWARD && id <= CMD_RESTART)
        off = !playing || !status.length_ms;
    else if(id == CMD_FIT)
        off = fullscreen || maximized || !status.width;
    return (on ? GUI_MENU_CHECKED : 0) | (off ? GUI_MENU_DISABLED : 0);
}

static void open_menu(const gui_menubar_menu_t *menu, int x, int y) {
    gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    for(int i = 0; i < menu->count; i++) {
        items[i] = menu->items[i];
        if(!(items[i].flags & GUI_MENU_SEPARATOR))
            items[i].flags |= command_state(items[i].id, NULL);
    }
    gui_menu_open(win, x, y, items, menu->count, command, NULL);
}

static void subtitle_button_pressed(void) {
    gui_rect_t r = gui_widget_window_bounds(&subtitle_button.widget);
    open_menu(&menus[3], r.x, r.y - 30 - 24 * menus[3].count);
}

/* The right button: the way to the tracks when the menu bar is hidden */
static int window_menu(gui_widget_t *widget, int x, int y) {
    static gui_menu_item_t items[GUI_MENU_MAX_ITEMS];
    gui_menubar_menu_t menu = { NULL, items, 0 };
    (void)widget;
    add_item(&menu, "&Play / Pause", "Space", CMD_PLAY, 0);
    add_item(&menu, "&Full Screen", "F11", CMD_FULLSCREEN, 0);
    for(int m = 2; m < 4; m++) {
        add_item(&menu, NULL, NULL, 0, GUI_MENU_SEPARATOR);
        for(int i = 0; i < menus[m].count; i++) {
            const gui_menu_item_t *item = &menus[m].items[i];
            if(item->flags & GUI_MENU_SEPARATOR)
                break;
            if(item->id == CMD_LOUDER)
                break;
            add_item(&menu, item->id == CMD_NO_SUBTITLES ? "No &Subtitles" : item->label, NULL, item->id, 0);
        }
    }
    add_item(&menu, NULL, NULL, 0, GUI_MENU_SEPARATOR);
    add_item(&menu, "&Open...", "Ctrl+O", CMD_OPEN, 0);
    open_menu(&menu, x, y);
    return 1;
}

/* --- Widgets -------------------------------------------------------------- */

static void position_changed(gui_slider_t *slider, int final) {
    /* While it is dragged the picture follows, as fast as the file can be read */
    if(final || !status.seeking)
        seek_to(slider->value, final);
}

static void loudness_changed(gui_slider_t *slider, int final) {
    (void)final;
    set_volume(slider->value);
}

/* On the picture: a click pauses, two make it as large as the screen */
static int screen_pressed(const gui_event_t *ev) {
    if(ev->type == GUI_WHEEL) {
        set_volume(volume + (ev->value > 0 ? 5 : -5));
        return 1;
    }
    if(ev->type != GUI_BUTTON || ev->code != BTN_LEFT || !ev->value)
        return 0;
    if(click_at) {
        click_at = 0;
        toggle_fullscreen();
    } else {
        click_at = ticks() + DOUBLE_MS;
    }
    return 1;
}

static void add_button(gui_tool_button_t *b, gui_symbol_t symbol, int size, void (*activate)(void)) {
    gui_tool_button_init(b, symbol, size, NULL, activate);
    gui_widget_attach(&bar.widget, &b->widget);
}

static void create_widgets(void) {
    gui_widgets_init(&widgets, win, &redraw);
    widgets.root.context_menu = window_menu;
    widgets.root.drag = window_drag;
    screen_init(&screen, screen_pressed);
    screen.subtitles = &subtitles;
    gui_widget_attach(&widgets.root, &screen.widget);
    gui_menubar_init(&menubar, menus, MENU_COUNT, command, NULL);
    menubar.state = command_state;
    gui_widget_attach(&widgets.root, &menubar.widget);
    place(&menubar.widget, GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(GUI_MENUBAR_HEIGHT));

    bar_init(&bar);
    gui_widget_attach(&widgets.root, &bar.widget);
    place(&bar.widget, GUI_START(0), GUI_END(-BAR_H), GUI_END(0), GUI_END(0));
    add_button(&play_button, GUI_SYMBOL_PLAY, 16, play_pause);
    play_button.primary = 1;
    place(&play_button.widget, GUI_START(10), GUI_CENTER(-17), GUI_START(44), GUI_CENTER(17));
    gui_label_init(&time_label, (gui_rect_t){0}, time_text, C_TEXT);
    gui_widget_attach(&bar.widget, &time_label.widget);
    place(&time_label.widget, GUI_START(56), GUI_CENTER(-8), GUI_START(172), GUI_CENTER(8));
    gui_slider_init(&position, 0, SKIP_MS, position_changed, NULL);
    position.disabled = 1;
    gui_widget_attach(&bar.widget, &position.widget);
    add_button(&subtitle_button, GUI_SYMBOL_SUBTITLES, 20, subtitle_button_pressed);
    add_button(&mute_button, GUI_SYMBOL_VOLUME, 20, toggle_mute);
    gui_slider_init(&loudness, 100, 5, loudness_changed, NULL);
    gui_widget_attach(&bar.widget, &loudness.widget);
    place(&loudness.widget, GUI_END(-160), GUI_CENTER(-10), GUI_END(-52), GUI_CENTER(10));
    add_button(&full_button, GUI_SYMBOL_FULLSCREEN, 18, toggle_fullscreen);
    place(&full_button.widget, GUI_END(-42), GUI_CENTER(-16), GUI_END(-10), GUI_CENTER(16));
    lay_out();
}

static void draw(gui_window_t *w, gui_renderer_t *renderer) {
    (void)w;
    gui_widgets_paint(&widgets, renderer);
}

/* --- What changes by itself ----------------------------------------------- */

static void just_opened(void) {
    greeted = 1;
    char *file;
    for(int i = 0; (file = folder_subtitles_for(path, i)); i++) {
        player_add_subtitles(player, file);
        free(file);
    }
    player_status(player, &status);
    if(status.error[0])
        show_notice(status.error);
    screen.note = !status.width && !status.failed;
    if(status.width)
        fit_window();
    gui_widget_invalidate(&screen.widget);
}

static void update_bar(void) {
    char text[sizeof(time_text)] = "", at[16], length[16];
    int max = (int)status.length_ms, off = !max || status.failed;
    if(position.max != max || position.disabled != off) {
        position.max = max;
        position.disabled = off;
        gui_widget_invalidate(&position.widget);
    }
    gui_slider_set(&position, (int)status.position_ms);
    if(status.opened && !status.failed) {
        format_time(at, sizeof(at), position.dragging ? position.value : status.position_ms);
        format_time(length, sizeof(length), max);
        snprintf(text, sizeof(text), max ? "%s / %s" : "%s", at, length);
    }
    if(strcmp(text, time_text)) {
        memcpy(time_text, text, sizeof(text));
        gui_widget_invalidate(&time_label.widget);
    }
    gui_tool_button_set(&play_button, player && !status.paused && !status.failed ? GUI_SYMBOL_PAUSE :
                        GUI_SYMBOL_PLAY, 0);
    gui_tool_button_set(&subtitle_button, GUI_SYMBOL_SUBTITLES, status.opened && status.selected[TRACK_SUBTITLES] >= 0);
    gui_tool_button_set(&full_button, fullscreen ? GUI_SYMBOL_WINDOW : GUI_SYMBOL_FULLSCREEN, 0);
}

static void update_picture(void) {
    const picture_t *p = player_picture(player, &next_picture);
    screen.width = status.width;
    screen.height = status.height;
    if(p && p->serial != picture_serial) {
        picture_serial = p->serial;
        if(!screen.picture)
            gui_widget_invalidate(&screen.widget);
        gui_redraw_add(&redraw, win, screen_picture_area(&screen));
    }
    screen.picture = p;
    unsigned before = subtitles.serial;
    player_subtitles(player, &subtitles);
    if(subtitles.serial != before)
        gui_widget_invalidate(&screen.widget);
}

static void update(void) {
    unsigned long now = ticks();
    if(click_at && now >= click_at) {
        click_at = 0;
        play_pause();
    }
    if(screen.notice[0] && now >= notice_until) {
        screen.notice[0] = 0;
        gui_widget_invalidate(&screen.widget);
    }
    if(player) {
        player_status(player, &status);
        if(status.opened && !greeted)
            just_opened();
        if(status.no_sound && !silent)
            show_notice("The sound can't be played here");
        silent = status.no_sound;
        update_picture();
        show_message(status.failed, status.failed ? status.error : !status.opened ? "Opening..." :
                     !screen.note ? "" : status.title[0] ? status.title : file_name(path));
    } else {
        screen.note = 0;
        show_message(0, "Open a video with File > Open... (Ctrl+O) or from Files");
    }
    fill_menus();
    int hides = fullscreen && now - moved >= HIDE_MS && !position.dragging && !loudness.dragging &&
                !gui_menu_is_open() && !gui_file_dialog_is_open() &&
                !(widgets.hover && widgets.hover != &screen.widget);
    show_controls(!hides);
    update_bar();
}

/* --- Events --------------------------------------------------------------- */

static void key_event(const gui_event_t *ev) {
    /* By key, not character: the same in every layout */
    if(!ev->value || (ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)))
        return;
    switch(ev->code) {
    case KC_LEFT: skip(-SKIP_MS); return;
    case KC_RIGHT: skip(SKIP_MS); return;
    case KC_UP: set_volume(volume + 5); return;
    case KC_DOWN: set_volume(volume - 5); return;
    default: break;
    }
    if(ev->value != 1)
        return;
    switch(ev->code) {
    case KC_SPACE: play_pause(); break;
    case KC_HOME: seek_to(0, 1); break;
    case KC_PAGEUP: step_file(-1); break;
    case KC_PAGEDOWN: step_file(1); break;
    case KC_F:
    case KC_ENTER: toggle_fullscreen(); break;
    case KC_ESC:
        if(fullscreen)
            set_fullscreen(0);
        break;
    case KC_M: toggle_mute(); break;
    case KC_S: next_track(TRACK_SUBTITLES); break;
    case KC_A: next_track(TRACK_AUDIO); break;
    default: break;
    }
}

static void window_event(const gui_event_t *ev) {
    if(ev->type == GUI_CLOSE) {
        done = 1;
    } else if(ev->type == GUI_RESIZE) {
        if(gui_resize(win, ev->w, ev->h) == 0)
            lay_out();
    } else if(ev->type == GUI_STATE) {
        fullscreen = (ev->value & GUI_STATE_FULLSCREEN) != 0;
        maximized = (ev->value & GUI_STATE_MAXIMIZED) != 0;
        minimized = (ev->value & GUI_STATE_MINIMIZED) != 0;
        moved = ticks();
        lay_out();
    } else if(ev->type == GUI_KEY) {
        key_event(ev);
    }
}

static void gui_events(void) {
    gui_event_t ev;
    int r;
    while(!done && (r = gui_event(&ev, 0)) != 0) {
        if(r < 0) {
            done = 1;
            return;
        }
        if(ev.type == GUI_MOTION || ev.type == GUI_BUTTON)
            moved = ticks();
        if(gui_file_dialog_event(&ev) || gui_menubar_event(&menubar, &ev) || ev.win != win->id ||
           gui_widgets_event(&widgets, &ev)) {
            /* The arrow keys belong to the film, not to the slider used last */
            if(widgets.focus)
                gui_widget_focus(&widgets, NULL);
            continue;
        }
        window_event(&ev);
    }
}

static void terminated(int sig) {
    (void)sig;
    done = 1;
    mx_object_signal(wake, 0, MX_SIGNAL_SIGNALED);
}

static void sooner(mx_duration_t *timeout, mx_duration_t t) {
    t = t < 0 ? 0 : t;
    if(*timeout == MX_TIME_INFINITE || t < *timeout)
        *timeout = t;
}

/* Until something happens, or something is due */
static void wait_for_events(void) {
    unsigned long now = ticks(), until[] = { screen.notice[0] ? notice_until : 0, click_at,
                                             fullscreen && controls ? moved + HIDE_MS : 0 };
    mx_duration_t timeout = MX_TIME_INFINITE;
    if(next_picture != MX_TIME_INFINITE && !minimized)
        sooner(&timeout, next_picture);
    if(player && !status.paused && !status.failed)
        sooner(&timeout, MX_MSEC(100));         /* the time, subtitles, the end */
    for(int i = 0; i < 3; i++)
        if(until[i])
            sooner(&timeout, until[i] > now ? MX_MSEC(until[i] - now) : MX_MSEC(50));
    if(gui_pending())
        return;
    mx_wait_item_t items[2] = {
        { gui_handle(), MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, 0 },
        { wake, MX_SIGNAL_SIGNALED, 0, 0 },
    };
    mx_object_wait_many(items, 2, timeout);
    mx_object_signal(wake, MX_SIGNAL_SIGNALED, 0);
}

int main(int argc, char **argv) {
    av_log_set_level(AV_LOG_FATAL);
    if(gui_connect() < 0) {
        fprintf(stderr, "video: cannot connect to the compositor\n");
        return 1;
    }
    win = gui_create("Video Player", 720, 405 + FRAME_H, 0);
    if(!win || mx_event_create(0, &wake) != MX_OK) {
        fprintf(stderr, "video: %s\n", strerror(errno));
        return 1;
    }
    struct sigaction sa = { .sa_handler = terminated };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    load_settings();
    create_widgets();
    apply_volume();
    screen.notice[0] = 0;
    if(argc > 1) {
        char *file = realpath(argv[1], NULL);
        if(file || (file = strdup(argv[1])))
            open_file(file);
    }

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    while(!done) {
        update();
        gui_redraw_render(&redraw, win, &renderer, draw);
        wait_for_events();
        gui_events();
    }

    gui_file_dialog_close();
    gui_menu_close();
    gui_renderer_destroy(&renderer);
    gui_destroy(win);           /* at once; the threads may take a moment */
    gui_disconnect();
    close_file();
    save_settings();
    return 0;
}
