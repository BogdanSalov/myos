/*
 * procmon: a small graphical process monitor for MyOS.
 * All process information is read from /proc through lib/proctext.
 * The monitor is intentionally read-only: it does not send signals or
 * change process state.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gui.h>
#include <input.h>

#define WIN_W       820
#define WIN_H       520
#define MAX_PROCS   64
#define ROW_H       21
#define LIST_Y      105
#define FOOTER_H    94

#define BG          0x111722
#define PANEL       0x1B2635
#define PANEL_ALT   0x202E40
#define HEADER      0x26364A
#define LINE        0x34465C
#define TEXT        0xE7EEF8
#define MUTED       0x91A2B8
#define ACCENT      0x69A7FF
#define GREEN       0x63D6A0
#define YELLOW      0xE9C46A
#define RED         0xEF7777

static gui_window_t *win;
static procinfo_t processes[MAX_PROCS];
static sysinfo_t system_info;
static int process_count;
static int selected_pid = -1;
static int scroll_offset;
static int dirty = 1;
static int failed;
static unsigned long last_refresh;

static const char *process_state(const procinfo_t *p) {
    if(p->killed && p->state != PROC_INFO_STOPPED) return "stopping";
    switch(p->state) {
        case PROC_INFO_RUNNING: return "running";
        case PROC_INFO_NEW: return "new";
        default: return "stopped";
    }
}

static void sort_processes(void) {
    for(int i = 0; i < process_count; i++)
        for(int j = i + 1; j < process_count; j++)
            if(processes[j].pid < processes[i].pid) {
                procinfo_t t = processes[i];
                processes[i] = processes[j];
                processes[j] = t;
            }
}

static void refresh(void) {
    int old_pid = selected_pid;
    process_count = proclist(processes, MAX_PROCS);
    if(process_count < 0 || sysinfo(&system_info) != 0) {
        process_count = 0;
        failed = 1;
    } else {
        failed = 0;
        sort_processes();
    }

    selected_pid = -1;
    for(int i = 0; i < process_count; i++)
        if(processes[i].pid == old_pid) {
            selected_pid = old_pid;
            break;
        }
    if(selected_pid < 0 && process_count > 0)
        selected_pid = processes[0].pid;

    int visible = win ? (win->canvas.height - LIST_Y - FOOTER_H - 8) / ROW_H : 12;
    if(visible < 1) visible = 1;
    if(scroll_offset > process_count - visible)
        scroll_offset = process_count > visible ? process_count - visible : 0;
    if(scroll_offset < 0) scroll_offset = 0;
    last_refresh = ticks();
    dirty = 1;
}

static int selected_index(void) {
    for(int i = 0; i < process_count; i++)
        if(processes[i].pid == selected_pid) return i;
    return -1;
}

static void text(int x, int y, const char *s, uint32_t color) {
    gui_text(win, x, y, s, color, 1);
}

static void draw(void) {
    char s[128];
    gui_fill(win, 0, 0, win->canvas.width, win->canvas.height, BG);

    /* Top summary */
    gui_fill(win, 0, 0, win->canvas.width, 75, PANEL);
    text(16, 10, "PROCESS MONITOR", ACCENT);
    text(16, 31, "Live view of /proc   |   F5: refresh   Up/Down: select   Esc: close", MUTED);

    if(failed) {
        text(16, 88, "Cannot read process information from /proc", RED);
        gui_damage(win, 0, 0, 0, 0);
        return;
    }

    int cpu_busy = system_info.uptime_ms ?
        (int)((system_info.uptime_ms - system_info.idle_ms) * 100 / system_info.uptime_ms) : 0;
    if(cpu_busy < 0) cpu_busy = 0;
    if(cpu_busy > 100) cpu_busy = 100;
    uint64_t used_kb = system_info.mem_total_kb > system_info.mem_free_kb ?
        system_info.mem_total_kb - system_info.mem_free_kb : 0;
    snprintf(s, sizeof(s), "Processes: %d", process_count);
    text(16, 55, s, TEXT);
    snprintf(s, sizeof(s), "CPU busy: %d%%", cpu_busy);
    text(190, 55, s, GREEN);
    snprintf(s, sizeof(s), "Memory: %lu / %lu MB",
             (unsigned long)(used_kb / 1024), (unsigned long)(system_info.mem_total_kb / 1024));
    text(340, 55, s, TEXT);
    snprintf(s, sizeof(s), "Uptime: %lu min", (unsigned long)(system_info.uptime_ms / 60000));
    text(610, 55, s, MUTED);

    /* Process table header */
    gui_fill(win, 0, 79, win->canvas.width, 22, HEADER);
    text(14, 86, "PID", MUTED);
    text(68, 86, "PPID", MUTED);
    text(124, 86, "STATE", MUTED);
    text(216, 86, "TYPE", MUTED);
    text(306, 86, "CPU AVG", MUTED);
    text(382, 86, "MEMORY", MUTED);
    text(480, 86, "NAME", MUTED);

    int visible = (win->canvas.height - LIST_Y - FOOTER_H - 8) / ROW_H;
    if(visible < 1) visible = 1;
    for(int row = 0; row < visible; row++) {
        int idx = scroll_offset + row;
        int y = LIST_Y + row * ROW_H;
        if(idx >= process_count) break;
        procinfo_t *p = &processes[idx];
        int chosen = p->pid == selected_pid;
        if(chosen) gui_fill(win, 0, y - 3, win->canvas.width, ROW_H, PANEL_ALT);
        else if(row & 1) gui_fill(win, 0, y - 3, win->canvas.width, ROW_H, 0x151F2C);

        uint64_t alive = system_info.uptime_ms > p->start_ms ? system_info.uptime_ms - p->start_ms : 0;
        unsigned long cpu = alive ? (unsigned long)(p->cpu_ms * 100 / alive) : 0;
        if(cpu > 999) cpu = 999;
        uint64_t mem = p->image_kb + p->stack_kb + p->canvas.heighteap_kb + p->kernel_stack_kb;
        const char *state = process_state(p);
        uint32_t state_color = p->killed ? RED : p->state == PROC_INFO_RUNNING ? GREEN : MUTED;
        snprintf(s, sizeof(s), "%d", p->pid); text(14, y, s, chosen ? TEXT : MUTED);
        snprintf(s, sizeof(s), "%d", p->ppid); text(68, y, s, MUTED);
        text(124, y, state, state_color);
        text(216, y, p->kernel ? "kernel" : p->background ? "background" : "program", MUTED);
        snprintf(s, sizeof(s), "%lu%%", cpu); text(306, y, s, cpu > 80 ? YELLOW : TEXT);
        snprintf(s, sizeof(s), "%lu KB", (unsigned long)mem); text(382, y, s, TEXT);
        text(480, y, p->name, chosen ? ACCENT : TEXT);
    }

    /* Selected process details */
    int fy = win->canvas.height - FOOTER_H;
    gui_fill(win, 0, fy, win->canvas.width, FOOTER_H, PANEL);
    gui_fill(win, 0, fy, win->canvas.width, 1, LINE);
    int idx = selected_index();
    if(idx >= 0) {
        procinfo_t *p = &processes[idx];
        snprintf(s, sizeof(s), "PID %d  %s  |  parent %d  |  %s", p->pid, p->name, p->ppid, process_state(p));
        text(14, fy + 9, s, ACCENT);
        snprintf(s, sizeof(s), "Image %lu KB   Stack %lu KB   Heap %lu KB   Kernel stack %lu KB",
                 (unsigned long)p->image_kb, (unsigned long)p->stack_kb,
                 (unsigned long)p->canvas.heighteap_kb, (unsigned long)p->kernel_stack_kb);
        text(14, fy + 29, s, TEXT);
        snprintf(s, sizeof(s), "CPU time %lu ms   Open files %d   Started at %lu ms",
                 (unsigned long)p->cpu_ms, p->open_files, (unsigned long)p->start_ms);
        text(14, fy + 49, s, TEXT);
        snprintf(s, sizeof(s), "Working directory: %.90s", p->cwd[0] ? p->cwd : "(kernel / unavailable)");
        text(14, fy + 69, s, MUTED);
    } else {
        text(14, fy + 20, "No process selected", MUTED);
    }

    gui_damage(win, 0, 0, 0, 0);
}

static void move_selection(int delta) {
    int idx = selected_index();
    if(idx < 0) return;
    idx += delta;
    if(idx < 0) idx = 0;
    if(idx >= process_count) idx = process_count - 1;
    if(idx < 0) return;
    selected_pid = processes[idx].pid;
    int visible = (win->canvas.height - LIST_Y - FOOTER_H - 8) / ROW_H;
    if(visible < 1) visible = 1;
    if(idx < scroll_offset) scroll_offset = idx;
    if(idx >= scroll_offset + visible) scroll_offset = idx - visible + 1;
    dirty = 1;
}

int main(void) {
    win = gui_create("Process Monitor", WIN_W, WIN_H, 0);
    if(!win) {
        printf("procmon: cannot connect to compositor: %s\n", strerror(errno));
        return 1;
    }

    refresh();
    while(1) {
        unsigned long now = ticks();
        if(now - last_refresh >= 1000) refresh();
        if(dirty && !win->frame_pending) {
            draw();
            dirty = 0;
        }

        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0) break;
        if(r == 0) continue;
        switch(ev.type) {
            case GUI_CLOSE:
                gui_destroy(win);
                gui_disconnect();
                return 0;
            case GUI_RESIZE:
                if(gui_resize(win, ev.w, ev.h) == 0) dirty = 1;
                break;
            case GUI_KEY:
                if(ev.value == 0) break;
                if(ev.code == KC_ESC || ev.code == KC_Q) {
                    gui_destroy(win); gui_disconnect(); return 0;
                } else if(ev.code == KC_UP) move_selection(-1);
                else if(ev.code == KC_DOWN) move_selection(1);
                else if(ev.code == KC_PAGEUP) move_selection(-8);
                else if(ev.code == KC_PAGEDOWN) move_selection(8);
                else if(ev.code == KC_F5) refresh();
                break;
            case GUI_WHEEL:
                scroll_offset -= ev.value * 3;
                if(scroll_offset < 0) scroll_offset = 0;
                {
                    int visible = (win->canvas.height - LIST_Y - FOOTER_H - 8) / ROW_H;
                    if(visible < 1) visible = 1;
                    if(scroll_offset > process_count - visible)
                        scroll_offset = process_count > visible ? process_count - visible : 0;
                }
                dirty = 1;
                break;
            case GUI_BUTTON:
                if(ev.value == 1 && ev.code == BTN_LEFT && ev.y >= LIST_Y - 3 && ev.y < win->canvas.height - FOOTER_H) {
                    int idx = scroll_offset + (ev.y - (LIST_Y - 3)) / ROW_H;
                    if(idx >= 0 && idx < process_count) {
                        selected_pid = processes[idx].pid;
                        dirty = 1;
                    }
                }
                break;
        }
    }
    gui_destroy(win);
    gui_disconnect();
    return 0;
}
