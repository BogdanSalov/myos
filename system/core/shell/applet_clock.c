#include "panel_applets.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static char clock_text[16] = "--:--";
static char date_text[16] = "----------";

static int update_clock(void) {
    char clock[16] = "--:--", date[16] = "----------";
    time_t now = time(NULL);
    struct tm tm;
    if(now != (time_t) -1 && localtime_r(&now, &tm)) {
        strftime(clock, sizeof(clock), "%H:%M", &tm);
        strftime(date, sizeof(date), "%Y-%m-%d", &tm);
    }
    if(strcmp(clock_text, clock) == 0 && strcmp(date_text, date) == 0)
        return 0;
    strcpy(clock_text, clock);
    strcpy(date_text, date);
    return 1;
}

static void draw_clock(gui_canvas_t *canvas, gui_rect_t area) {
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 13,
                             clock_text, SHELL_PANEL_TEXT);
    shell_applet_center_text(canvas, area, area.y + area.h / 2 - 1,
                             date_text, SHELL_PANEL_MUTED);
}

const shell_applet_t shell_clock_applet = {
    .width = 88,
    .interval_ms = 1000,
    .update = update_clock,
    .draw = draw_clock,
};
