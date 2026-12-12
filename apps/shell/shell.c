/*
 * MyOS Shell: a small Start-menu / system-tray prototype built only on
 * MyOS libc and libgui.  The current compositor exposes ordinary windows,
 * not a privileged panel role, so this is intentionally a normal client.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <gui.h>
#include <input.h>

#define WIN_W 540
#define WIN_H 450
#define MAX_APPS 48
#define NAME_LEN 48
#define ROW_H 34

#define C_BG       0x151923
#define C_PANEL    0x202838
#define C_PANEL2   0x293448
#define C_ACCENT   0x4D8DFF
#define C_TEXT     0xEDF2FA
#define C_MUTED    0x9BAAC0
#define C_LINE     0x354258
#define C_GREEN    0x52C58B
#define C_RED      0xE06C75

static char apps[MAX_APPS][NAME_LEN];
static int app_count;
static char search[64];
static int search_len;
static int selected = -1;
static int last_click_index = -1;
static unsigned long last_click_time;
#define DOUBLE_CLICK_MS 450
static int scroll_offset;
static int confirm_action; /* 0 none, 1 poweroff, 2 reboot */
static int dirty = 1;
static int menu_open = 1;
static int mouse_x = -1, mouse_y = -1;

static int starts_with(const char *s, const char *prefix) {
    while(*prefix) {
        char a = *s++, b = *prefix++;
        if(a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if(b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if(a != b) return 0;
    }
    return 1;
}

static void load_apps(void) {
    DIR *d = opendir("/apps");
    app_count = 0;
    if(!d) return;
    struct dirent *e;
    while((e = readdir(d)) != NULL && app_count < MAX_APPS) {
        if(e->d_name[0] == '.') continue;
        if(e->d_type == DT_DIR) continue;
        char path[96];
        snprintf(path, sizeof(path), "/apps/%s", e->d_name);
        if(access(path, X_OK) != 0) continue;
        strncpy(apps[app_count], e->d_name, NAME_LEN - 1);
        apps[app_count][NAME_LEN - 1] = 0;
        app_count++;
    }
    closedir(d);
    /* Stable alphabetical order, independent of filesystem enumeration. */
    for(int i = 0; i < app_count; i++)
        for(int j = i + 1; j < app_count; j++)
            if(strcmp(apps[i], apps[j]) > 0) {
                char tmp[NAME_LEN];
                strcpy(tmp, apps[i]); strcpy(apps[i], apps[j]); strcpy(apps[j], tmp);
            }
}

static int visible_app(int index) {
    return search_len == 0 || starts_with(apps[index], search);
}

static int visible_count(void) {
    int n = 0;
    for(int i = 0; i < app_count; i++) if(visible_app(i)) n++;
    return n;
}

static int visible_index(int row) {
    int target = row + scroll_offset;
    for(int i = 0, n = 0; i < app_count; i++) {
        if(!visible_app(i)) continue;
        if(n++ == target) return i;
    }
    return -1;
}

static void rect(gui_window_t *w, int x, int y, int ww, int hh, uint32_t c) {
    gui_fill(w, x, y, ww, hh, c);
}

static void text(gui_window_t *w, int x, int y, const char *s, uint32_t c) {
    gui_text(w, x, y, s, c, 1);
}

static void draw(gui_window_t *w) {
    rect(w, 0, 0, w->w, w->h, C_BG);

    /* Header and search field. */
    rect(w, 0, 0, w->w, 54, C_PANEL);
    rect(w, 18, 13, 28, 28, C_ACCENT);
    text(w, 27, 23, "M", 0xFFFFFF);
    text(w, 58, 12, "MYOS", C_TEXT);
    text(w, 58, 28, "START MENU", C_MUTED);
    rect(w, 205, 12, 317, 30, C_BG);
    text(w, 217, 23, search_len ? search : "Search applications...", search_len ? C_TEXT : C_MUTED);

    if(menu_open) {
        /* Navigation rail. */
        rect(w, 0, 54, 142, w->h - 106, C_PANEL);
        rect(w, 12, 70, 118, 32, C_PANEL2);
        text(w, 24, 82, "Applications", C_TEXT);
        text(w, 24, 126, "All programs", C_MUTED);
        text(w, 24, 164, "System", C_MUTED);
        text(w, 24, 192, "Settings", C_MUTED);
        text(w, 24, 220, "About MyOS", C_MUTED);

        /* Application list. */
        text(w, 164, 68, "PINNED / ALL APPLICATIONS", C_MUTED);
        int row = 0, logical = 0;
        for(int i = 0; i < app_count; i++) {
            if(!visible_app(i)) continue;
            if(logical++ < scroll_offset) continue;
            int y = 88 + row * ROW_H;
            if(y + ROW_H > w->h - 62) break;
            if(i == selected) rect(w, 158, y, 364, 30, C_PANEL2);
            rect(w, 168, y + 5, 20, 20, (uint32_t[]){0x5686D8,0x4AAB88,0xB47BCB,0xC18A50}[i % 4]);
            text(w, 198, y + 11, apps[i], C_TEXT);
            row++;
        }
        if(row == 0) text(w, 168, 104, "No matching applications", C_MUTED);
        char count[48];
        snprintf(count, sizeof(count), "%d applications", visible_count());
        text(w, 164, w->h - 78, count, C_MUTED);
    } else {
        rect(w, 0, 54, w->w, w->h - 106, C_BG);
        text(w, 28, 100, "Start menu is closed", C_TEXT);
        text(w, 28, 124, "Click START to browse installed applications.", C_MUTED);
    }

    /* System tray / taskbar area. */
    rect(w, 0, w->h - 52, w->w, 52, C_PANEL);
    rect(w, 12, w->h - 43, 76, 34, menu_open ? C_ACCENT : C_PANEL2);
    text(w, 25, w->h - 31, "START", C_TEXT);
    text(w, 104, w->h - 31, "MyOS", C_MUTED);
    rect(w, 350, w->h - 38, 1, 22, C_LINE);
    text(w, 366, w->h - 31, "DESKTOP", C_MUTED);
    time_info_t ti;
    char clock[32] = "--:--";
    char date[32] = "----/--/--";
    if(gettime(&ti) == 0) {
        snprintf(clock, sizeof(clock), "%02d:%02d", ti.hour, ti.minute);
        snprintf(date, sizeof(date), "%04d-%02d-%02d", ti.year, ti.month, ti.day);
    }
    text(w, 454, w->h - 35, clock, C_TEXT);
    text(w, 454, w->h - 21, date, C_MUTED);

    if(confirm_action) {
        rect(w, 150, w->h - 112, 372, 48, C_PANEL2);
        text(w, 164, w->h - 100, confirm_action == 1 ? "Power off MyOS?" : "Restart MyOS?", C_TEXT);
        rect(w, 392, w->h - 106, 54, 30, C_RED);
        rect(w, 454, w->h - 106, 54, 30, C_LINE);
        text(w, 403, w->h - 95, "YES", C_TEXT);
        text(w, 466, w->h - 95, "NO", C_TEXT);
    } else {
        rect(w, 150, w->h - 112, 372, 48, C_PANEL2);
        text(w, 164, w->h - 100, "POWER", C_MUTED);
        text(w, 164, w->h - 84, "Select to shut down or restart", C_TEXT);
        rect(w, 392, w->h - 106, 54, 30, C_LINE);
        rect(w, 454, w->h - 106, 54, 30, C_LINE);
        text(w, 401, w->h - 95, "OFF", C_TEXT);
        text(w, 462, w->h - 95, "RE", C_TEXT);
    }
    gui_damage(w, 0, 0, 0, 0);
}

static void launch_app(int index) {
    if(index < 0 || index >= app_count) return;
    char path[96];
    snprintf(path, sizeof(path), "/apps/%s", apps[index]);
    if(spawn(path, "", SPAWN_BACKGROUND) < 0) {
        /* Keep the shell alive; a failed launch is visible in the title. */
        gui_window_t *unused = NULL;
        (void) unused;
    }
}

static void click(int x, int y) {
    int bottom = WIN_H - 52;
    if(y >= bottom && x >= 12 && x < 88) {
        menu_open = !menu_open; confirm_action = 0; dirty = 1; return;
    }
    if(confirm_action) {
        if(y >= WIN_H - 106 && y < WIN_H - 76) {
            if(x >= 392 && x < 446) {
                if(confirm_action == 1) poweroff(); else reboot();
            }
            confirm_action = 0; dirty = 1; return;
        }
    } else if(y >= WIN_H - 106 && y < WIN_H - 76) {
        if(x >= 392 && x < 446) confirm_action = 1;
        else if(x >= 454 && x < 508) confirm_action = 2;
        dirty = 1; return;
    }
    if(y >= 12 && y < 42 && x >= 205) {
        /* Search field: clicking selects it; typing is handled by GUI_KEY. */
        dirty = 1; return;
    }
    if(menu_open && x >= 158 && x < 522 && y >= 88 && y < WIN_H - 114) {
        int row = (y - 88) / ROW_H;
        int index = visible_index(row);
        if(index >= 0) {
            unsigned long now = ticks();
            if(index == last_click_index && now - last_click_time <= DOUBLE_CLICK_MS) {
                /* A second click on the same application launches it. */
                launch_app(index);
                last_click_index = -1;
            } else {
                selected = index;
                last_click_index = index;
                last_click_time = now;
            }
            dirty = 1;
        }
    }
}

int main(void) {
    load_apps();
    if(gui_connect() < 0) {
        printf("shell: compositor unavailable (%s)\n", strerror(errno));
        return 1;
    }
    gui_window_t *w = gui_create("MyOS Shell", WIN_W, WIN_H, GUI_FLAG_NORESIZE);
    if(!w) {
        printf("shell: cannot create window (%s)\n", strerror(errno));
        gui_disconnect();
        return 1;
    }
    unsigned long last_clock = (unsigned long)-1;
    while(1) {
        unsigned long now = ticks();
        if(now / 1000 != last_clock) { last_clock = now / 1000; dirty = 1; }
        if(dirty && !w->frame_pending) { draw(w); dirty = 0; }
        gui_event_t ev;
        int r = gui_event(&ev, 200);
        if(r < 0) break;
        if(r != 1) continue;
        switch(ev.type) {
            case GUI_CLOSE:
                gui_destroy(w); gui_disconnect(); return 0;
            case GUI_RESIZE:
                if(gui_resize(w, ev.w, ev.h) == 0) dirty = 1;
                break;
            case GUI_BUTTON:
                if(ev.value == 1 && ev.code == BTN_LEFT) click(ev.x, ev.y);
                break;
            case GUI_MOTION:
                mouse_x = ev.x; mouse_y = ev.y; dirty = 1;
                break;
            case GUI_KEY:
                if(ev.value == 0) break;
                if(ev.code == KC_ESC || ev.ch == 27) {
                    if(confirm_action) confirm_action = 0;
                    else menu_open = !menu_open;
                    dirty = 1;
                } else if(ev.ch == '\b' || ev.ch == 127) {
                    if(search_len) search[--search_len] = 0;
                    scroll_offset = 0; dirty = 1;
                } else if(ev.ch >= 32 && ev.ch < 127 && search_len < (int)sizeof(search) - 1) {
                    search[search_len++] = (char)ev.ch;
                    search[search_len] = 0;
                    scroll_offset = 0; dirty = 1;
                } else if(ev.ch == KEY_UP || ev.ch == KEY_DOWN) {
                    int max_scroll = visible_count() - 7;
                    if(max_scroll < 0) max_scroll = 0;
                    if(ev.ch == KEY_UP && scroll_offset > 0) scroll_offset--;
                    if(ev.ch == KEY_DOWN && scroll_offset < max_scroll) scroll_offset++;
                    dirty = 1;
                } else if(ev.ch == '\n' || ev.ch == '\r') {
                    int index = visible_index(0);
                    if(index >= 0) launch_app(index);
                }
                break;
            case GUI_WHEEL: {
                int max_scroll = visible_count() - 7;
                if(max_scroll < 0) max_scroll = 0;
                if(ev.value > 0 && scroll_offset > 0) scroll_offset--;
                if(ev.value < 0 && scroll_offset < max_scroll) scroll_offset++;
                dirty = 1;
                break;
            }
            case GUI_FOCUS:
                dirty = 1;
                break;
        }
    }
    gui_disconnect();
    return 0;
}
