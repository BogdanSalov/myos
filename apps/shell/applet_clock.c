#include "panel_applets.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char clock_text[16] = "--:--";
static char date_text[16] = "----------";

static int update_clock(void) {
    time_info_t time;
    char clock[16] = "--:--", date[16] = "----------";
    if(gettime(&time) == 0) {
        snprintf(clock, sizeof(clock), "%02d:%02d", time.hour, time.minute);
        snprintf(date, sizeof(date), "%04d-%02d-%02d", time.year, time.month, time.day);
    }
    if(strcmp(clock_text, clock) == 0 && strcmp(date_text, date) == 0)
        return 0;
    strcpy(clock_text, clock);
    strcpy(date_text, date);
    return 1;
}

static void draw_clock(gui_canvas_t *canvas, gui_rect_t area) {
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 10,
                             clock_text, SHELL_PANEL_TEXT);
    shell_applet_center_text(canvas, area, area.y + area.h / 2 + 2,
                             date_text, SHELL_PANEL_MUTED);
}

const shell_applet_t shell_clock_applet = {
    .width = 88,
    .interval_ms = 1000,
    .update = update_clock,
    .draw = draw_clock,
};
