#include "screenshot.h"
#include "panel_applets.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <gui_text.h>
#include <input.h>
#include <myos.h>

#define NOTICE_W    280
#define NOTICE_H    36
#define NOTICE_MS   4000

static pid_t running;           // one at a time: a second one would show the first one's selection
static gui_window_t *notice;
static unsigned long notice_end;

static void close_notice(void) {
    gui_destroy(notice);
    notice = NULL;
}

void shell_screenshot_key(const gui_event_t *ev) {
    if(ev->code != KC_SYSRQ || ev->value != 1 || running)
        return;
    close_notice();             // not in the next picture
    char *all[] = { "screenshot", NULL }, *selected[] = { "screenshot", "-a", NULL };
    char **argv = (ev->mods & INPUT_MOD_SHIFT) ? selected : all;
    pid_t pid = spawnvp(argv[0], argv, SPAWN_BACKGROUND);
    if(pid < 0)
        printf("shell: screenshot: %s\n", strerror(errno));
    else
        running = pid;
}

void shell_screenshot_ended(pid_t pid, int status) {
    if(pid != running)
        return;
    running = 0;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    if(code == 3)               // cancelled
        return;
    notice = gui_create_panel("notice", NOTICE_W, NOTICE_H, GUI_EDGE_TOP, 0);
    if(!notice)
        return;
    gui_fill(notice, 0, 0, NOTICE_W, NOTICE_H, SHELL_PANEL_LINE);
    gui_fill(notice, 1, 0, NOTICE_W - 2, NOTICE_H - 1, SHELL_PANEL_BG);
    shell_applet_center_text(&notice->canvas, (gui_rect_t){0, 0, NOTICE_W, NOTICE_H}, 12,
                             code == 0 ? "Screenshot saved to Pictures" : "The screenshot was not saved",
                             SHELL_PANEL_TEXT);
    gui_damage(notice, 0, 0, 0, 0);
    notice_end = ticks() + NOTICE_MS;
}

int shell_screenshot_event(const gui_event_t *ev, mx_status_t (*open_path)(const char *)) {
    if(!notice || ev->win != notice->id)
        return 0;
    if(ev->type == GUI_BUTTON && ev->value == 1) {
        const char *home = getenv("HOME");
        char path[256];
        snprintf(path, sizeof(path), "%s/Pictures", home && strcmp(home, "/") != 0 ? home : "");
        close_notice();
        mx_status_t st = open_path(path);
        if(st != MX_OK)
            printf("shell: open %s: %s\n", path, strerror(-st));
    }
    return 1;
}

void shell_screenshot_update(void) {
    if(notice && ticks() >= notice_end)
        close_notice();
}
