#include <gui_theme.h>
/*
 * procmon: process monitor of MyOS, built from libgui widgets.
 *
 * Tabs:
 *   Processes      every process (sortable table, CPU now from the change since
 *                  the last update) and the details of the selected one:
 *                  General (status), Threads, Handles, Memory (maps), Files
 *   Kernel objects objects per type, every live object with its peer, details
 *                  and the processes holding handles to it
 *   System         CPUs (load from the idle time of each), memory, interrupts,
 *                  kernel (clock, timers, random pool)
 *
 * Data: what the kernel tells about the system object and the processes
 * (mx_object_query, topics of object_info.h). Process menu: send SIGTERM,
 * SIGKILL, SIGINT, SIGHUP (not to the kernel's processes or init).
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <myos.h>
#include <libsys.h>
#include <gui.h>
#include <gui_controls.h>
#include <gui_layout.h>
#include <gui_app.h>
#include <gui_table.h>
#include <gui_menu.h>
#include <gui_menubar.h>
#include <input.h>

#define WIN_W       980
#define WIN_H       660

#define SUMMARY_Y   GUI_MENUBAR_HEIGHT
#define SUMMARY_H   44
#define TABS_Y      (SUMMARY_Y + SUMMARY_H)
#define CONTENT_Y   (TABS_Y + GUI_TABS_HEIGHT)
#define STATUS_H    24

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_GREEN     0x63D6A0
#define C_YELLOW    0xE9C46A
#define C_RED       0xEF7777

#define MAX_PROCS   64
#define MAX_THREADS 256
#define MAX_HANDLES 1024
#define MAX_MAPS    256
#define MAX_FILES   64
#define MAX_OBJECTS 4096
#define MAX_HOLDS   8192
#define MAX_CPUS    64
#define MAX_KV      96
#define MAX_IRQS    64

/* ---- Data ---- */

typedef struct {
    mx_process_record_t p;
    int cpu_permille;       /* since the last update */
} proc_row_t;

static proc_row_t procs[MAX_PROCS];             /* every process */
static int nprocs;
static proc_row_t rows[MAX_PROCS];              /* shown: filtered and sorted */
static int nrows;
static int selected_pid = -1;
static mx_handle_t system_object;
static mx_system_info_t sys;
static mx_memory_info_t mem;
static int show_kernel = 1, paused;
static unsigned long interval = 1000, last_refresh;

/* CPU time at the last update, for the CPU now columns */
typedef struct { int id; uint64_t cpu_ms; } sample_t;
static sample_t proc_prev[MAX_PROCS], thread_prev[MAX_THREADS];
static int nproc_prev, nthread_prev, thread_prev_pid = -1;
static uint64_t prev_uptime, thread_prev_uptime;

typedef struct {
    mx_thread_record_t t;
    int cpu_permille;
} thread_row_t;
static thread_row_t threads[MAX_THREADS];
static int nthreads;
static mx_handle_record_t handles[MAX_HANDLES];
static int nhandles;

static mx_map_record_t maps[MAX_MAPS];
static int nmaps;
static mx_file_record_t files[MAX_FILES];
static int nfiles;

/* Every handle of every process: who holds an object */
typedef struct {
    int pid;
    char name[16];
    mx_handle_record_t h;
} hold_t;
static hold_t holds[MAX_HOLDS];
static int nholds;

static mx_object_stats_t obj_stats;
static mx_object_record_t objects[MAX_OBJECTS];
static int nobjects_all;
static int obj_rows[MAX_OBJECTS];               /* indices of the shown ones */
static int nobj_rows;
static int type_filter;                         /* MX_OBJ_TYPE_NONE: all */
static uint64_t selected_koid;
static int holder_rows[MAX_HOLDS];
static int nholder_rows;

typedef struct {
    mx_cpu_record_t c;
    int busy_permille;
} cpu_row_t;
static cpu_row_t cpus[MAX_CPUS], cpus_prev[MAX_CPUS];
static int ncpus, ncpus_prev;
static uint64_t cpus_prev_uptime;
static int cpu_total_permille;

typedef struct {
    int n;
    char key[MAX_KV][40];
    char value[MAX_KV][128];
    int heading[MAX_KV];
} kv_t;
static kv_t general_kv, memory_kv, kernel_kv;

static mx_interrupt_record_t irqs[MAX_IRQS];
static int nirqs;

/* ---- Widgets ---- */

static gui_window_t *win;
static gui_redraw_t redraw = {.full = 1};
static gui_widgets_t widgets;
static gui_menubar_t menubar;
static gui_panel_t background, summary, content, status_bar;
static gui_meter_t cpu_meter, mem_meter;
static gui_label_t summary_label, status_label, mode_label;
static gui_tabs_t main_tabs, detail_tabs, sys_tabs;
static gui_panel_t proc_page, obj_page, sys_page, detail_area, sys_area;
static gui_split_view_t process_split, object_split, holders_split;
static gui_table_t proc_table, general_table, thread_table, handle_table, map_table, file_table;
static gui_table_t type_table, object_table, holder_table;
static gui_table_t cpu_table, memory_table, irq_table, kernel_table;
static char summary_text[160], status_text[160], mode_text[48];
static int done;

enum { TAB_PROCESSES, TAB_OBJECTS, TAB_SYSTEM };
enum { DETAIL_GENERAL, DETAIL_THREADS, DETAIL_HANDLES, DETAIL_MEMORY, DETAIL_FILES };
enum { SYS_CPUS, SYS_MEMORY, SYS_IRQS, SYS_KERNEL };

/* ---- Formatting ---- */

static void fmt_kb(char *out, size_t n, uint64_t kb) {
    if(kb >= 10 * 1024)
        snprintf(out, n, "%lu.%lu MB", (unsigned long)(kb / 1024), (unsigned long)(kb % 1024 * 10 / 1024));
    else
        snprintf(out, n, "%lu KB", (unsigned long)kb);
}

static void fmt_ms(char *out, size_t n, uint64_t ms) {
    if(ms >= 3600000)
        snprintf(out, n, "%lu:%02lu:%02lu", (unsigned long)(ms / 3600000),
                 (unsigned long)(ms / 60000 % 60), (unsigned long)(ms / 1000 % 60));
    else if(ms >= 60000)
        snprintf(out, n, "%lu:%02lu.%lu", (unsigned long)(ms / 60000),
                 (unsigned long)(ms / 1000 % 60), (unsigned long)(ms / 100 % 10));
    else
        snprintf(out, n, "%lu.%03lu s", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000));
}

static void fmt_pct(char *out, size_t n, int permille) {
    snprintf(out, n, "%d.%d%%", permille / 10, permille % 10);
}

static const char *signal_names[] = {
    "", "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT", "BUS", "FPE", "KILL", "USR1", "SEGV",
    "USR2", "PIPE", "ALRM", "TERM", "STKFLT", "CHLD", "CONT", "STOP", "TSTP", "TTIN",
    "TTOU", "URG", "XCPU", "XFSZ", "VTALRM", "PROF", "WINCH", "IO", "PWR", "SYS",
};

/* A signal set (bit sig - 1) as names: "INT TERM RT34" */
static void fmt_sigset(char *out, size_t n, uint64_t set) {
    size_t len = 0;
    out[0] = 0;
    if(!set) {
        snprintf(out, n, "-");
        return;
    }
    for(int sig = 1; sig <= 64 && len + 8 < n; sig++) {
        if(!(set & (1ULL << (sig - 1)))) continue;
        int w = sig < 32 ? snprintf(out + len, n - len, "%s%s", len ? " " : "", signal_names[sig])
                         : snprintf(out + len, n - len, "%sRT%d", len ? " " : "", sig);
        if(w < 0) break;
        len += (size_t)w;
    }
}

static void fmt_rights(char *out, uint32_t r) {
    static const char letters[] = "rwmdtWsk";
    for(int i = 0; i < 8; i++)
        out[i] = (r & (1u << i)) ? letters[i] : '-';
    out[8] = 0;
}

static void fmt_signals(char *out, size_t n, uint32_t s) {
    static const struct { uint32_t bit; const char *name; } names[] = {
        {MX_SIGNAL_READABLE, "readable"}, {MX_SIGNAL_WRITABLE, "writable"},
        {MX_SIGNAL_PEER_CLOSED, "peer-closed"}, {MX_SIGNAL_ERROR, "error"},
        {MX_SIGNAL_SIGNALED, "signaled"},
    };
    size_t len = 0;
    out[0] = 0;
    for(unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if(s & names[i].bit) {
            int w = snprintf(out + len, n - len, "%s%s", len ? " " : "", names[i].name);
            if(w < 0 || (size_t)w >= n - len) return;
            len += (size_t)w;
        }
    if(s & MX_SIGNAL_USER_ALL)
        snprintf(out + len, n - len, "%suser %02x", len ? " " : "", s >> 24);
    else if(!len)
        snprintf(out, n, "-");
}

static const char *tty_name(int tty, char *buf, size_t n) {
    if(tty < 0) return "-";
    if(tty == MX_TTY_SERIAL) return "ttyS0";
    snprintf(buf, n, "pts/%d", tty);
    return buf;
}

static const char *process_state(const mx_process_record_t *p) {
    if((p->flags & MX_PROCESS_KILLED) && p->state != MX_PROCESS_STOPPED) return "stopping";
    switch(p->state) {
        case MX_PROCESS_RUNNING: return p->active_threads ? "running" : "sleeping";
        case MX_PROCESS_NEW: return "new";
        default: return "stopped";
    }
}

static const char *process_type(const mx_process_record_t *p) {
    return p->flags & MX_PROCESS_KERNEL ? "kernel" : p->flags & MX_PROCESS_BACKGROUND ? "background" : "program";
}

static uint64_t memory_kb(const mx_process_record_t *p) {
    return p->image_kb + p->stack_kb + p->heap_kb + p->mapped_kb +
           p->kernel_stack_kb * (p->threads ? p->threads : 1);
}

static proc_row_t *find_proc(int pid) {
    for(int i = 0; i < nprocs; i++)
        if(procs[i].p.pid == pid) return &procs[i];
    return NULL;
}

static const char *proc_name(int pid) {
    proc_row_t *r = find_proc(pid);
    return r ? r->p.name : "?";
}

static proc_row_t *selected_proc(void) {
    return find_proc(selected_pid);
}

static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status_text, sizeof(status_text), fmt, ap);
    va_end(ap);
    gui_widget_invalidate(&status_label.widget);
}

/* CPU since the last sample of id (permille of one CPU), and the new sample */
static int cpu_since(sample_t *prev, int nprev, int id, uint64_t cpu_ms, uint64_t span_ms,
                     uint64_t alive_ms) {
    for(int i = 0; i < nprev; i++)
        if(prev[i].id == id) {
            if(!span_ms || cpu_ms < prev[i].cpu_ms) return 0;
            uint64_t v = (cpu_ms - prev[i].cpu_ms) * 1000 / span_ms;
            return v > 64000 ? 64000 : (int)v;
        }
    /* New: its average since it started */
    if(!alive_ms) return 0;
    uint64_t v = cpu_ms * 1000 / alive_ms;
    return v > 64000 ? 64000 : (int)v;
}

/* ---- Sorting ---- */

static int cmp_u64(uint64_t a, uint64_t b) { return a < b ? -1 : a > b; }

static int proc_compare(const void *pa, const void *pb) {
    const proc_row_t *a = pa, *b = pb;
    int c = 0;
    switch(proc_table.sort_column) {
        case 1: c = a->p.ppid - b->p.ppid; break;
        case 2: c = strcmp(a->p.name, b->p.name); break;
        case 3: c = strcmp(process_state(&a->p), process_state(&b->p)); break;
        case 4: c = strcmp(process_type(&a->p), process_type(&b->p)); break;
        case 5: c = (int)a->p.threads - (int)b->p.threads; break;
        case 6: c = a->cpu_permille - b->cpu_permille; break;
        case 7: c = cmp_u64(a->p.cpu_ms, b->p.cpu_ms); break;
        case 8: c = cmp_u64(memory_kb(&a->p), memory_kb(&b->p)); break;
        case 9: c = (int)a->p.handles - (int)b->p.handles; break;
        case 10: c = (int)a->p.files - (int)b->p.files; break;
        case 11: c = a->p.tty - b->p.tty; break;
    }
    if(c == 0) c = a->p.pid - b->p.pid;
    return proc_table.sort_descending ? -c : c;
}

static int thread_compare(const void *pa, const void *pb) {
    const thread_row_t *a = pa, *b = pb;
    int c = 0;
    switch(thread_table.sort_column) {
        case 1: c = (int)a->t.state - (int)b->t.state; break;
        case 2: c = a->t.cpu - b->t.cpu; break;
        case 3: c = a->cpu_permille - b->cpu_permille; break;
        case 4: c = cmp_u64(a->t.cpu_ms, b->t.cpu_ms); break;
        case 5: c = cmp_u64(a->t.sys_ms, b->t.sys_ms); break;
        case 6: c = strcmp(a->t.wait, b->t.wait); break;
        case 7: c = cmp_u64(a->t.voluntary_switches + a->t.involuntary_switches,
                            b->t.voluntary_switches + b->t.involuntary_switches); break;
        case 8: c = cmp_u64(a->t.stack_kb, b->t.stack_kb); break;
    }
    if(c == 0) c = a->t.tid - b->t.tid;
    return thread_table.sort_descending ? -c : c;
}

static int handle_compare(const void *pa, const void *pb) {
    const mx_handle_record_t *a = pa, *b = pb;
    int c = 0;
    switch(handle_table.sort_column) {
        case 0: c = a->handle - b->handle; break;
        case 1: c = (int)a->type - (int)b->type; break;
        case 2: c = cmp_u64(a->koid, b->koid); break;
        case 3: c = cmp_u64(a->rights, b->rights); break;
        case 4: c = cmp_u64(a->signals, b->signals); break;
        case 5: c = (int)a->handle_count - (int)b->handle_count; break;
        case 6: c = cmp_u64(a->peer_koid, b->peer_koid); break;
        case 7: c = strcmp(a->info, b->info); break;
    }
    if(c == 0) c = cmp_u64(a->koid, b->koid);
    return handle_table.sort_descending ? -c : c;
}

static int holder_count(uint64_t koid) {
    int n = 0;
    for(int i = 0; i < nholds; i++)
        if(holds[i].h.koid == koid) n++;
    return n;
}

static int object_compare(const void *pa, const void *pb) {
    const mx_object_record_t *a = &objects[*(const int *)pa], *b = &objects[*(const int *)pb];
    int c = 0;
    switch(object_table.sort_column) {
        case 1: c = (int)a->type - (int)b->type; break;
        case 2: c = (int)a->ref_count - (int)b->ref_count; break;
        case 3: c = (int)a->handle_count - (int)b->handle_count; break;
        case 4: c = cmp_u64(a->signals, b->signals); break;
        case 5: c = cmp_u64(a->peer_koid, b->peer_koid); break;
        case 6: c = strcmp(a->info, b->info); break;
        case 7: c = holder_count(a->koid) - holder_count(b->koid); break;
    }
    if(c == 0) c = cmp_u64(a->koid, b->koid);
    return object_table.sort_descending ? -c : c;
}

/* ---- Loading ---- */

/* A list (at most size bytes of it) or one record: how many, -1 on error */
static int query(mx_handle_t h, uint32_t topic, void *buf, size_t size) {
    uint32_t n = 0;
    return mx_object_query(h, topic, buf, size, &n, NULL) == MX_OK ? (int)n : -1;
}

/* A list about a process: how many. Why there is none goes into *why */
static int query_process(int pid, uint32_t topic, void *buf, size_t size, const char **why) {
    mx_handle_t h;
    mx_status_t st = mx_process_open(system_object, pid, &h);
    if(st != MX_OK) {
        if(why) *why = st == MX_ERR_ACCESS_DENIED ? "The process belongs to another user" : "The process has ended";
        return 0;
    }
    int n = query(h, topic, buf, size);
    mx_handle_close(h);
    return n < 0 ? 0 : n;
}

/* The same about the selected process, for a table: none is what it says then */
static int query_selected(gui_table_t *table, const char *none, uint32_t topic, void *buf, size_t size) {
    proc_row_t *r = selected_proc();
    table->empty_text = none;
    return r ? query_process(r->p.pid, topic, buf, size, &table->empty_text) : 0;
}

static void load_processes(void) {
    static mx_process_record_t list[MAX_PROCS];
    int n = query(system_object, MX_INFO_PROCESSES, list, sizeof(list));
    if(n < 0 || query(system_object, MX_INFO_SYSTEM, &sys, sizeof(sys)) < 0 ||
       query(system_object, MX_INFO_MEMORY, &mem, sizeof(mem)) < 0) {
        nprocs = nrows = 0;
        set_status("The kernel does not tell about the system");
        return;
    }
    uint64_t span = prev_uptime && sys.uptime_ms > prev_uptime ? sys.uptime_ms - prev_uptime : 0;
    nprocs = n;
    for(int i = 0; i < n; i++) {
        procs[i].p = list[i];
        uint64_t alive = sys.uptime_ms > list[i].start_ms ? sys.uptime_ms - list[i].start_ms : 0;
        procs[i].cpu_permille = cpu_since(proc_prev, nproc_prev, list[i].pid, list[i].cpu_ms, span, alive);
    }
    for(int i = 0; i < n; i++)
        proc_prev[i] = (sample_t){list[i].pid, list[i].cpu_ms};
    nproc_prev = n;
    prev_uptime = sys.uptime_ms;
}

/* Rows of the process table from procs: filter, sort, keep the selection */
static void build_proc_rows(void) {
    nrows = 0;
    for(int i = 0; i < nprocs; i++)
        if(show_kernel || !(procs[i].p.flags & MX_PROCESS_KERNEL)) rows[nrows++] = procs[i];
    if(proc_table.sort_column < 0) proc_table.sort_column = 0;
    qsort(rows, nrows, sizeof(rows[0]), proc_compare);
    int sel = -1;
    for(int i = 0; i < nrows; i++)
        if(rows[i].p.pid == selected_pid) sel = i;
    if(sel < 0 && nrows) {
        sel = 0;
        selected_pid = rows[0].p.pid;
    }
    if(!nrows) selected_pid = -1;
    gui_table_set_count(&proc_table, nrows);
    gui_table_set_selected(&proc_table, sel);
}

static void load_cpus(void) {
    static mx_cpu_record_t list[MAX_CPUS];
    memcpy(cpus_prev, cpus, sizeof(cpus));
    ncpus_prev = ncpus;
    ncpus = 0;
    int n = query(system_object, MX_INFO_CPUS, list, sizeof(list));
    for(int i = 0; i < n; i++)
        if(list[i].flags & MX_CPU_SCHEDULING) cpus[ncpus++].c = list[i];
    /* Busy = the part of the time each CPU was not idle */
    uint64_t span = cpus_prev_uptime && sys.uptime_ms > cpus_prev_uptime ? sys.uptime_ms - cpus_prev_uptime : 0;
    uint64_t idle_sum = 0, span_sum = 0;
    for(int i = 0; i < ncpus; i++) {
        cpu_row_t *c = &cpus[i];
        uint64_t idle = 0, s = span;
        int found = 0;
        for(int j = 0; j < ncpus_prev; j++)
            if(cpus_prev[j].c.id == c->c.id && c->c.idle_ms >= cpus_prev[j].c.idle_ms) {
                idle = c->c.idle_ms - cpus_prev[j].c.idle_ms;
                found = 1;
            }
        if(!found || !s) {
            idle = c->c.idle_ms;
            s = sys.uptime_ms;
        }
        if(idle > s) idle = s;
        c->busy_permille = s ? (int)((s - idle) * 1000 / s) : 0;
        idle_sum += idle;
        span_sum += s;
    }
    cpu_total_permille = span_sum ? (int)((span_sum - idle_sum) * 1000 / span_sum) : 0;
    cpus_prev_uptime = sys.uptime_ms;
}

static void load_threads(void) {
    proc_row_t *r = selected_proc();
    nthreads = 0;
    if(r) {
        static mx_thread_record_t list[MAX_THREADS];
        int n = query_selected(&thread_table, NULL, MX_INFO_PROCESS_THREADS, list, sizeof(list));
        uint64_t span = thread_prev_pid == r->p.pid && sys.uptime_ms > thread_prev_uptime
                        ? sys.uptime_ms - thread_prev_uptime : 0;
        for(int i = 0; i < n; i++) {
            threads[i].t = list[i];
            uint64_t alive = sys.uptime_ms > list[i].start_ms ? sys.uptime_ms - list[i].start_ms : 0;
            threads[i].cpu_permille = cpu_since(thread_prev, thread_prev_pid == r->p.pid ? nthread_prev : 0,
                                                list[i].tid, list[i].cpu_ms, span, alive);
        }
        for(int i = 0; i < n; i++)
            thread_prev[i] = (sample_t){list[i].tid, list[i].cpu_ms};
        nthread_prev = n;
        thread_prev_pid = r->p.pid;
        thread_prev_uptime = sys.uptime_ms;
        nthreads = n;
    }
    if(thread_table.sort_column < 0) thread_table.sort_column = 0;
    qsort(threads, nthreads, sizeof(threads[0]), thread_compare);
    gui_table_set_count(&thread_table, nthreads);
}

/* Every handle of every process (holders of objects, owners of peers) */
static void load_holds(void) {
    static mx_handle_record_t buf[MAX_HANDLES];
    nholds = 0;
    for(int i = 0; i < nprocs; i++) {
        const mx_process_record_t *p = &procs[i].p;
        int count = query_process(p->pid, MX_INFO_PROCESS_HANDLES, buf, sizeof(buf), NULL);
        for(int j = 0; j < count && nholds < MAX_HOLDS; j++) {
            hold_t *h = &holds[nholds++];
            h->pid = p->pid;
            snprintf(h->name, sizeof(h->name), "%s", p->name);
            h->h = buf[j];
        }
    }
}

/* "sh (5)" for the first holder of koid other than pid skip, "" if none */
static void holder_text(char *out, size_t n, uint64_t koid, int skip_pid) {
    out[0] = 0;
    size_t len = 0;
    int shown = 0, more = 0;
    for(int i = 0; i < nholds; i++) {
        if(holds[i].h.koid != koid || holds[i].pid == skip_pid) continue;
        if(shown == 3) {
            more++;
            continue;
        }
        int w = snprintf(out + len, n - len, "%s%s (%d)", shown ? ", " : "", holds[i].name, holds[i].pid);
        if(w < 0 || (size_t)w >= n - len) break;
        len += (size_t)w;
        shown++;
    }
    if(more) snprintf(out + len, n - len, " +%d", more);
}

static void load_handles(void) {
    nhandles = query_selected(&handle_table, "No handles", MX_INFO_PROCESS_HANDLES, handles, sizeof(handles));
    load_holds();
    if(handle_table.sort_column < 0) handle_table.sort_column = 0;
    qsort(handles, nhandles, sizeof(handles[0]), handle_compare);
    gui_table_set_count(&handle_table, nhandles);
}

static void load_maps(void) {
    nmaps = query_selected(&map_table, "No memory mappings (kernel thread)", MX_INFO_PROCESS_MAPS, maps, sizeof(maps));
    gui_table_set_count(&map_table, nmaps);
}

static void load_files(void) {
    nfiles = query_selected(&file_table, "No open files", MX_INFO_PROCESS_FILES, files, sizeof(files));
    gui_table_set_count(&file_table, nfiles);
}

static void kv_add(kv_t *kv, const char *key, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void kv_add(kv_t *kv, const char *key, const char *fmt, ...) {
    if(kv->n >= MAX_KV) return;
    snprintf(kv->key[kv->n], sizeof(kv->key[0]), "%s", key);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(kv->value[kv->n], sizeof(kv->value[0]), fmt, ap);
    va_end(ap);
    kv->heading[kv->n] = 0;
    kv->n++;
}

static void kv_heading(kv_t *kv, const char *title) {
    if(kv->n >= MAX_KV) return;
    snprintf(kv->key[kv->n], sizeof(kv->key[0]), "%s", title);
    kv->value[kv->n][0] = 0;
    kv->heading[kv->n] = 1;
    kv->n++;
}

static void kv_kb(kv_t *kv, const char *key, uint64_t kb) {
    char s[32];
    fmt_kb(s, sizeof(s), kb);
    kv_add(kv, key, "%s", s);
}

static void load_general(void) {
    kv_t *kv = &general_kv;
    kv->n = 0;
    proc_row_t *r = selected_proc();
    if(r) {
        mx_process_record_t *p = &r->p;
        char a[64], b[64], c[160];
        kv_heading(kv, "Process");
        kv_add(kv, "Name", "%s", p->name);
        kv_add(kv, "PID", "%d", p->pid);
        kv_add(kv, "Parent", "%d (%s)", p->ppid, p->ppid ? proc_name(p->ppid) : "kernel");
        kv_add(kv, "Process group / session", "%d / %d", p->pgid, p->sid);
        kv_add(kv, "Terminal", "%s%s", tty_name(p->tty, a, sizeof(a)),
               p->tty >= 0 ? (p->flags & MX_PROCESS_FOREGROUND ? ", foreground" : ", background") : "");
        kv_add(kv, "State", "%s", process_state(p));
        kv_add(kv, "Type", "%s", process_type(p));
        kv_add(kv, "Working directory", "%s", p->cwd);
        kv_heading(kv, "CPU");
        fmt_pct(a, sizeof(a), r->cpu_permille);
        kv_add(kv, "CPU now", "%s", a);
        fmt_ms(a, sizeof(a), p->cpu_ms);
        fmt_ms(b, sizeof(b), p->user_ms);
        fmt_ms(c, sizeof(c), p->sys_ms);
        kv_add(kv, "CPU time", "%s (program %s, kernel %s)", a, b, c);
        fmt_ms(a, sizeof(a), p->start_ms);
        fmt_ms(b, sizeof(b), sys.uptime_ms > p->start_ms ? sys.uptime_ms - p->start_ms : 0);
        kv_add(kv, "Started", "at %s of uptime, running for %s", a, b);
        kv_add(kv, "Threads", "%u (%u running or ready)", p->threads, p->active_threads);
        kv_heading(kv, "Memory");
        kv_kb(kv, "Total", memory_kb(p));
        kv_kb(kv, "Program image", p->image_kb);
        kv_kb(kv, "Heap (brk)", p->heap_kb);
        kv_kb(kv, "Main stack", p->stack_kb);
        kv_kb(kv, "Mapped (mmap)", p->mapped_kb);
        fmt_kb(a, sizeof(a), p->kernel_stack_kb);
        kv_add(kv, "Kernel stacks", "%s x %u", a, p->threads ? p->threads : 1);
        kv_heading(kv, "Resources");
        kv_add(kv, "Handles", "%u", p->handles);
        kv_add(kv, "Open files", "%u", p->files);
        kv_heading(kv, "Signals");
        fmt_sigset(c, sizeof(c), p->sig_pending);
        kv_add(kv, "Pending", "%s", c);
        fmt_sigset(c, sizeof(c), p->sig_blocked);
        kv_add(kv, "Blocked (main thread)", "%s", c);
        fmt_sigset(c, sizeof(c), p->sig_ignored);
        kv_add(kv, "Ignored", "%s", c);
        fmt_sigset(c, sizeof(c), p->sig_caught);
        kv_add(kv, "Caught (handler)", "%s", c);
    }
    gui_table_set_count(&general_table, kv->n);
    gui_widget_invalidate(&general_table.widget);
}

static void build_object_rows(void) {
    nobj_rows = 0;
    for(int i = 0; i < nobjects_all; i++)
        if(type_filter == MX_OBJ_TYPE_NONE || (int)objects[i].type == type_filter)
            obj_rows[nobj_rows++] = i;
    if(object_table.sort_column < 0) object_table.sort_column = 0;
    qsort(obj_rows, nobj_rows, sizeof(int), object_compare);
    int sel = -1;
    for(int i = 0; i < nobj_rows; i++)
        if(objects[obj_rows[i]].koid == selected_koid) sel = i;
    gui_table_set_count(&object_table, nobj_rows);
    gui_table_set_selected(&object_table, sel);
    if(sel < 0) selected_koid = 0;
}

static void build_holder_rows(void) {
    nholder_rows = 0;
    if(selected_koid)
        for(int i = 0; i < nholds; i++)
            if(holds[i].h.koid == selected_koid) holder_rows[nholder_rows++] = i;
    gui_table_set_count(&holder_table, nholder_rows);
}

static void load_objects(void) {
    query(system_object, MX_INFO_OBJECT_STATS, &obj_stats, sizeof(obj_stats));
    nobjects_all = query(system_object, MX_INFO_OBJECTS, objects, sizeof(objects));
    if(nobjects_all < 0) nobjects_all = 0;
    load_holds();
    gui_table_set_count(&type_table, MX_OBJ_TYPE_COUNT);
    gui_widget_invalidate(&type_table.widget);
    build_object_rows();
    build_holder_rows();
}

static void load_memory(void) {
    kv_t *kv = &memory_kv;
    kv->n = 0;
    kv_heading(kv, "Physical memory");
    kv_kb(kv, "Installed (firmware)", mem.installed_kb);
    kv_kb(kv, "Managed by the kernel", mem.total_kb);
    kv_kb(kv, "Used", mem.total_kb - mem.free_kb);
    kv_kb(kv, "Free", mem.free_kb);
    kv_add(kv, "Page size", "%u B", sys.page_size);
    kv_heading(kv, "Kernel");
    kv_kb(kv, "Kernel area", mem.kernel_area_kb);
    kv_kb(kv, "Kernel image", mem.kernel_image_kb);
    kv_kb(kv, "Kernel heap", mem.kernel_heap_kb);
    kv_kb(kv, "Kernel heap used", mem.kernel_heap_used_kb);
    kv_kb(kv, "Page cache", mem.page_cache_kb);
    kv_kb(kv, "Framebuffer", mem.framebuffer_kb);
    kv_heading(kv, "Processes");
    uint64_t image = 0, heap = 0, stack = 0, mapped = 0;
    for(int i = 0; i < nprocs; i++) {
        image += procs[i].p.image_kb;
        heap += procs[i].p.heap_kb;
        stack += procs[i].p.stack_kb;
        mapped += procs[i].p.mapped_kb;
    }
    kv_kb(kv, "Program images", image);
    kv_kb(kv, "Heaps", heap);
    kv_kb(kv, "Stacks", stack);
    kv_kb(kv, "Mapped", mapped);
    gui_table_set_count(&memory_table, kv->n);
    gui_widget_invalidate(&memory_table.widget);
}

static void add_timers(kv_t *kv) {
    mx_timer_info_t t;
    if(query(system_object, MX_INFO_TIMER, &t, sizeof(t)) < 0) return;
    kv_heading(kv, "Clock and timers");
    kv_add(kv, "Clock source", "%s, %lu Hz, resolution %u ns", t.clock_source, t.clock_hz, t.resolution_ns);
    kv_add(kv, "Event timer", "%s", t.event_timer);
    kv_add(kv, "TSC", "%lu Hz (%s), %s, CPUs %s", t.tsc_hz, t.tsc_from,
           t.flags & MX_TIMER_TSC_INVARIANT ? "invariant" : "not invariant",
           t.flags & MX_TIMER_TSC_IN_STEP ? "in step" : "NOT in step");
    if(t.lapic_hz) kv_add(kv, "Local APIC timer", "%lu Hz", t.lapic_hz);
    if(t.hpet_hz)
        kv_add(kv, "HPET", "%lu Hz, %d bit counter, %u comparators", t.hpet_hz,
               t.flags & MX_TIMER_HPET_64BIT ? 64 : 32, t.hpet_comparators);
    else
        kv_add(kv, "HPET", "none");
    if(t.pm_timer_port) kv_add(kv, "ACPI PM timer", "port 0x%x, %u bit", t.pm_timer_port, t.pm_timer_bits);
    kv_add(kv, "Interrupts between CPUs", "%s", t.flags & MX_TIMER_IPI_OK ? "work" :
           t.flags & MX_TIMER_LOCAL_APIC ? "failed" : "no local APIC");
    kv_add(kv, "Watchdog", "%s, %lu NMIs", t.flags & MX_TIMER_WATCHDOG ? "on" : "off", t.nmis);
    for(int i = 0; i < ncpus; i++) {
        const mx_cpu_record_t *c = &cpus[i].c;
        char name[16];
        snprintf(name, sizeof(name), "CPU %u", c->id);
        kv_add(kv, name, "APIC id %u, package %u, core %u, thread %u; %lu timer interrupts, %lu interrupts", c->apic_id,
               c->package_id, c->core_id, c->smt_id, c->timer_interrupts, c->interrupts);
    }
}

static void add_random(kv_t *kv) {
    mx_random_info_t r;
    if(query(system_object, MX_INFO_RANDOM, &r, sizeof(r)) < 0) return;
    kv_heading(kv, "Random numbers");
    if(r.flags & MX_RANDOM_READY)
        kv_add(kv, "Ready", "yes (%s, %lu ms after boot)", r.ready_by, r.ready_ms);
    else
        kv_add(kv, "Ready", "no");
    kv_add(kv, "Pool", "%u of %u bits credited", r.pool_bits, r.pool_size_bits);
    kv_add(kv, "CPU generator", "%s%s%s", r.flags & MX_RANDOM_RDSEED ? "RDSEED " : "",
           r.flags & MX_RANDOM_RDRAND ? "RDRAND" : "none", r.flags & MX_RANDOM_CPU_TRUSTED ? "" : " (not trusted)");
    kv_add(kv, "CPU jitter", "%lu samples, %lu bits", r.jitter_samples, r.jitter_bits);
    kv_add(kv, "Interrupts", "%lu times", r.interrupt_dumps);
    kv_add(kv, "Input events", "%lu", r.input_events);
    kv_add(kv, "Bytes of devices / programs", "%lu / %lu", r.device_bytes, r.user_bytes);
    kv_add(kv, "Reseeds", "%lu, the last %lu ms ago", r.reseeds, r.reseeded_ago_ms);
}

static void load_kernel(void) {
    kv_t *kv = &kernel_kv;
    kv->n = 0;
    char a[32];
    mx_display_info_t screen;
    kv_heading(kv, "System");
    kv_add(kv, "Version", "%s", sys.version);
    fmt_ms(a, sizeof(a), sys.uptime_ms);
    kv_add(kv, "Uptime", "%s", a);
    kv_add(kv, "CPUs scheduling", "%d", ncpus);
    kv_add(kv, "Processes / threads", "%u / %u", sys.processes, sys.threads);
    kv_add(kv, "Kernel objects", "%u", obj_stats.total);
    if(query(system_object, MX_INFO_DISPLAY, &screen, sizeof(screen)) > 0 && screen.bpp)
        kv_add(kv, "Screen", "%u x %u, %u bpp", screen.width, screen.height, screen.bpp);
    else
        kv_add(kv, "Screen", "none");
    add_timers(kv);
    add_random(kv);
    gui_table_set_count(&kernel_table, kv->n);
    gui_widget_invalidate(&kernel_table.widget);
}

static void load_irqs(void) {
    nirqs = query(system_object, MX_INFO_INTERRUPTS, irqs, sizeof(irqs));
    if(nirqs < 0) nirqs = 0;
    gui_table_set_count(&irq_table, nirqs);
    gui_widget_invalidate(&irq_table.widget);
}

static void update_summary(void) {
    char s[64];
    fmt_pct(s, sizeof(s), cpu_total_permille);
    char text[80];
    snprintf(text, sizeof(text), "CPU %s  (%d CPUs)", s, ncpus);
    gui_meter_set(&cpu_meter, cpu_total_permille, text);
    uint64_t used = mem.total_kb > mem.free_kb ? mem.total_kb - mem.free_kb : 0;
    snprintf(text, sizeof(text), "Memory %lu / %lu MB", (unsigned long)(used / 1024),
             (unsigned long)(mem.total_kb / 1024));
    gui_meter_set(&mem_meter, mem.total_kb ? (int)(used * 1000 / mem.total_kb) : 0, text);
    fmt_ms(s, sizeof(s), sys.uptime_ms);
    snprintf(summary_text, sizeof(summary_text),
             "Processes %d   Threads %u   Kernel objects %u   Uptime %s",
             nprocs, sys.threads, obj_stats.total, s);
    gui_widget_invalidate(&summary_label.widget);
}

/* The data of what is on the screen now */
static void load_view(void) {
    if(main_tabs.selected == TAB_PROCESSES) {
        switch(detail_tabs.selected) {
            case DETAIL_GENERAL: load_general(); break;
            case DETAIL_THREADS: load_threads(); break;
            case DETAIL_HANDLES: load_handles(); break;
            case DETAIL_MEMORY: load_maps(); break;
            case DETAIL_FILES: load_files(); break;
        }
    } else if(main_tabs.selected == TAB_OBJECTS) {
        load_objects();
    } else {
        switch(sys_tabs.selected) {
            case SYS_CPUS: gui_table_set_count(&cpu_table, ncpus); break;
            case SYS_MEMORY: load_memory(); break;
            case SYS_IRQS: load_irqs(); break;
            case SYS_KERNEL: load_kernel(); break;
        }
    }
}

static void refresh(void) {
    load_processes();
    load_cpus();
    if(main_tabs.selected != TAB_OBJECTS)
        query(system_object, MX_INFO_OBJECT_STATS, &obj_stats, sizeof(obj_stats));
    build_proc_rows();
    load_view();
    update_summary();
    gui_widget_invalidate(&cpu_table.widget);
    last_refresh = ticks();
}

static void update_mode(void) {
    if(paused) snprintf(mode_text, sizeof(mode_text), "Updates paused (F5: now)");
    else snprintf(mode_text, sizeof(mode_text), "Updated every %lu s", interval / 1000);
    gui_widget_invalidate(&mode_label.widget);
}

/* ---- Table cells ---- */

static void proc_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_process_record_t *p = &rows[row].p;
    switch(col) {
        case 0: snprintf(buf, n, "%d", p->pid); break;
        case 1: snprintf(buf, n, "%d", p->ppid); *color = C_MUTED; break;
        case 2: snprintf(buf, n, "%s", p->name); break;
        case 3:
            snprintf(buf, n, "%s", process_state(p));
            *color = p->flags & MX_PROCESS_KILLED ? C_RED : p->state == MX_PROCESS_RUNNING && p->active_threads ? C_GREEN : C_MUTED;
            break;
        case 4:
            snprintf(buf, n, "%s", process_type(p));
            *color = C_MUTED;
            break;
        case 5: snprintf(buf, n, "%u", p->threads); break;
        case 6:
            fmt_pct(buf, n, rows[row].cpu_permille);
            if(rows[row].cpu_permille >= 500) *color = C_YELLOW;
            break;
        case 7: fmt_ms(buf, n, p->cpu_ms); break;
        case 8: fmt_kb(buf, n, memory_kb(p)); break;
        case 9: snprintf(buf, n, "%u", p->handles); break;
        case 10: snprintf(buf, n, "%u", p->files); break;
        case 11: {
            char tmp[16];
            snprintf(buf, n, "%s", tty_name(p->tty, tmp, sizeof(tmp)));
            *color = C_MUTED;
            break;
        }
    }
}

static void kv_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    kv_t *kv = t->data;
    if(row >= kv->n) return;
    if(kv->heading[row]) {
        if(col == 0) snprintf(buf, n, "%s", kv->key[row]);
        *color = C_ACCENT;
        return;
    }
    if(col == 0) {
        snprintf(buf, n, "   %s", kv->key[row]);
        *color = C_MUTED;
    } else {
        snprintf(buf, n, "%s", kv->value[row]);
    }
}

static const char *thread_states[] = {"running", "ready", "sleeping", "exited"};

static void thread_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_thread_record_t *x = &threads[row].t;
    switch(col) {
        case 0:
            snprintf(buf, n, "%d%s", x->tid, x->tid == selected_pid ? " (main)" : "");
            break;
        case 1:
            snprintf(buf, n, "%s", x->state < 4 ? thread_states[x->state] : "?");
            *color = x->state == MX_THREAD_RUNNING ? C_GREEN : x->state == MX_THREAD_READY ? C_YELLOW :
                     x->state == MX_THREAD_EXITED ? C_RED : C_MUTED;
            break;
        case 2: snprintf(buf, n, "%d", x->cpu); break;
        case 3: fmt_pct(buf, n, threads[row].cpu_permille); break;
        case 4: fmt_ms(buf, n, x->cpu_ms); break;
        case 5: {
            char u[24], k[24];
            fmt_ms(u, sizeof(u), x->user_ms);
            fmt_ms(k, sizeof(k), x->sys_ms);
            snprintf(buf, n, "%s / %s", u, k);
            break;
        }
        case 6:
            if(x->state != MX_THREAD_SLEEPING) {
                snprintf(buf, n, "-");
                *color = C_MUTED;
            } else if(x->timeout_ms >= 0) {
                snprintf(buf, n, "%s, %ld ms left", x->wait, x->timeout_ms);
            } else {
                snprintf(buf, n, "%s", x->wait);
            }
            break;
        case 7:
            snprintf(buf, n, "%lu / %lu", (unsigned long)x->voluntary_switches,
                     (unsigned long)x->involuntary_switches);
            break;
        case 8:
            if(x->stack_kb) fmt_kb(buf, n, x->stack_kb);
            else snprintf(buf, n, "-");
            break;
        case 9:
            if(x->affinity == ~0ULL) snprintf(buf, n, "any");
            else snprintf(buf, n, "%lx", (unsigned long)x->affinity);
            break;
        case 10: {
            char sigs[96], pend[64];
            fmt_sigset(sigs, sizeof(sigs), x->sig_blocked);
            fmt_sigset(pend, sizeof(pend), x->sig_pending);
            if(x->sig_pending) snprintf(buf, n, "%s; pending %s", sigs, pend);
            else snprintf(buf, n, "%s", sigs);
            if(!x->sig_blocked && !x->sig_pending) *color = C_MUTED;
            break;
        }
        case 11:
            if(x->tls) snprintf(buf, n, "%lx", (unsigned long)x->tls);
            else snprintf(buf, n, "-");
            *color = C_MUTED;
            break;
    }
}

/* The kernel's details of an object; a process or thread gets its name */
static void info_text(char *out, size_t n, uint32_t type, const char *info) {
    const char *pid = strstr(info, "pid=");
    if((type == MX_OBJ_TYPE_PROCESS || type == MX_OBJ_TYPE_THREAD) && pid) {
        proc_row_t *r = find_proc(atoi(pid + 4));
        if(r) {
            snprintf(out, n, "%s (%s)", info, r->p.name);
            return;
        }
    }
    snprintf(out, n, "%s", info);
}

static void handle_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_handle_record_t *h = &handles[row];
    switch(col) {
        case 0: snprintf(buf, n, "%d", h->handle); break;
        case 1: snprintf(buf, n, "%s", mx_obj_type_name(h->type)); *color = C_ACCENT; break;
        case 2: snprintf(buf, n, "%lu", (unsigned long)h->koid); break;
        case 3: {
            char r[9];
            fmt_rights(r, h->rights);
            snprintf(buf, n, "%s", r);
            break;
        }
        case 4: fmt_signals(buf, n, h->signals); break;
        case 5: snprintf(buf, n, "%u", h->handle_count); break;
        case 6:
            if(h->peer_koid) {
                char who[96];
                holder_text(who, sizeof(who), h->peer_koid, -1);
                snprintf(buf, n, "%lu%s%s", (unsigned long)h->peer_koid, who[0] ? " in " : "", who);
            } else {
                snprintf(buf, n, "-");
                *color = C_MUTED;
            }
            break;
        case 7: {
            char who[96];
            holder_text(who, sizeof(who), h->koid, selected_pid);
            char info[96];
            info_text(info, sizeof(info), h->type, h->info);
            if(who[0]) snprintf(buf, n, "%s%sshared with %s", info, info[0] ? "; " : "", who);
            else snprintf(buf, n, "%s", info);
            break;
        }
    }
}

static void map_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_map_record_t *m = &maps[row];
    switch(col) {
        case 0: snprintf(buf, n, "%016lx", (unsigned long)m->start); break;
        case 1: snprintf(buf, n, "%016lx", (unsigned long)m->end); break;
        case 2: fmt_kb(buf, n, (m->end - m->start) / 1024); break;
        case 3: snprintf(buf, n, "%c%c%c%c", m->prot & MX_VM_PERM_READ ? 'r' : '-', m->prot & MX_VM_PERM_WRITE ? 'w' : '-',
                         m->prot & MX_VM_PERM_EXECUTE ? 'x' : '-', m->flags & MX_MAP_SHARED ? 's' : 'p'); break;
        case 4: snprintf(buf, n, "%lx", (unsigned long)m->offset); *color = C_MUTED; break;
        case 5:
            if(m->flags & MX_MAP_DEVICE) snprintf(buf, n, "device memory");
            else if(!m->fs[0]) snprintf(buf, n, "anonymous memory");
            else if(m->path[0]) snprintf(buf, n, "%s", m->path);
            else snprintf(buf, n, "%s, inode %lu", m->fs, (unsigned long)m->ino);
            break;
    }
}

static const char *file_kind(const char *fs) {
    if(!strcmp(fs, "pipefs")) return "pipe";
    if(!strcmp(fs, "sockfs")) return "socket";
    if(!strcmp(fs, "devpts")) return "terminal (pty)";
    if(!strcmp(fs, "devfs")) return "device";
    if(!strcmp(fs, "tmpfs")) return "file in memory";
    if(!strcmp(fs, "procfs") || !strcmp(fs, "proc")) return "kernel information";
    if(!strcmp(fs, "vmofs")) return "VMO";
    if(!strncmp(fs, "fat", 3)) return "file on disk";
    return "";
}

static void file_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_file_record_t *f = &files[row];
    switch(col) {
        case 0: snprintf(buf, n, "%d", f->fd); break;
        case 1: snprintf(buf, n, "%s%s", f->mode & MX_FILE_READ ? "r" : "-", f->mode & MX_FILE_WRITE ? "w" : "-"); break;
        case 2: snprintf(buf, n, "%s", f->fs); *color = C_ACCENT; break;
        case 3: snprintf(buf, n, "%lu", (unsigned long)f->ino); break;
        case 4:
            snprintf(buf, n, "%s%s", f->path[0] ? f->path : file_kind(f->fs),
                     f->fd <= 2 ? (f->fd == 0 ? " (stdin)" : f->fd == 1 ? " (stdout)" : " (stderr)") : "");
            *color = C_MUTED;
            break;
    }
}

static void type_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    if(row == 0) {
        if(col == 0) snprintf(buf, n, "all");
        else if(col == 1) snprintf(buf, n, "%u", obj_stats.total);
        *color = C_ACCENT;
        return;
    }
    switch(col) {
        case 0: snprintf(buf, n, "%s", mx_obj_type_name(row)); break;
        case 1: snprintf(buf, n, "%u", obj_stats.live[row]); break;
        case 2: snprintf(buf, n, "%lu", (unsigned long)obj_stats.created[row]); *color = C_MUTED; break;
    }
}

static void object_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_object_record_t *o = &objects[obj_rows[row]];
    switch(col) {
        case 0: snprintf(buf, n, "%lu", (unsigned long)o->koid); break;
        case 1: snprintf(buf, n, "%s", mx_obj_type_name(o->type)); *color = C_ACCENT; break;
        case 2: snprintf(buf, n, "%u", o->ref_count); break;
        case 3:
            snprintf(buf, n, "%u", o->handle_count);
            if(!o->handle_count) *color = C_MUTED;
            break;
        case 4: fmt_signals(buf, n, o->signals); break;
        case 5:
            if(o->peer_koid) snprintf(buf, n, "%lu", (unsigned long)o->peer_koid);
            else {
                snprintf(buf, n, "-");
                *color = C_MUTED;
            }
            break;
        case 6: info_text(buf, n, o->type, o->info); break;
        case 7:
            holder_text(buf, n, o->koid, -1);
            if(!buf[0]) {
                snprintf(buf, n, o->handle_count ? "-" : "in flight / kernel");
                *color = C_MUTED;
            }
            break;
    }
}

static void holder_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    hold_t *h = &holds[holder_rows[row]];
    switch(col) {
        case 0: snprintf(buf, n, "%s", h->name); break;
        case 1: snprintf(buf, n, "%d", h->pid); break;
        case 2: snprintf(buf, n, "%d", h->h.handle); break;
        case 3: {
            char r[9];
            fmt_rights(r, h->h.rights);
            snprintf(buf, n, "%s", r);
            break;
        }
        case 4: fmt_signals(buf, n, h->h.signals); *color = C_MUTED; break;
    }
}

static void cpu_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_cpu_record_t *c = &cpus[row].c;
    switch(col) {
        case 0: snprintf(buf, n, "%u", c->id); break;
        case 1:
            fmt_pct(buf, n, cpus[row].busy_permille);
            if(cpus[row].busy_permille >= 800) *color = C_YELLOW;
            break;
        case 2:
            snprintf(buf, n, "%s", c->running);
            if(!c->running[0]) {
                snprintf(buf, n, "idle");
                *color = C_MUTED;
            }
            break;
        case 3: snprintf(buf, n, "%u", c->queued); break;
        case 4: snprintf(buf, n, "%u", c->load); break;
        case 5: snprintf(buf, n, "%lu", (unsigned long)c->switches); break;
        case 6: snprintf(buf, n, "%lu", (unsigned long)c->wakeups); break;
        case 7: snprintf(buf, n, "%lu / %lu", (unsigned long)c->pulled, (unsigned long)c->pushed); break;
        case 8: fmt_ms(buf, n, c->idle_ms); *color = C_MUTED; break;
    }
}

static void irq_cell(gui_table_t *t, int row, int col, char *buf, size_t n, uint32_t *color) {
    (void)t;
    mx_interrupt_record_t *q = &irqs[row];
    switch(col) {
        case 0: snprintf(buf, n, "0x%02x", q->vector); break;
        case 1: snprintf(buf, n, "%lu", (unsigned long)q->count); break;
        case 2:
            if(q->target_cpu >= 0) snprintf(buf, n, "%d", q->target_cpu);
            else snprintf(buf, n, "-");
            *color = C_MUTED;
            break;
        case 3: snprintf(buf, n, "%s", q->name); break;
    }
}

/* ---- Selection and actions ---- */

static void select_process(int pid) {
    if(pid == selected_pid) return;
    selected_pid = pid;
    thread_prev_pid = -1;
    load_view();
}

static void proc_selected(gui_table_t *t, int row) {
    (void)t;
    if(row >= 0 && row < nrows) select_process(rows[row].p.pid);
}

static void proc_sorted(gui_table_t *t, int col) {
    (void)t;
    (void)col;
    build_proc_rows();
}

static void thread_sorted(gui_table_t *t, int col) {
    (void)t;
    (void)col;
    qsort(threads, nthreads, sizeof(threads[0]), thread_compare);
    gui_widget_invalidate(&thread_table.widget);
}

static void handle_sorted(gui_table_t *t, int col) {
    (void)t;
    (void)col;
    qsort(handles, nhandles, sizeof(handles[0]), handle_compare);
    gui_widget_invalidate(&handle_table.widget);
}

static void object_sorted(gui_table_t *t, int col) {
    (void)t;
    (void)col;
    build_object_rows();
}

static void type_selected(gui_table_t *t, int row) {
    (void)t;
    type_filter = row;
    build_object_rows();
    build_holder_rows();
}

static void object_selected(gui_table_t *t, int row) {
    (void)t;
    selected_koid = row >= 0 && row < nobj_rows ? objects[obj_rows[row]].koid : 0;
    build_holder_rows();
}

/* Show an object: all types, selected, its holders below */
static void show_object(uint64_t koid) {
    if(!koid) return;
    gui_tabs_select(&main_tabs, TAB_OBJECTS);
    type_filter = MX_OBJ_TYPE_NONE;
    gui_table_set_selected(&type_table, 0);
    selected_koid = koid;
    build_object_rows();
    build_holder_rows();
    if(!selected_koid) set_status("Object %lu is gone", (unsigned long)koid);
    gui_widget_focus(&widgets, &object_table.widget);
}

/* Show a process: Processes tab, selected, detail tab */
static void show_process(int pid, int detail) {
    if(!find_proc(pid)) {
        set_status("Process %d is gone", pid);
        return;
    }
    if(!show_kernel && (find_proc(pid)->p.flags & MX_PROCESS_KERNEL)) {
        show_kernel = 1;
        build_proc_rows();
    }
    gui_tabs_select(&main_tabs, TAB_PROCESSES);
    selected_pid = pid;
    thread_prev_pid = -1;
    build_proc_rows();
    if(detail >= 0 && detail != detail_tabs.selected) gui_tabs_select(&detail_tabs, detail);
    else load_view();
    gui_widget_focus(&widgets, &proc_table.widget);
}

static void holder_activated(gui_table_t *t, int row) {
    (void)t;
    if(row < 0 || row >= nholder_rows) return;
    hold_t *h = &holds[holder_rows[row]];
    uint64_t koid = h->h.koid;
    show_process(h->pid, DETAIL_HANDLES);
    for(int i = 0; i < nhandles; i++)
        if(handles[i].koid == koid) gui_table_set_selected(&handle_table, i);
}

static void handle_activated(gui_table_t *t, int row) {
    (void)t;
    if(row >= 0 && row < nhandles) show_object(handles[row].koid);
}

static void proc_activated(gui_table_t *t, int row) {
    (void)t;
    (void)row;
    gui_tabs_select(&detail_tabs, DETAIL_GENERAL);
}

static void main_tab_changed(gui_tabs_t *t, int index) {
    (void)t;
    load_view();
    /* The page's main control: tables take the arrows, sub tabs Left/Right */
    gui_widget_t *focus = index == TAB_PROCESSES ? &proc_table.widget :
                          index == TAB_OBJECTS ? &object_table.widget : &sys_tabs.widget;
    gui_widget_focus(&widgets, focus);
}

static void sub_tab_changed(gui_tabs_t *t, int index) {
    (void)t;
    (void)index;
    load_view();
}

static int may_signal(const mx_process_record_t *p) {
    return p && !(p->flags & MX_PROCESS_KERNEL) && p->pid != 1;
}

static void send_signal(int sig) {
    proc_row_t *r = selected_proc();
    if(!r) return;
    if(!may_signal(&r->p)) {
        set_status("%s (%d) can't be signalled from here", r->p.name, r->p.pid);
        return;
    }
    if(kill(r->p.pid, sig) < 0)
        set_status("Could not send SIG%s to %s (%d): %s", signal_names[sig], r->p.name, r->p.pid,
                   strerror(errno));
    else
        set_status("Sent SIG%s to %s (%d)", signal_names[sig], r->p.name, r->p.pid);
    refresh();
}

/* ---- Menus ---- */

enum {
    CMD_REFRESH = 1, CMD_QUIT,
    CMD_TERM, CMD_KILL, CMD_INT, CMD_HUP, CMD_PARENT, CMD_HANDLES, CMD_THREADS,
    CMD_PAUSE, CMD_FAST, CMD_NORMAL, CMD_SLOW, CMD_KERNEL,
    CMD_TAB_PROC, CMD_TAB_OBJ, CMD_TAB_SYS,
    CMD_OBJ_PEER, CMD_OBJ_HOLDER,
};

static const gui_menu_item_t file_menu[] = {
    {"&Refresh", "F5", CMD_REFRESH, 0},
    GUI_MENU_SEP,
    {"&Quit", "Ctrl+Q", CMD_QUIT, 0},
};

static const gui_menu_item_t process_menu[] = {
    {"&Terminate (SIGTERM)", NULL, CMD_TERM, 0},
    {"&Kill (SIGKILL)", NULL, CMD_KILL, 0},
    {"&Interrupt (SIGINT)", NULL, CMD_INT, 0},
    {"&Hang up (SIGHUP)", NULL, CMD_HUP, 0},
    GUI_MENU_SEP,
    {"Go to &parent", "Ctrl+P", CMD_PARENT, 0},
    {"T&hreads", "Ctrl+T", CMD_THREADS, 0},
    {"Ha&ndles", "Ctrl+H", CMD_HANDLES, 0},
};

static const gui_menu_item_t view_menu[] = {
    {"&Processes", "Alt+1", CMD_TAB_PROC, 0},
    {"Kernel &objects", "Alt+2", CMD_TAB_OBJ, 0},
    {"&System", "Alt+3", CMD_TAB_SYS, 0},
    GUI_MENU_SEP,
    {"Show &kernel threads", "Ctrl+K", CMD_KERNEL, 0},
    GUI_MENU_SEP,
    {"P&ause updates", "Ctrl+Space", CMD_PAUSE, 0},
    {"Update every &1 s", NULL, CMD_FAST, 0},
    {"Update every &2 s", NULL, CMD_NORMAL, 0},
    {"Update every &5 s", NULL, CMD_SLOW, 0},
};

static const gui_menubar_menu_t menus[] = {
    GUI_MENUBAR_MENU("&File", file_menu),
    GUI_MENUBAR_MENU("&Process", process_menu),
    GUI_MENUBAR_MENU("&View", view_menu),
};

static const gui_menu_item_t object_menu[] = {
    {"Go to &peer", NULL, CMD_OBJ_PEER, 0},
    {"Go to &holder", NULL, CMD_OBJ_HOLDER, 0},
};

static mx_object_record_t *selected_object(void) {
    int row = object_table.selected;
    return row >= 0 && row < nobj_rows ? &objects[obj_rows[row]] : NULL;
}

static void command(int id, void *data) {
    (void)data;
    proc_row_t *r = selected_proc();
    switch(id) {
        case CMD_REFRESH: refresh(); break;
        case CMD_QUIT: done = 1; break;
        case CMD_TERM: send_signal(SIGTERM); break;
        case CMD_KILL: send_signal(SIGKILL); break;
        case CMD_INT: send_signal(SIGINT); break;
        case CMD_HUP: send_signal(SIGHUP); break;
        case CMD_PARENT:
            if(r && r->p.ppid) show_process(r->p.ppid, -1);
            break;
        case CMD_THREADS: show_process(selected_pid, DETAIL_THREADS); break;
        case CMD_HANDLES: show_process(selected_pid, DETAIL_HANDLES); break;
        case CMD_TAB_PROC: gui_tabs_select(&main_tabs, TAB_PROCESSES); break;
        case CMD_TAB_OBJ: gui_tabs_select(&main_tabs, TAB_OBJECTS); break;
        case CMD_TAB_SYS: gui_tabs_select(&main_tabs, TAB_SYSTEM); break;
        case CMD_KERNEL:
            show_kernel = !show_kernel;
            build_proc_rows();
            load_view();
            break;
        case CMD_PAUSE:
            paused = !paused;
            update_mode();
            break;
        case CMD_FAST: case CMD_NORMAL: case CMD_SLOW:
            interval = id == CMD_FAST ? 1000 : id == CMD_NORMAL ? 2000 : 5000;
            paused = 0;
            update_mode();
            break;
        case CMD_OBJ_PEER: {
            mx_object_record_t *o = selected_object();
            if(o && o->peer_koid) show_object(o->peer_koid);
            break;
        }
        case CMD_OBJ_HOLDER:
            if(nholder_rows) holder_activated(&holder_table, 0);
            break;
    }
}

static unsigned command_state(int id, void *data) {
    (void)data;
    proc_row_t *r = selected_proc();
    switch(id) {
        case CMD_TERM: case CMD_KILL: case CMD_INT: case CMD_HUP:
            return r && may_signal(&r->p) ? 0 : GUI_MENU_DISABLED;
        case CMD_PARENT: return r && r->p.ppid && find_proc(r->p.ppid) ? 0 : GUI_MENU_DISABLED;
        case CMD_THREADS: case CMD_HANDLES: return r ? 0 : GUI_MENU_DISABLED;
        case CMD_TAB_PROC: return main_tabs.selected == TAB_PROCESSES ? GUI_MENU_CHECKED : 0;
        case CMD_TAB_OBJ: return main_tabs.selected == TAB_OBJECTS ? GUI_MENU_CHECKED : 0;
        case CMD_TAB_SYS: return main_tabs.selected == TAB_SYSTEM ? GUI_MENU_CHECKED : 0;
        case CMD_KERNEL: return show_kernel ? GUI_MENU_CHECKED : 0;
        case CMD_PAUSE: return paused ? GUI_MENU_CHECKED : 0;
        case CMD_FAST: return !paused && interval == 1000 ? GUI_MENU_CHECKED : 0;
        case CMD_NORMAL: return !paused && interval == 2000 ? GUI_MENU_CHECKED : 0;
        case CMD_SLOW: return !paused && interval == 5000 ? GUI_MENU_CHECKED : 0;
        case CMD_OBJ_PEER: {
            mx_object_record_t *o = selected_object();
            return o && o->peer_koid ? 0 : GUI_MENU_DISABLED;
        }
        case CMD_OBJ_HOLDER: return nholder_rows ? 0 : GUI_MENU_DISABLED;
    }
    return 0;
}

static int open_menu(int x, int y, const gui_menu_item_t *table, int count) {
    if(count > GUI_MENU_MAX_ITEMS) count = GUI_MENU_MAX_ITEMS;
    return gui_menu_open_state(win, x, y, table, count, command, command_state, NULL) == 0;
}

static int proc_context(gui_widget_t *w, int x, int y) {
    (void)w;
    int row = gui_table_row_at(&proc_table, x, y);
    if(row >= 0) {
        gui_table_set_selected(&proc_table, row);
        select_process(rows[row].p.pid);
    }
    return open_menu(x, y, process_menu, sizeof(process_menu) / sizeof(process_menu[0]));
}

static int object_context(gui_widget_t *w, int x, int y) {
    (void)w;
    int row = gui_table_row_at(&object_table, x, y);
    if(row >= 0) {
        gui_table_set_selected(&object_table, row);
        object_selected(&object_table, row);
    }
    return open_menu(x, y, object_menu, sizeof(object_menu) / sizeof(object_menu[0]));
}

/* ---- Building the window ---- */

static const gui_table_column_t proc_columns[] = {
    {"PID", 56, GUI_ALIGN_RIGHT}, {"PPID", 56, GUI_ALIGN_RIGHT}, {"Name", 0, GUI_ALIGN_LEFT},
    {"State", 80, GUI_ALIGN_LEFT}, {"Type", 92, GUI_ALIGN_LEFT}, {"Thr", 44, GUI_ALIGN_RIGHT},
    {"CPU", 64, GUI_ALIGN_RIGHT}, {"CPU time", 84, GUI_ALIGN_RIGHT}, {"Memory", 86, GUI_ALIGN_RIGHT},
    {"Handles", 66, GUI_ALIGN_RIGHT}, {"Files", 50, GUI_ALIGN_RIGHT}, {"TTY", 60, GUI_ALIGN_LEFT},
};
static const gui_table_column_t kv_columns[] = {
    {"Field", 240, GUI_ALIGN_LEFT}, {"Value", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t thread_columns[] = {
    {"TID", 76, GUI_ALIGN_LEFT}, {"State", 70, GUI_ALIGN_LEFT}, {"CPU#", 48, GUI_ALIGN_RIGHT},
    {"CPU", 56, GUI_ALIGN_RIGHT}, {"CPU time", 74, GUI_ALIGN_RIGHT}, {"User / kernel", 120, GUI_ALIGN_RIGHT},
    {"Waits for", 140, GUI_ALIGN_LEFT}, {"Sleeps / preempts", 124, GUI_ALIGN_RIGHT},
    {"Stack", 60, GUI_ALIGN_RIGHT}, {"CPUs", 44, GUI_ALIGN_LEFT}, {"Blocked signals", 0, GUI_ALIGN_LEFT},
    {"TLS", 80, GUI_ALIGN_LEFT},
};
static const gui_table_column_t handle_columns[] = {
    {"Handle", 76, GUI_ALIGN_RIGHT}, {"Type", 70, GUI_ALIGN_LEFT}, {"Koid", 64, GUI_ALIGN_RIGHT},
    {"Rights", 82, GUI_ALIGN_LEFT}, {"Signals", 150, GUI_ALIGN_LEFT}, {"Count", 52, GUI_ALIGN_RIGHT},
    {"Peer", 170, GUI_ALIGN_LEFT}, {"Details", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t map_columns[] = {
    {"Start", 150, GUI_ALIGN_LEFT}, {"End", 150, GUI_ALIGN_LEFT}, {"Size", 86, GUI_ALIGN_RIGHT},
    {"Access", 64, GUI_ALIGN_LEFT}, {"Offset", 80, GUI_ALIGN_RIGHT}, {"Backing", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t file_columns[] = {
    {"FD", 50, GUI_ALIGN_RIGHT}, {"Mode", 60, GUI_ALIGN_LEFT}, {"Filesystem", 120, GUI_ALIGN_LEFT},
    {"Inode", 90, GUI_ALIGN_RIGHT}, {"Kind", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t type_columns[] = {
    {"Type", 0, GUI_ALIGN_LEFT}, {"Live", 60, GUI_ALIGN_RIGHT}, {"Created", 80, GUI_ALIGN_RIGHT},
};
static const gui_table_column_t object_columns[] = {
    {"Koid", 64, GUI_ALIGN_RIGHT}, {"Type", 70, GUI_ALIGN_LEFT}, {"Refs", 46, GUI_ALIGN_RIGHT},
    {"Handles", 64, GUI_ALIGN_RIGHT}, {"Signals", 130, GUI_ALIGN_LEFT}, {"Peer", 60, GUI_ALIGN_RIGHT},
    {"Details", 0, GUI_ALIGN_LEFT}, {"Held by", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t holder_columns[] = {
    {"Held by", 0, GUI_ALIGN_LEFT}, {"PID", 60, GUI_ALIGN_RIGHT}, {"Handle", 90, GUI_ALIGN_RIGHT},
    {"Rights", 90, GUI_ALIGN_LEFT}, {"Signals", 0, GUI_ALIGN_LEFT},
};
static const gui_table_column_t cpu_columns[] = {
    {"CPU", 50, GUI_ALIGN_RIGHT}, {"Busy", 70, GUI_ALIGN_RIGHT}, {"Running", 0, GUI_ALIGN_LEFT},
    {"Queued", 64, GUI_ALIGN_RIGHT}, {"Load", 56, GUI_ALIGN_RIGHT}, {"Switches", 100, GUI_ALIGN_RIGHT},
    {"Wakeups", 100, GUI_ALIGN_RIGHT}, {"Pulled / pushed", 120, GUI_ALIGN_RIGHT},
    {"Idle time", 100, GUI_ALIGN_RIGHT},
};
static const gui_table_column_t irq_columns[] = {
    {"Vector", 70, GUI_ALIGN_LEFT}, {"Count", 110, GUI_ALIGN_RIGHT}, {"To CPU", 70, GUI_ALIGN_RIGHT},
    {"Source", 0, GUI_ALIGN_LEFT},
};

#define COLUMNS(c) (c), (int)(sizeof(c) / sizeof((c)[0]))

static void table(gui_table_t *t, const gui_table_column_t *columns, int count,
                  void (*cell)(gui_table_t *, int, int, char *, size_t, uint32_t *), void *data) {
    gui_table_init(t, columns, count, data);
    t->cell = cell;
}

static void fill(gui_widget_t *w) {
    gui_widget_place(w, (gui_place_t){GUI_START(0), GUI_START(0), GUI_END(0), GUI_END(0)});
}

static void build(void) {
    gui_widgets_init(&widgets, win, &redraw);

    gui_panel_init(&background, C_BG, 0, 0);
    gui_widget_attach(&widgets.root, &background.widget);
    fill(&background.widget);

    gui_menubar_init(&menubar, menus, sizeof(menus) / sizeof(menus[0]), command, NULL);
    menubar.state = command_state;
    gui_menubar_attach(&widgets, &menubar);

    /* Summary: CPU and memory bars, counts */
    gui_panel_init(&summary, C_PANEL, C_LINE, GUI_PANEL_BOTTOM);
    gui_widget_attach(&background.widget, &summary.widget);
    gui_widget_place(&summary.widget, (gui_place_t){GUI_START(0), GUI_START(SUMMARY_Y), GUI_END(0),
                                                    GUI_START(SUMMARY_Y + SUMMARY_H)});
    gui_meter_init(&cpu_meter, 0x3F7F5F);
    gui_meter_init(&mem_meter, 0x35507A);
    gui_label_init(&summary_label, (gui_rect_t){0}, summary_text, C_MUTED);
    gui_widget_attach(&summary.widget, &cpu_meter.widget);
    gui_widget_attach(&summary.widget, &mem_meter.widget);
    gui_widget_attach(&summary.widget, &summary_label.widget);
    gui_widget_place(&cpu_meter.widget, (gui_place_t){GUI_START(12), GUI_START(11), GUI_START(232), GUI_START(33)});
    gui_widget_place(&mem_meter.widget, (gui_place_t){GUI_START(244), GUI_START(11), GUI_START(484), GUI_START(33)});
    gui_widget_place(&summary_label.widget, (gui_place_t){GUI_START(500), GUI_START(15), GUI_END(-12), GUI_START(31)});

    /* Status bar */
    gui_panel_init(&status_bar, C_PANEL, C_LINE, GUI_PANEL_TOP);
    gui_widget_attach(&background.widget, &status_bar.widget);
    gui_widget_place(&status_bar.widget, (gui_place_t){GUI_START(0), GUI_END(-STATUS_H), GUI_END(0), GUI_END(0)});
    gui_label_init(&status_label, (gui_rect_t){0}, status_text, C_MUTED);
    gui_label_init(&mode_label, (gui_rect_t){0}, mode_text, C_MUTED);
    gui_widget_attach(&status_bar.widget, &status_label.widget);
    gui_widget_attach(&status_bar.widget, &mode_label.widget);
    gui_widget_place(&status_label.widget, (gui_place_t){GUI_START(12), GUI_START(4), GUI_END(-220), GUI_END(-2)});
    gui_widget_place(&mode_label.widget, (gui_place_t){GUI_END(-210), GUI_START(4), GUI_END(-12), GUI_END(-2)});

    /* Pages */
    gui_panel_init(&content, C_BG, 0, 0);
    gui_widget_attach(&background.widget, &content.widget);
    gui_widget_place(&content.widget, (gui_place_t){GUI_START(0), GUI_START(CONTENT_Y), GUI_END(0),
                                                    GUI_END(-STATUS_H)});
    gui_tabs_init(&main_tabs, main_tab_changed, NULL);
    gui_widget_attach(&background.widget, &main_tabs.widget);
    gui_widget_place(&main_tabs.widget, (gui_place_t){GUI_START(0), GUI_START(TABS_Y), GUI_END(0), GUI_START(CONTENT_Y)});

    /* Processes: the table over the selected one's details */
    gui_panel_init(&proc_page, C_BG, 0, 0);
    gui_widget_attach(&content.widget, &proc_page.widget);
    fill(&proc_page.widget);
    table(&proc_table, COLUMNS(proc_columns), proc_cell, NULL);
    proc_table.sortable = 1;
    proc_table.sort_column = 0;
    proc_table.select = proc_selected;
    proc_table.activate = proc_activated;
    proc_table.sort = proc_sorted;
    proc_table.empty_text = "The kernel does not tell about processes";
    proc_table.widget.context_menu = proc_context;
    gui_split_view_init(&process_split, (gui_rect_t){0}, GUI_VERTICAL, 480, 88, 112, NULL, NULL);
    gui_split_view_attach(&proc_page.widget, &process_split);
    fill(&process_split.widget);
    gui_widget_attach(&process_split.first, &proc_table.widget);
    fill(&proc_table.widget);
    gui_tabs_init(&detail_tabs, sub_tab_changed, NULL);
    gui_widget_attach(&process_split.second, &detail_tabs.widget);
    gui_widget_place(&detail_tabs.widget, (gui_place_t){GUI_START(0), GUI_START(0), GUI_END(0),
                                                        GUI_START(GUI_TABS_HEIGHT)});
    gui_panel_init(&detail_area, C_BG, 0, 0);
    gui_widget_attach(&process_split.second, &detail_area.widget);
    gui_widget_place(&detail_area.widget, (gui_place_t){GUI_START(0), GUI_START(GUI_TABS_HEIGHT),
                                                        GUI_END(0), GUI_END(0)});
    table(&general_table, COLUMNS(kv_columns), kv_cell, &general_kv);
    general_table.empty_text = "No process selected";
    table(&thread_table, COLUMNS(thread_columns), thread_cell, NULL);
    thread_table.sortable = 1;
    thread_table.sort_column = 0;
    thread_table.sort = thread_sorted;
    table(&handle_table, COLUMNS(handle_columns), handle_cell, NULL);
    handle_table.sortable = 1;
    handle_table.sort_column = 0;
    handle_table.sort = handle_sorted;
    handle_table.activate = handle_activated;
    table(&map_table, COLUMNS(map_columns), map_cell, NULL);
    table(&file_table, COLUMNS(file_columns), file_cell, NULL);
    gui_table_t *details[] = {&general_table, &thread_table, &handle_table, &map_table, &file_table};
    const char *detail_names[] = {"General", "Threads", "Handles", "Memory", "Files"};
    for(int i = 0; i < 5; i++) {
        gui_widget_attach(&detail_area.widget, &details[i]->widget);
        fill(&details[i]->widget);
        gui_tabs_add(&detail_tabs, detail_names[i], &details[i]->widget);
    }

    /* Kernel objects: types | objects over their holders */
    gui_panel_init(&obj_page, C_BG, 0, 0);
    gui_widget_attach(&content.widget, &obj_page.widget);
    fill(&obj_page.widget);
    table(&type_table, COLUMNS(type_columns), type_cell, NULL);
    type_table.select = type_selected;
    gui_table_set_count(&type_table, MX_OBJ_TYPE_COUNT);
    gui_table_set_selected(&type_table, 0);
    gui_split_view_init(&object_split, (gui_rect_t){0}, GUI_HORIZONTAL, 240, 120, 220, NULL, NULL);
    gui_split_view_attach(&obj_page.widget, &object_split);
    fill(&object_split.widget);
    gui_widget_attach(&object_split.first, &type_table.widget);
    fill(&type_table.widget);
    gui_split_view_init(&holders_split, (gui_rect_t){0}, GUI_VERTICAL, 620, 88, 72, NULL, NULL);
    gui_split_view_attach(&object_split.second, &holders_split);
    fill(&holders_split.widget);
    table(&object_table, COLUMNS(object_columns), object_cell, NULL);
    object_table.sortable = 1;
    object_table.sort_column = 0;
    object_table.select = object_selected;
    object_table.sort = object_sorted;
    object_table.empty_text = "No objects";
    object_table.widget.context_menu = object_context;
    gui_widget_attach(&holders_split.first, &object_table.widget);
    fill(&object_table.widget);
    table(&holder_table, COLUMNS(holder_columns), holder_cell, NULL);
    holder_table.activate = holder_activated;
    holder_table.empty_text = "Select an object to see the handles to it";
    gui_widget_attach(&holders_split.second, &holder_table.widget);
    fill(&holder_table.widget);

    /* System */
    gui_panel_init(&sys_page, C_BG, 0, 0);
    gui_widget_attach(&content.widget, &sys_page.widget);
    fill(&sys_page.widget);
    gui_panel_init(&sys_area, C_BG, 0, 0);
    gui_tabs_init(&sys_tabs, sub_tab_changed, NULL);
    gui_widget_attach(&sys_page.widget, &sys_tabs.widget);
    gui_widget_place(&sys_tabs.widget, (gui_place_t){GUI_START(0), GUI_START(0), GUI_END(0), GUI_START(GUI_TABS_HEIGHT)});
    gui_widget_attach(&sys_page.widget, &sys_area.widget);
    gui_widget_place(&sys_area.widget, (gui_place_t){GUI_START(0), GUI_START(GUI_TABS_HEIGHT), GUI_END(0), GUI_END(0)});
    table(&cpu_table, COLUMNS(cpu_columns), cpu_cell, NULL);
    table(&memory_table, COLUMNS(kv_columns), kv_cell, &memory_kv);
    table(&irq_table, COLUMNS(irq_columns), irq_cell, NULL);
    irq_table.empty_text = "No interrupts";
    table(&kernel_table, COLUMNS(kv_columns), kv_cell, &kernel_kv);
    gui_table_t *sys_tables[] = {&cpu_table, &memory_table, &irq_table, &kernel_table};
    const char *sys_names[] = {"CPUs", "Memory", "Interrupts", "Kernel"};
    for(int i = 0; i < 4; i++) {
        gui_widget_attach(&sys_area.widget, &sys_tables[i]->widget);
        fill(&sys_tables[i]->widget);
        gui_tabs_add(&sys_tabs, sys_names[i], &sys_tables[i]->widget);
    }

    gui_tabs_add(&main_tabs, "Processes", &proc_page.widget);
    gui_tabs_add(&main_tabs, "Kernel objects", &obj_page.widget);
    gui_tabs_add(&main_tabs, "System", &sys_page.widget);
    gui_widget_focus(&widgets, &proc_table.widget);
}

static void draw(gui_window_t *w, gui_renderer_t *renderer) {
    (void)w;
    gui_widgets_paint(&widgets, renderer);
}

/* Keys the widgets left: tab switching and the old shortcuts */
static void key(const gui_event_t *ev) {
    if(!ev->value) return;
    int ctrl = ev->mods & INPUT_MOD_CTRL;
    if(ctrl && ev->code == KC_PAGEUP)
        gui_tabs_select(&main_tabs, main_tabs.selected > 0 ? main_tabs.selected - 1 : 2);
    else if(ctrl && ev->code == KC_PAGEDOWN)
        gui_tabs_select(&main_tabs, (main_tabs.selected + 1) % 3);
    else if(!ctrl && (ev->code == KC_ESC || ev->code == KC_Q))
        done = 1;
}

static void app_event(const gui_event_t *ev, void *data) {
    (void)data;
    if(ev->type == GUI_CLOSE) done = 1;
    else if(ev->type == GUI_KEY) key(ev);
}

int main(void) {
    mx_status_t st = mx_system_open(&system_object);
    if(st != MX_OK) {
        printf("procmon: cannot look at the system: %s\n", strerror(mx_status_to_errno(st)));
        return 1;
    }
    if(gui_connect() < 0) {
        printf("procmon: cannot connect to compositor: %s\n", strerror(errno));
        return 1;
    }
    win = gui_create("Process Monitor", WIN_W, WIN_H, 0);
    if(!win) {
        printf("procmon: cannot create window: %s\n", strerror(errno));
        gui_disconnect();
        return 1;
    }
    build();
    snprintf(status_text, sizeof(status_text), "Double click: details. Right click: actions.");
    update_mode();
    refresh();

    gui_renderer_t renderer;
    gui_renderer_init_software(&renderer, &win->canvas);
    gui_app_t app;
    gui_app_window_t entry = {0};
    gui_app_init(&app);
    int result = gui_app_add_window(&app, &entry, &widgets, &renderer, draw,
                                    app_event, NULL, GUI_APP_AUTO_RESIZE);
    while(result == 0 && !done) {
        if(!paused && ticks() - last_refresh >= interval) refresh();
        unsigned long wait = paused ? 1000 : interval - (ticks() - last_refresh);
        if(wait > interval) wait = 0;
        if(gui_app_step(&app, NULL, 0, (int)wait + 1) < 0) result = -1;
    }
    gui_app_remove_window(&entry);
    gui_menu_close();
    gui_widget_detach(&menubar.widget);
    gui_widget_detach(&background.widget);
    gui_renderer_destroy(&renderer);
    gui_destroy(win);
    gui_disconnect();
    return result < 0 ? 1 : 0;
}
