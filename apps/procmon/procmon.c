#include <gui_controls.h>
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
#include <proctext.h>
#include <errno.h>
#include <myos.h>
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
static procinfo_t snapshots[2][MAX_PROCS];
static procinfo_t *processes = snapshots[0];
static sysinfo_t system_info;
static int process_count;
static int selected_pid = -1;
static int scroll_offset;
static gui_redraw_t redraw = { .full = 1 };
static gui_widgets_t widgets;
static gui_list_view_t process_list;
static gui_label_t heading, help_label;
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
    for(int i = 1; i < process_count; i++) {
        if(processes[i-1].pid <= processes[i].pid) continue;
        procinfo_t t = processes[i];
        int j = i;
        while(j && processes[j-1].pid > t.pid) {
            processes[j] = processes[j-1];
            j--;
        }
        processes[j] = t;
    }
}

static unsigned long cpu_percent(const procinfo_t *p, uint64_t uptime) {
    uint64_t alive = uptime > p->start_ms ? uptime - p->start_ms : 0;
    uint64_t cpu = alive ? p->cpu_ms * 100 / alive : 0;
    return cpu > 999 ? 999 : cpu;
}

static uint64_t memory_kb(const procinfo_t *p) {
    return p->image_kb + p->stack_kb + p->heap_kb + p->mapped_kb + p->kernel_stack_kb;
}

static int busy(const sysinfo_t *s) {
    if(s->idle_ms >= s->uptime_ms) return 0;
    return (int)((s->uptime_ms - s->idle_ms) * 100 / s->uptime_ms);
}

static unsigned long used_mb(const sysinfo_t *s) {
    return s->mem_total_kb > s->mem_free_kb ? (s->mem_total_kb - s->mem_free_kb) / 1024 : 0;
}

static int selected_index(void);
static int visible_rows(void);

static void refresh(void) {
    int old_pid = selected_pid, old_idx = selected_index();
    int old_count = process_count, old_scroll = scroll_offset, was_failed = failed;
    sysinfo_t old = system_info;
    procinfo_t *prev = processes;
    processes = prev == snapshots[0] ? snapshots[1] : snapshots[0];
    process_count = proc_list(processes, MAX_PROCS);
    if(process_count < 0 || proc_sysinfo(&system_info) != 0) {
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

    int visible = visible_rows();
    scroll_offset = gui_list_scroll(scroll_offset, process_count, visible);
    last_refresh = ticks();
    if(failed != was_failed) gui_redraw_all(&redraw);
    if(failed || redraw.full) return;

    int width = win->canvas.width;
    if(old_count != process_count || busy(&old) != busy(&system_info) ||
       used_mb(&old) != used_mb(&system_info) ||
       old.mem_total_kb / 1024 != system_info.mem_total_kb / 1024 ||
       old.uptime_ms / 60000 != system_info.uptime_ms / 60000)
        gui_redraw_add(&redraw, win, (gui_rect_t){0, 55, width, 12});

    int idx = selected_index();
    for(int row = 0; row < visible; row++) {
        int a = old_scroll + row, b = scroll_offset + row;
        if(a >= old_count && b >= process_count) break;
        if(a < old_count && b < process_count) {
            const procinfo_t *p = &prev[a], *q = &processes[b];
            if((a == old_idx) == (b == idx) && p->pid == q->pid && p->ppid == q->ppid &&
               p->state == q->state && p->killed == q->killed && p->kernel == q->kernel &&
               p->background == q->background && !strcmp(p->name, q->name) &&
               memory_kb(p) == memory_kb(q) &&
               cpu_percent(p, old.uptime_ms) == cpu_percent(q, system_info.uptime_ms))
                continue;
        }
        gui_list_damage_row(&redraw, win, b, scroll_offset, visible, LIST_Y - 3, ROW_H);
    }
    if(old_pid != selected_pid ||
       (idx >= 0 && old_idx >= 0 && memcmp(&prev[old_idx], &processes[idx], sizeof(procinfo_t))))
        gui_redraw_add(&redraw, win, (gui_rect_t){0, win->canvas.height - FOOTER_H, width, FOOTER_H});
}

static int selected_index(void) {
    for(int i = 0; i < process_count; i++)
        if(processes[i].pid == selected_pid) return i;
    return -1;
}

static void text(gui_renderer_t *renderer, int x, int y, const char *s, uint32_t color) {
    gui_render_text_clipped(renderer, x, y, win->canvas.width - x, s, color, 1);
}

static void draw_process_row(gui_renderer_t *renderer, gui_rect_t rect, int idx, int chosen) {
    char s[128];
    int y = rect.y + 3;
    procinfo_t *p = &processes[idx];
    unsigned long cpu = cpu_percent(p, system_info.uptime_ms);
    uint64_t mem = memory_kb(p);
    const char *state = process_state(p);
    uint32_t state_color = p->killed ? RED : p->state == PROC_INFO_RUNNING ? GREEN : MUTED;
    snprintf(s, sizeof(s), "%d", p->pid); text(renderer, 14, y, s, chosen ? TEXT : MUTED);
    snprintf(s, sizeof(s), "%d", p->ppid); text(renderer, 68, y, s, MUTED);
    text(renderer, 124, y, state, state_color);
    text(renderer, 216, y, p->kernel ? "kernel" : p->background ? "background" : "program", MUTED);
    snprintf(s, sizeof(s), "%lu%%", cpu); text(renderer, 306, y, s, cpu > 80 ? YELLOW : TEXT);
    snprintf(s, sizeof(s), "%lu KB", (unsigned long)mem); text(renderer, 382, y, s, TEXT);
    gui_render_text(renderer, 480, y, rect.w - 488,
                               p->name, chosen ? ACCENT : TEXT, 1);
}

/* Placed relative to the window: they follow a resize by themselves. */
static void place_widgets(void) {
    gui_widget_place(&heading.widget, (gui_place_t){
        GUI_START(16), GUI_START(10), GUI_END(-16), GUI_START(22)});
    gui_widget_place(&help_label.widget, (gui_place_t){
        GUI_START(16), GUI_START(31), GUI_END(-16), GUI_START(43)});
    gui_widget_place(&process_list.widget, (gui_place_t){
        GUI_START(0), GUI_START(LIST_Y - 3), GUI_END(0), GUI_END(-FOOTER_H - 5)});
}

static int visible_rows(void) {
    return gui_list_rows(win->canvas.height - LIST_Y - FOOTER_H - 8, ROW_H);
}

static void selection_damage(int old, int old_scroll) {
    if(old_scroll != scroll_offset) gui_redraw_add(&redraw, win, process_list.widget.bounds);
    int visible = visible_rows();
    gui_list_damage_row(&redraw, win, old, scroll_offset, visible, LIST_Y - 3, ROW_H);
    gui_list_damage_row(&redraw, win, selected_index(), scroll_offset, visible, LIST_Y - 3, ROW_H);
    gui_redraw_add(&redraw, win, (gui_rect_t){0, win->canvas.height - FOOTER_H,
                                             win->canvas.width, FOOTER_H});
}

static void select_process(int idx) {
    int old = selected_index();
    if(old == idx) return;
    selected_pid = processes[idx].pid;
    selection_damage(old, scroll_offset);
}

static void draw(gui_window_t *win, gui_renderer_t *renderer) {
    char s[128];
    gui_render_fill(renderer, (gui_rect_t){0, 0, win->canvas.width, win->canvas.height}, BG);

    if(renderer->clip.y >= LIST_Y - 3 &&
       renderer->clip.y + renderer->clip.h <= win->canvas.height - FOOTER_H && !failed) {
        gui_widgets_paint(&widgets, renderer);
        return;
    }
    /* Top summary */
    gui_render_fill(renderer, (gui_rect_t){0, 0, win->canvas.width, 75}, PANEL);

    if(failed) {
        text(renderer, 16, 88, "Cannot read process information from /proc", RED);
        gui_widgets_paint(&widgets, renderer);
        return;
    }

    int cpu_busy = busy(&system_info);
    snprintf(s, sizeof(s), "Processes: %d", process_count);
    text(renderer, 16, 55, s, TEXT);
    snprintf(s, sizeof(s), "CPU busy: %d%%", cpu_busy);
    text(renderer, 190, 55, s, GREEN);
    snprintf(s, sizeof(s), "Memory: %lu / %lu MB",
             used_mb(&system_info), (unsigned long)(system_info.mem_total_kb / 1024));
    text(renderer, 340, 55, s, TEXT);
    snprintf(s, sizeof(s), "Uptime: %lu min", (unsigned long)(system_info.uptime_ms / 60000));
    text(renderer, 610, 55, s, MUTED);

    /* Process table header */
    gui_render_fill(renderer, (gui_rect_t){0, 79, win->canvas.width, 22}, HEADER);
    text(renderer, 14, 86, "PID", MUTED);
    text(renderer, 68, 86, "PPID", MUTED);
    text(renderer, 124, 86, "STATE", MUTED);
    text(renderer, 216, 86, "TYPE", MUTED);
    text(renderer, 306, 86, "CPU AVG", MUTED);
    text(renderer, 382, 86, "MEMORY", MUTED);
    text(renderer, 480, 86, "NAME", MUTED);

    /* Selected process details */
    int fy = win->canvas.height - FOOTER_H;
    gui_render_fill(renderer, (gui_rect_t){0, fy, win->canvas.width, FOOTER_H}, PANEL);
    gui_render_fill(renderer, (gui_rect_t){0, fy, win->canvas.width, 1}, LINE);
    int idx = selected_index();
    if(idx >= 0) {
        procinfo_t *p = &processes[idx];
        snprintf(s, sizeof(s), "PID %d  %s  |  parent %d  |  %s", p->pid, p->name, p->ppid, process_state(p));
        text(renderer, 14, fy + 9, s, ACCENT);
        snprintf(s, sizeof(s), "Image %lu KB   Stack %lu KB   Heap %lu KB   Mapped %lu KB   Kernel stack %lu KB",
                 (unsigned long)p->image_kb, (unsigned long)p->stack_kb,
                 (unsigned long)p->heap_kb, (unsigned long)p->mapped_kb, (unsigned long)p->kernel_stack_kb);
        text(renderer, 14, fy + 29, s, TEXT);
        snprintf(s, sizeof(s), "CPU time %lu ms   Open files %d   Started at %lu ms",
                 (unsigned long)p->cpu_ms, p->open_files, (unsigned long)p->start_ms);
        text(renderer, 14, fy + 49, s, TEXT);
        snprintf(s, sizeof(s), "Working directory: %.90s", p->cwd[0] ? p->cwd : "(kernel / unavailable)");
        text(renderer, 14, fy + 69, s, MUTED);
    } else {
        text(renderer, 14, fy + 20, "No process selected", MUTED);
    }
    gui_widgets_paint(&widgets, renderer);
}

static void move_selection(int delta) {
    int idx = selected_index();
    if(idx < 0) return;
    int old = idx, old_scroll = scroll_offset;
    idx += delta;
    if(idx < 0) idx = 0;
    if(idx >= process_count) idx = process_count - 1;
    if(idx == old) return;
    selected_pid = processes[idx].pid;
    scroll_offset = gui_list_reveal(scroll_offset, idx, process_count, visible_rows());
    selection_damage(old, old_scroll);
}

int main(void) {
    win = gui_create("Process Monitor", WIN_W, WIN_H, 0);
    if(!win) {
        printf("procmon: cannot connect to compositor: %s\n", strerror(errno));
        return 1;
    }

    gui_widgets_init(&widgets, win, &redraw);
    gui_label_init(&heading, (gui_rect_t){0}, "PROCESS MONITOR", ACCENT);
    gui_label_init(&help_label, (gui_rect_t){0},
                   "Live view of /proc   |   F5: refresh   Up/Down: select   Esc: close", MUTED);
    gui_list_view_init(&process_list, ROW_H, draw_process_row, select_process);
    process_list.selection = PANEL_ALT;
    process_list.stripe = 0x151F2C;
    gui_widget_attach(&widgets.root, &heading.widget);
    gui_widget_attach(&widgets.root, &help_label.widget);
    gui_widget_attach(&widgets.root, &process_list.widget);
    place_widgets();
    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);

    refresh();
    int done = 0;
    while(!done) {
        unsigned long now = ticks();
        if(now - last_refresh >= 1000) refresh();
        gui_list_view_update(&process_list, process_count, scroll_offset, selected_index());
        gui_redraw_render(&redraw, win, &renderer, draw);

        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0) break;
        if(r == 0 || ev.win != win->id || gui_widgets_event(&widgets, &ev)) continue;
        switch(ev.type) {
            case GUI_CLOSE:
                done = 1;
                break;
            case GUI_RESIZE:
                if(gui_resize(win, ev.w, ev.h) == 0) {
                    gui_widgets_layout(&widgets);
                    scroll_offset = gui_list_scroll(scroll_offset, process_count, visible_rows());
                }
                break;
            case GUI_KEY:
                if(ev.value == 0) break;
                if(ev.code == KC_ESC || ev.code == KC_Q) {
                    done = 1;
                } else if(ev.code == KC_UP) move_selection(-1);
                else if(ev.code == KC_DOWN) move_selection(1);
                else if(ev.code == KC_PAGEUP) move_selection(-8);
                else if(ev.code == KC_PAGEDOWN) move_selection(8);
                else if(ev.code == KC_F5) refresh();
                break;
            case GUI_WHEEL:
                if(ev.value) {
                    int offset = gui_list_scroll((int64_t)scroll_offset - (int64_t)ev.value * 3,
                                                 process_count, visible_rows());
                    if(offset != scroll_offset) gui_redraw_add(&redraw, win, process_list.widget.bounds);
                    scroll_offset = offset;
                }
                break;
        }
    }
    gui_widget_detach(&process_list.widget);
    gui_widget_detach(&heading.widget);
    gui_widget_detach(&help_label.widget);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    return 0;
}
