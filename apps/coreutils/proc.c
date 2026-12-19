#include "util.h"

/*
 * proc [-l]   processes: state, CPU use, memory
 *   -l: directory, open files and memory of every process
 * Everything comes from /proc (/proc/<pid>/status, /proc/uptime)
 */
static char *state_name(procinfo_t *p) {
    if(p->killed && p->state != PROC_INFO_STOPPED)
        return "stopping";
    switch(p->state) {
        case PROC_INFO_RUNNING: return "running";
        case PROC_INFO_NEW:     return "new";
        default:                return "stopped";
    }
}

int main(int argc, char **argv) {
    int longfmt = (argc > 1 && strcmp(argv[1], "-l") == 0);
    static procinfo_t list[64];
    sysinfo_t s;
    int n = proc_list(list, 64);
    if(n < 0 || proc_sysinfo(&s) != 0) {
        printf("proc: cannot read /proc\n");
        return 1;
    }

    // Sort by pid
    for(int i = 0; i < n; i++)
        for(int j = i + 1; j < n; j++)
            if(list[j].pid < list[i].pid) {
                procinfo_t t = list[i];
                list[i] = list[j];
                list[j] = t;
            }

    printf("  PID  PPID  STATE     TYPE     CPU   CPU TIME     MEMORY   STARTED   NAME\n");
    uint64_t total_mem = 0;
    for(int i = 0; i < n; i++) {
        procinfo_t *p = &list[i];
        uint64_t alive = s.uptime_ms - p->start_ms;
        int cpu = alive ? (int) (p->cpu_ms * 100 / alive) : 0;
        uint64_t mem_kb = p->image_kb + p->stack_kb + p->heap_kb + p->mapped_kb + p->kernel_stack_kb;
        total_mem += mem_kb;
        char t_cpu[24], t_start[24], mem[16];
        fmt_duration(t_cpu, sizeof(t_cpu), p->cpu_ms);
        fmt_duration(t_start, sizeof(t_start), p->start_ms);
        fmt_size(mem, sizeof(mem), mem_kb * 1024);
        printf("%5d %5d  %-8s  %-7s %3d%%  %9s  %9s  %8s   %s%s\n", p->pid, p->ppid, state_name(p),
               p->kernel ? "kernel" : (p->background ? "backgr." : "program"),
               cpu, t_cpu, mem, t_start, p->name, p->foreground ? " (keyboard)" : "");
        if(longfmt) {
            if(!p->kernel)
                printf("         directory: %s\n", p->cwd[0] ? p->cwd : "(devices)");
            if(p->kernel)
                printf("         kernel stack %lu KB\n", (unsigned long) p->kernel_stack_kb);
            else
                printf("         image %lu KB, stack %lu KB, heap %lu KB, mapped %lu KB, kernel stack %lu KB, %d open files\n",
                       (unsigned long) p->image_kb, (unsigned long) p->stack_kb, (unsigned long) p->heap_kb,
                       (unsigned long) p->mapped_kb,
                       (unsigned long) p->kernel_stack_kb, p->open_files);
        }
    }
    int busy = s.uptime_ms ? (int) ((s.uptime_ms - s.idle_ms) * 100 / s.uptime_ms) : 0;
    char up[24], mem[16];
    fmt_duration(up, sizeof(up), s.uptime_ms);
    fmt_size(mem, sizeof(mem), total_mem * 1024);
    printf("%d processes, %s of memory; up %s, CPU busy %d%% of the time\n", n, mem, up, busy);
    return 0;
}
