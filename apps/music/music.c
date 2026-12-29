#include <gui_status_bar.h>
#include <gui_theme.h>
/*
 * music: the music player (libgui widgets).
 *
 * music [file|folder|list.m3u ...]. One runs for a user: a second start hands its
 * files to the first one (music_remote.h), which is also how the media keys come.
 *
 * This file is the window and what the user can do. engine.c plays, playlist.c has
 * the tracks and reads their tags, view.c draws. Formats belong to lib/libmedia.
 *
 * Settings and the list are kept in $HOME/.music.cfg and $HOME/.music.m3u.
 */

#include "engine.h"
#include "equalizer.h"
#include "playlist.h"
#include "view.h"

#include <audio_stream.h>
#include <errno.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_drag.h>
#include <gui_file_dialog.h>
#include <gui_menubar.h>
#include <gui_table.h>
#include <gui_tooltip.h>
#include <gui_text.h>
#include <input.h>
#include <libsys.h>
#include <music_remote.h>
#include <myos.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARGIN      14
#define HEAD_H      (COVER_SIZE + 2 * MARGIN)
#define BAR_H       84
#define STATUS_H    24
#define TIME_W      64
#define SKIP_MS     5000
#define RESTART_MS  3000        /* "previous" begins the track again after this */
#define MESSAGE_MS  8000
#define SAVE_MS     3000
#define FRAME_MS    40
#define CLIENTS     8

enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE };

enum {
    CMD_OPEN = 1, CMD_FOLDER, CMD_SAVE, CMD_QUIT,
    CMD_PLAY, CMD_STOP, CMD_NEXT, CMD_PREVIOUS, CMD_FORWARD, CMD_BACK,
    CMD_SHUFFLE, CMD_REPEAT_OFF, CMD_REPEAT_ALL, CMD_REPEAT_ONE, CMD_MUTE, CMD_LOUDER, CMD_QUIETER,
    CMD_PLAY_ROW, CMD_REMOVE, CMD_UP, CMD_DOWN, CMD_SHOW, CMD_CLEAR,
    CMD_SORT,                           /* + SORT_* */
    CMD_SPECTRUM = CMD_SORT + 8,
    CMD_EQUALIZER,                      /* + the preset; the last ones */
};

static gui_window_t *win;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_panel_t header_panel, control_panel;
static gui_status_bar_t status_bar;
static now_playing_t now;
static spectrum_t spectrum;
static gui_table_t table;
static gui_tooltip_t tooltip;
static gui_model_t track_model;
static gui_selection_t track_selection;
static gui_slider_t position, loudness;
static gui_label_t elapsed_label, length_label;
static gui_tool_button_t shuffle_button, previous_button, play_button, next_button, stop_button,
                         repeat_button, mute_button;
static char elapsed_text[16], length_text[16], status_text[256];

static mx_handle_t wake, service = MX_HANDLE_INVALID, clients[CLIENTS];
static volatile sig_atomic_t done;
static int minimized;

static struct {
    int volume, muted, shuffle, repeat, equalizer, spectrum;
} settings = { .volume = 80, .spectrum = 1 };

static engine_status_t status;
static int current;             /* the track that is played or was last, 0: none */
static int current_row;         /* where it was, for when it is removed */
static unsigned info_serial;
static image_t cover;
static char message[200];
static int message_bad;
static unsigned long message_until;
static unsigned long save_at;   /* 0: nothing to save */
static int restore_row = -1;    /* a track to show once the list is read */
static int64_t restore_ms;

/* --- Messages and settings ------------------------------------------------ */

static void show_message(int bad, const char *text) {
    snprintf(message, sizeof(message), "%s", text);
    message_bad = bad;
    message_until = ticks() + MESSAGE_MS;
}

static void changed(void) {
    if(!save_at)
        save_at = ticks() + SAVE_MS;
}

static int home_path(char *out, size_t size, const char *name) {
    const char *home = getenv("HOME");
    return home && home[0] == '/' && snprintf(out, size, "%s/%s", home, name) < (int)size;
}

static void save(void) {
    char path[512];
    save_at = 0;
    if(!home_path(path, sizeof(path), ".music.cfg"))
        return;
    FILE *f = fopen(path, "w");
    if(f) {
        fprintf(f, "volume=%d\nmuted=%d\nshuffle=%d\nrepeat=%d\nequalizer=%d\nspectrum=%d\ntrack=%d\nposition=%lld\n",
                settings.volume, settings.muted, settings.shuffle, settings.repeat, settings.equalizer,
                settings.spectrum, playlist_find(current), (long long)status.position_ms);
        fclose(f);
    }
    if(home_path(path, sizeof(path), ".music.m3u"))
        playlist_save(path);
}

static int limited(long value, int max) {
    return value < 0 ? 0 : value > max ? max : (int)value;
}

static void load_settings(int restore) {
    char path[512], line[64];
    if(!home_path(path, sizeof(path), ".music.cfg"))
        return;
    int presets = 0;
    while(equalizer_name(presets))
        presets++;
    FILE *f = fopen(path, "r");
    while(f && fgets(line, sizeof(line), f)) {
        char *value = strchr(line, '=');
        if(!value)
            continue;
        *value++ = 0;
        long n = strtol(value, NULL, 10);
        if(!strcmp(line, "volume")) settings.volume = limited(n, 100);
        else if(!strcmp(line, "muted")) settings.muted = n != 0;
        else if(!strcmp(line, "shuffle")) settings.shuffle = n != 0;
        else if(!strcmp(line, "repeat")) settings.repeat = limited(n, REPEAT_ONE);
        else if(!strcmp(line, "equalizer")) settings.equalizer = limited(n, presets - 1);
        else if(!strcmp(line, "spectrum")) settings.spectrum = n != 0;
        else if(!strcmp(line, "track") && restore) restore_row = (int)n;
        else if(!strcmp(line, "position") && restore) restore_ms = n;
    }
    if(f)
        fclose(f);
    if(home_path(path, sizeof(path), ".music.m3u"))
        playlist_add(path, 0);
}

/* --- Playing -------------------------------------------------------------- */

/* The engine opens the next track ahead: tell it again after every change of
 * the list, the order or the current track */
static void update_next(void) {
    int row = playlist_find(current), next;
    if(row >= 0)
        current_row = row;
    if(settings.repeat == REPEAT_ONE && row >= 0)
        next = row;
    else if(row < 0 && !settings.shuffle && current_row < playlist_count())
        next = current_row;             /* the one after a removed track took its place */
    else
        next = playlist_step(row, 1, settings.shuffle, settings.repeat == REPEAT_ALL);
    const track_t *t = playlist_at(next);
    engine_set_next(t ? t->id : 0, t ? t->path : NULL);
}

static void play_row(int row, int64_t start_ms, int paused) {
    track_t *t = playlist_at(row);
    if(!t)
        return;
    restore_row = -1;
    t->failed = 0;
    current = t->id;
    engine_play(t->id, t->path, start_ms, paused);
    update_next();
    gui_table_reveal(&table, row);
    gui_widget_invalidate(&table.widget);
    changed();
}

/* The user picked this one: when shuffled, all the others come after it */
static void choose_row(int row) {
    const track_t *t = playlist_at(row);
    if(t && settings.shuffle)
        playlist_shuffle(t->id);
    play_row(row, 0, 0);
}

static void step(int direction) {
    int row = playlist_find(current);
    if(direction < 0 && status.state != ENGINE_STOPPED && status.position_ms > RESTART_MS) {
        engine_seek(0);
        return;
    }
    if(row < 0 && direction > 0 && !settings.shuffle && current_row < playlist_count())
        play_row(current_row, 0, 0);
    else
        play_row(playlist_step(row, direction, settings.shuffle, 1), 0, status.state == ENGINE_PAUSED);
}

static void open_files(void);

static void play_pause(void) {
    if(status.state != ENGINE_STOPPED) {
        engine_pause(status.state == ENGINE_PLAYING);
        return;
    }
    int row = playlist_find(current);
    if(row < 0)
        row = table.selected >= 0 ? table.selected : playlist_step(-1, 1, settings.shuffle, 1);
    if(playlist_count())
        play_row(row, 0, 0);
    else
        open_files();
}

static void next_track(void) {
    step(1);
}

static void previous_track(void) {
    step(-1);
}

static void stop_playing(void) {
    engine_stop();
}

static void skip(int64_t ms) {
    int64_t to = status.position_ms + ms;
    if(status.state == ENGINE_STOPPED || (status.length_ms && to >= status.length_ms))
        return;
    engine_seek(to < 0 ? 0 : to);
}

static void apply_volume(void) {
    /* Squared: equal steps of the slider sound about equal */
    unsigned v = settings.muted ? 0 : (unsigned)(settings.volume * settings.volume);
    engine_set_volume(v * AUDIO_STREAM_VOLUME_MAX / 10000);
    gui_slider_set(&loudness, settings.volume);
    gui_tool_button_set(&mute_button, settings.muted || !settings.volume ? GUI_SYMBOL_MUTE : GUI_SYMBOL_VOLUME, 0);
    changed();
}

static void set_volume(int volume) {
    settings.volume = limited(volume, 100);
    settings.muted = 0;
    apply_volume();
}

static void toggle_mute(void) {
    settings.muted = !settings.muted;
    apply_volume();
}

static void order_changed(void) {
    gui_tool_button_set(&shuffle_button, GUI_SYMBOL_SHUFFLE, settings.shuffle);
    gui_tool_button_set(&repeat_button, settings.repeat == REPEAT_ONE ? GUI_SYMBOL_REPEAT_ONE : GUI_SYMBOL_REPEAT,
                        settings.repeat != REPEAT_OFF);
    repeat_button.hint = settings.repeat == REPEAT_ONE ? "Repeat: this track (R)" :
                         settings.repeat == REPEAT_ALL ? "Repeat: the whole list (R)" : "Repeat: off (R)";
    update_next();
    changed();
}

static void toggle_shuffle(void) {
    settings.shuffle = !settings.shuffle;
    if(settings.shuffle)
        playlist_shuffle(current);
    order_changed();
}

static void cycle_repeat(void) {
    settings.repeat = (settings.repeat + 1) % 3;
    order_changed();
}

/* --- The list ------------------------------------------------------------- */

static void list_changed(void) {
    gui_model_reset(&track_model, playlist_count());
    update_next();
    changed();
}

static void remove_row(void) {
    int row = table.selected;
    if(row < 0)
        return;
    current_row = playlist_find(current);
    if(current_row < 0 || row < current_row)
        current_row = row;
    playlist_remove(row);
    list_changed();
}

static void move_row(int by) {
    int to = table.selected + by;
    if(table.selected < 0 || to < 0 || to >= playlist_count())
        return;
    playlist_move(table.selected, to);
    table.sort_column = -1;
    list_changed();
}

static void sort_list(int column, int descending) {
    playlist_sort(column, descending);
    list_changed();
}

static const int sort_columns[] = { SORT_PATH, SORT_TITLE, SORT_ARTIST, SORT_ALBUM, SORT_LENGTH };

static void header_clicked(gui_table_t *t, int column) {
    sort_list(sort_columns[column], t->sort_descending);
}

static void row_activated(gui_table_t *t, int row) {
    (void)t;
    choose_row(row);
}

static void clear_list(void) {
    engine_stop();
    playlist_clear();
    current = current_row = 0;
    table.sort_column = -1;
    list_changed();
}

static void format_time(char *out, size_t size, int64_t ms) {
    int s = (int)(ms / 1000);
    if(s >= 3600)
        snprintf(out, size, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, size, "%d:%02d", s / 60, s % 60);
}

static uint64_t track_id(void *data, int row) {
    (void)data;
    const track_t *t = playlist_at(row);
    return t ? (uint64_t)(unsigned)t->id : 0;
}

static void table_cell(void *data, int row, int column, char *buf, size_t size, uint32_t *color) {
    (void)data;
    const track_t *t = playlist_at(row);
    if(!t)
        return;
    if(t->failed)
        *color = C_RED;
    else if(t->id == current)
        *color = C_ACCENT;
    else if(column != 1)
        *color = C_MUTED;
    if(column == 0)
        snprintf(buf, size, "%d", row + 1);
    else if(column == 1)
        snprintf(buf, size, "%s", t->title);
    else if(column == 2)
        snprintf(buf, size, "%s", t->artist);
    else if(column == 3)
        snprintf(buf, size, "%s", t->album);
    else if(t->length_ms)
        format_time(buf, size, t->length_ms);
}

static const gui_table_column_t columns[] = {
    { "#", 48, GUI_ALIGN_LEFT },
    { "Title", 0, GUI_ALIGN_LEFT },
    { "Artist", 0, GUI_ALIGN_LEFT },
    { "Album", 0, GUI_ALIGN_LEFT },
    { "Length", 72, GUI_ALIGN_RIGHT },
};

/* --- Files ---------------------------------------------------------------- */

static void files_chosen(const char *path, void *play) {
    if(path)
        playlist_add(path, play != NULL);
}

/* The first one is played when there was nothing to play. */
static void open_dropped(const char *path) {
    playlist_add(path, playlist_count() == 0);
}

static int window_drag(gui_widget_t *widget, const gui_event_t *ev) {
    (void)widget;
    return gui_drag_open(ev, open_dropped);
}

static void show_dialog(const gui_file_dialog_t *d, gui_file_dialog_done_t chosen) {
    static int play = 1;
    if(gui_file_dialog_open_auto(win, d, chosen, &play) < 0)
        show_message(1, strerror(errno));
}

/* "All music" out of the patterns of every format, then each alone */
static void open_files(void) {
    static char all[256];
    static gui_file_filter_t filters[16];
    static int count;
    if(!count) {
        filters[count++] = (gui_file_filter_t){ "Music and playlists", all };
        for(int i = 0; media_format_name(i) && count < 14; i++) {
            strncat(all, media_format_patterns(i), sizeof(all) - strlen(all) - 1);
            strncat(all, ";", sizeof(all) - strlen(all) - 1);
            filters[count++] = (gui_file_filter_t){ media_format_name(i), media_format_patterns(i) };
        }
        strncat(all, "*.m3u;*.m3u8", sizeof(all) - strlen(all) - 1);
        filters[count++] = (gui_file_filter_t){ "Playlists", "*.m3u;*.m3u8" };
        filters[count++] = (gui_file_filter_t){ "All files", "*" };
    }
    gui_file_dialog_t d = { .mode = GUI_FILE_OPEN, .title = "Open Music", .filters = filters,
                            .filter_count = count };
    show_dialog(&d, files_chosen);
}

static void open_folder(void) {
    gui_file_dialog_t d = { .mode = GUI_FILE_FOLDER, .title = "Open a Folder with Music" };
    show_dialog(&d, files_chosen);
}

static void save_chosen(const char *path, void *data) {
    (void)data;
    if(!path)
        return;
    if(playlist_save(path) < 0) {
        char text[sizeof(message)];
        snprintf(text, sizeof(text), "Cannot save the playlist: %s", strerror(errno));
        show_message(1, text);
    } else {
        show_message(0, "The playlist is saved");
    }
}

static void save_list(void) {
    static const gui_file_filter_t filters[] = { { "Playlists", "*.m3u8;*.m3u" } };
    gui_file_dialog_t d = { .mode = GUI_FILE_SAVE, .title = "Save Playlist", .name = "playlist.m3u8",
                            .filters = filters, .filter_count = 1 };
    show_dialog(&d, save_chosen);
}

/* --- Menus ---------------------------------------------------------------- */

static const gui_menu_item_t file_menu[] = {
    {"&Open Files...", "Ctrl+O", CMD_OPEN, 0},
    {"Open &Folder...", "Ctrl+Shift+O", CMD_FOLDER, 0},
    {"&Save Playlist...", "Ctrl+S", CMD_SAVE, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", CMD_QUIT, 0},
};
static const gui_menu_item_t playback_menu[] = {
    {"&Play / Pause", "Space", CMD_PLAY, 0},
    {"&Stop", NULL, CMD_STOP, 0},
    {"&Next Track", "Ctrl+Right", CMD_NEXT, 0},
    {"P&revious Track", "Ctrl+Left", CMD_PREVIOUS, 0},
    {"5 Seconds &Forward", "Right", CMD_FORWARD, 0},
    {"5 Seconds &Back", "Left", CMD_BACK, 0},
    GUI_MENU_SEP,
    {"S&huffle", "S", CMD_SHUFFLE, 0},
    {"Don't Repeat", "R", CMD_REPEAT_OFF, 0},
    {"Repeat the &List", "R", CMD_REPEAT_ALL, 0},
    {"Repeat &One Track", "R", CMD_REPEAT_ONE, 0},
    GUI_MENU_SEP,
    {"Lo&uder", "Ctrl+Up", CMD_LOUDER, 0},
    {"&Quieter", "Ctrl+Down", CMD_QUIETER, 0},
    {"&Mute", "M", CMD_MUTE, 0},
};
static const gui_menu_item_t list_menu[] = {
    {"&Play", "Enter", CMD_PLAY_ROW, 0},
    {"&Remove from the List", "Del", CMD_REMOVE, 0},
    {"Move &Up", "Alt+Up", CMD_UP, 0},
    {"Move &Down", "Alt+Down", CMD_DOWN, 0},
    GUI_MENU_SEP,
    {"&Show the Current Track", "Ctrl+J", CMD_SHOW, 0},
    {"Sort by &Title", NULL, CMD_SORT + SORT_TITLE, 0},
    {"Sort by &Artist", NULL, CMD_SORT + SORT_ARTIST, 0},
    {"Sort by A&lbum", NULL, CMD_SORT + SORT_ALBUM, 0},
    {"Sort by &File", NULL, CMD_SORT + SORT_PATH, 0},
    GUI_MENU_SEP,
    {"&Clear the List", NULL, CMD_CLEAR, 0},
};
static const gui_menu_item_t view_menu[] = {
    {"&Spectrum", NULL, CMD_SPECTRUM, 0},
};
static gui_menu_item_t equalizer_menu[GUI_MENU_MAX_ITEMS];
static gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&Playback", playback_menu),
    GUI_MENUBAR_MENU("P&laylist", list_menu),
    {"&Equalizer", equalizer_menu, 0},
    GUI_MENUBAR_MENU("&View", view_menu),
};
#define MENU_COUNT ((int)(sizeof(menus) / sizeof(menus[0])))

static void command(int id, void *data) {
    (void)data;
    if(id >= CMD_EQUALIZER) {
        settings.equalizer = id - CMD_EQUALIZER;
        engine_set_equalizer(settings.equalizer);
        changed();
        return;
    }
    switch(id) {
    case CMD_OPEN: open_files(); break;
    case CMD_FOLDER: open_folder(); break;
    case CMD_SAVE: save_list(); break;
    case CMD_QUIT: done = 1; break;
    case CMD_PLAY: play_pause(); break;
    case CMD_STOP: stop_playing(); break;
    case CMD_NEXT: step(1); break;
    case CMD_PREVIOUS: step(-1); break;
    case CMD_FORWARD: skip(SKIP_MS); break;
    case CMD_BACK: skip(-SKIP_MS); break;
    case CMD_SHUFFLE: toggle_shuffle(); break;
    case CMD_REPEAT_OFF:
    case CMD_REPEAT_ALL:
    case CMD_REPEAT_ONE:
        settings.repeat = id - CMD_REPEAT_OFF;
        order_changed();
        break;
    case CMD_MUTE: toggle_mute(); break;
    case CMD_LOUDER: set_volume(settings.volume + 5); break;
    case CMD_QUIETER: set_volume(settings.volume - 5); break;
    case CMD_PLAY_ROW: choose_row(table.selected); break;
    case CMD_REMOVE: remove_row(); break;
    case CMD_UP: move_row(-1); break;
    case CMD_DOWN: move_row(1); break;
    case CMD_SHOW:
        gui_table_set_selected(&table, playlist_find(current));
        gui_table_reveal(&table, table.selected);
        break;
    case CMD_CLEAR: clear_list(); break;
    case CMD_SPECTRUM:
        settings.spectrum = !settings.spectrum;
        gui_widget_set_hidden(&spectrum.widget, !settings.spectrum);
        changed();
        break;
    default:
        table.sort_column = -1;
        sort_list(id - CMD_SORT, 0);
    }
}

static unsigned command_state(int id, void *data) {
    (void)data;
    int on = 0, off = 0;
    if(id >= CMD_EQUALIZER)
        on = id - CMD_EQUALIZER == settings.equalizer;
    else if(id >= CMD_REPEAT_OFF && id <= CMD_REPEAT_ONE)
        on = id - CMD_REPEAT_OFF == settings.repeat;
    else if(id == CMD_SHUFFLE)
        on = settings.shuffle;
    else if(id == CMD_MUTE)
        on = settings.muted;
    else if(id == CMD_SPECTRUM)
        on = settings.spectrum;
    else if(id == CMD_STOP || id == CMD_FORWARD || id == CMD_BACK)
        off = status.state == ENGINE_STOPPED;
    else if(id == CMD_PLAY_ROW || id == CMD_REMOVE || id == CMD_UP || id == CMD_DOWN)
        off = table.selected < 0;
    else if(id == CMD_SHOW)
        off = playlist_find(current) < 0;
    else if(id == CMD_SAVE || id == CMD_NEXT || id == CMD_PREVIOUS || id == CMD_CLEAR || id > CMD_SORT)
        off = playlist_count() == 0;
    return (on ? GUI_MENU_CHECKED : 0) | (off ? GUI_MENU_DISABLED : 0);
}

static int open_context_menu(const gui_menu_item_t *from, int count, int x, int y) {
    return gui_menu_open_state(win, x, y, from, count, command, command_state, NULL) == 0;
}

static int table_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    int row = gui_table_row_at(&table, x, y);
    if(row >= 0)
        gui_table_set_selected(&table, row);
    return open_context_menu(list_menu, menus[2].count, x, y);
}

static int window_menu(gui_widget_t *widget, int x, int y) {
    (void)widget;
    return open_context_menu(playback_menu, menus[1].count, x, y);
}

/* --- The window ----------------------------------------------------------- */

static void position_changed(gui_slider_t *slider, int final) {
    if(final)
        engine_seek(slider->value);
}

static void loudness_changed(gui_slider_t *slider, int final) {
    (void)final;
    set_volume(slider->value);
}

static void put(gui_widget_t *w, gui_edge_t left, gui_edge_t top, gui_edge_t right, gui_edge_t bottom) {
    gui_widget_attach(&widgets.root, w);
    gui_widget_place(w, (gui_place_t){ left, top, right, bottom });
}

static void put_button(gui_tool_button_t *b, gui_symbol_t icon, int size, const char *hint, void (*activate)(void),
                       int x, int half) {
    int y = -STATUS_H - 30;     /* the middle of the row */
    gui_tool_button_init(b, icon, size, hint, activate);
    put(&b->widget, GUI_CENTER(x - half), GUI_END(y - half), GUI_CENTER(x + half), GUI_END(y + half));
}

static void create_widgets(void) {
    int below_head = GUI_MENUBAR_HEIGHT + HEAD_H, bar = -STATUS_H - BAR_H;
    gui_widgets_init(&widgets, win, &redraw);
    gui_panel_init(&header_panel,C_PANEL,C_LINE,0);
    gui_panel_init(&control_panel,C_PANEL,C_LINE,GUI_PANEL_TOP);
    gui_status_bar_init(&status_bar,(gui_rect_t){0},status_text,NULL,0);
    put(&header_panel.widget,GUI_START(0),GUI_START(0),GUI_END(0),GUI_START(below_head));
    put(&control_panel.widget,GUI_START(0),GUI_END(bar),GUI_END(0),GUI_END(-STATUS_H));
    put(&status_bar.widget,GUI_START(0),GUI_END(-STATUS_H),GUI_END(0),GUI_END(0));
    widgets.root.context_menu = window_menu;
    widgets.root.drag = window_drag;

    int presets = 0;
    for(; equalizer_name(presets) && presets < GUI_MENU_MAX_ITEMS; presets++)
        equalizer_menu[presets] = (gui_menu_item_t){ equalizer_name(presets), NULL, CMD_EQUALIZER + presets, 0 };
    menus[3].count = presets;
    gui_menubar_init(&menubar, menus, MENU_COUNT, command, NULL);
    menubar.state = command_state;
    gui_menubar_attach(&widgets, &menubar);
    gui_tooltip_init(&tooltip, &widgets, 600);

    now_playing_init(&now);
    put(&now.widget, GUI_START(MARGIN), GUI_START(GUI_MENUBAR_HEIGHT + MARGIN), GUI_EDGE(640, 0),
        GUI_START(below_head - MARGIN));
    spectrum_init(&spectrum);
    put(&spectrum.widget, GUI_EDGE(650, 0), GUI_START(GUI_MENUBAR_HEIGHT + MARGIN), GUI_END(-MARGIN),
        GUI_START(below_head - MARGIN));
    gui_widget_set_hidden(&spectrum.widget, !settings.spectrum);

    gui_table_init(&table, columns, (int)(sizeof(columns) / sizeof(columns[0])), NULL);
    table.row_height = 24;
    table.sortable = 1;
    gui_model_init(&track_model, playlist_count(), track_id, table_cell, NULL);
    gui_selection_init(&track_selection, 0);
    gui_table_bind_model(&table, &track_model, &track_selection);
    table.sort = header_clicked;
    table.activate = row_activated;
    table.empty_text = "The list is empty. Open files (Ctrl+O) or a whole folder (Ctrl+Shift+O).";
    table.widget.context_menu = table_menu;
    put(&table.widget, GUI_START(0), GUI_START(below_head), GUI_END(0), GUI_END(bar));

    gui_slider_init(&position, 0, SKIP_MS, position_changed, NULL);
    position.disabled = 1;
    put(&position.widget, GUI_START(TIME_W), GUI_END(bar + 8), GUI_END(-TIME_W), GUI_END(bar + 28));
    gui_label_init(&elapsed_label, (gui_rect_t){0}, elapsed_text, C_MUTED);
    put(&elapsed_label.widget, GUI_START(MARGIN), GUI_END(bar + 10), GUI_START(TIME_W - 4), GUI_END(bar + 26));
    gui_label_init(&length_label, (gui_rect_t){0}, length_text, C_MUTED);
    put(&length_label.widget, GUI_END(-TIME_W + 10), GUI_END(bar + 10), GUI_END(-4), GUI_END(bar + 26));

    put_button(&shuffle_button, GUI_SYMBOL_SHUFFLE, 20, "Shuffle (S)", toggle_shuffle, -124, 18);
    put_button(&previous_button, GUI_SYMBOL_PREVIOUS, 18, "Previous track (Ctrl+Left)", previous_track, -52, 18);
    put_button(&play_button, GUI_SYMBOL_PLAY, 18, "Play (Space)", play_pause, 0, 21);
    play_button.primary = 1;
    put_button(&next_button, GUI_SYMBOL_NEXT, 18, "Next track (Ctrl+Right)", next_track, 52, 18);
    put_button(&stop_button, GUI_SYMBOL_STOP, 16, "Stop", stop_playing, -88, 18);
    put_button(&repeat_button, GUI_SYMBOL_REPEAT, 20, "Repeat", cycle_repeat, 88, 18);

    gui_tool_button_init(&mute_button, GUI_SYMBOL_VOLUME, 20, "Mute (M)", toggle_mute);
    put(&mute_button.widget, GUI_END(-178), GUI_END(-STATUS_H - 46), GUI_END(-146), GUI_END(-STATUS_H - 14));
    gui_slider_init(&loudness, 100, 5, loudness_changed, NULL);
    put(&loudness.widget, GUI_END(-138), GUI_END(-STATUS_H - 40), GUI_END(-MARGIN), GUI_END(-STATUS_H - 20));

    gui_widget_focus(&widgets, &table.widget);
}

static void draw(gui_window_t *w, gui_renderer_t *renderer) {
    (void)w;
    gui_widgets_paint(&widgets, renderer);
    gui_tooltip_paint(&tooltip, renderer);
}

static void set_label(gui_label_t *label, char *text, size_t size, const char *to, uint32_t color) {
    if(!strcmp(text, to) && label->color == color)
        return;
    snprintf(text, size, "%s", to);
    label->color = color;
    gui_widget_invalidate(&label->widget);
}

static void set_status_bar(const char *text,uint32_t color) {
    if(!strcmp(status_text,text) && status_bar.custom_color && status_bar.text_color==color) return;
    snprintf(status_text,sizeof(status_text),"%s",text);
    gui_status_bar_set_text(&status_bar,status_text);
    gui_status_bar_set_color(&status_bar,color);
}

static void show_track(void) {
    const track_t *t = playlist_at(playlist_find(status.track ? status.track : current));
    const media_info_t *info = &status.info;
    now_playing_t n = now;
    int stopped = !status.track;
    snprintf(n.title, sizeof(n.title), "%s", info->title[0] ? info->title : t ? t->title : "Nothing is playing");
    snprintf(n.artist, sizeof(n.artist), "%s", info->artist[0] ? info->artist : t ? t->artist :
             stopped ? "Open music with File > Open Files... or from Files" : "");
    const char *album = info->album[0] ? info->album : t ? t->album : "";
    if(info->year)
        snprintf(n.album, sizeof(n.album), "%s%s%u", album, album[0] ? ", " : "", info->year);
    else
        snprintf(n.album, sizeof(n.album), "%s", album);
    n.format[0] = 0;
    if(info->format) {
        size_t at = (size_t)snprintf(n.format, sizeof(n.format), "%s   %u.%u kHz   ", info->format,
                                     info->rate / 1000, info->rate % 1000 / 100);
        if(info->bits)
            at += (size_t)snprintf(n.format + at, sizeof(n.format) - at, "%u bit   ", info->bits);
        else if(info->bitrate)
            at += (size_t)snprintf(n.format + at, sizeof(n.format) - at, "%u kbit/s   ", (info->bitrate + 500) / 1000);
        if(info->channels <= 2)
            snprintf(n.format + at, sizeof(n.format) - at, "%s", info->channels == 1 ? "Mono" : "Stereo");
        else
            snprintf(n.format + at, sizeof(n.format) - at, "%u channels", info->channels);
    }
    if(memcmp(&n, &now, sizeof(now))) {
        now = n;
        gui_widget_invalidate(&now.widget);
        char title[GUI_TITLE_LEN];
        snprintf(title, sizeof(title), "%.*s - Music Player", GUI_TITLE_LEN - 20, now.title);
        gui_set_title(win, t || !stopped ? title : "Music Player");
    }
}

static void set_cover(const image_t *image) {
    now.cover = NULL;
    free(cover.rgba);
    cover = image ? *image : (image_t){0};
    if(image)
        now.cover = &cover;
    gui_widget_invalidate(&now.widget);
}

/* The engine's news. */
static void update_status(void) {
    int before = status.track;
    engine_status(&status);
    if(status.failed) {
        track_t *t = playlist_at(playlist_find(status.failed));
        char text[sizeof(message)];
        snprintf(text, sizeof(text), "%.90s: %.90s", t ? t->title : "The file", status.error);
        show_message(1, text);
        if(t)
            t->failed = 1;
        gui_widget_invalidate(&table.widget);
        /* It was to be heard now: go on with the one after it */
        if(status.failed == current && status.state == ENGINE_STOPPED) {
            int next = playlist_step(playlist_find(current), 1, settings.shuffle, 0);
            if(next >= 0)
                play_row(next, 0, 0);
            engine_status(&status);
        } else {
            update_next();
        }
    }
    if(status.no_output)
        show_message(1, status.error);
    if(status.track && status.track != before && status.track != current) {
        /* It went on by itself */
        current = status.track;
        int row = playlist_find(current);
        update_next();
        if(row >= 0)
            gui_table_reveal(&table, row);
        gui_widget_invalidate(&table.widget);
        changed();
    }
    if(status.ended && status.state == ENGINE_STOPPED) {
        const track_t *t = playlist_at(playlist_step(-1, 1, settings.shuffle, 1));
        current = t ? t->id : 0;        /* play starts from the beginning again */
        gui_widget_invalidate(&table.widget);
    }
    if(status.info_serial != info_serial) {
        info_serial = status.info_serial;
        set_cover(NULL);
        size_t size;
        uint8_t *file = engine_take_cover(&size);
        if(file)
            cover_load(file, size, info_serial, wake);
        if(status.track)
            playlist_set_info(playlist_find(status.track), &status.info);
    }
    image_t ready;
    if(cover_take(info_serial, &ready))
        set_cover(&ready);
}

static void update_window(void) {
    int length = (int)status.length_ms, stopped = status.state == ENGINE_STOPPED;
    if(position.max != length || position.disabled != (length == 0)) {
        position.max = length;
        position.disabled = length == 0;
        gui_widget_invalidate(&position.widget);
    }
    gui_slider_set(&position, (int)status.position_ms);

    char text[sizeof(status_text)] = "";
    if(!stopped)
        format_time(text, sizeof(text), position.dragging ? position.value : status.position_ms);
    set_label(&elapsed_label, elapsed_text, sizeof(elapsed_text), text, position.dragging ? C_TEXT : C_MUTED);
    text[0] = 0;
    if(length)
        format_time(text, sizeof(text), length);
    set_label(&length_label, length_text, sizeof(length_text), text, C_MUTED);

    int playing = status.state == ENGINE_PLAYING;
    play_button.hint = playing ? "Pause (Space)" : "Play (Space)";
    gui_tool_button_set(&play_button, playing ? GUI_SYMBOL_PAUSE : GUI_SYMBOL_PLAY, 0);

    const char *hint = minimized || gui_menu_is_open() || gui_file_dialog_is_open() ?
                       NULL : gui_tool_button_hint(&widgets);
    gui_widget_t *target = hint ? widgets.hover : NULL;
    if(tooltip.target != target || tooltip.text != hint)
        gui_tooltip_set(&tooltip, target, hint);
    gui_tooltip_update(&tooltip, gui_monotonic_ms());
    if(message[0] && ticks() >= message_until)
        message[0] = 0;
    if(message[0]) {
        set_status_bar(message,message_bad ? C_RED : C_TEXT);
    } else {
        char total[16];
        int n = playlist_count();
        format_time(total, sizeof(total), playlist_length());
        snprintf(text, sizeof(text), "%d track%s   %s%s", n, n == 1 ? "" : "s", n ? total : "",
                 playlist_busy() ? "   Reading files..." : "");
        set_status_bar(text,C_MUTED);
    }
    show_track();
}

/* Nonzero while it moves */
static int animate(void) {
    static unsigned long last;
    static int moves;
    float samples[SPECTRUM_SAMPLES];
    unsigned rate;
    if(!settings.spectrum || minimized)
        return 0;
    int playing = status.state == ENGINE_PLAYING;
    if((playing || moves) && ticks() - last >= FRAME_MS && !win->frame_pending) {
        last = ticks();
        unsigned n = engine_samples(samples, SPECTRUM_SAMPLES, &rate);
        moves = spectrum_update(&spectrum, n ? samples : NULL, rate);
    }
    return playing || moves;
}

static void key_event(const gui_event_t *ev) {
    /* By key, not character: the same in every layout */
    if(!ev->value || (ev->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT)))
        return;
    if(ev->code == KC_LEFT || ev->code == KC_RIGHT)
        skip(ev->code == KC_LEFT ? -SKIP_MS : SKIP_MS);
    else if(ev->value != 1)
        return;
    else if(ev->code == KC_SPACE)
        play_pause();
    else if(ev->code == KC_DELETE)
        remove_row();
    else if(ev->code == KC_S)
        toggle_shuffle();
    else if(ev->code == KC_R)
        cycle_repeat();
    else if(ev->code == KC_M)
        toggle_mute();
}

static void gui_events(void) {
    gui_event_t ev;
    int r;
    while(!done && (r = gui_event(&ev, 0)) != 0) {
        if(r < 0) {
            done = 1;
            return;
        }
        if(ev.win != win->id || gui_widgets_event(&widgets, &ev))
            continue;
        if(ev.type == GUI_CLOSE)
            done = 1;
        else if(ev.type == GUI_RESIZE && gui_resize(win, ev.w, ev.h) == 0)
            gui_widgets_layout(&widgets);
        else if(ev.type == GUI_STATE)
            minimized = (ev.value & GUI_STATE_MINIMIZED) != 0;
        else if(ev.type == GUI_KEY)
            key_event(&ev);
    }
}

/* --- Orders from outside -------------------------------------------------- */

static mx_status_t order(uint32_t operation, const char *path) {
    switch(operation) {
    case MUSIC_OPEN:
        playlist_add(path, 1);
        /* fall through */
    case MUSIC_SHOW:
        gui_manage(win->id, GUI_MANAGE_ACTIVATE);
        break;
    case MUSIC_ADD: playlist_add(path, 0); break;
    case MUSIC_PLAY_PAUSE: play_pause(); break;
    case MUSIC_STOP: stop_playing(); break;
    case MUSIC_NEXT: step(1); break;
    case MUSIC_PREVIOUS: step(-1); break;
    default: return MX_ERR_INVALID_ARGS;
    }
    return MX_OK;
}

static void serve(int i) {
    music_msg_t m;
    uint32_t bytes, handles;
    mx_status_t st = mx_channel_read(clients[i], &m, sizeof(m), NULL, 0, &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT)
        return;
    if(st == MX_OK && bytes == sizeof(m)) {
        m.path[sizeof(m.path) - 1] = 0;
        m.status = order(m.operation, m.path);
        if(mx_channel_write(clients[i], &m, sizeof(m), NULL, 0) == MX_OK)
            return;
    }
    mx_handle_close(clients[i]);
    clients[i] = MX_HANDLE_INVALID;
}

static void accept_client(void) {
    mx_handle_t channel;
    if(mx_svc_accept(service, 0, &channel) != MX_OK)
        return;
    for(int i = 0; i < CLIENTS; i++)
        if(clients[i] == MX_HANDLE_INVALID) {
            clients[i] = channel;
            return;
        }
    mx_handle_close(channel);
}

/* The files of the command line to the player that runs. 0: there is none */
static int hand_over(int argc, char **argv) {
    if(argc < 2)
        return music_remote(MUSIC_SHOW, NULL) == MX_OK;
    for(int i = 1; i < argc; i++) {
        char *path = realpath(argv[i], NULL);
        mx_status_t st = music_remote(i == 1 ? MUSIC_OPEN : MUSIC_ADD, path ? path : argv[i]);
        free(path);
        if(st != MX_OK)
            return i > 1;
    }
    return 1;
}

/* --- Main ----------------------------------------------------------------- */

static void terminated(int sig) {
    (void)sig;
    done = 1;
    mx_object_signal(wake, 0, MX_SIGNAL_SIGNALED);
}

/* Until something happens or timeout ms are over, -1: no limit */
static void wait_for_events(int64_t timeout) {
    mx_wait_item_t items[CLIENTS + 2];
    int client_index[CLIENTS + 2];
    uint32_t n = 0;
    items[n] = (mx_wait_item_t){.handle = wake, .waitfor = MX_SIGNAL_SIGNALED};
    client_index[n++] = -1;
    if(service != MX_HANDLE_INVALID) {
        items[n] = (mx_wait_item_t){.handle = service, .waitfor = MX_SIGNAL_READABLE};
        client_index[n++] = -2;
    }
    for(int i = 0; i < CLIENTS; i++) {
        if(clients[i] == MX_HANDLE_INVALID) continue;
        items[n] = (mx_wait_item_t){.handle = clients[i], .waitfor = MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED};
        client_index[n++] = i;
    }
    int gui_ready;
    if(gui_wait_sources_for(items, n, timeout < 0 ? MX_TIME_INFINITE : MX_MSEC(timeout), &gui_ready) < 0) {
        done = 1;
        return;
    }
    for(uint32_t i = 0; i < n; i++) {
        if(!(items[i].pending & items[i].waitfor)) continue;
        int index = client_index[i];
        if(index == -1) mx_object_signal(wake, MX_SIGNAL_SIGNALED, 0);
        else if(index == -2) accept_client();
        else if(clients[index] == items[i].handle) serve(index);
    }
}

static int64_t next_timeout(int moves) {
    int64_t timeout = -1;
    if(gui_pending())
        return 0;
    if(moves)
        timeout = FRAME_MS;
    else if(status.state == ENGINE_PLAYING && !minimized)
        timeout = 200;
    unsigned long now_ms = ticks(), until[] = { message[0] ? message_until : 0, save_at };
    for(int i = 0; i < 2; i++)
        if(until[i]) {
            int64_t left = until[i] > now_ms ? (int64_t)(until[i] - now_ms) : 0;
            if(timeout < 0 || left < timeout)
                timeout = left;
        }
    int tip_wait = gui_tooltip_timeout(&tooltip, gui_monotonic_ms());
    if(tip_wait >= 0 && (timeout < 0 || tip_wait < timeout)) timeout = tip_wait;
    return timeout;
}

static void take_tracks(void) {
    int added;
    if(playlist_update(&added)) {
        table.sort_column = -1;
        list_changed();
    }
    if(added)
        choose_row(playlist_find(added));
    if(restore_row >= 0 && restore_row < playlist_count())
        play_row(restore_row, restore_ms, 1);
}

int main(int argc, char **argv) {
    if(hand_over(argc, argv))
        return 0;
    mx_handle_t registry;
    mx_svc_root(&registry);
    mx_status_t st = mx_svc_register(registry, MUSIC_SERVICE_NAME, &service);
    if(st == MX_ERR_ALREADY_EXISTS && hand_over(argc, argv))
        return 0;
    if(st != MX_OK)
        service = MX_HANDLE_INVALID;

    if(gui_connect() < 0) {
        fprintf(stderr, "music: cannot connect to the compositor\n");
        return 1;
    }
    win = gui_create("Music Player", 860, 560, 0);
    if(!win || mx_event_create(0, &wake) != MX_OK || engine_start(wake) < 0 || playlist_start(wake) < 0) {
        fprintf(stderr, "music: %s\n", strerror(errno));
        return 1;
    }
    struct sigaction sa = { .sa_handler = terminated };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    load_settings(argc < 2);
    create_widgets();
    apply_volume();
    order_changed();
    engine_set_equalizer(settings.equalizer);
    save_at = 0;
    for(int i = 1; i < argc; i++) {
        char *path = realpath(argv[i], NULL);
        playlist_add(path ? path : argv[i], i == 1);
        free(path);
    }

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    while(!done) {
        take_tracks();
        update_status();
        update_window();
        int moves = animate();
        if(save_at && ticks() >= save_at)
            save();
        gui_redraw_render(&redraw, win, &renderer, draw);
        wait_for_events(next_timeout(moves));
        gui_events();
    }

    engine_status(&status);
    save();
    engine_shutdown();
    gui_file_dialog_close();
    gui_menu_close();
    gui_tooltip_set(&tooltip, NULL, NULL);
    gui_table_unbind_model(&table);
    gui_selection_destroy(&track_selection);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    return 0;
}
