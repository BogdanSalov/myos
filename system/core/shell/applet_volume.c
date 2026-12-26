#include "panel_applets.h"

#include <audio_service.h>
#include <gui.h>
#include <input.h>
#include <stdio.h>

/*
 * The volume of the sound device (audiod): a speaker and the percents. The
 * volume keys of the keyboard (GUI_HOTKEY) change it, a click mutes.
 */

#define VOLUME_STEP 5

static mx_handle_t channel = MX_HANDLE_INVALID;
static int volume = -1, muted;      /* -1: no audiod or no sound device */

/* Asks for the state, or sets it. A closed channel (audiod was restarted) is
 * opened again the next time. */
static void ask(int set, int new_volume, int new_muted) {
    volume = -1;
    if(channel == MX_HANDLE_INVALID && audio_connect(&channel) != MX_OK) {
        channel = MX_HANDLE_INVALID;
        return;
    }
    audio_reply_t reply;
    mx_status_t st = set ? audio_set_volume(channel, new_volume, new_muted, &reply)
                         : audio_call(channel, AUDIO_STATUS, NULL, &reply);
    if(st != MX_OK) {
        mx_handle_close(channel);
        channel = MX_HANDLE_INVALID;
        return;
    }
    volume = reply.volume;
    muted = (int)reply.muted;
}

static int update_volume(void) {
    static int shown_volume = -2, shown_muted;
    ask(0, 0, 0);
    if(shown_volume == volume && shown_muted == muted)
        return 0;
    shown_volume = volume;
    shown_muted = muted;
    return 1;
}

static void change(int new_volume, int new_muted) {
    if(volume < 0)
        return;
    if(new_volume < 0) new_volume = 0;
    if(new_volume > AUDIO_VOLUME_MAX) new_volume = AUDIO_VOLUME_MAX;
    ask(1, new_volume, new_muted);
    shell_applets_refresh(&shell_volume_applet);
}

void shell_volume_key_event(const gui_event_t *ev) {
    if(ev->code == KC_VOLUMEUP)
        change(volume + VOLUME_STEP, 0);
    else if(ev->code == KC_VOLUMEDOWN)
        change(volume - VOLUME_STEP, muted);
    else if(ev->code == KC_MUTE && ev->value == 1)
        change(volume, !muted);
}

static int click_volume(void) {
    change(volume, !muted);
    return 1;
}

static void draw_volume(gui_canvas_t *canvas, gui_rect_t area) {
    uint32_t color = volume < 0 || muted ? SHELL_PANEL_MUTED : SHELL_PANEL_TEXT;
    int x = area.x + 6, y = area.y + area.h / 2;
    gui_canvas_fill(canvas, x, y - 2, 3, 5, color);
    for(int i = 0; i < 4; i++)
        gui_canvas_fill(canvas, x + 3 + i, y - 2 - i, 1, 5 + 2 * i, color);
    char label[8] = "--";
    if(volume >= 0 && muted)
        snprintf(label, sizeof(label), "off");
    else if(volume >= 0)
        snprintf(label, sizeof(label), "%d%%", volume);
    shell_applet_center_text(canvas, (gui_rect_t){area.x + 12, area.y, area.w - 12, area.h},
                             area.y + (area.h - 12) / 2, label, color);
}

const shell_applet_t shell_volume_applet = {
    .width = 58,
    .interval_ms = 2000,
    .update = update_volume,
    .draw = draw_volume,
    .click = click_volume,
};
