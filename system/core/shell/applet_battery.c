#include "panel_applets.h"
#include <power.h>
#include <stdio.h>
#include <string.h>

static power_status_t status = {.percent=MX_POWER_UNKNOWN,.remaining_minutes=MX_POWER_UNKNOWN,
                                 .health=MX_POWER_UNKNOWN};
static int update(void) {
    power_status_t next = {.percent=MX_POWER_UNKNOWN,.remaining_minutes=MX_POWER_UNKNOWN,
                            .health=MX_POWER_UNKNOWN};
    if(power_get_status(&next)!=MX_OK) {
        memset(&next,0,sizeof(next));
        next.percent=next.remaining_minutes=next.health=MX_POWER_UNKNOWN;
        next.flags=MX_POWER_STALE;
    }
    if(!memcmp(&status,&next,sizeof(next))) return 0;
    status=next;
    return 1;
}
static void draw(gui_canvas_t *canvas, gui_rect_t area) {
    int x=area.x+4,y=area.y+area.h/2-6;
    uint32_t color=status.percent==MX_POWER_UNKNOWN ? SHELL_PANEL_MUTED :
        status.flags & MX_POWER_CRITICAL ? 0xe77c7c : SHELL_PANEL_TEXT;
    gui_canvas_fill(canvas,x,y,21,1,color);
    gui_canvas_fill(canvas,x,y+11,21,1,color);
    gui_canvas_fill(canvas,x,y,1,12,color);
    gui_canvas_fill(canvas,x+20,y,1,12,color);
    gui_canvas_fill(canvas,x+21,y+4,2,4,color);
    if(status.percent!=MX_POWER_UNKNOWN) {
        int fill=(int)(status.percent*17/100);
        if(fill) gui_canvas_fill(canvas,x+2,y+2,fill,8,
            status.flags & MX_POWER_CHARGING ? 0x63d6a0 : color);
    }
    char text[12]="--";
    if(status.percent!=MX_POWER_UNKNOWN)
        snprintf(text,sizeof(text),"%u%%",status.percent);
    else if(status.ac==POWER_AC_ONLINE && !status.batteries) strcpy(text,"AC");
    shell_applet_center_text(canvas,(gui_rect_t){area.x+27,area.y,area.w-27,area.h},
                             area.y+(area.h-12)/2,text,color);
}
static void details(gui_window_t *win) {
    gui_canvas_t *c=&win->canvas;
    gui_canvas_fill(c,0,0,c->width,c->height,SHELL_PANEL_BG);
    char line[96];
    int y=12;
    gui_canvas_text_ellipsized(c,12,y,c->width-24,"Power supply",SHELL_PANEL_TEXT,1);
    y+=24;
    if(status.percent==MX_POWER_UNKNOWN)
        snprintf(line,sizeof(line),"Battery: %s",status.batteries ? "Unknown" : "Not detected");
    else snprintf(line,sizeof(line),"Battery: %u%%",status.percent);
    gui_canvas_text_ellipsized(c,12,y,c->width-24,line,SHELL_PANEL_TEXT,1); y+=20;
    snprintf(line,sizeof(line),"AC: %s",status.ac==POWER_AC_ONLINE ? "Connected" :
             status.ac==POWER_AC_OFFLINE ? "Disconnected" : "Unknown");
    gui_canvas_text_ellipsized(c,12,y,c->width-24,line,SHELL_PANEL_MUTED,1); y+=20;
    const char *state=status.flags & MX_POWER_CHARGING ? "Charging" :
        status.flags & MX_POWER_DISCHARGING ? "Discharging" : "Unknown / idle";
    gui_canvas_text_ellipsized(c,12,y,c->width-24,state,SHELL_PANEL_TEXT,1); y+=20;
    if(status.remaining_minutes==MX_POWER_UNKNOWN) strcpy(line,"Time remaining: unknown");
    else snprintf(line,sizeof(line),"%s: %u min",
        status.flags & MX_POWER_CHARGING ? "Until full" : "Time remaining",status.remaining_minutes);
    gui_canvas_text_ellipsized(c,12,y,c->width-24,line,SHELL_PANEL_MUTED,1); y+=20;
    if(status.health==MX_POWER_UNKNOWN) strcpy(line,"Battery health: unknown");
    else snprintf(line,sizeof(line),"Battery health: %u%%",status.health);
    gui_canvas_text_ellipsized(c,12,y,c->width-24,line,SHELL_PANEL_MUTED,1); y+=20;
    snprintf(line,sizeof(line),"Suggested profile: %s",
        status.recommended_profile==POWER_PROFILE_SAVER ? "Saver" :
        status.recommended_profile==POWER_PROFILE_BALANCED ? "Balanced" : "Unknown");
    gui_canvas_text_ellipsized(c,12,y,c->width-24,line,SHELL_PANEL_MUTED,1);
}
const shell_applet_t shell_battery_applet={
    .width=78,.interval_ms=5000,.update=update,.draw=draw,
    .details_width=250,.details_height=170,.draw_details=details
};
