#include "panel_applets.h"

#include <gui.h>
#include <string.h>

/*
 * The keyboard layout: the short name of the active one ("EN", "UA") from the
 * compositor's GUI_LAYOUT; a click makes the next one active (like Alt+Shift).
 */

static char labels[GUI_TITLE_LEN + 1];
static int active, count;
static int shown_active = -1, shown_count = -1;

void shell_keyboard_layout_event(const gui_event_t *ev) {
    memcpy(labels, ev->text, GUI_TITLE_LEN);
    labels[GUI_TITLE_LEN] = 0;
    active = (int)ev->code;
    count = ev->value;
    shell_applets_refresh(&shell_keyboard_applet);
}

static int update_keyboard(void) {
    if(shown_active == active && shown_count == count)
        return 0;
    shown_active = active;
    shown_count = count;
    return 1;
}

static void draw_keyboard(gui_canvas_t *canvas, gui_rect_t area) {
    if(count < 1)
        return;
    // The active one of "EN,UA"
    char label[16] = "";
    const char *p = labels;
    for(int i = 0; i < active && p; i++) {
        p = strchr(p, ',');
        if(p) p++;
    }
    if(p) {
        size_t n = 0;
        while(p[n] && p[n] != ',') n++;
        if(n >= sizeof(label)) n = sizeof(label) - 1;
        memcpy(label, p, n);
        label[n] = 0;
    }
    shell_applet_center_text(canvas, area, area.y + (area.h - 12) / 2,
                             label, SHELL_PANEL_TEXT);
}

static int click_keyboard(void) {
    if(count < 2)
        return 0;
    gui_set_keyboard_layout((active + 1) % count);
    return 1;
}

const shell_applet_t shell_keyboard_applet = {
    .width = 36,
    .interval_ms = 60000,
    .update = update_keyboard,
    .draw = draw_keyboard,
    .click = click_keyboard,
};
